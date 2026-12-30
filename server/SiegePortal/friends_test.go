package main

import (
	"bytes"
	"encoding/json"
	"net/http/httptest"
	"testing"
	"time"
)

func TestPortalFriendsFullFlowAndRename(t *testing.T) {
	dir := t.TempDir()
	p := &Portal{
		cfg:      Config{DataDir: dir},
		accounts: map[string]*Account{},
		leases:   map[string]*lease{},
		shards:   map[string]*shardState{},
		refusals: map[string]refusal{},
	}
	alice := &Account{Name: "Alice", LastLogin: time.Now().Add(-2 * time.Hour)}
	bob := &Account{Name: "Bob", LastLogin: time.Now().Add(-10 * time.Minute)}
	p.accounts["alice"] = alice
	p.accounts["bob"] = bob
	p.leases["bob"] = &lease{Session: "s1", Server: "eu", Expires: time.Now().Add(5 * time.Minute)}

	// 1. Alice sends request to Bob
	rec := httptest.NewRecorder()
	p.handleFriendRequest(rec, httptest.NewRequest("POST", "/api/friends/request", bytes.NewBufferString(`{"Account":"bob"}`)), alice)
	if rec.Code != 200 {
		t.Fatalf("send request got %d: %s", rec.Code, rec.Body.String())
	}

	// 2. Bob sees incoming request from Alice
	rec = httptest.NewRecorder()
	p.handleGetFriends(rec, httptest.NewRequest("GET", "/api/friends", nil), bob)
	var bobSt friendStateResponse
	_ = json.Unmarshal(rec.Body.Bytes(), &bobSt)
	if len(bobSt.Incoming) != 1 || bobSt.Incoming[0].Account != "Alice" {
		t.Fatalf("expected incoming from Alice, got %+v", bobSt)
	}

	// 3. Bob accepts -> mutual friends; Alice sees Bob Online on EU
	rec = httptest.NewRecorder()
	p.handleFriendAccept(rec, httptest.NewRequest("POST", "/api/friends/accept", bytes.NewBufferString(`{"Account":"alice"}`)), bob)
	if rec.Code != 200 {
		t.Fatalf("accept got %d: %s", rec.Code, rec.Body.String())
	}

	rec = httptest.NewRecorder()
	p.handleGetFriends(rec, httptest.NewRequest("GET", "/api/friends", nil), alice)
	var aliceSt friendStateResponse
	_ = json.Unmarshal(rec.Body.Bytes(), &aliceSt)
	if len(aliceSt.Friends) != 1 || aliceSt.Friends[0].Account != "Bob" || !aliceSt.Friends[0].Online || aliceSt.Friends[0].Shard != "EU" {
		t.Fatalf("expected Bob online on EU, got %+v", aliceSt)
	}

	// 4. Reload from disk preserves friends
	p2 := &Portal{cfg: Config{DataDir: dir}, accounts: p.accounts, leases: p.leases}
	p2.loadFriends()
	p2.mu.Lock()
	st2 := p2.buildFriendStateLocked("alice")
	p2.mu.Unlock()
	if len(st2.Friends) != 1 || st2.Friends[0].Account != "Bob" {
		t.Fatalf("reload lost friends: %+v", st2)
	}

	// 5. Rename Bob -> Robert updates friend graph
	p2.mu.Lock()
	bob.Name = "Robert"
	delete(p2.accounts, "bob")
	p2.accounts["robert"] = bob
	p2.renameFriendsLocked("bob", "robert")
	st3 := p2.buildFriendStateLocked("alice")
	p2.mu.Unlock()
	if len(st3.Friends) != 1 || st3.Friends[0].Account != "Robert" {
		t.Fatalf("rename did not update friends: %+v", st3)
	}

	// 6. Remove friend removes both sides
	rec = httptest.NewRecorder()
	p2.handleFriendRemove(rec, httptest.NewRequest("POST", "/api/friends/remove", bytes.NewBufferString(`{"Account":"Robert"}`)), alice)
	if rec.Code != 200 {
		t.Fatalf("remove got %d", rec.Code)
	}
	p2.mu.Lock()
	if len(p2.buildFriendStateLocked("alice").Friends) != 0 || len(p2.buildFriendStateLocked("robert").Friends) != 0 {
		p2.mu.Unlock()
		t.Fatal("remove should clear both sides")
	}
	p2.mu.Unlock()
}

func TestFriendLauncherPresenceAndLastSeen(t *testing.T) {
	p := &Portal{
		cfg: Config{DataDir: t.TempDir()},
		accounts: map[string]*Account{
			"alice": {Name: "Alice", Created: time.Now().UTC()},
			"bob":   {Name: "Bob", Created: time.Now().UTC(), LastLogin: time.Now().UTC().Add(-3 * time.Hour)},
		},
		leases:       map[string]*lease{},
		launcherSeen: map[string]time.Time{},
		friends: &friendGraph{
			Friends: map[string][]string{"alice": {"bob"}, "bob": {"alice"}},
			Pending: map[string][]pendingFriendReq{},
		},
	}

	// Offline -> LastSeen formatted cleanly ("3 hours ago")
	p.mu.Lock()
	on, sh, ls := p.onlineStatusLocked("bob")
	p.mu.Unlock()
	if on || sh != "" || ls != "3 hours ago" {
		t.Fatalf("offline status=(%v,%q,%q) want (false,'','3 hours ago')", on, sh, ls)
	}

	// Launcher online only -> Online · Launcher
	p.touchLauncherPresence("Bob")
	p.mu.Lock()
	on, sh, ls = p.onlineStatusLocked("bob")
	p.mu.Unlock()
	if !on || sh != "Launcher" || ls != "Online" {
		t.Fatalf("launcher status=(%v,%q,%q) want (true,'Launcher','Online')", on, sh, ls)
	}

	// Active in-game lease on EU overrides Launcher -> Online · EU
	p.mu.Lock()
	p.leases["bob"] = &lease{Server: "eu", Expires: time.Now().Add(time.Minute)}
	on, sh, ls = p.onlineStatusLocked("bob")
	delete(p.leases, "bob")
	p.mu.Unlock()
	if !on || sh != "EU" || ls != "Online" {
		t.Fatalf("in-game status=(%v,%q,%q) want (true,'EU','Online')", on, sh, ls)
	}

	// Explicit offline clears Launcher presence immediately
	rec := httptest.NewRecorder()
	p.handlePresenceOffline(rec, httptest.NewRequest("POST", "/api/presence/offline", nil), p.accounts["bob"])
	p.mu.Lock()
	on, sh, _ = p.onlineStatusLocked("bob")
	p.mu.Unlock()
	if on || sh != "" {
		t.Fatalf("after offline status=(%v,%q) want (false,'')", on, sh)
	}
}
