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

func TestDirectMessagesFriendsAuthUnreadAndGMChatMirror(t *testing.T) {
	dir := t.TempDir()
	p := &Portal{
		cfg: Config{
			DataDir: dir,
			Servers: []ServerEntry{{ID: "na", Name: "North America"}, {ID: "eu", Name: "Central Europe"}},
		},
		accounts: map[string]*Account{
			"alice": {Name: "Alice", Created: time.Now().UTC()},
			"bob":   {Name: "Bob", Created: time.Now().UTC()},
			"eve":   {Name: "Eve", Created: time.Now().UTC()},
		},
		leases:  map[string]*lease{},
		friends: &friendGraph{Friends: map[string][]string{"alice": {"bob"}, "bob": {"alice"}}, Pending: map[string][]pendingFriendReq{}},
	}
	p.loadDMs()

	// Non-friend DM is rejected with 403
	rec := httptest.NewRecorder()
	req := httptest.NewRequest("POST", "/api/dm/send", bytes.NewBufferString(`{"to":"Eve","text":"hello stranger"}`))
	p.handleSendDM(rec, req, p.accounts["alice"])
	if rec.Code != http.StatusForbidden {
		t.Fatalf("expected 403 for non-friend DM, got %d: %s", rec.Code, rec.Body.String())
	}

	// Friend DM succeeds
	rec = httptest.NewRecorder()
	req = httptest.NewRequest("POST", "/api/dm/send", bytes.NewBufferString(`{"to":"Bob","text":"ready for clock?"}`))
	p.handleSendDM(rec, req, p.accounts["alice"])
	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200 for friend DM, got %d: %s", rec.Code, rec.Body.String())
	}

	// Bob sees 1 unread from Alice
	rec = httptest.NewRecorder()
	p.handleDMSummary(rec, httptest.NewRequest("GET", "/api/dm/summary", nil), p.accounts["bob"])
	var sum struct {
		Unread      map[string]int `json:"unread"`
		TotalUnread int            `json:"total_unread"`
	}
	_ = json.Unmarshal(rec.Body.Bytes(), &sum)
	if sum.TotalUnread != 1 || sum.Unread["alice"] != 1 {
		t.Fatalf("expected 1 unread from alice for bob, got %+v", sum)
	}

	// Bob fetches messages -> marks read
	rec = httptest.NewRecorder()
	p.handleGetDMMessages(rec, httptest.NewRequest("GET", "/api/dm/messages?with=Alice", nil), p.accounts["bob"])
	var msgs struct {
		Messages []dmMessage `json:"messages"`
	}
	_ = json.Unmarshal(rec.Body.Bytes(), &msgs)
	if len(msgs.Messages) != 1 || msgs.Messages[0].Text != "ready for clock?" {
		t.Fatalf("unexpected messages: %+v", msgs)
	}

	// Bob now sees 0 unread
	rec = httptest.NewRecorder()
	p.handleDMSummary(rec, httptest.NewRequest("GET", "/api/dm/summary", nil), p.accounts["bob"])
	sum.Unread = nil
	sum.TotalUnread = -1
	_ = json.Unmarshal(rec.Body.Bytes(), &sum)
	if sum.TotalUnread != 0 {
		t.Fatalf("expected 0 unread after reading, got %+v", sum)
	}

	// Verify GM chat_log.jsonl mirror recorded channel="dm", shard="launcher", sender="Alice", target="Bob"
	b, err := os.ReadFile(p.chatLogPath())
	if err != nil {
		t.Fatalf("chat_log.jsonl missing: %v", err)
	}
	line := strings.TrimSpace(string(b))
	var logRec chatLogEntry
	if err := json.Unmarshal([]byte(line), &logRec); err != nil {
		t.Fatalf("invalid jsonl entry %q: %v", line, err)
	}
	if logRec.Channel != "dm" || logRec.Shard != "launcher" || logRec.Sender != "Alice" || logRec.Target != "Bob" || logRec.Message != "ready for clock?" {
		t.Fatalf("unexpected GM chat log entry: %+v", logRec)
	}

	// Verify account realm preference persists per account across logins
	rec = httptest.NewRecorder()
	p.handleSetAccountServer(rec, httptest.NewRequest("POST", "/api/account/server", bytes.NewBufferString(`{"server_id":"eu"}`)), p.accounts["alice"])
	if rec.Code != http.StatusOK || p.accounts["alice"].LastServerID != "eu" {
		t.Fatalf("set server failed: %d %q", rec.Code, p.accounts["alice"].LastServerID)
	}
	rec = httptest.NewRecorder()
	p.handleGetAccountPrefs(rec, httptest.NewRequest("GET", "/api/account/prefs", nil), p.accounts["alice"])
	var prefs struct {
		LastServerID string `json:"last_server_id"`
	}
	_ = json.Unmarshal(rec.Body.Bytes(), &prefs)
	if prefs.LastServerID != "eu" {
		t.Fatalf("prefs last_server_id=%q want eu", prefs.LastServerID)
	}
	if p.accounts["bob"].LastServerID != "" {
		t.Fatalf("bob should default to empty realm, got %q", p.accounts["bob"].LastServerID)
	}
}
