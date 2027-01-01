package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"reflect"
	"strings"
	"sync"
	"testing"
	"time"
)

func TestGUISecurityNonceAndBranding(t *testing.T) {
	gameDir = t.TempDir()
	settings = Settings{PortalURL: "http://127.0.0.1:1", Account: "Hero", Token: "tok", Resolution: "auto", SyncMinutes: 2}
	app := newGUIApp()
	app.ready = true
	app.gameDirValid = true
	h := app.handler()

	// 1. Index HTML injects nonce, shows Dungeon Siege MMO & Patch 1.4.6, and NEVER mentions SiegeLauncher
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, httptest.NewRequest("GET", "/", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("GET / got %d", rec.Code)
	}
	html := rec.Body.String()
	wantScript := `window.__LAUNCHER_NONCE__ = "` + app.nonce + `"`
	if !strings.Contains(html, wantScript) {
		t.Fatalf("expected exact nonce assignment %q in index.html", wantScript)
	}
	if strings.Contains(html, "__INJECT_LAUNCHER_NONCE__") {
		t.Fatal("unreplaced __INJECT_LAUNCHER_NONCE__ placeholder found in index.html")
	}
	if !strings.Contains(html, "Dungeon Siege MMO") {
		t.Fatal("expected Dungeon Siege MMO branding in index.html")
	}
	if !strings.Contains(html, "Patch 1.4.6") {
		t.Fatal("expected Patch 1.4.6 display in index.html")
	}
	regIdx := strings.Index(html, `id="tab-register"`)
	signIdx := strings.Index(html, `id="tab-signin"`)
	if regIdx < 0 || signIdx < 0 || regIdx >= signIdx {
		t.Fatalf("expected Create Account tab before Sign In tab (reg=%d, sign=%d)", regIdx, signIdx)
	}
	if strings.Contains(html, `id="toast-stack"`) {
		t.Fatal("toast-stack must be removed from index.html")
	}
	low := strings.ToLower(html)
	if strings.Contains(low, "siegelauncher") || strings.Contains(low, "siege launcher") {
		t.Fatal("index.html must not contain SiegeLauncher / Siege Launcher anywhere")
	}

	// Check JS & CSS for zero user-facing SiegeLauncher strings (and verify Georgia lining numerals)
	for _, asset := range []string{"/app.js", "/armory.js", "/style.css"} {
		r := httptest.NewRecorder()
		h.ServeHTTP(r, httptest.NewRequest("GET", asset, nil))
		if r.Code != http.StatusOK {
			t.Fatalf("GET %s got %d", asset, r.Code)
		}
		al := strings.ToLower(r.Body.String())
		if strings.Contains(al, "siegelauncher") || strings.Contains(al, "siege launcher") {
			t.Fatalf("%s must not mention SiegeLauncher", asset)
		}
		if asset == "/style.css" {
			if !strings.Contains(al, "font-variant-numeric: lining-nums") || !strings.Contains(al, `font-feature-settings: "lnum" 1`) {
				t.Fatal("style.css must enable lining-nums / lnum so Georgia numerals sit cleanly on the baseline")
			}
		}
	}

	// 2. API rejects missing/wrong nonce
	recUnauth := httptest.NewRecorder()
	h.ServeHTTP(recUnauth, httptest.NewRequest("GET", "/api/state", nil))
	if recUnauth.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 without nonce, got %d", recUnauth.Code)
	}

	// 3. API accepts valid nonce
	reqAuth := httptest.NewRequest("GET", "/api/state", nil)
	reqAuth.Header.Set("X-Launcher-Token", app.nonce)
	recAuth := httptest.NewRecorder()
	h.ServeHTTP(recAuth, reqAuth)
	if recAuth.Code != http.StatusOK {
		t.Fatalf("expected 200 with nonce, got %d", recAuth.Code)
	}
	var st map[string]any
	if err := json.Unmarshal(recAuth.Body.Bytes(), &st); err != nil {
		t.Fatalf("bad state json: %v", err)
	}
	if st["version"] != version {
		t.Fatalf("version=%v want %s", st["version"], version)
	}
}

func TestGUIArmoryRewriteAndPathGuard(t *testing.T) {
	app := newGUIApp()
	in := []byte(`{"portrait_url":"/api/character/portrait?account=Nikita&name=Big","icon":"/static/wiki_icons/swd.png"}`)
	out := string(app.rewriteArmoryURLs(in))
	if !strings.Contains(out, "/api/armory/portrait?nonce="+app.nonce+"&account=Nikita") {
		t.Fatalf("portrait url not rewritten properly: %s", out)
	}
	if !strings.Contains(out, `"/api/armory/static/wiki_icons/swd.png"`) {
		t.Fatalf("static icon url not rewritten properly: %s", out)
	}

	// Traversal blocked
	h := app.handler()
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, httptest.NewRequest("GET", "/api/armory/static/../../etc/passwd", nil))
	if rec.Code != http.StatusBadRequest && rec.Code != http.StatusMovedPermanently && rec.Code != http.StatusTemporaryRedirect {
		t.Fatalf("expected blocked traversal, got %d", rec.Code)
	}
}

func TestGUIFriendsLocalFallbackLifecycle(t *testing.T) {
	// Point PortalURL to a mock returning 404 on /api/friends*
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.NotFound(w, r)
	}))
	defer ts.Close()

	gameDir = t.TempDir()
	settings = Settings{PortalURL: ts.URL, Account: "Amom", Token: "tok", SyncMinutes: 2}
	app := newGUIApp()
	h := app.handler()

	call := func(path, method string, body any) *httptest.ResponseRecorder {
		var buf bytes.Buffer
		if body != nil {
			_ = json.NewEncoder(&buf).Encode(body)
		}
		req := httptest.NewRequest(method, path, &buf)
		req.Header.Set("X-Launcher-Token", app.nonce)
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		return rec
	}

	// Self-add rejected
	if r := call("/api/friends/request", "POST", map[string]string{"account": "amom"}); r.Code != http.StatusBadRequest {
		t.Fatalf("self-add expected 400, got %d", r.Code)
	}
	// Send request
	if r := call("/api/friends/request", "POST", map[string]string{"account": "Nikita"}); r.Code != http.StatusOK {
		t.Fatalf("send request expected 200, got %d: %s", r.Code, r.Body.String())
	}
	// Duplicate request rejected
	if r := call("/api/friends/request", "POST", map[string]string{"account": "nikita"}); r.Code != http.StatusBadRequest {
		t.Fatalf("duplicate request expected 400, got %d", r.Code)
	}
	// Local preview add -> appears in friends list
	rAdd := call("/api/friends/action", "POST", map[string]string{"action": "local_accept", "account": "Nikita"})
	if rAdd.Code != http.StatusOK {
		t.Fatalf("local_accept failed: %d %s", rAdd.Code, rAdd.Body.String())
	}
	var addBody struct {
		Friends FriendsState `json:"friends"`
	}
	_ = json.Unmarshal(rAdd.Body.Bytes(), &addBody)
	if !addBody.Friends.LocalMode || len(addBody.Friends.Friends) != 1 || addBody.Friends.Friends[0].Account != "Nikita" {
		t.Fatalf("unexpected friends state after add: %+v", addBody.Friends)
	}
	// Remove friend
	rRem := call("/api/friends/action", "POST", map[string]string{"action": "remove", "account": "Nikita"})
	if rRem.Code != http.StatusOK {
		t.Fatalf("remove failed: %d", rRem.Code)
	}
	_ = json.Unmarshal(rRem.Body.Bytes(), &addBody)
	if len(addBody.Friends.Friends) != 0 {
		t.Fatalf("expected 0 friends after remove, got %+v", addBody.Friends)
	}
}

func TestGUISettingsEndpoints(t *testing.T) {
	gameDir = t.TempDir()
	settings = Settings{PortalURL: "http://127.0.0.1:1", Account: "Hero", Token: "tok", Resolution: "auto", SyncMinutes: 2}
	app := newGUIApp()
	h := app.handler()

	post := func(path string, body any) *httptest.ResponseRecorder {
		b, _ := json.Marshal(body)
		req := httptest.NewRequest("POST", path, bytes.NewReader(b))
		req.Header.Set("X-Launcher-Token", app.nonce)
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		return rec
	}

	if r := post("/api/settings/resolution", map[string]string{"resolution": "1600x900"}); r.Code != 200 || settings.Resolution != "1600x900" {
		t.Fatalf("resolution failed: %d %q", r.Code, settings.Resolution)
	}
	if r := post("/api/settings/resolution", map[string]string{"resolution": "bad"}); r.Code != 400 {
		t.Fatalf("bad resolution expected 400, got %d", r.Code)
	}
	if !discordPresenceEnabled() {
		t.Fatal("discord presence must always be enabled")
	}
	if r := post("/api/settings/ability-keys", map[string]any{"keys": []string{"f1", "shift+2", "alt+e", "off"}}); r.Code != 200 {
		t.Fatalf("ability keys failed: %d %s", r.Code, r.Body.String())
	}
	got := effectiveAbilityKeys()
	want := [4]string{"F1", "Shift+2", "Alt+E", "Off"}
	if got != want {
		t.Fatalf("ability keys=%v want %v", got, want)
	}
}

func TestGUINoDefaultRealmAndCrossMachineMemory(t *testing.T) {
	savedRealm := ""
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/api/status":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"servers": []map[string]any{
					{"id": "na", "name": "North America", "region": "NA"},
					{"id": "eu", "name": "Central Europe", "region": "EU"},
				},
			})
		case "/api/login":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"token":          "tok123",
				"name":           "NewHero",
				"created":        savedRealm == "",
				"last_server_id": savedRealm,
			})
		case "/api/account/prefs":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"account":        "NewHero",
				"last_server_id": savedRealm,
			})
		case "/api/account/server":
			var body struct {
				ServerID string `json:"server_id"`
			}
			_ = json.NewDecoder(r.Body).Decode(&body)
			savedRealm = body.ServerID
			_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "last_server_id": savedRealm})
		default:
			http.NotFound(w, r)
		}
	}))
	defer ts.Close()

	gameDir = t.TempDir()
	settings = Settings{PortalURL: ts.URL, SyncMinutes: 2}
	app := newGUIApp()
	if err := app.refreshPortalStatus(); err != nil {
		t.Fatalf("refreshPortalStatus: %v", err)
	}
	if settings.ServerID != "" {
		t.Fatalf("expected no default realm selected on first open, got %q", settings.ServerID)
	}

	// Simulate brand-new account creation: still nothing selected
	app.syncAccountServerPref("", true)
	if settings.ServerID != "" {
		t.Fatalf("expected empty realm on brand new account, got %q", settings.ServerID)
	}

	// Selecting EU persists locally and to portal
	h := app.handler()
	settings.Account = "NewHero"
	settings.Token = "tok123"
	req := httptest.NewRequest("POST", "/api/select-server", bytes.NewBufferString(`{"server_id":"eu"}`))
	req.Header.Set("X-Launcher-Token", app.nonce)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != 200 || settings.ServerID != "eu" {
		t.Fatalf("select-server failed: %d %q", rec.Code, settings.ServerID)
	}

	// Simulate signing in on a brand-new machine (empty local settings): portal returns "eu"
	savedRealm = "eu"
	settings.ServerID = ""
	settings.AccountServers = nil
	app.syncAccountServerPref("", false)
	if settings.ServerID != "eu" {
		t.Fatalf("expected cross-machine realm preference 'eu', got %q", settings.ServerID)
	}
}

func TestGUIPublicChatroomAndDMLocalFallback(t *testing.T) {
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.NotFound(w, r)
	}))
	defer ts.Close()

	gameDir = t.TempDir()
	settings = Settings{PortalURL: ts.URL, Account: "Amom", Token: "tok", SyncMinutes: 2}
	app := newGUIApp()
	h := app.handler()

	call := func(path, method string, body any) *httptest.ResponseRecorder {
		var buf bytes.Buffer
		if body != nil {
			_ = json.NewEncoder(&buf).Encode(body)
		}
		req := httptest.NewRequest(method, path, &buf)
		req.Header.Set("X-Launcher-Token", app.nonce)
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		return rec
	}

	// Not joined by default -> sending rejected
	if r := call("/api/chatroom/send", "POST", map[string]string{"text": "hi"}); r.Code != http.StatusForbidden {
		t.Fatalf("expected 403 before join, got %d", r.Code)
	}
	// Join -> open_count becomes 1, send works
	if r := call("/api/chatroom/join", "POST", nil); r.Code != 200 {
		t.Fatalf("join failed: %d", r.Code)
	}
	if r := call("/api/chatroom/send", "POST", map[string]string{"text": "hello room"}); r.Code != 200 {
		t.Fatalf("send failed: %d %s", r.Code, r.Body.String())
	}
	// Leave -> forgets all messages, count drops to 0
	if r := call("/api/chatroom/leave", "POST", nil); r.Code != 200 {
		t.Fatalf("leave failed: %d", r.Code)
	}
	if r := call("/api/chatroom/join", "POST", nil); r.Code != 200 {
		t.Fatalf("rejoin failed: %d", r.Code)
	}
	rPoll := call("/api/chatroom/poll?after=0", "GET", nil)
	var pr struct {
		Messages []launcherChatroomMsg `json:"messages"`
	}
	_ = json.Unmarshal(rPoll.Body.Bytes(), &pr)
	if len(pr.Messages) != 0 {
		t.Fatalf("expected old chatroom messages forgotten after close, got %+v", pr.Messages)
	}

	// Direct message send & fetch local preview fallback
	if r := call("/api/dm/send", "POST", map[string]string{"to": "Nikita", "text": "yo!"}); r.Code != 200 {
		t.Fatalf("dm send failed: %d %s", r.Code, r.Body.String())
	}
	rDM := call("/api/dm/messages?with=Nikita", "GET", nil)
	var dmResp launcherDMListResp
	_ = json.Unmarshal(rDM.Body.Bytes(), &dmResp)
	if len(dmResp.Messages) != 1 || dmResp.Messages[0].Text != "yo!" {
		t.Fatalf("unexpected dm messages: %+v", dmResp)
	}
}

func TestGUIPublicChatroomBackgroundBufferingAndRejoin(t *testing.T) {
	origInterval := chatroomBgPollInterval
	chatroomBgPollInterval = 40 * time.Millisecond
	defer func() { chatroomBgPollInterval = origInterval }()

	var mu sync.Mutex
	joinedOnServer := false
	nextID := int64(10)
	var serverMsgs []launcherChatroomMsg
	joinCalls := 0

	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		mu.Lock()
		defer mu.Unlock()
		switch r.URL.Path {
		case "/api/chatroom/join":
			joinedOnServer = true
			joinCalls++
			_ = json.NewEncoder(w).Encode(map[string]any{
				"joined":     true,
				"since_id":   nextID,
				"open_count": 2,
			})
		case "/api/chatroom/leave":
			joinedOnServer = false
			_ = json.NewEncoder(w).Encode(map[string]any{
				"joined":     false,
				"open_count": 1,
			})
		case "/api/chatroom/poll":
			if !joinedOnServer {
				_ = json.NewEncoder(w).Encode(map[string]any{
					"joined":     false,
					"open_count": 1,
					"messages":   []launcherChatroomMsg{},
				})
				return
			}
			var afterID int64
			if raw := r.URL.Query().Get("after"); raw != "" {
				_, _ = fmt.Sscan(raw, &afterID)
			}
			var out []launcherChatroomMsg
			for _, m := range serverMsgs {
				if m.ID > afterID {
					out = append(out, m)
				}
			}
			_ = json.NewEncoder(w).Encode(map[string]any{
				"joined":     true,
				"open_count": 2,
				"messages":   out,
			})
		case "/api/chatroom/status":
			_ = json.NewEncoder(w).Encode(map[string]any{"open_count": 1})
		default:
			http.NotFound(w, r)
		}
	}))
	defer ts.Close()

	gameDir = t.TempDir()
	settings = Settings{PortalURL: ts.URL, Account: "Amom", Token: "tok", SyncMinutes: 2}
	app := newGUIApp()
	defer app.leaveChatroom()
	h := app.handler()

	call := func(path, method string) *httptest.ResponseRecorder {
		req := httptest.NewRequest(method, path, nil)
		req.Header.Set("X-Launcher-Token", app.nonce)
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		return rec
	}

	// Join chatroom (since_id = 10)
	if r := call("/api/chatroom/join", "POST"); r.Code != 200 {
		t.Fatalf("join failed: %d %s", r.Code, r.Body.String())
	}

	// Simulate messages arriving while JS UI is minimized/throttled (not polling /api/chatroom/poll)
	mu.Lock()
	nextID = 11
	serverMsgs = append(serverMsgs, launcherChatroomMsg{ID: 11, From: "Nikita", Text: "hey while minimized"})
	nextID = 12
	serverMsgs = append(serverMsgs, launcherChatroomMsg{ID: 12, From: "Andreou", Text: "still here?"})
	mu.Unlock()

	// Wait for Go background poller to buffer them even without any UI poll
	time.Sleep(150 * time.Millisecond)

	// Un-minimize: UI polls with its old cursor (after=10) -> must get BOTH buffered messages
	rPoll := call("/api/chatroom/poll?after=10", "GET")
	var pr struct {
		Joined   bool                  `json:"joined"`
		Messages []launcherChatroomMsg `json:"messages"`
	}
	if err := json.Unmarshal(rPoll.Body.Bytes(), &pr); err != nil {
		t.Fatal(err)
	}
	if !pr.Joined || len(pr.Messages) != 2 || pr.Messages[0].ID != 11 || pr.Messages[1].ID != 12 {
		t.Fatalf("expected 2 buffered messages while minimized, got joined=%v msgs=%+v", pr.Joined, pr.Messages)
	}

	// Simulate portal pruning membership (e.g., sleep/blip) -> Go background poller must auto-rejoin
	mu.Lock()
	joinedOnServer = false
	prevJoins := joinCalls
	mu.Unlock()
	time.Sleep(150 * time.Millisecond)
	mu.Lock()
	rejoined := joinedOnServer && joinCalls > prevJoins
	mu.Unlock()
	if !rejoined {
		t.Fatalf("expected background poller to transparently re-join after server prune")
	}

	// Leave chatroom -> forgets entire buffer immediately
	if r := call("/api/chatroom/leave", "POST"); r.Code != 200 {
		t.Fatalf("leave failed: %d", r.Code)
	}
	app.chatroomMu.Lock()
	bufLen := len(app.chatroomBuffer)
	app.chatroomMu.Unlock()
	if bufLen != 0 {
		t.Fatalf("expected chatroomBuffer wiped on leave, got %d", bufLen)
	}
}

func TestSelfUpdateRestartHelpersAndEnvGuard(t *testing.T) {
	// 1. Check Updates restart (no auto-play): strips transient --cleanup-legacy & old --auto-play
	got := restartArgsForSelfUpdate([]string{"--cleanup-legacy", "--browser", "--auto-play", "eu"}, "")
	want := []string{"--browser"}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("restartArgs(no autoplay) = %v, want %v", got, want)
	}

	// 2. Play restart: replaces any previous --auto-play with the chosen realm
	got = restartArgsForSelfUpdate([]string{"--cleanup-legacy", "--auto-play", "eu", "--browser"}, "na")
	want = []string{"--browser", "--auto-play", "na"}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("restartArgs(autoplay na) = %v, want %v", got, want)
	}

	// 3. envWithKey deduplicates case-insensitively on Windows
	env := envWithKey([]string{"PATH=C:\\Win", "siegelauncher_updated=0", "FOO=bar"}, "SIEGELAUNCHER_UPDATED", "1")
	wantEnv := []string{"PATH=C:\\Win", "FOO=bar", "SIEGELAUNCHER_UPDATED=1"}
	if !reflect.DeepEqual(env, wantEnv) {
		t.Fatalf("envWithKey = %v, want %v", env, wantEnv)
	}

	// 4. autoUpdateWithOptions immediately clears SIEGELAUNCHER_UPDATED even on manifest error
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.Error(w, "boom", http.StatusInternalServerError)
	}))
	defer ts.Close()
	origSettings := settings
	defer func() { settings = origSettings }()
	settings = Settings{PortalURL: ts.URL}
	t.Setenv("SIEGELAUNCHER_UPDATED", "1")
	_, _ = autoUpdateWithOptions(nil, updateOpts{StrictErr: false, AllowLoopGuard: true})
	if v := os.Getenv("SIEGELAUNCHER_UPDATED"); v != "" {
		t.Fatalf("expected SIEGELAUNCHER_UPDATED cleared even after failed manifest check, got %q", v)
	}
}
