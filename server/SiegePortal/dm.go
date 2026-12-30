package main

import (
	"encoding/json"
	"io"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"
)

const (
	dmMaxStoredMessages = 5000
	dmMaxMessageLen     = 600
	dmRateWindow        = 10 * time.Second
	dmRateLimit         = 12
)

type dmMessage struct {
	ID        int64  `json:"id"`
	From      string `json:"from"`
	To        string `json:"to"`
	Text      string `json:"text"`
	Timestamp string `json:"ts"`
}

type dmStore struct {
	NextID   int64            `json:"next_id"`
	Messages []dmMessage      `json:"messages"`
	ReadAt   map[string]int64 `json:"read_at"` // "viewerLower|peerLower" -> last read message ID

	rate map[string][]time.Time `json:"-"`
}

func (p *Portal) dmPath() string {
	return filepath.Join(p.cfg.DataDir, "dm_messages.json")
}

func (p *Portal) ensureDMsLocked() {
	if p.dms == nil {
		p.dms = &dmStore{
			Messages: []dmMessage{},
			ReadAt:   map[string]int64{},
			rate:     map[string][]time.Time{},
		}
	}
	if p.dms.Messages == nil {
		p.dms.Messages = []dmMessage{}
	}
	if p.dms.ReadAt == nil {
		p.dms.ReadAt = map[string]int64{}
	}
	if p.dms.rate == nil {
		p.dms.rate = map[string][]time.Time{}
	}
}

func (p *Portal) loadDMs() {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.ensureDMsLocked()
	b, err := os.ReadFile(p.dmPath())
	if err != nil {
		return
	}
	var st dmStore
	if err := json.Unmarshal(b, &st); err != nil {
		log.Printf("dm: could not parse %s: %v", p.dmPath(), err)
		return
	}
	if st.Messages == nil {
		st.Messages = []dmMessage{}
	}
	if st.ReadAt == nil {
		st.ReadAt = map[string]int64{}
	}
	st.rate = map[string][]time.Time{}
	for _, m := range st.Messages {
		if m.ID > st.NextID {
			st.NextID = m.ID
		}
	}
	p.dms = &st
}

func (p *Portal) saveDMsLocked() error {
	p.ensureDMsLocked()
	b, err := json.MarshalIndent(p.dms, "", "  ")
	if err != nil {
		return err
	}
	return writeAtomic(p.dmPath(), b)
}

func dmReadKey(viewerLower, peerLower string) string {
	return viewerLower + "|" + peerLower
}

func sanitizeLauncherChatText(raw string, maxRunes int) string {
	var b strings.Builder
	prevSpace := false
	count := 0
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
		count++
		if count >= maxRunes {
			break
		}
	}
	return strings.TrimSpace(b.String())
}

func (p *Portal) renameDMsLocked(oldKey, oldName, newKey, newName string) {
	if oldKey == newKey || oldKey == "" || newKey == "" {
		return
	}
	p.ensureDMsLocked()
	changed := false
	for i := range p.dms.Messages {
		if strings.EqualFold(p.dms.Messages[i].From, oldKey) || strings.EqualFold(p.dms.Messages[i].From, oldName) {
			p.dms.Messages[i].From = newName
			changed = true
		}
		if strings.EqualFold(p.dms.Messages[i].To, oldKey) || strings.EqualFold(p.dms.Messages[i].To, oldName) {
			p.dms.Messages[i].To = newName
			changed = true
		}
	}
	newRead := make(map[string]int64, len(p.dms.ReadAt))
	for k, v := range p.dms.ReadAt {
		a, b, ok := strings.Cut(k, "|")
		if !ok {
			newRead[k] = v
			continue
		}
		if a == oldKey {
			a = newKey
			changed = true
		}
		if b == oldKey {
			b = newKey
			changed = true
		}
		nk := dmReadKey(a, b)
		if v > newRead[nk] {
			newRead[nk] = v
		}
	}
	p.dms.ReadAt = newRead
	if changed {
		_ = p.saveDMsLocked()
	}
}

// GET /api/dm/summary -> unread counts + latest message per friend
func (p *Portal) handleDMSummary(w http.ResponseWriter, r *http.Request, acct *Account) {
	myKey := strings.ToLower(acct.Name)
	p.mu.Lock()
	defer p.mu.Unlock()
	p.ensureDMsLocked()
	p.ensureFriendsLocked()

	unread := map[string]int{}
	last := map[string]dmMessage{}
	totalUnread := 0

	for _, m := range p.dms.Messages {
		fk := strings.ToLower(m.From)
		tk := strings.ToLower(m.To)
		var peer string
		incoming := false
		if fk == myKey {
			peer = tk
		} else if tk == myKey {
			peer = fk
			incoming = true
		} else {
			continue
		}
		last[peer] = m
		if incoming {
			readID := p.dms.ReadAt[dmReadKey(myKey, peer)]
			if m.ID > readID {
				unread[peer]++
				totalUnread++
			}
		}
	}

	jsonOut(w, map[string]any{
		"unread":       unread,
		"total_unread": totalUnread,
		"last":         last,
	})
}

// GET /api/dm/messages?with=<account>&after=<id>&mark_read=1
func (p *Portal) handleGetDMMessages(w http.ResponseWriter, r *http.Request, acct *Account) {
	myKey := strings.ToLower(acct.Name)
	peerRaw := strings.TrimSpace(r.URL.Query().Get("with"))
	peerKey := strings.ToLower(peerRaw)
	if peerKey == "" || peerKey == myKey {
		jsonErr(w, 400, "missing peer account")
		return
	}
	var afterID int64
	if rawAfter := strings.TrimSpace(r.URL.Query().Get("after")); rawAfter != "" {
		if parsed, err := strconv.ParseInt(rawAfter, 10, 64); err == nil && parsed > 0 {
			afterID = parsed
		}
	}
	markRead := r.URL.Query().Get("mark_read") != "0"

	p.mu.Lock()
	defer p.mu.Unlock()
	p.ensureDMsLocked()
	p.ensureFriendsLocked()

	peerName := p.canonicalAccountLocked(peerKey)
	isFriend := sliceContains(p.friends.Friends[myKey], peerKey)

	convo := make([]dmMessage, 0, 32)
	var latestID int64
	for _, m := range p.dms.Messages {
		fk := strings.ToLower(m.From)
		tk := strings.ToLower(m.To)
		if (fk == myKey && tk == peerKey) || (fk == peerKey && tk == myKey) {
			if m.ID > latestID {
				latestID = m.ID
			}
			if m.ID > afterID {
				convo = append(convo, m)
			}
		}
	}
	if len(convo) > 150 {
		convo = convo[len(convo)-150:]
	}

	if markRead && latestID > p.dms.ReadAt[dmReadKey(myKey, peerKey)] {
		p.dms.ReadAt[dmReadKey(myKey, peerKey)] = latestID
		_ = p.saveDMsLocked()
	}

	jsonOut(w, map[string]any{
		"with":      peerName,
		"is_friend": isFriend,
		"messages":  convo,
	})
}

// POST /api/dm/send {"to":"<account>","text":"..."}
func (p *Portal) handleSendDM(w http.ResponseWriter, r *http.Request, acct *Account) {
	var req struct {
		To   string `json:"to"`
		Text string `json:"text"`
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 8192)).Decode(&req); err != nil {
		jsonErr(w, 400, "bad request")
		return
	}
	myKey := strings.ToLower(acct.Name)
	targetKey := strings.ToLower(strings.TrimSpace(req.To))
	if targetKey == "" || targetKey == myKey {
		jsonErr(w, 400, "invalid recipient")
		return
	}
	text := sanitizeLauncherChatText(req.Text, dmMaxMessageLen)
	if text == "" {
		jsonErr(w, 400, "message cannot be empty")
		return
	}

	p.mu.Lock()
	p.ensureDMsLocked()
	p.ensureFriendsLocked()

	target := p.accounts[targetKey]
	if target == nil || target.Banned {
		p.mu.Unlock()
		jsonErr(w, 404, "recipient account not found")
		return
	}
	if !sliceContains(p.friends.Friends[myKey], targetKey) {
		p.mu.Unlock()
		jsonErr(w, 403, "you can only send direct messages to players on your friends list")
		return
	}

	now := time.Now().UTC()
	recent := p.dms.rate[myKey]
	kept := recent[:0]
	for _, ts := range recent {
		if now.Sub(ts) < dmRateWindow {
			kept = append(kept, ts)
		}
	}
	if len(kept) >= dmRateLimit {
		p.dms.rate[myKey] = kept
		p.mu.Unlock()
		jsonErr(w, 429, "sending messages too fast; please wait a moment")
		return
	}
	p.dms.rate[myKey] = append(kept, now)

	p.dms.NextID++
	msg := dmMessage{
		ID:        p.dms.NextID,
		From:      acct.Name,
		To:        target.Name,
		Text:      text,
		Timestamp: now.Format(time.RFC3339),
	}
	p.dms.Messages = append(p.dms.Messages, msg)
	if len(p.dms.Messages) > dmMaxStoredMessages {
		p.dms.Messages = p.dms.Messages[len(p.dms.Messages)-dmMaxStoredMessages:]
	}
	p.dms.ReadAt[dmReadKey(myKey, targetKey)] = msg.ID
	saveErr := p.saveDMsLocked()
	p.mu.Unlock()

	if saveErr != nil {
		log.Printf("dm: save failed: %v", saveErr)
		jsonErr(w, 500, "could not store direct message")
		return
	}

	// Mirror to chat_log.jsonl so the website GM Panel shows all friend DMs under Direct Messages.
	if err := p.recordChatLogEntry(chatLogEntry{
		Timestamp: msg.Timestamp,
		Shard:     "launcher",
		Channel:   "dm",
		Sender:    msg.From,
		Target:    msg.To,
		Message:   msg.Text,
	}); err != nil {
		log.Printf("dm: chat_log mirror warning: %v", err)
	}

	jsonOut(w, map[string]any{
		"ok":      true,
		"message": msg,
	})
}
