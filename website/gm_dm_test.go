package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func TestGMChatDirectMessagesFilter(t *testing.T) {
	origPortalDir := portalDir
	defer func() {
		portalDir = origPortalDir
		sessionsMu.Lock()
		delete(sessions, "test-gm-tok")
		sessionsMu.Unlock()
	}()

	tmp := t.TempDir()
	portalDir = tmp
	dataDir := filepath.Join(tmp, "portal-data")
	if err := os.MkdirAll(dataDir, 0o755); err != nil {
		t.Fatal(err)
	}

	now := time.Now().UTC().Format(time.RFC3339)
	lines := "" +
		`{"ts":"` + now + `","shard":"eu","channel":"public","sender":"Aragorn","message":"hello eu"}` + "\n" +
		`{"ts":"` + now + `","shard":"na","channel":"whisper","sender":"Nikita","target":"Aragorn","message":"psst"}` + "\n" +
		`{"ts":"` + now + `","shard":"launcher","channel":"dm","sender":"Amompharetus","target":"Nikita","message":"dm test"}` + "\n" +
		`{"ts":"` + now + `","shard":"launcher","channel":"chatroom","sender":"RyzeNL","message":"anyone for clock?"}` + "\n"
	if err := os.WriteFile(filepath.Join(dataDir, "chat_log.jsonl"), []byte(lines), 0o644); err != nil {
		t.Fatal(err)
	}

	sessionsMu.Lock()
	sessions["test-gm-tok"] = WebSession{
		Token:     "test-gm-tok",
		Username:  "amompharetus",
		IsGM:      true,
		ExpiresAt: time.Now().Add(time.Hour),
	}
	sessionsMu.Unlock()

	call := func(query string) []gmChatEntry {
		req := httptest.NewRequest("GET", "/api/gm/chat?"+query, nil)
		req.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: "test-gm-tok"})
		rec := httptest.NewRecorder()
		handleGMChat(rec, req)
		if rec.Code != http.StatusOK {
			t.Fatalf("GET /api/gm/chat?%s got %d: %s", query, rec.Code, rec.Body.String())
		}
		var out struct {
			Messages []gmChatEntry `json:"messages"`
		}
		if err := json.Unmarshal(rec.Body.Bytes(), &out); err != nil {
			t.Fatal(err)
		}
		return out.Messages
	}

	dmMsgs := call("channel=dm&shard=all")
	if len(dmMsgs) != 1 || dmMsgs[0].Channel != "dm" || dmMsgs[0].Sender != "Amompharetus" || dmMsgs[0].Target != "Nikita" {
		t.Fatalf("expected 1 dm message, got %+v", dmMsgs)
	}

	roomMsgs := call("channel=chatroom&shard=eu")
	if len(roomMsgs) != 1 || roomMsgs[0].Channel != "chatroom" || roomMsgs[0].Sender != "RyzeNL" {
		t.Fatalf("expected 1 chatroom message even with shard filter set, got %+v", roomMsgs)
	}

	ingameMsgs := call("channel=ingame&shard=all")
	if len(ingameMsgs) != 1 || ingameMsgs[0].Channel != "public" {
		t.Fatalf("expected 1 ingame message excluding dm, chatroom & whisper, got %+v", ingameMsgs)
	}

	allMsgs := call("channel=all&shard=all")
	if len(allMsgs) != 4 {
		t.Fatalf("expected 4 total messages, got %d", len(allMsgs))
	}

	launcherMsgs := call("channel=all&shard=launcher")
	if len(launcherMsgs) != 2 {
		t.Fatalf("expected 2 launcher messages (dm + chatroom), got %+v", launcherMsgs)
	}
}
