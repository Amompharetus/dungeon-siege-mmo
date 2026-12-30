package main

import (
	"bufio"
	"encoding/json"
	"io"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

const chatRetentionDays = 30

type chatIngestRequest struct {
	Channel string `json:"channel"`
	Sender  string `json:"sender"`
	Target  string `json:"target"`
	Message string `json:"message"`
	Raw     string `json:"raw"`
}

type chatLogEntry struct {
	Timestamp string `json:"ts"`
	Shard     string `json:"shard"`
	Channel   string `json:"channel"`
	Sender    string `json:"sender,omitempty"`
	Target    string `json:"target,omitempty"`
	Message   string `json:"message"`
	Raw       string `json:"raw,omitempty"`
}

var (
	chatLogMu        sync.Mutex
	chatLastPrune    time.Time
	chatWritesSinceP int
)

func (p *Portal) chatLogPath() string {
	return filepath.Join(p.cfg.DataDir, "chat_log.jsonl")
}

// POST /api/shard/chat (X-Shard-Id, X-Shard-Key)
// Appends a player chat event (public, whisper, lobby, lobby_whisper) to portal-data/chat_log.jsonl
// and prunes records older than 30 days.
func (p *Portal) handleShardChat(w http.ResponseWriter, r *http.Request) {
	entry, ok := p.checkShardAuth(r)
	if !ok {
		jsonErr(w, 403, "unknown shard or bad key")
		return
	}

	var req chatIngestRequest
	if err := json.NewDecoder(io.LimitReader(r.Body, 8192)).Decode(&req); err != nil {
		jsonErr(w, 400, "bad request")
		return
	}

	msg := strings.TrimSpace(req.Message)
	raw := strings.TrimSpace(req.Raw)
	if msg == "" && raw == "" {
		jsonErr(w, 400, "empty message")
		return
	}
	if msg == "" {
		msg = raw
	}
	if len(msg) > 1000 {
		msg = msg[:1000]
	}
	if len(raw) > 1000 {
		raw = raw[:1000]
	}

	ch := strings.ToLower(strings.TrimSpace(req.Channel))
	switch ch {
	case "public", "whisper", "lobby", "lobby_whisper":
	default:
		ch = "public"
	}

	rec := chatLogEntry{
		Timestamp: time.Now().UTC().Format(time.RFC3339),
		Shard:     strings.ToLower(strings.TrimSpace(entry.ID)),
		Channel:   ch,
		Sender:    strings.TrimSpace(req.Sender),
		Target:    strings.TrimSpace(req.Target),
		Message:   msg,
		Raw:       raw,
	}

	if err := p.recordChatLogEntry(rec); err != nil {
		log.Printf("chatlog: failed writing chat_log.jsonl: %v", err)
		jsonErr(w, 500, "write failed")
		return
	}

	jsonOut(w, map[string]any{"ok": true})
}

func (p *Portal) recordChatLogEntry(rec chatLogEntry) error {
	line, err := json.Marshal(rec)
	if err != nil {
		return err
	}
	chatLogMu.Lock()
	err = p.appendChatLogLocked(line)
	chatLogMu.Unlock()
	return err
}

func (p *Portal) appendChatLogLocked(line []byte) error {
	path := p.chatLogPath()
	if err := os.MkdirAll(filepath.Dir(path), 0755); err != nil {
		return err
	}
	f, err := os.OpenFile(path, os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0644)
	if err != nil {
		return err
	}
	_, werr := f.Write(append(line, '\n'))
	cerr := f.Close()
	if werr != nil {
		return werr
	}
	if cerr != nil {
		return cerr
	}

	chatWritesSinceP++
	if chatWritesSinceP >= 200 || time.Since(chatLastPrune) > 6*time.Hour {
		if err := pruneChatLogLocked(path, time.Now().UTC().AddDate(0, 0, -chatRetentionDays)); err != nil {
			log.Printf("chatlog: prune warning: %v", err)
		} else {
			chatWritesSinceP = 0
			chatLastPrune = time.Now()
		}
	}
	return nil
}

func pruneChatLogLocked(path string, cutoff time.Time) error {
	f, err := os.Open(path)
	if err != nil {
		if os.IsNotExist(err) {
			return nil
		}
		return err
	}
	var kept [][]byte
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 64*1024), 1024*1024)
	for sc.Scan() {
		rawLine := strings.TrimSpace(sc.Text())
		if rawLine == "" {
			continue
		}
		var rec chatLogEntry
		if err := json.Unmarshal([]byte(rawLine), &rec); err != nil {
			continue
		}
		ts, err := time.Parse(time.RFC3339, rec.Timestamp)
		if err != nil || ts.Before(cutoff) {
			continue
		}
		kept = append(kept, []byte(rawLine))
	}
	_ = f.Close()

	tmp := path + ".tmp"
	out, err := os.OpenFile(tmp, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0644)
	if err != nil {
		return err
	}
	for _, b := range kept {
		if _, err := out.Write(append(b, '\n')); err != nil {
			_ = out.Close()
			_ = os.Remove(tmp)
			return err
		}
	}
	if err := out.Close(); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	return os.Rename(tmp, path)
}
