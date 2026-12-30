package main

import (
	"encoding/json"
	"io"
	"log"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"
)

const (
	chatroomMemberTTL  = 15 * time.Second
	chatroomMaxHistory = 200
	chatroomMaxMsgLen  = 400
	chatroomRateWindow = 10 * time.Second
	chatroomRateLimit  = 8
)

type chatroomMessage struct {
	ID        int64  `json:"id"`
	From      string `json:"from"`
	Text      string `json:"text"`
	Timestamp string `json:"ts"`
}

type chatroomMember struct {
	Name     string
	LastSeen time.Time
	JoinedAt int64 // message ID watermark at join time; member never sees earlier messages
}

type publicChatroom struct {
	mu       sync.Mutex
	nextID   int64
	members  map[string]*chatroomMember
	messages []chatroomMessage
	rate     map[string][]time.Time
	nowFn    func() time.Time
}

func newPublicChatroom() *publicChatroom {
	return &publicChatroom{
		members:  map[string]*chatroomMember{},
		messages: make([]chatroomMessage, 0, 64),
		rate:     map[string][]time.Time{},
		nowFn:    func() time.Time { return time.Now().UTC() },
	}
}

func (p *Portal) ensureChatroom() *publicChatroom {
	if p.chatroom == nil {
		p.chatroom = newPublicChatroom()
	}
	return p.chatroom
}

func (c *publicChatroom) now() time.Time {
	if c.nowFn != nil {
		return c.nowFn()
	}
	return time.Now().UTC()
}

func (c *publicChatroom) pruneLocked(now time.Time) {
	for k, m := range c.members {
		if now.Sub(m.LastSeen) > chatroomMemberTTL {
			delete(c.members, k)
		}
	}
}

// GET /api/chatroom/status -> {"open_count": N}
func (p *Portal) handleChatroomStatus(w http.ResponseWriter, r *http.Request) {
	c := p.ensureChatroom()
	c.mu.Lock()
	c.pruneLocked(c.now())
	count := len(c.members)
	c.mu.Unlock()
	jsonOut(w, map[string]any{
		"open_count": count,
	})
}

// POST /api/chatroom/join -> registers member as having chatroom open; returns since_id watermark
// so only messages posted after this join moment are visible.
func (p *Portal) handleChatroomJoin(w http.ResponseWriter, r *http.Request, acct *Account) {
	key := strings.ToLower(acct.Name)
	c := p.ensureChatroom()
	c.mu.Lock()
	now := c.now()
	c.pruneLocked(now)
	sinceID := c.nextID
	c.members[key] = &chatroomMember{
		Name:     acct.Name,
		LastSeen: now,
		JoinedAt: sinceID,
	}
	count := len(c.members)
	c.mu.Unlock()

	jsonOut(w, map[string]any{
		"joined":     true,
		"since_id":   sinceID,
		"open_count": count,
	})
}

// POST /api/chatroom/leave -> removes member from open count immediately.
func (p *Portal) handleChatroomLeave(w http.ResponseWriter, r *http.Request, acct *Account) {
	key := strings.ToLower(acct.Name)
	c := p.ensureChatroom()
	c.mu.Lock()
	c.pruneLocked(c.now())
	delete(c.members, key)
	count := len(c.members)
	c.mu.Unlock()

	jsonOut(w, map[string]any{
		"joined":     false,
		"open_count": count,
	})
}

// GET /api/chatroom/poll?after=<id> -> heartbeats presence and returns messages strictly newer than max(after, joined_at).
func (p *Portal) handleChatroomPoll(w http.ResponseWriter, r *http.Request, acct *Account) {
	key := strings.ToLower(acct.Name)
	var afterID int64
	if raw := strings.TrimSpace(r.URL.Query().Get("after")); raw != "" {
		if parsed, err := strconv.ParseInt(raw, 10, 64); err == nil && parsed > 0 {
			afterID = parsed
		}
	}

	c := p.ensureChatroom()
	c.mu.Lock()
	now := c.now()
	c.pruneLocked(now)
	mem := c.members[key]
	if mem == nil {
		count := len(c.members)
		c.mu.Unlock()
		jsonOut(w, map[string]any{
			"joined":     false,
			"open_count": count,
			"messages":   []chatroomMessage{},
		})
		return
	}
	mem.LastSeen = now
	floorID := mem.JoinedAt
	if afterID > floorID {
		floorID = afterID
	}
	out := make([]chatroomMessage, 0, 16)
	for _, m := range c.messages {
		if m.ID > floorID {
			out = append(out, m)
		}
	}
	count := len(c.members)
	c.mu.Unlock()

	jsonOut(w, map[string]any{
		"joined":     true,
		"open_count": count,
		"messages":   out,
	})
}

// POST /api/chatroom/send {"text":"..."}
func (p *Portal) handleChatroomSend(w http.ResponseWriter, r *http.Request, acct *Account) {
	var req struct {
		Text string `json:"text"`
	}
	if err := json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req); err != nil {
		jsonErr(w, 400, "bad request")
		return
	}
	text := sanitizeLauncherChatText(req.Text, chatroomMaxMsgLen)
	if text == "" {
		jsonErr(w, 400, "message cannot be empty")
		return
	}

	key := strings.ToLower(acct.Name)
	c := p.ensureChatroom()
	c.mu.Lock()
	now := c.now()
	c.pruneLocked(now)
	mem := c.members[key]
	if mem == nil {
		c.mu.Unlock()
		jsonErr(w, 403, "open the Public Chatroom before sending messages")
		return
	}
	mem.LastSeen = now

	recent := c.rate[key]
	kept := recent[:0]
	for _, ts := range recent {
		if now.Sub(ts) < chatroomRateWindow {
			kept = append(kept, ts)
		}
	}
	if len(kept) >= chatroomRateLimit {
		c.rate[key] = kept
		c.mu.Unlock()
		jsonErr(w, 429, "sending messages too fast; please wait a moment")
		return
	}
	c.rate[key] = append(kept, now)

	c.nextID++
	msg := chatroomMessage{
		ID:        c.nextID,
		From:      acct.Name,
		Text:      text,
		Timestamp: now.Format(time.RFC3339),
	}
	c.messages = append(c.messages, msg)
	if len(c.messages) > chatroomMaxHistory {
		c.messages = c.messages[len(c.messages)-chatroomMaxHistory:]
	}
	count := len(c.members)
	c.mu.Unlock()

	// Mirror to chat_log.jsonl for the GM Panel (Public Chatroom remains ephemeral for launcher players).
	if p.cfg.DataDir != "" {
		if err := p.recordChatLogEntry(chatLogEntry{
			Timestamp: msg.Timestamp,
			Shard:     "launcher",
			Channel:   "chatroom",
			Sender:    msg.From,
			Message:   msg.Text,
		}); err != nil {
			log.Printf("chatroom: chat_log mirror warning: %v", err)
		}
	}

	jsonOut(w, map[string]any{
		"ok":         true,
		"message":    msg,
		"open_count": count,
	})
}
