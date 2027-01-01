package main

import (
	"bytes"
	"crypto/rand"
	"embed"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"net"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

//go:embed ui
var uiFS embed.FS

type serverStatusItem struct {
	ID          string            `json:"id"`
	Name        string            `json:"name"`
	Region      string            `json:"region"`
	GameAddress string            `json:"game_address"`
	GamePort    int               `json:"game_port"`
	MaxPlayers  int               `json:"max_players"`
	Online      bool              `json:"online"`
	Players     string            `json:"players"`
	Game        map[string]string `json:"game"`
	OnDemand    bool              `json:"on_demand"`
	Instance    string            `json:"instance_state"`
	SendFreq    int               `json:"send_frequency"`
	NeedCode    bool              `json:"join_code_required"`
	VetLevel    int               `json:"veteran_level"`
	HostChar    string            `json:"host_character"`
}

type portalStatusResp struct {
	ServerName  string             `json:"server_name"`
	GameAddress string             `json:"game_address"`
	GamePort    int                `json:"game_port"`
	MaxPlayers  int                `json:"max_players"`
	Invite      bool               `json:"invite_required"`
	Game        map[string]string  `json:"game"`
	Servers     []serverStatusItem `json:"servers"`
}

type resolutionOption struct {
	Value     string `json:"value"`
	Label     string `json:"label"`
	SameShape bool   `json:"same_shape"`
}

type guiApp struct {
	mu           sync.Mutex
	nonce        string
	ready        bool
	loggedIn     bool
	webAuthed    bool
	gameDirValid bool
	gameDirErr   string

	// Portal status
	portalReachable bool
	portalErr       string
	inviteRequired  bool
	servers         []serverStatusItem
	legacyServer    *serverStatusItem

	// Launch / update state machine
	busy          bool
	phase         string // "idle", "updating", "waking", "syncing", "launching", "playing", "saving"
	statusText    string
	progressDone  int
	progressTotal int
	activeRealm   string

	// Pending password confirmation after unexpected new-account creation
	pendingNewPassword string

	// Ephemeral Public Chatroom state (never joined by default; wiped on close/exit)
	chatroomMu        sync.Mutex
	chatroomJoined    bool
	chatroomOpenCount int
	chatroomSinceID   int64
	chatroomLastID    int64
	chatroomBuffer    []launcherChatroomMsg
	chatroomPollGen   uint64
	chatroomPollStop  chan struct{}
	chatroomLocalID   int64
	chatroomLocalMsgs []launcherChatroomMsg

	// In-memory cache for static website icons (wiki_icons/*)
	iconCacheMu sync.RWMutex
	iconCache   map[string]cachedAsset

	// SSE subscribers
	subMu sync.Mutex
	subs  map[chan string]struct{}

	// Recent log messages
	logs []string

	// Persistent Discord Rich Presence controller ("Launcher" while idle, realm/char while in-game)
	presence *discordPresenceManager

	// Flips true as soon as the WebView2 or browser UI successfully fetches /api/state
	uiLoaded atomic.Bool
}

type cachedAsset struct {
	body        []byte
	contentType string
}

func newGUIApp() *guiApp {
	b := make([]byte, 16)
	_, _ = rand.Read(b)
	return &guiApp{
		nonce:      hex.EncodeToString(b),
		phase:      "updating",
		statusText: "Initializing Dungeon Siege MMO...",
		iconCache:  map[string]cachedAsset{},
		subs:       map[chan string]struct{}{},
	}
}

func (a *guiApp) isGameRunningOrSaving() bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.phase == "playing" || a.phase == "saving" || a.phase == "syncing" || a.phase == "launching" || a.phase == "waking"
}

func (a *guiApp) addLog(line string) {
	line = strings.TrimSpace(line)
	if line == "" {
		return
	}
	a.mu.Lock()
	a.logs = append(a.logs, line)
	if len(a.logs) > 80 {
		a.logs = a.logs[len(a.logs)-80:]
	}
	a.mu.Unlock()
}

func (a *guiApp) setProgress(phase, text string, done, total int) {
	a.mu.Lock()
	a.phase = phase
	a.busy = phase != "idle"
	a.statusText = text
	a.progressDone = done
	a.progressTotal = total
	a.mu.Unlock()
	a.broadcast("state", a.snapshot())
}

func (a *guiApp) broadcast(event string, payload any) {
	b, err := json.Marshal(payload)
	if err != nil {
		return
	}
	msg := fmt.Sprintf("event: %s\ndata: %s\n\n", event, string(b))
	a.subMu.Lock()
	for ch := range a.subs {
		select {
		case ch <- msg:
		default:
		}
	}
	a.subMu.Unlock()
}

func (a *guiApp) sendToast(kind, message string) {
	// Floating notification popups are intentionally disabled in the launcher UI.
}

func (a *guiApp) buildResolutionOptions() ([]resolutionOption, int, int) {
	dw, dh := desktopResolution()
	opts := []resolutionOption{
		{Value: "auto", Label: "Automatic (Desktop)", SameShape: true},
	}
	if dw > 0 && dh > 0 {
		opts[0].Label = fmt.Sprintf("Automatic (%dx%d)", dw, dh)
	}
	for _, r := range commonResolutions {
		if dw > 0 && dh > 0 && (r[0] > dw || r[1] > dh) {
			continue
		}
		v := fmt.Sprintf("%dx%d", r[0], r[1])
		opts = append(opts, resolutionOption{
			Value:     v,
			Label:     v,
			SameShape: sameShape(r[0], r[1], dw, dh),
		})
	}
	return opts, dw, dh
}

func (a *guiApp) snapshot() map[string]any {
	resOpts, dw, dh := a.buildResolutionOptions()
	keys := effectiveAbilityKeys()
	curRes := strings.TrimSpace(settings.Resolution)
	if curRes == "" {
		curRes = "auto"
	}
	pending := loadPending()
	hasPending := pending != nil && strings.EqualFold(pending.Account, settings.Account)

	a.chatroomMu.Lock()
	chatroomCount := a.chatroomOpenCount
	a.chatroomMu.Unlock()

	a.mu.Lock()
	defer a.mu.Unlock()
	servers := make([]serverStatusItem, len(a.servers))
	copy(servers, a.servers)
	logs := make([]string, len(a.logs))
	copy(logs, a.logs)

	return map[string]any{
		"version":             version,
		"ready":               a.ready,
		"game_dir":            gameDir,
		"game_dir_valid":      a.gameDirValid,
		"game_dir_err":        a.gameDirErr,
		"logged_in":           a.loggedIn,
		"has_saved_session":   strings.TrimSpace(settings.Token) != "",
		"web_authed":          a.webAuthed,
		"account":             settings.Account,
		"server_id":           settings.ServerID,
		"chatroom_open_count": chatroomCount,
		"portal_reachable": a.portalReachable,
		"portal_err":       a.portalErr,
		"invite_required":  a.inviteRequired,
		"servers":          servers,
		"busy":             a.busy,
		"phase":            a.phase,
		"settings_locked":  a.phase == "playing" || a.phase == "saving" || a.phase == "syncing" || a.phase == "launching" || a.phase == "waking",
		"status_text":      a.statusText,
		"progress_done":    a.progressDone,
		"progress_total":   a.progressTotal,
		"active_realm":     a.activeRealm,
		"needs_pw_confirm": a.pendingNewPassword != "",
		"has_pending_save": hasPending,
		"settings": map[string]any{
			"resolution":         curRes,
			"resolution_label":   resolutionLabel(),
			"desktop_width":      dw,
			"desktop_height":     dh,
			"resolution_options": resOpts,
			"discord_presence":   discordPresenceEnabled(),
			"ability_keys":       []string{keys[0], keys[1], keys[2], keys[3]},
			"ability_keys_label": abilityKeysLabel(),
			"ability_slot_names": abilitySlotNames,
			"language":           languageCode(),
			"language_label":     languageLabel(),
			"sync_minutes":       settings.SyncMinutes,
		},
		"logs": logs,
	}
}

func (a *guiApp) refreshPortalStatus() error {
	var st portalStatusResp
	if err := getJSON("/api/status", "", &st); err != nil {
		a.mu.Lock()
		a.portalReachable = false
		a.portalErr = fmt.Sprintf("Cannot reach the game portal: %v", err)
		a.mu.Unlock()
		return err
	}
	servers := st.Servers
	if len(servers) == 0 {
		servers = []serverStatusItem{{
			ID:          "default",
			Name:        st.ServerName,
			Region:      "MMO",
			GameAddress: st.GameAddress,
			GamePort:    st.GamePort,
			MaxPlayers:  st.MaxPlayers,
			Online:      st.Game["online"] == "true",
			Players:     st.Game["players"],
			Game:        st.Game,
		}}
	}
	a.mu.Lock()
	a.portalReachable = true
	a.portalErr = ""
	a.inviteRequired = st.Invite
	a.servers = servers
	// Auto-select server if none saved or --server passed
	if serverArg != "" {
		for _, sv := range servers {
			if strings.EqualFold(sv.ID, serverArg) {
				settings.ServerID = sv.ID
				break
			}
		}
	}
	// Only keep settings.ServerID if it matches an available realm; never auto-select a realm on first use.
	if settings.ServerID != "" {
		found := false
		for _, sv := range servers {
			if strings.EqualFold(sv.ID, settings.ServerID) {
				settings.ServerID = sv.ID
				found = true
				break
			}
		}
		if !found {
			settings.ServerID = ""
		}
	}
	a.mu.Unlock()
	return nil
}

// syncAccountServerPref pulls the account's remembered realm from SiegePortal (for cross-machine memory),
// falling back to local per-account memory if the portal hasn't been updated yet.
// First-time accounts or accounts that have never chosen a realm end up with settings.ServerID == "".
func (a *guiApp) syncAccountServerPref(loginLastServer string, created bool) {
	acctKey := strings.ToLower(strings.TrimSpace(settings.Account))
	if acctKey == "" {
		return
	}
	if created {
		settings.ServerID = ""
		if settings.AccountServers != nil {
			delete(settings.AccountServers, acctKey)
		}
		saveSettings()
		return
	}

	resolved := ""
	portalSupported := false
	if strings.TrimSpace(loginLastServer) != "" {
		resolved = strings.TrimSpace(loginLastServer)
		portalSupported = true
	} else if settings.Token != "" {
		var prefs struct {
			Account      string `json:"account"`
			LastServerID string `json:"last_server_id"`
		}
		if err := getJSON("/api/account/prefs", settings.Token, &prefs); err == nil {
			resolved = strings.TrimSpace(prefs.LastServerID)
			portalSupported = true
		}
	}

	if !portalSupported {
		if settings.AccountServers != nil {
			resolved = strings.TrimSpace(settings.AccountServers[acctKey])
		}
	}

	// Validate against currently known servers (unless servers list hasn't loaded yet)
	a.mu.Lock()
	if resolved != "" && len(a.servers) > 0 {
		matched := ""
		for _, sv := range a.servers {
			if strings.EqualFold(sv.ID, resolved) {
				matched = sv.ID
				break
			}
		}
		resolved = matched
	}
	settings.ServerID = resolved
	if settings.AccountServers == nil {
		settings.AccountServers = map[string]string{}
	}
	if resolved != "" {
		settings.AccountServers[acctKey] = resolved
	} else {
		delete(settings.AccountServers, acctKey)
	}
	a.mu.Unlock()
	saveSettings()
}

func (a *guiApp) probeExistingSession() {
	if settings.Token == "" {
		a.mu.Lock()
		a.loggedIn = false
		a.webAuthed = false
		a.mu.Unlock()
		return
	}
	var probe struct{}
	err := postJSON("/api/session/renew?session=", settings.Token, nil, &probe)
	var ae *apiError
	if errors.As(err, &ae) && ae.Code == 409 {
		say("Logged in as %s.", settings.Account)
		webOK := a.probeWebToken()
		a.syncAccountServerPref("", false)
		a.mu.Lock()
		a.loggedIn = true
		a.webAuthed = webOK
		a.mu.Unlock()
		return
	}
	say("Your previous session expired. Please sign in again.")
	settings.Token = ""
	settings.WebToken = ""
	saveSettings()
	a.mu.Lock()
	a.loggedIn = false
	a.webAuthed = false
	a.mu.Unlock()
}

func (a *guiApp) probeWebToken() bool {
	tok := strings.TrimSpace(settings.WebToken)
	if tok == "" {
		return false
	}
	req, err := http.NewRequest("GET", websiteBaseURL+"/api/auth/status", nil)
	if err != nil {
		return false
	}
	req.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: tok})
	resp, err := client.Do(req)
	if err != nil {
		return false
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return false
	}
	var res struct {
		Authenticated bool   `json:"authenticated"`
		Username      string `json:"username"`
	}
	if json.NewDecoder(resp.Body).Decode(&res) != nil {
		return false
	}
	if res.Authenticated && strings.EqualFold(res.Username, settings.Account) {
		return true
	}
	settings.WebToken = ""
	saveSettings()
	return false
}

func (a *guiApp) signInWebsiteSilent(username, password string) bool {
	body, _ := json.Marshal(map[string]string{"username": username, "password": password})
	req, err := http.NewRequest("POST", websiteBaseURL+"/api/auth/login", bytes.NewReader(body))
	if err != nil {
		return false
	}
	req.Header.Set("Content-Type", "application/json")
	resp, err := client.Do(req)
	if err != nil {
		return false
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return false
	}
	var res struct {
		Status string `json:"status"`
		Token  string `json:"token"`
	}
	if json.NewDecoder(resp.Body).Decode(&res) != nil || res.Token == "" {
		return false
	}
	settings.WebToken = res.Token
	saveSettings()
	return true
}

func (a *guiApp) startupSequence() {
	if _, err := os.Stat(filepath.Join(gameDir, "DSLOA.exe")); err != nil {
		a.mu.Lock()
		a.gameDirValid = false
		a.gameDirErr = fmt.Sprintf("DSLOA.exe was not found in %s. Place the launcher inside your Dungeon Siege folder next to DSLOA.exe.", gameDir)
		a.ready = true
		a.phase = "idle"
		a.busy = false
		a.statusText = "DSLOA.exe not found in this folder"
		a.mu.Unlock()
		a.broadcast("state", a.snapshot())
		return
	}
	a.mu.Lock()
	a.gameDirValid = true
	a.mu.Unlock()

	if err := loadSettings(); err != nil {
		a.mu.Lock()
		a.gameDirValid = false
		a.gameDirErr = err.Error()
		a.ready = true
		a.phase = "idle"
		a.busy = false
		a.statusText = "Unable to read or write launcher settings"
		a.mu.Unlock()
		a.broadcast("state", a.snapshot())
		return
	}

	a.setProgress("updating", "Checking for updates...", 0, 0)
	if _, err := autoUpdateWithOptions(func(msg string, done, total int) {
		a.setProgress("updating", msg, done, total)
	}, updateOpts{StrictErr: false, AllowLoopGuard: true}); err != nil {
		say("Update check issue: %v", err)
	}

	a.setProgress("updating", "Checking realm status...", 0, 0)
	_ = a.refreshPortalStatus()
	a.probeExistingSession()
	_ = a.refreshChatroomStatus()

	a.mu.Lock()
	a.ready = true
	a.phase = "idle"
	a.busy = false
	if a.portalReachable {
		a.statusText = "Ready to enter the Utraean Peninsula"
	} else {
		a.statusText = "Could not reach server. Click refresh to retry."
	}
	a.mu.Unlock()
	a.broadcast("state", a.snapshot())

	if a.loggedIn {
		if fst, err := getFriendsList(true); err == nil {
			a.broadcast("friends", fst)
		}
	}

	// Background realm, chatroom count & friends refresh ticker
	go func() {
		t := time.NewTicker(15 * time.Second)
		defer t.Stop()
		for range t.C {
			a.mu.Lock()
			ph := a.phase
			li := a.loggedIn
			a.mu.Unlock()
			if ph == "updating" || ph == "waking" || ph == "syncing" || ph == "saving" {
				continue
			}
			_ = a.refreshChatroomStatus()
			if a.refreshPortalStatus() == nil {
				a.broadcast("state", a.snapshot())
			}
			if li {
				if fst, err := getFriendsList(true); err == nil {
					a.broadcast("friends", fst)
				}
			}
		}
	}()

	// If the launcher just self-updated after the player clicked Play, continue straight into
	// launching the realm they picked without making them click Play a second time.
	if wantAutoPlay := strings.TrimSpace(autoPlayArg); wantAutoPlay != "" {
		autoPlayArg = ""
		a.mu.Lock()
		var target *serverStatusItem
		if a.gameDirValid && a.loggedIn && settings.Token != "" && a.portalReachable && !a.busy {
			for i := range a.servers {
				if strings.EqualFold(a.servers[i].ID, wantAutoPlay) && !a.servers[i].NeedCode {
					sv := a.servers[i]
					target = &sv
					break
				}
			}
		}
		if target != nil {
			settings.ServerID = target.ID
			a.busy = true
			a.phase = "syncing"
			a.activeRealm = target.Name
			a.statusText = "Launcher updated. Launching " + target.Name + "..."
		}
		a.mu.Unlock()
		if target != nil {
			saveSettings()
			a.broadcast("state", a.snapshot())
			go a.launchGame(*target, "")
		}
	}
}

// ---------- HTTP API Router ----------

func (a *guiApp) handler() http.Handler {
	mux := http.NewServeMux()
	uiSub, _ := fs.Sub(uiFS, "ui")
	fileSrv := http.FileServer(http.FS(uiSub))

	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/" || r.URL.Path == "/index.html" {
			data, err := fs.ReadFile(uiSub, "index.html")
			if err != nil {
				http.Error(w, "UI missing", 500)
				return
			}
			injected := strings.ReplaceAll(string(data), "__INJECT_LAUNCHER_NONCE__", a.nonce)
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
			w.Header().Set("Cache-Control", "no-store")
			_, _ = w.Write([]byte(injected))
			return
		}
		fileSrv.ServeHTTP(w, r)
	})

	guard := func(next http.HandlerFunc) http.HandlerFunc {
		return func(w http.ResponseWriter, r *http.Request) {
			tok := r.Header.Get("X-Launcher-Token")
			if tok == "" {
				tok = r.URL.Query().Get("nonce")
			}
			if tok != a.nonce {
				http.Error(w, `{"error":"unauthorized"}`, http.StatusUnauthorized)
				return
			}
			w.Header().Set("Cache-Control", "no-store")
			next(w, r)
		}
	}

	mux.HandleFunc("/api/state", guard(a.handleGetState))
	mux.HandleFunc("/api/events", guard(a.handleSSE))
	mux.HandleFunc("/api/refresh", guard(a.handleRefresh))
	mux.HandleFunc("/api/check-updates", guard(a.handleCheckUpdates))
	mux.HandleFunc("/api/select-server", guard(a.handleSelectServer))
	mux.HandleFunc("/api/auth/login", guard(a.handleLogin))
	mux.HandleFunc("/api/auth/confirm-password", guard(a.handleConfirmPassword))
	mux.HandleFunc("/api/auth/web-signin", guard(a.handleWebSignin))
	mux.HandleFunc("/api/auth/logout", guard(a.handleLogout))
	mux.HandleFunc("/api/account/password", guard(a.handleChangePassword))
	mux.HandleFunc("/api/account/rename", guard(a.handleRenameAccount))
	mux.HandleFunc("/api/settings/resolution", guard(a.handleSetResolution))
	mux.HandleFunc("/api/settings/ability-keys", guard(a.handleSetAbilityKeys))
	mux.HandleFunc("/api/settings/language", guard(a.handleSetLanguage))
	mux.HandleFunc("/api/play", guard(a.handlePlay))
	mux.HandleFunc("/api/friends", guard(a.handleGetFriends))
	mux.HandleFunc("/api/friends/request", guard(a.handleFriendRequest))
	mux.HandleFunc("/api/friends/action", guard(a.handleFriendAction))
	mux.HandleFunc("/api/dm/summary", guard(a.handleDMSummary))
	mux.HandleFunc("/api/dm/messages", guard(a.handleGetDMMessages))
	mux.HandleFunc("/api/dm/send", guard(a.handleSendDM))
	mux.HandleFunc("/api/chatroom/status", guard(a.handleChatroomStatus))
	mux.HandleFunc("/api/chatroom/join", guard(a.handleChatroomJoin))
	mux.HandleFunc("/api/chatroom/leave", guard(a.handleChatroomLeave))
	mux.HandleFunc("/api/chatroom/poll", guard(a.handleChatroomPoll))
	mux.HandleFunc("/api/chatroom/send", guard(a.handleChatroomSend))
	mux.HandleFunc("/api/armory/account", guard(a.handleArmoryAccount))
	mux.HandleFunc("/api/armory/character", guard(a.handleArmoryCharacter))
	mux.HandleFunc("/api/armory/portrait", guard(a.handleArmoryPortrait))
	mux.HandleFunc("/api/armory/static/", a.handleArmoryStatic)
	mux.HandleFunc("/api/patchnotes", guard(a.handleGetPatchNotes))
	mux.HandleFunc("/api/open-website-armory", guard(a.handleOpenWebsiteArmory))
	mux.HandleFunc("/api/open-url", guard(a.handleOpenURL))

	return mux
}

func writeJSON(w http.ResponseWriter, code int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(v)
}

func (a *guiApp) handleGetState(w http.ResponseWriter, r *http.Request) {
	if a.uiLoaded.CompareAndSwap(false, true) {
		logf("gui: UI connected from %s (%s)", r.RemoteAddr, r.UserAgent())
	}
	writeJSON(w, http.StatusOK, a.snapshot())
}

func (a *guiApp) handleSSE(w http.ResponseWriter, r *http.Request) {
	flusher, ok := w.(http.Flusher)
	if !ok {
		http.Error(w, "streaming unsupported", 500)
		return
	}
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Connection", "keep-alive")

	ch := make(chan string, 32)
	a.subMu.Lock()
	a.subs[ch] = struct{}{}
	a.subMu.Unlock()
	defer func() {
		a.subMu.Lock()
		delete(a.subs, ch)
		a.subMu.Unlock()
	}()

	// Initial state push
	if b, err := json.Marshal(a.snapshot()); err == nil {
		fmt.Fprintf(w, "event: state\ndata: %s\n\n", string(b))
		flusher.Flush()
	}

	ctx := r.Context()
	keepAlive := time.NewTicker(25 * time.Second)
	defer keepAlive.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case msg := <-ch:
			_, _ = io.WriteString(w, msg)
			flusher.Flush()
		case <-keepAlive.C:
			_, _ = io.WriteString(w, ": ping\n\n")
			flusher.Flush()
		}
	}
}

func (a *guiApp) handleRefresh(w http.ResponseWriter, r *http.Request) {
	_ = a.refreshPortalStatus()
	_ = a.refreshChatroomStatus()
	st := a.snapshot()
	a.broadcast("state", st)
	writeJSON(w, http.StatusOK, st)
}

func (a *guiApp) handleCheckUpdates(w http.ResponseWriter, r *http.Request) {
	a.mu.Lock()
	if a.busy {
		a.mu.Unlock()
		writeJSON(w, http.StatusConflict, map[string]string{"error": "Another operation is currently in progress."})
		return
	}
	a.busy = true
	a.phase = "updating"
	a.statusText = "Checking for updates..."
	a.progressDone = 0
	a.progressTotal = 0
	a.mu.Unlock()
	a.broadcast("state", a.snapshot())

	go func() {
		started := time.Now()
		updated, err := autoUpdateWithOptions(func(msg string, done, total int) {
			a.setProgress("updating", msg, done, total)
		}, updateOpts{StrictErr: true, AllowLoopGuard: false})
		_ = a.refreshPortalStatus()
		_ = a.refreshChatroomStatus()
		if elapsed := time.Since(started); elapsed < 500*time.Millisecond {
			time.Sleep(500*time.Millisecond - elapsed)
		}
		if err != nil {
			a.setProgress("idle", "Update check failed: "+err.Error(), 0, 0)
			return
		}
		doneMsg := "All files are up to date."
		if updated > 0 {
			doneMsg = fmt.Sprintf("Updated %d file(s). Ready to play.", updated)
		}
		a.setProgress("idle", doneMsg, 0, 0)
		go func(expected string) {
			time.Sleep(4500 * time.Millisecond)
			a.mu.Lock()
			reset := a.phase == "idle" && a.statusText == expected
			if reset {
				a.statusText = "Ready to enter the Utraean Peninsula"
			}
			a.mu.Unlock()
			if reset {
				a.broadcast("state", a.snapshot())
			}
		}(doneMsg)
	}()
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (a *guiApp) handleSelectServer(w http.ResponseWriter, r *http.Request) {
	if a.isGameRunningOrSaving() {
		writeJSON(w, http.StatusConflict, map[string]string{"error": "Close Dungeon Siege before switching realms."})
		return
	}
	var req struct {
		ServerID string `json:"server_id"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil || strings.TrimSpace(req.ServerID) == "" {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid server id."})
		return
	}
	a.mu.Lock()
	chosen := ""
	for _, sv := range a.servers {
		if strings.EqualFold(sv.ID, req.ServerID) {
			chosen = sv.ID
			break
		}
	}
	if chosen != "" {
		settings.ServerID = chosen
		if acctKey := strings.ToLower(strings.TrimSpace(settings.Account)); acctKey != "" {
			if settings.AccountServers == nil {
				settings.AccountServers = map[string]string{}
			}
			settings.AccountServers[acctKey] = chosen
		}
	}
	a.mu.Unlock()
	if chosen == "" {
		writeJSON(w, http.StatusNotFound, map[string]string{"error": "Realm not found."})
		return
	}
	saveSettings()
	if tok := strings.TrimSpace(settings.Token); tok != "" {
		go func(sid, token string) {
			_ = postJSON("/api/account/server", token, map[string]string{"server_id": sid}, nil)
		}(chosen, tok)
	}
	st := a.snapshot()
	a.broadcast("state", st)
	writeJSON(w, http.StatusOK, st)
}

func (a *guiApp) handleLogin(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Name            string `json:"name"`
		Password        string `json:"password"`
		ConfirmPassword string `json:"confirm_password"`
		Invite          string `json:"invite"`
		Creating        bool   `json:"creating"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	name := strings.TrimSpace(req.Name)
	pass := req.Password
	if name == "" {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Please enter an account name."})
		return
	}
	if len(pass) < minPasswordLen {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": fmt.Sprintf("Password must be at least %d characters.", minPasswordLen)})
		return
	}
	if req.Creating && pass != req.ConfirmPassword {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "The two passwords do not match."})
		return
	}

	var res struct {
		Token        string `json:"token"`
		Name         string `json:"name"`
		Created      bool   `json:"created"`
		LastServerID string `json:"last_server_id"`
	}
	err := postJSON("/api/login", "", map[string]string{
		"Name":     name,
		"Password": pass,
		"Invite":   strings.TrimSpace(req.Invite),
	}, &res)
	if err != nil {
		msg := err.Error()
		var ae *apiError
		if errors.As(err, &ae) {
			if req.Creating && ae.Code == 401 {
				msg = "That account name is already taken. Pick another name, or switch to Sign In if it is yours."
			} else {
				msg = ae.Msg
			}
		}
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": msg})
		return
	}

	settings.Account = res.Name
	settings.Token = res.Token
	settings.ServerID = ""
	a.syncAccountServerPref(res.LastServerID, res.Created)

	webOK := a.signInWebsiteSilent(res.Name, pass)

	needsConfirm := res.Created && !req.Creating
	notice := ""
	switch {
	case res.Created && req.Creating:
		notice = fmt.Sprintf("Account %s created. Welcome to Dungeon Siege MMO!", res.Name)
	case res.Created && !req.Creating:
		notice = fmt.Sprintf("No account named %s existed, so a new account was created for you. Please confirm your password.", res.Name)
	case req.Creating:
		notice = fmt.Sprintf("Account %s already existed with that password, so you are signed in.", res.Name)
	default:
		notice = fmt.Sprintf("Welcome back, %s.", res.Name)
	}
	say("%s", notice)

	a.mu.Lock()
	a.loggedIn = true
	a.webAuthed = webOK
	if needsConfirm {
		a.pendingNewPassword = pass
	} else {
		a.pendingNewPassword = ""
	}
	a.mu.Unlock()

	st := a.snapshot()
	a.broadcast("state", st)
	go func() {
		if fst, err := getFriendsList(true); err == nil {
			a.broadcast("friends", fst)
		}
	}()
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":               true,
		"notice":           notice,
		"needs_pw_confirm": needsConfirm,
		"state":            st,
	})
}

func (a *guiApp) handleConfirmPassword(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Confirm    string `json:"confirm"`
		NewPass    string `json:"new_password"`
		NewPass2   string `json:"new_password_confirm"`
		KeepAsIs   bool   `json:"keep_as_is"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	a.mu.Lock()
	expected := a.pendingNewPassword
	a.mu.Unlock()
	if expected == "" {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "state": a.snapshot()})
		return
	}
	if req.KeepAsIs {
		a.mu.Lock()
		a.pendingNewPassword = ""
		a.mu.Unlock()
		st := a.snapshot()
		a.broadcast("state", st)
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": "Kept original password.", "state": st})
		return
	}
	if req.NewPass != "" {
		if len(req.NewPass) < minPasswordLen {
			writeJSON(w, http.StatusBadRequest, map[string]string{"error": fmt.Sprintf("Password must be at least %d characters.", minPasswordLen)})
			return
		}
		if req.NewPass != req.NewPass2 {
			writeJSON(w, http.StatusBadRequest, map[string]string{"error": "The two passwords do not match."})
			return
		}
		if err := postJSON("/api/account/password", settings.Token, map[string]string{"NewPassword": req.NewPass}, nil); err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]string{"error": err.Error()})
			return
		}
		webOK := a.signInWebsiteSilent(settings.Account, req.NewPass)
		a.mu.Lock()
		a.pendingNewPassword = ""
		a.webAuthed = webOK
		a.mu.Unlock()
		st := a.snapshot()
		a.broadcast("state", st)
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": "Password updated.", "state": st})
		return
	}
	if req.Confirm != expected {
		writeJSON(w, http.StatusConflict, map[string]any{
			"mismatch": true,
			"error":    "That does not match the password you typed. Set a new password below so you are not locked out.",
		})
		return
	}
	a.mu.Lock()
	a.pendingNewPassword = ""
	a.mu.Unlock()
	st := a.snapshot()
	a.broadcast("state", st)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": "Password confirmed.", "state": st})
}

func (a *guiApp) handleWebSignin(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Password string `json:"password"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil || strings.TrimSpace(req.Password) == "" {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Enter your account password."})
		return
	}
	if settings.Account == "" {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "Not signed in."})
		return
	}
	if !a.signInWebsiteSilent(settings.Account, req.Password) {
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "Password was not accepted by the Armory service."})
		return
	}
	a.mu.Lock()
	a.webAuthed = true
	a.mu.Unlock()
	st := a.snapshot()
	a.broadcast("state", st)
	go func() {
		if fst, err := getFriendsList(true); err == nil {
			a.broadcast("friends", fst)
		}
	}()
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "state": st})
}

func (a *guiApp) handleLogout(w http.ResponseWriter, r *http.Request) {
	if a.isGameRunningOrSaving() {
		writeJSON(w, http.StatusConflict, map[string]string{"error": "Close Dungeon Siege first before signing out."})
		return
	}
	a.leaveChatroom()
	a.sendLauncherOffline()
	old := settings.Account
	settings.Token = ""
	settings.WebToken = ""
	settings.Account = ""
	settings.ServerID = ""
	saveSettings()
	say("Signed out of %s.", old)
	a.mu.Lock()
	a.loggedIn = false
	a.webAuthed = false
	a.pendingNewPassword = ""
	a.mu.Unlock()
	st := a.snapshot()
	a.broadcast("state", st)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "state": st})
}

func (a *guiApp) handleChangePassword(w http.ResponseWriter, r *http.Request) {
	if a.isGameRunningOrSaving() {
		writeJSON(w, http.StatusConflict, map[string]string{"error": "Close Dungeon Siege before changing your password."})
		return
	}
	var req struct {
		Password string `json:"password"`
		Confirm  string `json:"confirm"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	if len(req.Password) < minPasswordLen {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": fmt.Sprintf("Password must be at least %d characters.", minPasswordLen)})
		return
	}
	if req.Password != req.Confirm {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "The two passwords do not match."})
		return
	}
	if err := postJSON("/api/account/password", settings.Token, map[string]string{"NewPassword": req.Password}, nil); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": err.Error()})
		return
	}
	_ = a.signInWebsiteSilent(settings.Account, req.Password)
	say("Password changed.")
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": "Password changed. Use the new password next time you sign in."})
}

func (a *guiApp) handleRenameAccount(w http.ResponseWriter, r *http.Request) {
	if a.isGameRunningOrSaving() {
		writeJSON(w, http.StatusConflict, map[string]string{"error": "Close Dungeon Siege before renaming your account."})
		return
	}
	var req struct {
		NewName string `json:"new_name"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	name := strings.TrimSpace(req.NewName)
	if name == "" {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Enter a new account name (3-20 letters, digits, or _)."})
		return
	}
	var res struct {
		Name  string `json:"name"`
		Token string `json:"token"`
	}
	if err := postJSON("/api/account/rename", settings.Token, map[string]string{"NewName": name}, &res); err != nil {
		msg := err.Error()
		var ae *apiError
		if errors.As(err, &ae) {
			msg = ae.Msg
		}
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": msg})
		return
	}
	old := settings.Account
	settings.Account = res.Name
	settings.Token = res.Token
	if settings.AccountServers != nil {
		oldKey := strings.ToLower(strings.TrimSpace(old))
		newKey := strings.ToLower(strings.TrimSpace(res.Name))
		if v, ok := settings.AccountServers[oldKey]; ok && oldKey != newKey {
			settings.AccountServers[newKey] = v
			delete(settings.AccountServers, oldKey)
		}
	}
	saveSettings()

	// Move local MMOProfile folder cleanly
	base := filepath.Join(gameDir, "MMOProfile")
	from, to := filepath.Join(base, old), filepath.Join(base, res.Name)
	if _, err := os.Stat(from); err == nil && !strings.EqualFold(from, to) {
		if _, err := os.Stat(to); err == nil {
			bk := filepath.Join(base, "_local_backups", res.Name+"_old_"+time.Now().Format("20060102-150405"))
			_ = os.MkdirAll(filepath.Dir(bk), 0o755)
			_ = os.Rename(to, bk)
		}
		_ = os.Rename(from, to)
	} else if err == nil {
		tmp := to + "_renaming"
		if os.Rename(from, tmp) == nil {
			_ = os.Rename(tmp, to)
		}
	}
	// Move local friends file if present
	oldF, newF := localFriendsPath(old), localFriendsPath(res.Name)
	if !strings.EqualFold(oldF, newF) {
		_ = os.Rename(oldF, newF)
	}

	say("Account renamed from %s to %s.", old, res.Name)
	st := a.snapshot()
	a.broadcast("state", st)
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":      true,
		"message": fmt.Sprintf("Account renamed from %s to %s. Your characters and saves moved with it.", old, res.Name),
		"state":   st,
	})
}

func (a *guiApp) handleSetResolution(w http.ResponseWriter, r *http.Request) {
	if a.isGameRunningOrSaving() {
		writeJSON(w, http.StatusConflict, map[string]string{"error": "Close Dungeon Siege before changing screen resolution."})
		return
	}
	var req struct {
		Resolution string `json:"resolution"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	raw := strings.ToLower(strings.TrimSpace(req.Resolution))
	if raw == "" || raw == "auto" {
		settings.Resolution = "auto"
	} else {
		var wVal, hVal int
		if _, err := fmt.Sscanf(raw, "%dx%d", &wVal, &hVal); err != nil || wVal < 640 || hVal < 480 || wVal > 7680 || hVal > 4320 {
			writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Enter a resolution like 1920x1080 (minimum 640x480)."})
			return
		}
		settings.Resolution = fmt.Sprintf("%dx%d", wVal, hVal)
	}
	saveSettings()
	say("Resolution: %s.", resolutionLabel())
	st := a.snapshot()
	a.broadcast("state", st)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "state": st})
}

func (a *guiApp) handleSetAbilityKeys(w http.ResponseWriter, r *http.Request) {
	if a.isGameRunningOrSaving() {
		writeJSON(w, http.StatusConflict, map[string]string{"error": "Close Dungeon Siege before changing ability hotkeys."})
		return
	}
	var req struct {
		Keys []string `json:"keys"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil || len(req.Keys) != 4 {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Expected 4 ability key bindings."})
		return
	}
	var next [4]string
	for i := 0; i < 4; i++ {
		c, ok := canonicalizeAbilityKey(req.Keys[i])
		if !ok {
			writeJSON(w, http.StatusBadRequest, map[string]string{"error": fmt.Sprintf("Unrecognized key %q for slot %d.", req.Keys[i], i+1)})
			return
		}
		next[i] = c
	}
	if next == defaultAbilityKeys {
		settings.AbilityKeys = nil
	} else {
		settings.AbilityKeys = []string{next[0], next[1], next[2], next[3]}
	}
	saveSettings()
	say("Ability hotkeys: %s.", abilityKeysLabel())
	st := a.snapshot()
	a.broadcast("state", st)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "state": st})
}

func (a *guiApp) handleSetLanguage(w http.ResponseWriter, r *http.Request) {
	if a.isGameRunningOrSaving() {
		writeJSON(w, http.StatusConflict, map[string]string{"error": "Close Dungeon Siege before changing game language."})
		return
	}
	var req struct {
		Language string `json:"language"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	lang := "en"
	if strings.EqualFold(strings.TrimSpace(req.Language), "fr") {
		lang = "fr"
	}
	settings.Language = lang
	saveSettings()

	if lang == "en" {
		_ = syncLanguagePackWithProgress(nil, nil)
		st := a.snapshot()
		a.broadcast("state", st)
		writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": "Language set to English.", "state": st})
		return
	}

	// French pack download asynchronously with live progress
	a.setProgress("updating", "Preparing French language pack...", 0, 0)
	go func() {
		var man manifestResponse
		if err := getJSON("/api/manifest", "", &man); err != nil {
			a.sendToast("error", "Language saved, but could not fetch pack right now: "+err.Error())
			a.setProgress("idle", "Ready to enter the Utraean Peninsula", 0, 0)
			return
		}
		if err := syncLanguagePackWithProgress(man.OptionalPacks, func(msg string, done, total int) {
			a.setProgress("updating", msg, done, total)
		}); err != nil {
			a.sendToast("error", err.Error())
			a.setProgress("idle", "Language pack download failed", 0, 0)
			return
		}
		a.sendToast("success", "French language pack installed.")
		a.setProgress("idle", "Ready to enter the Utraean Peninsula", 0, 0)
	}()
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "downloading": true, "state": a.snapshot()})
}

// ---------- Game Launch Flow ----------

func (a *guiApp) handlePlay(w http.ResponseWriter, r *http.Request) {
	var req struct {
		ServerID string `json:"server_id"`
		JoinCode string `json:"join_code"`
	}
	_ = json.NewDecoder(r.Body).Decode(&req)

	a.mu.Lock()
	if !a.gameDirValid {
		errMsg := a.gameDirErr
		a.mu.Unlock()
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": errMsg})
		return
	}
	if !a.loggedIn || settings.Token == "" {
		a.mu.Unlock()
		writeJSON(w, http.StatusUnauthorized, map[string]string{"error": "Please sign in first."})
		return
	}
	if a.busy {
		a.mu.Unlock()
		writeJSON(w, http.StatusConflict, map[string]string{"error": "Launch or sync is already in progress."})
		return
	}
	wantID := strings.TrimSpace(req.ServerID)
	if wantID == "" {
		wantID = settings.ServerID
	}
	var chosen *serverStatusItem
	for i := range a.servers {
		if strings.EqualFold(a.servers[i].ID, wantID) {
			sv := a.servers[i]
			chosen = &sv
			break
		}
	}
	if chosen == nil {
		a.mu.Unlock()
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Select a realm first."})
		return
	}
	if chosen.NeedCode && strings.TrimSpace(req.JoinCode) == "" {
		a.mu.Unlock()
		writeJSON(w, http.StatusOK, map[string]any{
			"need_join_code": true,
			"realm_name":     chosen.Name,
			"server_id":      chosen.ID,
		})
		return
	}
	settings.ServerID = chosen.ID
	a.busy = true
	a.phase = "syncing"
	a.activeRealm = chosen.Name
	a.statusText = "Preparing to launch..."
	a.mu.Unlock()
	saveSettings()
	a.broadcast("state", a.snapshot())

	go a.launchGame(*chosen, strings.TrimSpace(req.JoinCode))
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (a *guiApp) launchGame(sv serverStatusItem, joinCode string) {
	fail := func(msg string) {
		say("Launch error: %s", msg)
		a.mu.Lock()
		a.activeRealm = ""
		a.mu.Unlock()
		a.setProgress("idle", msg, 0, 0)
	}

	// 0. Auto-update launcher & game files before launching so clicking Play on a
	// launcher that was left open across a patch always pulls the latest update
	// (restarting and resuming Play automatically if the launcher binary itself updated).
	a.setProgress("updating", "Checking for updates...", 0, 0)
	autoPlayID := ""
	if !sv.NeedCode && joinCode == "" {
		autoPlayID = sv.ID
	}
	if _, err := autoUpdateWithOptions(func(msg string, done, total int) {
		a.setProgress("updating", msg, done, total)
	}, updateOpts{StrictErr: false, AllowLoopGuard: false, AutoPlayServerID: autoPlayID}); err != nil {
		fail(err.Error())
		return
	}

	// 1. DirectPlay
	a.setProgress("syncing", "Checking DirectPlay...", 0, 0)
	if err := ensureDirectPlay(); err != nil {
		fail(err.Error())
		return
	}

	// 2. Refresh latest realm status before waking
	_ = a.refreshPortalStatus()
	a.mu.Lock()
	for _, s := range a.servers {
		if strings.EqualFold(s.ID, sv.ID) {
			sv = s
			break
		}
	}
	a.mu.Unlock()

	// 3. On-demand wake if sleeping
	if sv.OnDemand && !sv.Online {
		a.setProgress("waking", fmt.Sprintf("Waking %s: starting server (~1 min)...", sv.Name), 0, 0)
		addr, port, maxp, game, err := wakeAndWaitWithProgress(sv.ID, func(elapsedSec int, phase string) {
			a.setProgress("waking", fmt.Sprintf("Starting %s (%ds): %s", sv.Name, elapsedSec, phase), elapsedSec, 90)
		})
		if err != nil {
			fail(err.Error())
			return
		}
		sv.GameAddress, sv.GamePort, sv.Game = addr, port, game
		if maxp > 0 {
			sv.MaxPlayers = maxp
		}
		sv.Online = true
		_ = a.refreshPortalStatus()
	}

	// 4. Session lease
	a.setProgress("syncing", "Starting play session...", 0, 0)
	host, _ := os.Hostname()
	var sess struct {
		Session string `json:"session"`
		Lease   int    `json:"lease_seconds"`
		SaveRev int    `json:"save_rev"`
		Ticket  string `json:"ticket"`
	}
	if err := postJSON("/api/session/start", settings.Token, map[string]any{
		"Machine": host,
		"Server":  sv.ID,
		"Code":    joinCode,
	}, &sess); err != nil {
		var ae *apiError
		if sv.NeedCode && errors.As(err, &ae) && ae.Code == 403 {
			a.broadcast("need_join_code", map[string]string{
				"server_id":  sv.ID,
				"realm_name": sv.Name,
				"error":      ae.Msg,
			})
			a.setProgress("idle", "Ready to enter the Utraean Peninsula", 0, 0)
			return
		}
		fail(err.Error())
		return
	}

	// 5. Sync online profile
	a.setProgress("syncing", "Syncing character save...", 0, 0)
	_ = os.MkdirAll(filepath.Join(gameDir, "MMOProfile", settings.Account), 0o755)
	profile := spacelessPath(filepath.Join(gameDir, "MMOProfile", settings.Account), settings.Account)
	if strings.Contains(profile, " ") {
		endSession(sess.Session)
		fail("Could not find a profile folder without spaces: " + profile)
		return
	}
	lastServerRev = sess.SaveRev
	if err := syncProfile(profile, sess.Session, sess.SaveRev); err != nil {
		endSession(sess.Session)
		fail(err.Error())
		return
	}
	seedDisplayConfig(profile)

	// 6. Configure SiegeHost.ini & install proxy DLL
	a.setProgress("launching", "Configuring game client...", 0, 0)
	gameAddr := sv.GameAddress
	if isLocalPortal() {
		gameAddr = "127.0.0.1"
	}
	ip, err := resolveIPv4(gameAddr)
	if err != nil {
		endSession(sess.Session)
		fail(fmt.Sprintf("Cannot resolve game address %q: %v", sv.GameAddress, err))
		return
	}
	joinPort := sv.GamePort
	if joinPort == 0 {
		joinPort = 2350
	} else if joinPort < 0 {
		joinPort = 0
	}
	iniBase := fmt.Sprintf("[SiegeHost]\r\nEnabled=1\r\nRole=client\r\nMaxPlayers=%d\r\nLogDirectPlay=1\r\n[AutoJoin]\r\nAddress=%s\r\nPort=%d\r\nPlayerName=%s\r\nRetries=20\r\n",
		clamp(sv.MaxPlayers, 0, 30), ip, joinPort, settings.Account)
	if sv.SendFreq > 0 {
		iniBase += fmt.Sprintf("[Net]\r\nSendFrequency=%d\r\n", clamp(sv.SendFreq, 1, 60))
	}
	if sv.VetLevel > 0 {
		iniBase += fmt.Sprintf("[World]\r\nVeteranRequiredLevel=%d\r\n", clamp(sv.VetLevel, 1, 200))
	}
	if sv.HostChar != "" && !strings.ContainsAny(sv.HostChar, "\r\n") {
		iniBase += fmt.Sprintf("[AutoHost]\r\nHostCharacter=%s\r\n", sv.HostChar)
	}
	iniBase += formatAbilityKeysIni(effectiveAbilityKeys())
	writeIni := func(ticket string) error {
		return os.WriteFile(filepath.Join(gameDir, "SiegeHost.ini"), []byte(iniBase+"[JoinGuard]\r\nTicket="+ticket+"\r\n"), 0o644)
	}
	if err := writeIni(sess.Ticket); err != nil {
		endSession(sess.Session)
		fail(fmt.Sprintf("Cannot write SiegeHost.ini (is the folder read-only?): %v", err))
		return
	}
	refusedFile := filepath.Join(gameDir, "SiegeHostLogs", "join_refused.txt")
	_ = os.Remove(refusedFile)

	exe, _ := os.Executable()
	proxySrc := filepath.Join(filepath.Dir(exe), "SiegeHost-Mss32.dll")
	if _, serr := os.Stat(proxySrc); serr != nil {
		proxySrc = filepath.Join(gameDir, "SiegeHost-Mss32.dll")
	}
	if msg, err := installSiegeHost(gameDir, proxySrc); err != nil {
		endSession(sess.Session)
		fail(fmt.Sprintf("Could not install game patch DLL: %v", err))
		return
	} else {
		say("Client patch: %s", msg)
	}

	// 7. Start DSLOA.exe
	dargs, dw, dh := displayArgs()
	if dw > 0 && dh > 0 {
		syncIniResolution(profile, dw, dh)
	}
	args := append([]string{"nointro=true", "zonematch=true", "multi=true", "user_path=" + profile}, dargs...)
	if settings.ExtraArgs != "" {
		args = append(args, strings.Fields(settings.ExtraArgs)...)
	}
	say("Starting Dungeon Siege (%s as %s)...", sv.Name, settings.Account)
	cmd := exec.Command(filepath.Join(gameDir, "DSLOA.exe"), args...)
	cmd.Dir = gameDir
	started := time.Now()
	if err := cmd.Start(); err != nil {
		endSession(sess.Session)
		fail(fmt.Sprintf("Could not start DSLOA.exe: %v", err))
		return
	}
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()

	initPlayers, _ := strconv.Atoi(strings.TrimSpace(sv.Game["players"]))
	presenceCfg := discordPresenceConfig{
		GamePID:    cmd.Process.Pid,
		GameDir:    gameDir,
		ProfileDir: profile,
		ServerID:   sv.ID,
		RealmName:  sv.Name,
		Players:    initPlayers,
		MaxPlayers: sv.MaxPlayers,
		Started:    started,
	}
	var stopPresence func()
	if a.presence != nil {
		a.presence.EnterGame(presenceCfg)
		stopPresence = a.presence.LeaveGame
	} else {
		stopPresence = startDiscordPresence(presenceCfg)
	}
	defer stopPresence()

	a.setProgress("playing", fmt.Sprintf("Playing on %s. Backing up every %d min (keep launcher open).", sv.Name, settings.SyncMinutes), 0, 0)

	saveDir := filepath.Join(profile, "Save")
	lastHash := hashDir(saveDir)
	renew := time.NewTicker(time.Duration(max(30, sess.Lease/3)) * time.Second)
	syncTick := time.NewTicker(time.Duration(settings.SyncMinutes) * time.Minute)
	defer renew.Stop()
	defer syncTick.Stop()

	for {
		select {
		case <-renew.C:
			var rn struct {
				Ticket  string `json:"ticket"`
				Refused string `json:"refused"`
			}
			if err := postJSON("/api/session/renew?session="+sess.Session, settings.Token, nil, &rn); err != nil {
				say("WARNING: session renew failed: %v", err)
			} else {
				if rn.Ticket != "" && rn.Ticket != sess.Ticket {
					sess.Ticket = rn.Ticket
					_ = writeIni(sess.Ticket)
				}
				if rn.Refused != "" {
					say("Server notice: %s", rn.Refused)
					a.sendToast("error", "The game server did not let you in: "+rn.Refused)
				}
			}
		case <-syncTick.C:
			if h := hashDir(saveDir); h != lastHash {
				if err := uploadSave(profile, sess.Session); err != nil {
					say("WARNING: online backup failed (will retry): %v", err)
				} else {
					lastHash = h
					a.setProgress("playing", fmt.Sprintf("Playing on %s (character backed up at %s)", sv.Name, time.Now().Format("15:04")), 0, 0)
				}
			}
		case err := <-done:
			stopPresence()
			a.setProgress("saving", "Game closed. Uploading your character save...", 0, 0)
			say("Game closed (%v). Uploading your character...", errOrOK(err))
			if failedToStart(err, time.Since(started)) {
				a.sendToast("error", "Dungeon Siege stopped right after starting. This is usually screen resolution. Open Account & Settings and pick a smaller resolution like 1024x768.")
			}
			_ = writeIni("")
			if b, rerr := os.ReadFile(refusedFile); rerr == nil && len(strings.TrimSpace(string(b))) > 0 {
				a.sendToast("error", "The game server did not let you in: "+strings.TrimSpace(string(b)))
				_ = os.Remove(refusedFile)
			}
			time.Sleep(2 * time.Second)
			var upErr error
			for i := 0; i < 5; i++ {
				a.setProgress("saving", fmt.Sprintf("Uploading character save (attempt %d/5)...", i+1), i, 5)
				if upErr = uploadSave(profile, sess.Session); upErr == nil {
					break
				}
				say("  upload attempt %d failed: %v", i+1, upErr)
				time.Sleep(5 * time.Second)
			}
			var rn struct {
				Refused string `json:"refused"`
			}
			if postJSON("/api/session/renew?session="+sess.Session, settings.Token, nil, &rn) == nil && rn.Refused != "" {
				a.sendToast("error", "The game server did not let you in: "+rn.Refused)
			}
			endSession(sess.Session)
			a.mu.Lock()
			a.activeRealm = ""
			a.mu.Unlock()
			if upErr != nil {
				savePending(settings.Account, lastServerRev, upErr.Error())
				a.sendToast("error", "Could not upload your character save. It is safely kept on this PC and will upload next time you play.")
				a.setProgress("idle", "Unsaved local progress kept safely on this PC", 0, 0)
				return
			}
			clearPending()
			say("All saved online.")
			a.sendToast("success", "Character save backed up online.")
			_ = a.refreshPortalStatus()
			a.setProgress("idle", "Ready to enter the Utraean Peninsula", 0, 0)
			if fst, err := getFriendsList(true); err == nil {
				a.broadcast("friends", fst)
			}
			return
		}
	}
}

// ---------- Friends API ----------

func (a *guiApp) handleGetFriends(w http.ResponseWriter, r *http.Request) {
	force := r.URL.Query().Get("force") == "1"
	st, err := getFriendsList(force)
	if err != nil {
		writeJSON(w, http.StatusBadGateway, map[string]string{"error": err.Error()})
		return
	}
	writeJSON(w, http.StatusOK, st)
}

func (a *guiApp) handleFriendRequest(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Account string `json:"account"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	st, msg, err := sendFriendRequest(req.Account)
	if err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": err.Error()})
		return
	}
	a.broadcast("friends", st)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": msg, "friends": st})
}

func (a *guiApp) handleFriendAction(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Action  string `json:"action"`
		Account string `json:"account"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	st, msg, err := friendAction(req.Action, req.Account)
	if err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": err.Error()})
		return
	}
	a.broadcast("friends", st)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "message": msg, "friends": st})
}

// ---------- Armory Proxy (Exact Website Data & Assets) ----------

func (a *guiApp) proxyWebsiteGET(upstreamPath string) ([]byte, string, int, error) {
	tok := strings.TrimSpace(settings.WebToken)
	req, err := http.NewRequest("GET", websiteBaseURL+upstreamPath, nil)
	if err != nil {
		return nil, "", 500, err
	}
	if tok != "" {
		req.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: tok})
	}
	if pt := strings.TrimSpace(settings.Token); pt != "" {
		req.Header.Set("Authorization", "Bearer "+pt)
	}
	resp, err := client.Do(req)
	if err != nil {
		return nil, "", 502, err
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(io.LimitReader(resp.Body, 8<<20))
	if err != nil {
		return nil, "", 502, err
	}
	return body, resp.Header.Get("Content-Type"), resp.StatusCode, nil
}

func (a *guiApp) rewriteArmoryURLs(raw []byte) []byte {
	s := string(raw)
	n := url.QueryEscape(a.nonce)
	s = strings.ReplaceAll(s, `"/api/character/portrait?`, `"/api/armory/portrait?nonce=`+n+`&`)
	s = strings.ReplaceAll(s, `"/static/`, `"/api/armory/static/`)
	return []byte(s)
}

func (a *guiApp) handleArmoryAccount(w http.ResponseWriter, r *http.Request) {
	acct := strings.TrimSpace(r.URL.Query().Get("account"))
	if acct == "" {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Missing account name."})
		return
	}
	if strings.TrimSpace(settings.WebToken) == "" && strings.TrimSpace(settings.Token) == "" {
		writeJSON(w, http.StatusUnauthorized, map[string]any{
			"error":           "Armory session needed",
			"need_web_signin": true,
		})
		return
	}
	body, ctype, code, err := a.proxyWebsiteGET("/api/account/armory?account=" + url.QueryEscape(acct))
	if err != nil {
		writeJSON(w, http.StatusBadGateway, map[string]string{"error": "Could not reach Armory service."})
		return
	}
	if code == http.StatusUnauthorized {
		a.mu.Lock()
		a.webAuthed = false
		a.mu.Unlock()
		writeJSON(w, http.StatusUnauthorized, map[string]any{
			"error":           "Your Armory session expired. Re-enter your password to unlock Armory.",
			"need_web_signin": true,
		})
		return
	}
	if ctype == "" {
		ctype = "application/json"
	}
	w.Header().Set("Content-Type", ctype)
	w.WriteHeader(code)
	_, _ = w.Write(a.rewriteArmoryURLs(body))
}

func (a *guiApp) handleArmoryCharacter(w http.ResponseWriter, r *http.Request) {
	acct := strings.TrimSpace(r.URL.Query().Get("account"))
	name := strings.TrimSpace(r.URL.Query().Get("name"))
	if acct == "" || name == "" {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Missing account or character name."})
		return
	}
	if strings.TrimSpace(settings.WebToken) == "" && strings.TrimSpace(settings.Token) == "" {
		writeJSON(w, http.StatusUnauthorized, map[string]any{
			"error":           "Armory session needed",
			"need_web_signin": true,
		})
		return
	}
	q := "/api/character?account=" + url.QueryEscape(acct) + "&name=" + url.QueryEscape(name)
	body, ctype, code, err := a.proxyWebsiteGET(q)
	if err != nil {
		writeJSON(w, http.StatusBadGateway, map[string]string{"error": "Could not reach Armory service."})
		return
	}
	if code == http.StatusUnauthorized {
		a.mu.Lock()
		a.webAuthed = false
		a.mu.Unlock()
		writeJSON(w, http.StatusUnauthorized, map[string]any{
			"error":           "Armory session expired.",
			"need_web_signin": true,
		})
		return
	}
	if ctype == "" {
		ctype = "application/json"
	}
	w.Header().Set("Content-Type", ctype)
	w.WriteHeader(code)
	_, _ = w.Write(a.rewriteArmoryURLs(body))
}

func (a *guiApp) handleArmoryPortrait(w http.ResponseWriter, r *http.Request) {
	acct := strings.TrimSpace(r.URL.Query().Get("account"))
	name := strings.TrimSpace(r.URL.Query().Get("name"))
	if acct == "" || name == "" {
		w.WriteHeader(http.StatusBadRequest)
		return
	}
	q := "/api/character/portrait?account=" + url.QueryEscape(acct) + "&name=" + url.QueryEscape(name)
	body, ctype, code, err := a.proxyWebsiteGET(q)
	if err != nil {
		w.WriteHeader(http.StatusBadGateway)
		return
	}
	if ctype != "" {
		w.Header().Set("Content-Type", ctype)
	}
	w.Header().Set("Cache-Control", "private, max-age=120")
	w.WriteHeader(code)
	_, _ = w.Write(body)
}

func (a *guiApp) handleArmoryStatic(w http.ResponseWriter, r *http.Request) {
	rel := strings.TrimPrefix(r.URL.Path, "/api/armory/static/")
	if rel == "" || strings.Contains(rel, "..") || (!strings.HasPrefix(rel, "wiki_icons/") && !strings.HasPrefix(rel, "wiki_races/")) {
		w.WriteHeader(http.StatusBadRequest)
		return
	}
	a.iconCacheMu.RLock()
	cached, ok := a.iconCache[rel]
	a.iconCacheMu.RUnlock()
	if ok {
		w.Header().Set("Content-Type", cached.contentType)
		w.Header().Set("Cache-Control", "public, max-age=3600")
		_, _ = w.Write(cached.body)
		return
	}
	body, ctype, code, err := a.proxyWebsiteGET("/static/" + rel)
	if err != nil || code != http.StatusOK {
		w.WriteHeader(http.StatusNotFound)
		return
	}
	if ctype == "" {
		ctype = "image/png"
	}
	a.iconCacheMu.Lock()
	if len(a.iconCache) < 512 {
		a.iconCache[rel] = cachedAsset{body: body, contentType: ctype}
	}
	a.iconCacheMu.Unlock()
	w.Header().Set("Content-Type", ctype)
	w.Header().Set("Cache-Control", "public, max-age=3600")
	_, _ = w.Write(body)
}

func (a *guiApp) handleGetPatchNotes(w http.ResponseWriter, r *http.Request) {
	path := "/api/patchnotes"
	if r.URL.Query().Get("refresh") == "1" {
		path += "?refresh=1"
	}
	var payload map[string]any
	err := getJSON(path, "", &payload)
	if err == nil {
		writeJSON(w, http.StatusOK, payload)
		return
	}
	var ae *apiError
	if errors.As(err, &ae) && ae.Code == http.StatusNotFound {
		// Portal hasn't been updated with /api/patchnotes yet; allow local preview cache until deployed.
		for _, localFile := range []string{
			filepath.Join(gameDir, "MMOProfile", "_patchnotes_preview.json"),
			filepath.Join(gameDir, "patchnotes_local.json"),
		} {
			if b, rerr := os.ReadFile(localFile); rerr == nil && json.Unmarshal(b, &payload) == nil {
				writeJSON(w, http.StatusOK, payload)
				return
			}
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"configured":   false,
			"portal_ready": false,
			"notes":        []any{},
		})
		return
	}
	writeJSON(w, http.StatusBadGateway, map[string]string{"error": "Could not load patch notes: " + err.Error()})
}

// handleOpenWebsiteArmory opens an Armory page on dungeonsiegemmo.online in the user's browser,
// requesting a single-use auto-login handoff code when signed in so the browser opens already logged in.
func (a *guiApp) handleOpenWebsiteArmory(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Path string `json:"path"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid request."})
		return
	}
	p := strings.TrimSpace(req.Path)
	if p == "" || !strings.HasPrefix(p, "/") || strings.HasPrefix(p, "//") {
		p = "/"
	}
	targetURL := websiteBaseURL + p

	a.mu.Lock()
	isLoggedIn := a.loggedIn
	a.mu.Unlock()

	if isLoggedIn && (settings.Token != "" || settings.WebToken != "") {
		hreq, err := http.NewRequest("POST", websiteBaseURL+"/api/auth/handoff", nil)
		if err == nil {
			if tok := strings.TrimSpace(settings.WebToken); tok != "" {
				hreq.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: tok})
			}
			if pt := strings.TrimSpace(settings.Token); pt != "" {
				hreq.Header.Set("Authorization", "Bearer "+pt)
			}
			if hresp, herr := client.Do(hreq); herr == nil {
				defer hresp.Body.Close()
				if hresp.StatusCode == http.StatusOK {
					var hd struct {
						Code string `json:"code"`
					}
					if json.NewDecoder(hresp.Body).Decode(&hd) == nil && hd.Code != "" {
						targetURL = websiteBaseURL + "/auth/handoff?code=" + url.QueryEscape(hd.Code) + "&next=" + url.QueryEscape(p)
					}
				}
			}
		}
	}

	openExternalURL(targetURL)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (a *guiApp) handleOpenURL(w http.ResponseWriter, r *http.Request) {
	var req struct {
		URL string `json:"url"`
	}
	if json.NewDecoder(r.Body).Decode(&req) != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Invalid URL."})
		return
	}
	u := strings.TrimSpace(req.URL)
	parsed, err := url.Parse(u)
	if err != nil || (parsed.Scheme != "https" && parsed.Scheme != "http") || parsed.Host == "" {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "Unsupported external URL."})
		return
	}
	openExternalURL(u)
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func runGUI() error {
	app := newGUIApp()
	uiLogHook = func(msg string) {
		app.addLog(msg)
	}
	defer func() { uiLogHook = nil }()

	// Preload saved settings before serving /api/state so returning players do not flash Create Account
	// while fresh installs without a saved token land directly on Create Account on frame 1.
	if _, err := os.Stat(filepath.Join(gameDir, "DSLOA.exe")); err == nil {
		_ = loadSettings()
	}

	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return fmt.Errorf("could not start local launcher server: %v", err)
	}
	defer ln.Close()

	srv := &http.Server{Handler: app.handler()}
	go func() { _ = srv.Serve(ln) }()
	defer srv.Close()

	go app.startupSequence()

	app.presence = startLauncherDiscordPresence()
	defer app.presence.Stop()

	uiURL := fmt.Sprintf("http://%s/", ln.Addr().String())
	err = runNativeWindow(uiURL, app)
	app.presence.Stop()
	app.leaveChatroom()
	app.sendLauncherOffline()
	return err
}

func (a *guiApp) sendLauncherOffline() {
	tok := strings.TrimSpace(settings.Token)
	if tok == "" {
		return
	}
	_ = postJSON("/api/presence/offline", tok, nil, nil)
}
