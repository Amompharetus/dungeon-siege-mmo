package main

import (
	"encoding/json"
	"errors"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"
)

type launcherDMMessage struct {
	ID        int64  `json:"id"`
	From      string `json:"from"`
	To        string `json:"to"`
	Text      string `json:"text"`
	Timestamp string `json:"ts"`
}

type launcherDMSummary struct {
	Unread      map[string]int               `json:"unread"`
	TotalUnread int                          `json:"total_unread"`
	Last        map[string]launcherDMMessage `json:"last"`
	LocalMode   bool                         `json:"local_mode,omitempty"`
}

type launcherDMListResp struct {
	With      string              `json:"with"`
	IsFriend  bool                `json:"is_friend"`
	Messages  []launcherDMMessage `json:"messages"`
	LocalMode bool                `json:"local_mode,omitempty"`
}

type launcherChatroomMsg struct {
	ID        int64  `json:"id"`
	From      string `json:"from"`
	Text      string `json:"text"`
	Timestamp string `json:"ts"`
}

type localDMStore struct {
	NextID   int64               `json:"next_id"`
	Messages []launcherDMMessage `json:"messages"`
}

var localDMMu sync.Mutex

func localDMPath() string {
	return filepath.Join(gameDir, "MMOProfile", "_dm_local.json")
}

func loadLocalDMsLocked() localDMStore {
	var st localDMStore
	b, err := os.ReadFile(localDMPath())
	if err != nil {
		return st
	}
	_ = json.Unmarshal(b, &st)
	if st.Messages == nil {
		st.Messages = []launcherDMMessage{}
	}
	return st
}

func saveLocalDMsLocked(st localDMStore) {
	p := localDMPath()
	_ = os.MkdirAll(filepath.Dir(p), 0o755)
	b, err := json.MarshalIndent(st, "", "  ")
	if err != nil {
		return
	}
	tmp := p + ".tmp"
	if os.WriteFile(tmp, b, 0o644) == nil {
		_ = os.Rename(tmp, p)
	}
}

func isPortalNotFound(err error) bool {
	var ae *apiError
	return errors.As(err, &ae) && ae.Code == http.StatusNotFound
}

func sanitizeLocalMsgText(raw string, maxRunes int) string {
	var b strings.Builder
	prevSpace := false
	n := 0
	for _, r := range strings.TrimSpace(raw) {
		if r == '\r' || r == '\n' || r == '\t' {
			r = ' '
		}
		if r < 0x20 || r == 0x7f {
			continue
		}
		if r == ' ' {
			if prevSpace {
				continue
			}
			prevSpace = true
		} else {
			prevSpace = false
		}
		b.WriteRune(r)
		n++
		if n >= maxRunes {
			break
		}
	}
	return strings.TrimSpace(b.String())
}

// ==================== DIRECT MESSAGES ====================

func (a *guiApp) handleDMSummary(w http.ResponseWriter, r *http.Request) {
	if settings.Token == "" || settings.Account == "" {
		writeJSON(w, http.StatusOK, launcherDMSummary{Unread: map[string]int{}, Last: map[string]launcherDMMessage{}})
		return
	}
	var out launcherDMSummary
	err := getJSON("/api/dm/summary", settings.Token, &out)
	if err == nil {
		if out.Unread == nil {
			out.Unread = map[string]int{}
		}
		if out.Last == nil {
			out.Last = map[string]launcherDMMessage{}
		}
		writeJSON(w, http.StatusOK, out)
		return
	}
	if isPortalNotFound(err) {
		localDMMu.Lock()
		st := loadLocalDMsLocked()
		localDMMu.Unlock()
		myKey := strings.ToLower(settings.Account)
		last := map[string]launcherDMMessage{}
		for _, m := range st.Messages {
			fk, tk := strings.ToLower(m.From), strings.ToLower(m.To)
			if fk == myKey {
				last[tk] = m
			} else if tk == myKey {
				last[fk] = m
			}
		}
		writeJSON(w, http.StatusOK, launcherDMSummary{
			Unread:      map[string]int{},
			TotalUnread: 0,
			Last:        last,
			LocalMode:   true,
		})
		return
	}
	writeJSON(w, http.StatusBadGateway, map[string]string{"error": err.Error()})
}

func (a *guiApp) handleGetDMMessages(w http.ResponseWriter, r *http.Request) {
	if settings.Token == "" || settings.Account == "" {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "Sign in first."})
		return
	}
	peer := strings.TrimSpace(r.URL.Query().Get("with"))
	if peer == "" {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Missing friend account."})
		return
	}
	after := strings.TrimSpace(r.URL.Query().Get("after"))
	markRead := strings.TrimSpace(r.URL.Query().Get("mark_read"))
	q := url.Values{}
	q.Set("with", peer)
	if after != "" {
		q.Set("after", after)
	}
	if markRead != "" {
		q.Set("mark_read", markRead)
	}

	var out launcherDMListResp
	err := getJSON("/api/dm/messages?"+q.Encode(), settings.Token, &out)
	if err == nil {
		if out.Messages == nil {
			out.Messages = []launcherDMMessage{}
		}
		writeJSON(w, http.StatusOK, out)
		return
	}
	if isPortalNotFound(err) {
		var afterID int64
		if parsed, perr := strconv.ParseInt(after, 10, 64); perr == nil && parsed > 0 {
			afterID = parsed
		}
		localDMMu.Lock()
		st := loadLocalDMsLocked()
		localDMMu.Unlock()
		myKey := strings.ToLower(settings.Account)
		peerKey := strings.ToLower(peer)
		msgs := make([]launcherDMMessage, 0, 16)
		for _, m := range st.Messages {
			fk, tk := strings.ToLower(m.From), strings.ToLower(m.To)
			if ((fk == myKey && tk == peerKey) || (fk == peerKey && tk == myKey)) && m.ID > afterID {
				msgs = append(msgs, m)
			}
		}
		writeJSON(w, http.StatusOK, launcherDMListResp{
			With:      peer,
			IsFriend:  true,
			Messages:  msgs,
			LocalMode: true,
		})
		return
	}
	msg := err.Error()
	var ae *apiError
	if errors.As(err, &ae) {
		msg = ae.Msg
	}
	writeJSON(w, http.StatusBadRequest, map[string]string{"error": msg})
}

func (a *guiApp) handleSendDM(w http.ResponseWriter, r *http.Request) {
	if settings.Token == "" || settings.Account == "" {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "Sign in first."})
		return
	}
	var req struct {
		To   string `json:"to"`
		Text string `json:"text"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	to := strings.TrimSpace(req.To)
	text := sanitizeLocalMsgText(req.Text, 600)
	if to == "" || text == "" {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Enter a message."})
		return
	}

	var out struct {
		OK      bool              `json:"ok"`
		Message launcherDMMessage `json:"message"`
	}
	err := postJSON("/api/dm/send", settings.Token, map[string]string{"to": to, "text": text}, &out)
	if err == nil {
		writeJSON(w, http.StatusOK, out)
		return
	}
	if isPortalNotFound(err) {
		localDMMu.Lock()
		st := loadLocalDMsLocked()
		st.NextID++
		msg := launcherDMMessage{
			ID:        st.NextID,
			From:      settings.Account,
			To:        to,
			Text:      text,
			Timestamp: time.Now().UTC().Format(time.RFC3339),
		}
		st.Messages = append(st.Messages, msg)
		if len(st.Messages) > 500 {
			st.Messages = st.Messages[len(st.Messages)-500:]
		}
		saveLocalDMsLocked(st)
		localDMMu.Unlock()
		writeJSON(w, http.StatusOK, map[string]any{
			"ok":         true,
			"message":    msg,
			"local_mode": true,
		})
		return
	}
	msg := err.Error()
	code := http.StatusBadRequest
	var ae *apiError
	if errors.As(err, &ae) {
		msg = ae.Msg
		if ae.Code >= 400 && ae.Code < 600 {
			code = ae.Code
		}
	}
	writeJSON(w, code, map[string]string{"error": msg})
}

// ==================== PUBLIC CHATROOM (EPHEMERAL) ====================

func (a *guiApp) refreshChatroomStatus() int {
	var res struct {
		OpenCount int `json:"open_count"`
	}
	err := getJSON("/api/chatroom/status", "", &res)
	a.chatroomMu.Lock()
	if err == nil {
		a.chatroomOpenCount = res.OpenCount
	} else if isPortalNotFound(err) {
		if a.chatroomJoined {
			a.chatroomOpenCount = 1
		} else {
			a.chatroomOpenCount = 0
		}
	}
	cnt := a.chatroomOpenCount
	a.chatroomMu.Unlock()
	return cnt
}

func (a *guiApp) leaveChatroom() int {
	a.chatroomMu.Lock()
	wasJoined := a.chatroomJoined
	a.chatroomJoined = false
	a.chatroomLocalMsgs = nil // Forget all messages immediately
	a.chatroomMu.Unlock()

	if wasJoined && settings.Token != "" {
		var res struct {
			OpenCount int `json:"open_count"`
		}
		if err := postJSON("/api/chatroom/leave", settings.Token, nil, &res); err == nil {
			a.chatroomMu.Lock()
			a.chatroomOpenCount = res.OpenCount
			cnt := a.chatroomOpenCount
			a.chatroomMu.Unlock()
			a.broadcast("state", a.snapshot())
			return cnt
		}
	}
	cnt := a.refreshChatroomStatus()
	a.broadcast("state", a.snapshot())
	return cnt
}

func (a *guiApp) handleChatroomStatus(w http.ResponseWriter, r *http.Request) {
	cnt := a.refreshChatroomStatus()
	writeJSON(w, http.StatusOK, map[string]any{"open_count": cnt})
}

func (a *guiApp) handleChatroomJoin(w http.ResponseWriter, r *http.Request) {
	if settings.Token == "" || settings.Account == "" {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "Sign in first."})
		return
	}
	a.chatroomMu.Lock()
	a.chatroomLocalMsgs = nil // Always start fresh with zero prior messages
	a.chatroomMu.Unlock()

	var res struct {
		Joined    bool  `json:"joined"`
		SinceID   int64 `json:"since_id"`
		OpenCount int   `json:"open_count"`
	}
	err := postJSON("/api/chatroom/join", settings.Token, nil, &res)
	if err == nil {
		a.chatroomMu.Lock()
		a.chatroomJoined = true
		a.chatroomOpenCount = res.OpenCount
		a.chatroomMu.Unlock()
		a.broadcast("state", a.snapshot())
		writeJSON(w, http.StatusOK, res)
		return
	}
	if isPortalNotFound(err) {
		a.chatroomMu.Lock()
		a.chatroomJoined = true
		a.chatroomOpenCount = 1
		sinceID := a.chatroomLocalID
		a.chatroomMu.Unlock()
		a.broadcast("state", a.snapshot())
		writeJSON(w, http.StatusOK, map[string]any{
			"joined":     true,
			"since_id":   sinceID,
			"open_count": 1,
			"local_mode": true,
		})
		return
	}
	msg := err.Error()
	var ae *apiError
	if errors.As(err, &ae) {
		msg = ae.Msg
	}
	writeJSON(w, http.StatusBadRequest, map[string]string{"error": msg})
}

func (a *guiApp) handleChatroomLeave(w http.ResponseWriter, r *http.Request) {
	cnt := a.leaveChatroom()
	writeJSON(w, http.StatusOK, map[string]any{
		"joined":     false,
		"open_count": cnt,
	})
}

func (a *guiApp) handleChatroomPoll(w http.ResponseWriter, r *http.Request) {
	if settings.Token == "" || settings.Account == "" {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "Sign in first."})
		return
	}
	after := strings.TrimSpace(r.URL.Query().Get("after"))
	q := ""
	if after != "" {
		q = "?after=" + url.QueryEscape(after)
	}
	var res struct {
		Joined    bool                  `json:"joined"`
		OpenCount int                   `json:"open_count"`
		Messages  []launcherChatroomMsg `json:"messages"`
	}
	err := getJSON("/api/chatroom/poll"+q, settings.Token, &res)
	if err == nil {
		if res.Messages == nil {
			res.Messages = []launcherChatroomMsg{}
		}
		a.chatroomMu.Lock()
		changed := a.chatroomOpenCount != res.OpenCount
		a.chatroomOpenCount = res.OpenCount
		a.chatroomJoined = res.Joined
		a.chatroomMu.Unlock()
		if changed {
			a.broadcast("state", a.snapshot())
		}
		writeJSON(w, http.StatusOK, res)
		return
	}
	if isPortalNotFound(err) {
		var afterID int64
		if parsed, perr := strconv.ParseInt(after, 10, 64); perr == nil && parsed > 0 {
			afterID = parsed
		}
		a.chatroomMu.Lock()
		joined := a.chatroomJoined
		out := make([]launcherChatroomMsg, 0, len(a.chatroomLocalMsgs))
		if joined {
			for _, m := range a.chatroomLocalMsgs {
				if m.ID > afterID {
					out = append(out, m)
				}
			}
		}
		cnt := 0
		if joined {
			cnt = 1
		}
		a.chatroomOpenCount = cnt
		a.chatroomMu.Unlock()
		writeJSON(w, http.StatusOK, map[string]any{
			"joined":     joined,
			"open_count": cnt,
			"messages":   out,
			"local_mode": true,
		})
		return
	}
	writeJSON(w, http.StatusBadGateway, map[string]string{"error": err.Error()})
}

func (a *guiApp) handleChatroomSend(w http.ResponseWriter, r *http.Request) {
	if settings.Token == "" || settings.Account == "" {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "Sign in first."})
		return
	}
	var req struct {
		Text string `json:"text"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	text := sanitizeLocalMsgText(req.Text, 400)
	if text == "" {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Enter a message."})
		return
	}
	var res struct {
		OK        bool                `json:"ok"`
		Message   launcherChatroomMsg `json:"message"`
		OpenCount int                 `json:"open_count"`
	}
	err := postJSON("/api/chatroom/send", settings.Token, map[string]string{"text": text}, &res)
	if err == nil {
		a.chatroomMu.Lock()
		a.chatroomOpenCount = res.OpenCount
		a.chatroomMu.Unlock()
		writeJSON(w, http.StatusOK, res)
		return
	}
	if isPortalNotFound(err) {
		a.chatroomMu.Lock()
		if !a.chatroomJoined {
			a.chatroomMu.Unlock()
			writeJSON(w, http.StatusForbidden, map[string]string{"error": "Open the Public Chatroom before sending messages."})
			return
		}
		a.chatroomLocalID++
		msg := launcherChatroomMsg{
			ID:        a.chatroomLocalID,
			From:      settings.Account,
			Text:      text,
			Timestamp: time.Now().UTC().Format(time.RFC3339),
		}
		a.chatroomLocalMsgs = append(a.chatroomLocalMsgs, msg)
		if len(a.chatroomLocalMsgs) > 100 {
			a.chatroomLocalMsgs = a.chatroomLocalMsgs[len(a.chatroomLocalMsgs)-100:]
		}
		a.chatroomMu.Unlock()
		writeJSON(w, http.StatusOK, map[string]any{
			"ok":         true,
			"message":    msg,
			"open_count": 1,
			"local_mode": true,
		})
		return
	}
	msg := err.Error()
	code := http.StatusBadRequest
	var ae *apiError
	if errors.As(err, &ae) {
		msg = ae.Msg
		if ae.Code >= 400 && ae.Code < 600 {
			code = ae.Code
		}
	}
	writeJSON(w, code, map[string]string{"error": msg})
}
