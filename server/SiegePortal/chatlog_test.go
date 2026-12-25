package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestHandleShardChatAndPrune(t *testing.T) {
	tmp := t.TempDir()
	p := &Portal{
		cfg: Config{
			DataDir: tmp,
			Servers: []ServerEntry{
				{ID: "eu", ShardKey: "eu-secret"},
			},
		},
		shards: map[string]*shardState{},
	}

	post := func(id, key, body string) *httptest.ResponseRecorder {
		req := httptest.NewRequest(http.MethodPost, "/api/shard/chat", strings.NewReader(body))
		if id != "" {
			req.Header.Set("X-Shard-Id", id)
		}
		if key != "" {
			req.Header.Set("X-Shard-Key", key)
		}
		rec := httptest.NewRecorder()
		p.handleShardChat(rec, req)
		return rec
	}

	if rr := post("eu", "wrong", `{"message":"hi"}`); rr.Code != 403 {
		t.Fatalf("expected 403 for bad key, got %d", rr.Code)
	}
	if rr := post("eu", "eu-secret", `{"channel":"whisper","sender":"Alice","target":"Bob","message":"psst","raw":"Alice: psst"}`); rr.Code != 200 {
		t.Fatalf("expected 200 for valid whisper, got %d: %s", rr.Code, rr.Body.String())
	}

	data, err := os.ReadFile(filepath.Join(tmp, "chat_log.jsonl"))
	if err != nil {
		t.Fatalf("read chat_log.jsonl: %v", err)
	}
	var got chatLogEntry
	if err := json.Unmarshal([]byte(strings.TrimSpace(string(data))), &got); err != nil {
		t.Fatalf("unmarshal: %v", err)
	}
	if got.Shard != "eu" || got.Channel != "whisper" || got.Sender != "Alice" || got.Target != "Bob" || got.Message != "psst" {
		t.Fatalf("unexpected entry: %+v", got)
	}

	// Prepend an expired 40-day-old entry and test prune
	oldRec, _ := json.Marshal(chatLogEntry{
		Timestamp: time.Now().UTC().AddDate(0, 0, -40).Format(time.RFC3339),
		Shard:     "na",
		Channel:   "public",
		Sender:    "OldGuy",
		Message:   "ancient",
	})
	path := filepath.Join(tmp, "chat_log.jsonl")
	if err := os.WriteFile(path, append(append(oldRec, '\n'), data...), 0644); err != nil {
		t.Fatalf("write combined: %v", err)
	}
	if err := pruneChatLogLocked(path, time.Now().UTC().AddDate(0, 0, -30)); err != nil {
		t.Fatalf("prune: %v", err)
	}
	after, _ := os.ReadFile(path)
	lines := strings.Split(strings.TrimSpace(string(after)), "\n")
	if len(lines) != 1 || !strings.Contains(lines[0], "psst") {
		t.Fatalf("expected 1 kept line, got %d: %s", len(lines), string(after))
	}
}
