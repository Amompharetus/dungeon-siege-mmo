package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
	"time"
)

func TestPublicChatroomEphemeralJoinOnlyAfterMessagesAndCount(t *testing.T) {
	now := time.Date(2026, 12, 30, 15, 0, 0, 0, time.UTC)
	cr := newPublicChatroom()
	cr.nowFn = func() time.Time { return now }
	p := &Portal{cfg: Config{DataDir: t.TempDir()}, chatroom: cr}
	alice := &Account{Name: "Alice"}
	bob := &Account{Name: "Bob"}

	// Initially 0 people have the chatroom open
	rec := httptest.NewRecorder()
	p.handleChatroomStatus(rec, httptest.NewRequest("GET", "/api/chatroom/status", nil))
	var st struct {
		OpenCount int `json:"open_count"`
	}
	_ = json.Unmarshal(rec.Body.Bytes(), &st)
	if st.OpenCount != 0 {
		t.Fatalf("initial open_count=%d want 0", st.OpenCount)
	}

	// Sending before joining is rejected
	rec = httptest.NewRecorder()
	p.handleChatroomSend(rec, httptest.NewRequest("POST", "/api/chatroom/send", bytes.NewBufferString(`{"text":"sneak"}`)), alice)
	if rec.Code != http.StatusForbidden {
		t.Fatalf("expected 403 when sending while not joined, got %d", rec.Code)
	}

	// Alice joins -> open_count = 1, sends message #1 BEFORE Bob joins
	rec = httptest.NewRecorder()
	p.handleChatroomJoin(rec, httptest.NewRequest("POST", "/api/chatroom/join", nil), alice)
	var joinA struct {
		SinceID   int64 `json:"since_id"`
		OpenCount int   `json:"open_count"`
	}
	_ = json.Unmarshal(rec.Body.Bytes(), &joinA)
	if joinA.OpenCount != 1 {
		t.Fatalf("alice join open_count=%d want 1", joinA.OpenCount)
	}

	rec = httptest.NewRecorder()
	p.handleChatroomSend(rec, httptest.NewRequest("POST", "/api/chatroom/send", bytes.NewBufferString(`{"text":"before bob joined"}`)), alice)
	if rec.Code != http.StatusOK {
		t.Fatalf("alice send failed: %d", rec.Code)
	}

	// Bob joins AFTER message #1 -> open_count = 2, must NOT see "before bob joined"
	rec = httptest.NewRecorder()
	p.handleChatroomJoin(rec, httptest.NewRequest("POST", "/api/chatroom/join", nil), bob)
	var joinB struct {
		SinceID   int64 `json:"since_id"`
		OpenCount int   `json:"open_count"`
	}
	_ = json.Unmarshal(rec.Body.Bytes(), &joinB)
	if joinB.OpenCount != 2 || joinB.SinceID != 1 {
		t.Fatalf("bob join=%+v want open_count=2 since_id=1", joinB)
	}

	// Even if Bob polls with after=0, server enforces JoinedAt watermark so Bob gets 0 old messages
	rec = httptest.NewRecorder()
	p.handleChatroomPoll(rec, httptest.NewRequest("GET", "/api/chatroom/poll?after=0", nil), bob)
	var pollB struct {
		Joined    bool              `json:"joined"`
		OpenCount int               `json:"open_count"`
		Messages  []chatroomMessage `json:"messages"`
	}
	_ = json.Unmarshal(rec.Body.Bytes(), &pollB)
	if !pollB.Joined || pollB.OpenCount != 2 || len(pollB.Messages) != 0 {
		t.Fatalf("bob should not see pre-join messages: %+v", pollB)
	}

	// Alice sends message #2 -> Bob sees ONLY message #2
	rec = httptest.NewRecorder()
	p.handleChatroomSend(rec, httptest.NewRequest("POST", "/api/chatroom/send", bytes.NewBufferString(`{"text":"welcome bob"}`)), alice)
	if rec.Code != http.StatusOK {
		t.Fatalf("alice send #2 failed: %d", rec.Code)
	}
	rec = httptest.NewRecorder()
	p.handleChatroomPoll(rec, httptest.NewRequest("GET", "/api/chatroom/poll?after=1", nil), bob)
	pollB.Messages = nil
	_ = json.Unmarshal(rec.Body.Bytes(), &pollB)
	if len(pollB.Messages) != 1 || pollB.Messages[0].Text != "welcome bob" {
		t.Fatalf("bob should see only post-join message, got %+v", pollB)
	}

	// Bob leaves -> open_count drops to 1; re-joining starts fresh and forgets message #2 too
	rec = httptest.NewRecorder()
	p.handleChatroomLeave(rec, httptest.NewRequest("POST", "/api/chatroom/leave", nil), bob)
	rec = httptest.NewRecorder()
	p.handleChatroomStatus(rec, httptest.NewRequest("GET", "/api/chatroom/status", nil))
	_ = json.Unmarshal(rec.Body.Bytes(), &st)
	if st.OpenCount != 1 {
		t.Fatalf("after bob leaves open_count=%d want 1", st.OpenCount)
	}

	// Stale presence expires automatically if a launcher exits without calling /leave
	now = now.Add(chatroomMemberTTL + time.Second)
	rec = httptest.NewRecorder()
	p.handleChatroomStatus(rec, httptest.NewRequest("GET", "/api/chatroom/status", nil))
	_ = json.Unmarshal(rec.Body.Bytes(), &st)
	if st.OpenCount != 0 {
		t.Fatalf("after TTL expiry open_count=%d want 0", st.OpenCount)
	}

	// Verify Public Chatroom messages were mirrored to chat_log.jsonl under channel="chatroom" for GM Panel
	rawLog, err := os.ReadFile(p.chatLogPath())
	if err != nil {
		t.Fatalf("expected chat_log.jsonl to exist: %v", err)
	}
	lines := strings.Split(strings.TrimSpace(string(rawLog)), "\n")
	if len(lines) != 2 {
		t.Fatalf("expected 2 chatroom messages mirrored to chat_log.jsonl, got %d", len(lines))
	}
	var lastRec chatLogEntry
	if err := json.Unmarshal([]byte(lines[1]), &lastRec); err != nil {
		t.Fatalf("invalid jsonl line: %v", err)
	}
	if lastRec.Channel != "chatroom" || lastRec.Shard != "launcher" || lastRec.Sender != "Alice" || lastRec.Message != "welcome bob" {
		t.Fatalf("unexpected mirrored chatroom record: %+v", lastRec)
	}
}
