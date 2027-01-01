package main

import (
	"encoding/json"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"time"
)

type friendGraph struct {
	// Friends maps lower(account) -> sorted slice of lower(friendAccount)
	Friends map[string][]string `json:"friends"`
	// Pending maps lower(recipient) -> []pendingReq (incoming friend requests)
	Pending map[string][]pendingFriendReq `json:"pending"`
}

type pendingFriendReq struct {
	From      string `json:"from"` // lower(sender)
	CreatedAt string `json:"created_at"`
}

type friendViewEntry struct {
	Account   string `json:"account"`
	Online    bool   `json:"online"`
	Shard     string `json:"shard,omitempty"`
	Character string `json:"character,omitempty"`
	LastSeen  string `json:"last_seen,omitempty"`
}

type friendReqViewEntry struct {
	Account   string `json:"account"`
	Online    bool   `json:"online"`
	Shard     string `json:"shard,omitempty"`
	CreatedAt string `json:"created_at,omitempty"`
}

type friendStateResponse struct {
	Friends  []friendViewEntry    `json:"friends"`
	Incoming []friendReqViewEntry `json:"incoming"`
	Outgoing []friendReqViewEntry `json:"outgoing"`
}

func (p *Portal) friendsPath() string {
	return filepath.Join(p.cfg.DataDir, "friends.json")
}

func (p *Portal) ensureFriendsLocked() {
	if p.friends == nil {
		p.friends = &friendGraph{
			Friends: map[string][]string{},
			Pending: map[string][]pendingFriendReq{},
		}
	}
	if p.friends.Friends == nil {
		p.friends.Friends = map[string][]string{}
	}
	if p.friends.Pending == nil {
		p.friends.Pending = map[string][]pendingFriendReq{}
	}
}

func (p *Portal) loadFriends() {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.ensureFriendsLocked()
	b, err := os.ReadFile(p.friendsPath())
	if err != nil {
		return
	}
	var g friendGraph
	if err := json.Unmarshal(b, &g); err != nil {
		log.Printf("friends: could not parse %s: %v", p.friendsPath(), err)
		return
	}
	if g.Friends == nil {
		g.Friends = map[string][]string{}
	}
	if g.Pending == nil {
		g.Pending = map[string][]pendingFriendReq{}
	}
	p.friends = &g
}

func (p *Portal) saveFriendsLocked() error {
	p.ensureFriendsLocked()
	b, err := json.MarshalIndent(p.friends, "", "  ")
	if err != nil {
		return err
	}
	return writeAtomic(p.friendsPath(), b)
}

func (p *Portal) canonicalAccountLocked(key string) string {
	if a := p.accounts[key]; a != nil && a.Name != "" {
		return a.Name
	}
	return key
}

const launcherPresenceTTL = 45 * time.Second

func (p *Portal) touchLauncherPresence(name string) {
	key := strings.ToLower(strings.TrimSpace(name))
	if key == "" {
		return
	}
	now := time.Now()
	p.mu.Lock()
	if p.launcherSeen == nil {
		p.launcherSeen = map[string]time.Time{}
	}
	p.launcherSeen[key] = now
	if a := p.accounts[key]; a != nil {
		a.LauncherLastSeen = now.UTC()
		p.charsDirty = true
	}
	p.mu.Unlock()
}

func (p *Portal) handlePresenceOffline(w http.ResponseWriter, r *http.Request, acct *Account) {
	key := strings.ToLower(acct.Name)
	now := time.Now().UTC()
	p.mu.Lock()
	if p.launcherSeen != nil {
		delete(p.launcherSeen, key)
	}
	if a := p.accounts[key]; a != nil {
		a.LauncherLastSeen = now
		_ = p.saveAccountsLocked()
	}
	p.mu.Unlock()
	jsonOut(w, map[string]any{"ok": true})
}

// launcherLastSeenLocked returns the last time this account was seen online on the launcher.
// Once LauncherLastSeen is populated, it is authoritative and never overridden by in-game
// SaveTime or character updates. Only for legacy accounts created before LauncherLastSeen was
// tracked (LauncherLastSeen is zero) do we fall back to max(LastLogin, SaveTime, non-AcceptOnce
// CharRec.Updated), since playing/saving required opening the launcher and saved tokens avoid
// refreshing LastLogin for up to 90 days. Caller holds p.mu.
func (p *Portal) launcherLastSeenLocked(key string) time.Time {
	var t time.Time
	if a := p.accounts[key]; a != nil {
		if !a.LauncherLastSeen.IsZero() && a.LauncherLastSeen.Year() >= 2020 {
			t = a.LauncherLastSeen
		} else {
			if !a.LastLogin.IsZero() && a.LastLogin.Year() >= 2020 && a.LastLogin.After(t) {
				t = a.LastLogin
			}
			if !a.SaveTime.IsZero() && a.SaveTime.Year() >= 2020 && a.SaveTime.After(t) {
				t = a.SaveTime
			}
			for _, ch := range a.Chars {
				if ch != nil && !ch.AcceptOnce && !ch.Updated.IsZero() && ch.Updated.Year() >= 2020 && ch.Updated.After(t) {
					t = ch.Updated
				}
			}
		}
	}
	if p.launcherSeen != nil {
		if seen, ok := p.launcherSeen[key]; ok && seen.After(t) {
			t = seen
		}
	}
	if t.Year() < 2020 {
		return time.Time{}
	}
	return t
}

func (p *Portal) onlineStatusLocked(key string) (online bool, shard string, lastSeen string) {
	now := time.Now()
	if l := p.leases[key]; l != nil && now.Before(l.Expires) {
		sh := strings.ToUpper(strings.TrimSpace(l.Server))
		if sh == "" {
			sh = "Online"
		}
		return true, sh, "Online"
	}
	if p.launcherSeen != nil {
		if seen, ok := p.launcherSeen[key]; ok && now.Sub(seen) <= launcherPresenceTTL {
			return true, "Launcher", "Online"
		}
	}
	if t := p.launcherLastSeenLocked(key); !t.IsZero() {
		return false, "", formatAgoSimple(now.Sub(t))
	}
	return false, "", "Offline"
}

// handlePresenceAccount is a loopback-only internal endpoint used by the website Account Armory
// to read real-time launcher presence and launcher last-seen timestamps.
func (p *Portal) handlePresenceAccount(w http.ResponseWriter, r *http.Request) {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		host = r.RemoteAddr
	}
	ip := net.ParseIP(strings.Trim(host, "[]"))
	if ip == nil || !ip.IsLoopback() {
		jsonErr(w, http.StatusForbidden, "loopback only")
		return
	}
	key := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("name")))
	if key == "" {
		jsonErr(w, http.StatusBadRequest, "missing name")
		return
	}
	p.mu.Lock()
	a := p.accounts[key]
	if a == nil || a.Banned {
		p.mu.Unlock()
		jsonErr(w, http.StatusNotFound, "account not found")
		return
	}
	on, sh, ls := p.onlineStatusLocked(key)
	now := time.Now()
	launcherOn := false
	if p.launcherSeen != nil {
		if seen, ok := p.launcherSeen[key]; ok && now.Sub(seen) <= launcherPresenceTTL {
			launcherOn = true
		}
	}
	t := p.launcherLastSeenLocked(key)
	canon := a.Name
	p.mu.Unlock()
	var ts int64
	if !t.IsZero() {
		ts = t.Unix()
	}
	jsonOut(w, map[string]any{
		"account":         canon,
		"online":          on,
		"shard":           sh,
		"launcher_online": launcherOn,
		"last_seen":       ls,
		"last_seen_time":  ts,
	})
}

func formatAgoSimple(d time.Duration) string {
	if d < 0 {
		d = 0
	}
	switch {
	case d < time.Minute:
		return "just now"
	case d < time.Hour:
		m := int(d.Minutes())
		if m == 1 {
			return "1 minute ago"
		}
		return fmt.Sprintf("%d minutes ago", m)
	case d < 24*time.Hour:
		h := int(d.Hours())
		if h == 1 {
			return "1 hour ago"
		}
		return fmt.Sprintf("%d hours ago", h)
	default:
		days := int(d.Hours() / 24)
		if days == 1 {
			return "1 day ago"
		}
		return fmt.Sprintf("%d days ago", days)
	}
}

func (p *Portal) buildFriendStateLocked(myKey string) friendStateResponse {
	p.ensureFriendsLocked()
	res := friendStateResponse{
		Friends:  []friendViewEntry{},
		Incoming: []friendReqViewEntry{},
		Outgoing: []friendReqViewEntry{},
	}
	for _, fk := range p.friends.Friends[myKey] {
		if _, exists := p.accounts[fk]; !exists {
			continue
		}
		on, sh, ls := p.onlineStatusLocked(fk)
		res.Friends = append(res.Friends, friendViewEntry{
			Account:  p.canonicalAccountLocked(fk),
			Online:   on,
			Shard:    sh,
			LastSeen: ls,
		})
	}
	sort.Slice(res.Friends, func(i, j int) bool {
		if res.Friends[i].Online != res.Friends[j].Online {
			return res.Friends[i].Online
		}
		return strings.ToLower(res.Friends[i].Account) < strings.ToLower(res.Friends[j].Account)
	})

	for _, req := range p.friends.Pending[myKey] {
		if _, exists := p.accounts[req.From]; !exists {
			continue
		}
		on, sh, _ := p.onlineStatusLocked(req.From)
		res.Incoming = append(res.Incoming, friendReqViewEntry{
			Account:   p.canonicalAccountLocked(req.From),
			Online:    on,
			Shard:     sh,
			CreatedAt: req.CreatedAt,
		})
	}
	for recip, list := range p.friends.Pending {
		if _, exists := p.accounts[recip]; !exists {
			continue
		}
		for _, req := range list {
			if req.From == myKey {
				on, sh, _ := p.onlineStatusLocked(recip)
				res.Outgoing = append(res.Outgoing, friendReqViewEntry{
					Account:   p.canonicalAccountLocked(recip),
					Online:    on,
					Shard:     sh,
					CreatedAt: req.CreatedAt,
				})
			}
		}
	}
	sort.Slice(res.Outgoing, func(i, j int) bool {
		return strings.ToLower(res.Outgoing[i].Account) < strings.ToLower(res.Outgoing[j].Account)
	})
	return res
}

func sliceContains(ss []string, target string) bool {
	for _, s := range ss {
		if s == target {
			return true
		}
	}
	return false
}

func sliceRemove(ss []string, target string) []string {
	out := make([]string, 0, len(ss))
	for _, s := range ss {
		if s != target {
			out = append(out, s)
		}
	}
	return out
}

func (p *Portal) renameFriendsLocked(oldKey, newKey string) {
	if oldKey == newKey || oldKey == "" || newKey == "" {
		return
	}
	p.ensureFriendsLocked()
	changed := false
	if list, ok := p.friends.Friends[oldKey]; ok {
		p.friends.Friends[newKey] = list
		delete(p.friends.Friends, oldKey)
		changed = true
	}
	for k, list := range p.friends.Friends {
		for i, v := range list {
			if v == oldKey {
				list[i] = newKey
				changed = true
			}
		}
		p.friends.Friends[k] = list
	}
	if list, ok := p.friends.Pending[oldKey]; ok {
		p.friends.Pending[newKey] = list
		delete(p.friends.Pending, oldKey)
		changed = true
	}
	for k, list := range p.friends.Pending {
		for i := range list {
			if list[i].From == oldKey {
				list[i].From = newKey
				changed = true
			}
		}
		p.friends.Pending[k] = list
	}
	if changed {
		_ = p.saveFriendsLocked()
	}
}

func (p *Portal) handleGetFriends(w http.ResponseWriter, r *http.Request, acct *Account) {
	p.mu.Lock()
	defer p.mu.Unlock()
	jsonOut(w, p.buildFriendStateLocked(strings.ToLower(acct.Name)))
}

func (p *Portal) handleFriendRequest(w http.ResponseWriter, r *http.Request, acct *Account) {
	var req struct{ Account string }
	if err := json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req); err != nil {
		jsonErr(w, 400, "bad request")
		return
	}
	targetKey := strings.ToLower(strings.TrimSpace(req.Account))
	myKey := strings.ToLower(acct.Name)
	if targetKey == "" {
		jsonErr(w, 400, "missing account name")
		return
	}
	if targetKey == myKey {
		jsonErr(w, 400, "you cannot add yourself as a friend")
		return
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	target := p.accounts[targetKey]
	if target == nil || target.Banned {
		jsonErr(w, 404, fmt.Sprintf("account %q not found", strings.TrimSpace(req.Account)))
		return
	}
	p.ensureFriendsLocked()
	if sliceContains(p.friends.Friends[myKey], targetKey) {
		jsonErr(w, 409, fmt.Sprintf("%s is already on your friends list", target.Name))
		return
	}
	// If target already sent us a request, accept it immediately!
	incoming := p.friends.Pending[myKey]
	for idx, inc := range incoming {
		if inc.From == targetKey {
			p.friends.Pending[myKey] = append(incoming[:idx], incoming[idx+1:]...)
			p.friends.Friends[myKey] = append(p.friends.Friends[myKey], targetKey)
			p.friends.Friends[targetKey] = append(p.friends.Friends[targetKey], myKey)
			_ = p.saveFriendsLocked()
			jsonOut(w, map[string]any{
				"status":  "accepted",
				"message": fmt.Sprintf("%s is now your friend.", target.Name),
				"state":   p.buildFriendStateLocked(myKey),
			})
			return
		}
	}
	for _, existing := range p.friends.Pending[targetKey] {
		if existing.From == myKey {
			jsonErr(w, 409, fmt.Sprintf("a friend request to %s is already pending", target.Name))
			return
		}
	}
	p.friends.Pending[targetKey] = append(p.friends.Pending[targetKey], pendingFriendReq{
		From:      myKey,
		CreatedAt: time.Now().UTC().Format(time.RFC3339),
	})
	_ = p.saveFriendsLocked()
	jsonOut(w, map[string]any{
		"status":  "sent",
		"message": fmt.Sprintf("Friend request sent to %s.", target.Name),
		"state":   p.buildFriendStateLocked(myKey),
	})
}

func (p *Portal) handleFriendAccept(w http.ResponseWriter, r *http.Request, acct *Account) {
	var req struct{ Account string }
	if err := json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req); err != nil {
		jsonErr(w, 400, "bad request")
		return
	}
	fromKey := strings.ToLower(strings.TrimSpace(req.Account))
	myKey := strings.ToLower(acct.Name)
	p.mu.Lock()
	defer p.mu.Unlock()
	p.ensureFriendsLocked()
	found := false
	kept := make([]pendingFriendReq, 0, len(p.friends.Pending[myKey]))
	for _, inc := range p.friends.Pending[myKey] {
		if inc.From == fromKey {
			found = true
			continue
		}
		kept = append(kept, inc)
	}
	if !found {
		jsonErr(w, 404, "friend request not found")
		return
	}
	p.friends.Pending[myKey] = kept
	if !sliceContains(p.friends.Friends[myKey], fromKey) {
		p.friends.Friends[myKey] = append(p.friends.Friends[myKey], fromKey)
	}
	if !sliceContains(p.friends.Friends[fromKey], myKey) {
		p.friends.Friends[fromKey] = append(p.friends.Friends[fromKey], myKey)
	}
	_ = p.saveFriendsLocked()
	jsonOut(w, map[string]any{
		"ok":      true,
		"message": fmt.Sprintf("%s is now your friend.", p.canonicalAccountLocked(fromKey)),
		"state":   p.buildFriendStateLocked(myKey),
	})
}

func (p *Portal) handleFriendDecline(w http.ResponseWriter, r *http.Request, acct *Account) {
	var req struct{ Account string }
	if err := json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req); err != nil {
		jsonErr(w, 400, "bad request")
		return
	}
	fromKey := strings.ToLower(strings.TrimSpace(req.Account))
	myKey := strings.ToLower(acct.Name)
	p.mu.Lock()
	defer p.mu.Unlock()
	p.ensureFriendsLocked()
	kept := make([]pendingFriendReq, 0, len(p.friends.Pending[myKey]))
	for _, inc := range p.friends.Pending[myKey] {
		if inc.From != fromKey {
			kept = append(kept, inc)
		}
	}
	p.friends.Pending[myKey] = kept
	_ = p.saveFriendsLocked()
	jsonOut(w, map[string]any{
		"ok":      true,
		"message": fmt.Sprintf("Declined request from %s.", p.canonicalAccountLocked(fromKey)),
		"state":   p.buildFriendStateLocked(myKey),
	})
}

func (p *Portal) handleFriendCancel(w http.ResponseWriter, r *http.Request, acct *Account) {
	var req struct{ Account string }
	if err := json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req); err != nil {
		jsonErr(w, 400, "bad request")
		return
	}
	targetKey := strings.ToLower(strings.TrimSpace(req.Account))
	myKey := strings.ToLower(acct.Name)
	p.mu.Lock()
	defer p.mu.Unlock()
	p.ensureFriendsLocked()
	kept := make([]pendingFriendReq, 0, len(p.friends.Pending[targetKey]))
	for _, inc := range p.friends.Pending[targetKey] {
		if inc.From != myKey {
			kept = append(kept, inc)
		}
	}
	p.friends.Pending[targetKey] = kept
	_ = p.saveFriendsLocked()
	jsonOut(w, map[string]any{
		"ok":      true,
		"message": fmt.Sprintf("Cancelled friend request to %s.", p.canonicalAccountLocked(targetKey)),
		"state":   p.buildFriendStateLocked(myKey),
	})
}

func (p *Portal) handleFriendRemove(w http.ResponseWriter, r *http.Request, acct *Account) {
	var req struct{ Account string }
	if err := json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req); err != nil {
		jsonErr(w, 400, "bad request")
		return
	}
	targetKey := strings.ToLower(strings.TrimSpace(req.Account))
	myKey := strings.ToLower(acct.Name)
	p.mu.Lock()
	defer p.mu.Unlock()
	p.ensureFriendsLocked()
	p.friends.Friends[myKey] = sliceRemove(p.friends.Friends[myKey], targetKey)
	p.friends.Friends[targetKey] = sliceRemove(p.friends.Friends[targetKey], myKey)
	_ = p.saveFriendsLocked()
	jsonOut(w, map[string]any{
		"ok":      true,
		"message": fmt.Sprintf("Removed %s from friends.", p.canonicalAccountLocked(targetKey)),
		"state":   p.buildFriendStateLocked(myKey),
	})
}
