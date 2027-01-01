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

	// Explicit offline clears Launcher presence immediately and persists LauncherLastSeen
	rec := httptest.NewRecorder()
	p.handlePresenceOffline(rec, httptest.NewRequest("POST", "/api/presence/offline", nil), p.accounts["bob"])
	p.mu.Lock()
	on, sh, ls = p.onlineStatusLocked("bob")
	savedLauncherSeen := p.accounts["bob"].LauncherLastSeen
	p.mu.Unlock()
	if on || sh != "" || ls != "just now" {
		t.Fatalf("after offline status=(%v,%q,%q) want (false,'','just now')", on, sh, ls)
	}
	if savedLauncherSeen.IsZero() {
		t.Fatal("expected LauncherLastSeen persisted on offline")
	}

	// Newer in-game SaveTime and CharRec.Updated must NOT override tracked LauncherLastSeen
	p.mu.Lock()
	p.accounts["bob"].LauncherLastSeen = time.Now().UTC().Add(-4 * time.Hour)
	p.accounts["bob"].SaveTime = time.Now().UTC().Add(-5 * time.Minute)
	p.accounts["bob"].Chars = map[string]*CharRec{
		"hero": {Name: "Hero", XP: 1000, Updated: time.Now().UTC().Add(-1 * time.Minute)},
	}
	on, sh, ls = p.onlineStatusLocked("bob")
	p.mu.Unlock()
	if on || sh != "" || ls != "4 hours ago" {
		t.Fatalf("in-game SaveTime/Chars leaked into launcher LastSeen: (%v,%q,%q)", on, sh, ls)
	}

	// Legacy account (LauncherLastSeen zero, old LastLogin from saved token) falls back to
	// recent SaveTime / non-AcceptOnce CharRec.Updated (never AcceptOnce migration timestamps).
	p.mu.Lock()
	p.accounts["legacy"] = &Account{
		Name:      "Legacy",
		Created:   time.Now().UTC().Add(-90 * 24 * time.Hour),
		LastLogin: time.Now().UTC().Add(-58 * 24 * time.Hour),
		SaveTime:  time.Now().UTC().Add(-20 * time.Hour),
		Chars: map[string]*CharRec{
			"main":     {Name: "Main", XP: 5000, Updated: time.Now().UTC().Add(-18 * time.Hour)},
			"migrated": {Name: "Migrated", XP: -1, AcceptOnce: true, Updated: time.Now().UTC().Add(-2 * time.Minute)},
		},
	}
	on, sh, ls = p.onlineStatusLocked("legacy")
	p.mu.Unlock()
	if on || sh != "" || ls != "18 hours ago" {
		t.Fatalf("legacy fallback status=(%v,%q,%q) want (false,'','18 hours ago')", on, sh, ls)
	}

	// Loopback presence endpoint returns launcher last seen & rejects non-loopback
	nonLocal := httptest.NewRequest("GET", "/api/presence/account?name=bob", nil)
	nonLocal.RemoteAddr = "203.0.113.5:5555"
	rec = httptest.NewRecorder()
	p.handlePresenceAccount(rec, nonLocal)
	if rec.Code != 403 {
		t.Fatalf("non-loopback expected 403, got %d", rec.Code)
	}

	localReq := httptest.NewRequest("GET", "/api/presence/account?name=bob", nil)
	localReq.RemoteAddr = "127.0.0.1:5555"
	rec = httptest.NewRecorder()
	p.handlePresenceAccount(rec, localReq)
	if rec.Code != 200 {
		t.Fatalf("loopback expected 200, got %d: %s", rec.Code, rec.Body.String())
	}
	var pres map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &pres)
	if pres["last_seen"] != "4 hours ago" || pres["launcher_online"] != false {
		t.Fatalf("unexpected presence response: %+v", pres)
	}
}
