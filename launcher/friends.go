package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

const websiteBaseURL = "https://dungeonsiegemmo.online"

type FriendEntry struct {
	Account   string `json:"account"`
	Online    bool   `json:"online"`
	Shard     string `json:"shard,omitempty"`
	Character string `json:"character,omitempty"`
	Zone      string `json:"zone,omitempty"`
	LastSeen  string `json:"last_seen,omitempty"`
	AddedAt   string `json:"added_at,omitempty"`
}

type FriendRequestEntry struct {
	Account   string `json:"account"`
	Online    bool   `json:"online"`
	Shard     string `json:"shard,omitempty"`
	Character string `json:"character,omitempty"`
	CreatedAt string `json:"created_at,omitempty"`
}

type FriendsState struct {
	Friends   []FriendEntry        `json:"friends"`
	Incoming  []FriendRequestEntry `json:"incoming"`
	Outgoing  []FriendRequestEntry `json:"outgoing"`
	LocalMode bool                 `json:"local_mode"`
}

type localFriendsStore struct {
	Friends  []string            `json:"friends"`
	Incoming []localFriendReqRec `json:"incoming"`
	Outgoing []localFriendReqRec `json:"outgoing"`
}

type localFriendReqRec struct {
	Account   string `json:"account"`
	CreatedAt string `json:"created_at"`
}

type presenceInfo struct {
	Canonical string
	Online    bool
	Shard     string
	Character string
	Zone      string
	LastSeen  string
	LastUnix  int64
}

type presenceCache struct {
	mu      sync.Mutex
	fetched time.Time
	byAcct  map[string]presenceInfo
}

var livePresence = &presenceCache{byAcct: map[string]presenceInfo{}}

func localFriendsPath(account string) string {
	clean := strings.ToLower(strings.TrimSpace(account))
	if clean == "" {
		clean = "default"
	}
	return filepath.Join(gameDir, "MMOProfile", "_friends_"+clean+".json")
}

func loadLocalFriends(account string) localFriendsStore {
	var st localFriendsStore
	b, err := os.ReadFile(localFriendsPath(account))
	if err != nil {
		return st
	}
	_ = json.Unmarshal(b, &st)
	return st
}

func saveLocalFriends(account string, st localFriendsStore) {
	p := localFriendsPath(account)
	_ = os.MkdirAll(filepath.Dir(p), 0o755)
	b, err := json.MarshalIndent(st, "", "  ")
	if err != nil {
		return
	}
	tmp := p + ".tmp"
	if os.WriteFile(tmp, b, 0o644) == nil {
		_ = os.Rename(tmp, p)
	}
}

func isPortalFriends404(err error) bool {
	var ae *apiError
	return errors.As(err, &ae) && ae.Code == http.StatusNotFound
}

// fetchWebPresence queries dungeonsiegemmo.online/api/status (authenticated via WebToken) to get
// real-time online/offline status, active character, realm (NA/EU), zone, and last-seen for accounts.
func fetchWebPresence(force bool) map[string]presenceInfo {
	livePresence.mu.Lock()
	if !force && time.Since(livePresence.fetched) < 15*time.Second && len(livePresence.byAcct) > 0 {
		out := make(map[string]presenceInfo, len(livePresence.byAcct))
		for k, v := range livePresence.byAcct {
			out[k] = v
		}
		livePresence.mu.Unlock()
		return out
	}
	livePresence.mu.Unlock()

	tok := strings.TrimSpace(settings.WebToken)
	pt := strings.TrimSpace(settings.Token)
	if tok == "" && pt == "" {
		return map[string]presenceInfo{}
	}

	req, err := http.NewRequest("GET", websiteBaseURL+"/api/status", nil)
	if err != nil {
		return map[string]presenceInfo{}
	}
	if tok != "" {
		req.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: tok})
	}
	if pt != "" {
		req.Header.Set("Authorization", "Bearer "+pt)
	}
	resp, err := client.Do(req)
	if err != nil {
		return map[string]presenceInfo{}
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return map[string]presenceInfo{}
	}

	type realmPlayer struct {
		Name    string `json:"name"`
		Account string `json:"account"`
		Zone    string `json:"zone"`
	}
	type realmBlock struct {
		Players []realmPlayer `json:"players"`
	}
	type ladderChar struct {
		AccountName   string `json:"account_name"`
		CharacterName string `json:"character_name"`
		LastSeen      string `json:"last_seen"`
		LastSeenTime  int64  `json:"last_seen_time"`
		IsOnline      bool   `json:"is_online"`
		OnlineShard   string `json:"online_shard"`
	}
	var payload struct {
		NA     realmBlock   `json:"na"`
		EU     realmBlock   `json:"eu"`
		Ladder []ladderChar `json:"ladder"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&payload); err != nil {
		return map[string]presenceInfo{}
	}

	m := map[string]presenceInfo{}
	for _, ch := range payload.Ladder {
		k := strings.ToLower(strings.TrimSpace(ch.AccountName))
		if k == "" {
			continue
		}
		cur, exists := m[k]
		if !exists {
			cur = presenceInfo{Canonical: ch.AccountName}
		}
		if ch.IsOnline {
			cur.Online = true
			cur.Character = ch.CharacterName
			cur.Shard = ch.OnlineShard
			cur.LastSeen = "Online"
			cur.LastUnix = ch.LastSeenTime
		} else if !cur.Online && ch.LastSeenTime >= cur.LastUnix {
			cur.LastSeen = ch.LastSeen
			cur.LastUnix = ch.LastSeenTime
		}
		m[k] = cur
	}
	applyRealm := func(shard string, players []realmPlayer) {
		for _, pl := range players {
			k := strings.ToLower(strings.TrimSpace(pl.Account))
			if k == "" {
				continue
			}
			cur := m[k]
			if cur.Canonical == "" {
				cur.Canonical = pl.Account
			}
			cur.Online = true
			cur.Shard = shard
			if pl.Name != "" {
				cur.Character = pl.Name
			}
			if pl.Zone != "" {
				cur.Zone = pl.Zone
			}
			cur.LastSeen = "Online"
			m[k] = cur
		}
	}
	applyRealm("NA", payload.NA.Players)
	applyRealm("EU", payload.EU.Players)

	livePresence.mu.Lock()
	livePresence.fetched = time.Now()
	livePresence.byAcct = m
	out := make(map[string]presenceInfo, len(m))
	for k, v := range m {
		out[k] = v
	}
	livePresence.mu.Unlock()
	return out
}

// lookupAccountCanonical checks dungeonsiegemmo.online/api/account/armory for canonical name + live
// presence when adding a friend in local-preview mode. Returns ("", false, err) if not found.
func lookupAccountOnWeb(account string) (presenceInfo, bool, error) {
	tok := strings.TrimSpace(settings.WebToken)
	pt := strings.TrimSpace(settings.Token)
	if tok == "" && pt == "" {
		return presenceInfo{Canonical: account}, true, nil
	}
	u := websiteBaseURL + "/api/account/armory?account=" + url.QueryEscape(account)
	req, err := http.NewRequest("GET", u, nil)
	if err != nil {
		return presenceInfo{}, false, err
	}
	if tok != "" {
		req.AddCookie(&http.Cookie{Name: "ds1mmo_session", Value: tok})
	}
	if pt != "" {
		req.Header.Set("Authorization", "Bearer "+pt)
	}
	resp, err := client.Do(req)
	if err != nil {
		return presenceInfo{Canonical: account}, true, nil
	}
	defer resp.Body.Close()
	if resp.StatusCode == http.StatusNotFound {
		return presenceInfo{}, false, nil
	}
	if resp.StatusCode != http.StatusOK {
		return presenceInfo{Canonical: account}, true, nil
	}
	var data struct {
		AccountName string `json:"account_name"`
		IsOnline    bool   `json:"is_online"`
		OnlineShard string `json:"online_shard"`
		LastSeen    string `json:"last_seen"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&data); err != nil || data.AccountName == "" {
		return presenceInfo{Canonical: account}, true, nil
	}
	return presenceInfo{
		Canonical: data.AccountName,
		Online:    data.IsOnline,
		Shard:     data.OnlineShard,
		LastSeen:  data.LastSeen,
	}, true, nil
}

func enrichFriendsState(st *FriendsState, forcePresence bool) {
	pres := fetchWebPresence(forcePresence)
	for i := range st.Friends {
		k := strings.ToLower(st.Friends[i].Account)
		if p, ok := pres[k]; ok {
			if p.Canonical != "" {
				st.Friends[i].Account = p.Canonical
			}
			if p.Online {
				st.Friends[i].Online = true
				if p.Shard != "" {
					st.Friends[i].Shard = p.Shard
				}
				if p.Character != "" {
					st.Friends[i].Character = p.Character
				}
				if p.Zone != "" {
					st.Friends[i].Zone = p.Zone
				}
				st.Friends[i].LastSeen = "Online"
			}
			// Do not overwrite offline friends' LastSeen with website ladder in-game LastSeen;
			// SiegePortal provides the authoritative launcher last-seen timestamp.
		}
	}
	for i := range st.Incoming {
		k := strings.ToLower(st.Incoming[i].Account)
		if p, ok := pres[k]; ok {
			if p.Canonical != "" {
				st.Incoming[i].Account = p.Canonical
			}
			st.Incoming[i].Online = p.Online
			st.Incoming[i].Shard = p.Shard
			st.Incoming[i].Character = p.Character
		}
	}
	for i := range st.Outgoing {
		k := strings.ToLower(st.Outgoing[i].Account)
		if p, ok := pres[k]; ok {
			if p.Canonical != "" {
				st.Outgoing[i].Account = p.Canonical
			}
			st.Outgoing[i].Online = p.Online
			st.Outgoing[i].Shard = p.Shard
			st.Outgoing[i].Character = p.Character
		}
	}
	sort.Slice(st.Friends, func(i, j int) bool {
		if st.Friends[i].Online != st.Friends[j].Online {
			return st.Friends[i].Online
		}
		return strings.ToLower(st.Friends[i].Account) < strings.ToLower(st.Friends[j].Account)
	})
}

func getFriendsList(forcePresence bool) (FriendsState, error) {
	if settings.Token == "" || settings.Account == "" {
		return FriendsState{
			Friends:  []FriendEntry{},
			Incoming: []FriendRequestEntry{},
			Outgoing: []FriendRequestEntry{},
		}, nil
	}
	var st FriendsState
	err := getJSON("/api/friends", settings.Token, &st)
	if err == nil {
		if st.Friends == nil {
			st.Friends = []FriendEntry{}
		}
		if st.Incoming == nil {
			st.Incoming = []FriendRequestEntry{}
		}
		if st.Outgoing == nil {
			st.Outgoing = []FriendRequestEntry{}
		}
		st.LocalMode = false
		enrichFriendsState(&st, forcePresence)
		return st, nil
	}
	if !isPortalFriends404(err) {
		return FriendsState{
			Friends:  []FriendEntry{},
			Incoming: []FriendRequestEntry{},
			Outgoing: []FriendRequestEntry{},
		}, err
	}

	// Portal does not expose /api/friends yet: clean local-preview fallback enriched with live presence.
	loc := loadLocalFriends(settings.Account)
	out := FriendsState{
		Friends:   make([]FriendEntry, 0, len(loc.Friends)),
		Incoming:  make([]FriendRequestEntry, 0, len(loc.Incoming)),
		Outgoing:  make([]FriendRequestEntry, 0, len(loc.Outgoing)),
		LocalMode: true,
	}
	for _, name := range loc.Friends {
		out.Friends = append(out.Friends, FriendEntry{Account: name})
	}
	for _, req := range loc.Incoming {
		out.Incoming = append(out.Incoming, FriendRequestEntry{Account: req.Account, CreatedAt: req.CreatedAt})
	}
	for _, req := range loc.Outgoing {
		out.Outgoing = append(out.Outgoing, FriendRequestEntry{Account: req.Account, CreatedAt: req.CreatedAt})
	}
	enrichFriendsState(&out, forcePresence)
	return out, nil
}

func sendFriendRequest(target string) (FriendsState, string, error) {
	target = strings.TrimSpace(target)
	if target == "" {
		return FriendsState{}, "", errors.New("Enter an account name.")
	}
	if strings.EqualFold(target, settings.Account) {
		return FriendsState{}, "", errors.New("You cannot add your own account as a friend.")
	}
	var resp struct {
		Status  string       `json:"status"`
		Message string       `json:"message"`
		State   FriendsState `json:"state"`
	}
	err := postJSON("/api/friends/request", settings.Token, map[string]string{"Account": target}, &resp)
	if err == nil {
		enrichFriendsState(&resp.State, false)
		msg := resp.Message
		if msg == "" {
			msg = "Friend request sent to " + target + "."
		}
		return resp.State, msg, nil
	}
	if !isPortalFriends404(err) {
		return FriendsState{}, "", err
	}

	// Local-preview fallback: validate real account against dungeonsiegemmo.online Armory if web-signed-in
	info, exists, lerr := lookupAccountOnWeb(target)
	if lerr == nil && !exists {
		return FriendsState{}, "", fmt.Errorf("No MMO account named %q was found.", target)
	}
	canonical := target
	if info.Canonical != "" {
		canonical = info.Canonical
	}
	loc := loadLocalFriends(settings.Account)
	for _, f := range loc.Friends {
		if strings.EqualFold(f, canonical) {
			return FriendsState{}, "", fmt.Errorf("%s is already on your friends list.", canonical)
		}
	}
	for _, o := range loc.Outgoing {
		if strings.EqualFold(o.Account, canonical) {
			return FriendsState{}, "", fmt.Errorf("A friend request to %s is already pending.", canonical)
		}
	}
	// If they were already in Incoming, auto-accept
	for idx, inc := range loc.Incoming {
		if strings.EqualFold(inc.Account, canonical) {
			loc.Incoming = append(loc.Incoming[:idx], loc.Incoming[idx+1:]...)
			loc.Friends = append(loc.Friends, canonical)
			saveLocalFriends(settings.Account, loc)
			st, _ := getFriendsList(true)
			return st, canonical + " added to your friends list.", nil
		}
	}
	loc.Outgoing = append(loc.Outgoing, localFriendReqRec{
		Account:   canonical,
		CreatedAt: time.Now().UTC().Format(time.RFC3339),
	})
	saveLocalFriends(settings.Account, loc)
	st, _ := getFriendsList(true)
	return st, "Friend request sent to " + canonical + ".", nil
}

func friendAction(action, target string) (FriendsState, string, error) {
	target = strings.TrimSpace(target)
	if target == "" {
		return FriendsState{}, "", errors.New("Missing account name.")
	}
	endpoint := ""
	switch action {
	case "accept":
		endpoint = "/api/friends/accept"
	case "decline":
		endpoint = "/api/friends/decline"
	case "cancel":
		endpoint = "/api/friends/cancel"
	case "remove":
		endpoint = "/api/friends/remove"
	case "local_accept":
		// Local preview helper only used when portal /api/friends is not deployed yet
		endpoint = ""
	default:
		return FriendsState{}, "", errors.New("Unknown friend action.")
	}

	if endpoint != "" {
		var resp struct {
			Message string       `json:"message"`
			State   FriendsState `json:"state"`
		}
		err := postJSON(endpoint, settings.Token, map[string]string{"Account": target}, &resp)
		if err == nil {
			enrichFriendsState(&resp.State, false)
			return resp.State, resp.Message, nil
		}
		if !isPortalFriends404(err) {
			return FriendsState{}, "", err
		}
	}

	// Local-preview fallback
	loc := loadLocalFriends(settings.Account)
	msg := ""
	switch action {
	case "accept":
		found := false
		kept := loc.Incoming[:0]
		for _, r := range loc.Incoming {
			if strings.EqualFold(r.Account, target) {
				found = true
				target = r.Account
				continue
			}
			kept = append(kept, r)
		}
		loc.Incoming = kept
		if found {
			already := false
			for _, f := range loc.Friends {
				if strings.EqualFold(f, target) {
					already = true
				}
			}
			if !already {
				loc.Friends = append(loc.Friends, target)
			}
			msg = target + " is now your friend."
		}
	case "local_accept":
		kept := loc.Outgoing[:0]
		for _, r := range loc.Outgoing {
			if strings.EqualFold(r.Account, target) {
				target = r.Account
				continue
			}
			kept = append(kept, r)
		}
		loc.Outgoing = kept
		already := false
		for _, f := range loc.Friends {
			if strings.EqualFold(f, target) {
				already = true
			}
		}
		if !already {
			loc.Friends = append(loc.Friends, target)
		}
		msg = target + " added to your friends list."
	case "decline":
		kept := loc.Incoming[:0]
		for _, r := range loc.Incoming {
			if strings.EqualFold(r.Account, target) {
				continue
			}
			kept = append(kept, r)
		}
		loc.Incoming = kept
		msg = "Declined request from " + target + "."
	case "cancel":
		kept := loc.Outgoing[:0]
		for _, r := range loc.Outgoing {
			if strings.EqualFold(r.Account, target) {
				continue
			}
			kept = append(kept, r)
		}
		loc.Outgoing = kept
		msg = "Cancelled request to " + target + "."
	case "remove":
		kept := loc.Friends[:0]
		for _, f := range loc.Friends {
			if strings.EqualFold(f, target) {
				continue
			}
			kept = append(kept, f)
		}
		loc.Friends = kept
		msg = "Removed " + target + " from friends."
	}
	saveLocalFriends(settings.Account, loc)
	st, _ := getFriendsList(true)
	return st, msg, nil
}
