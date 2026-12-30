package main

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

type handoffEntry struct {
	Username  string
	ExpiresAt time.Time
}

var (
	handoffMu    sync.Mutex
	handoffCodes = map[string]handoffEntry{}
)

// verifyPortalBearerToken verifies an HMAC-signed SiegePortal Bearer token using
// <portalDir>/portal-data/secret.key and resolves the canonical non-banned account name.
func verifyPortalBearerToken(r *http.Request) (string, bool) {
	hdr := strings.TrimSpace(r.Header.Get("Authorization"))
	if !strings.HasPrefix(hdr, "Bearer ") {
		return "", false
	}
	tok := strings.TrimSpace(strings.TrimPrefix(hdr, "Bearer "))
	parts := strings.Split(tok, ".")
	if len(parts) != 2 {
		return "", false
	}
	payload, err1 := base64.RawURLEncoding.DecodeString(parts[0])
	sig, err2 := base64.RawURLEncoding.DecodeString(parts[1])
	if err1 != nil || err2 != nil {
		return "", false
	}
	secret, err := os.ReadFile(filepath.Join(portalDir, "portal-data", "secret.key"))
	if err != nil || len(secret) < 32 {
		return "", false
	}
	mac := hmac.New(sha256.New, secret)
	mac.Write(payload)
	if !hmac.Equal(sig, mac.Sum(nil)) {
		return "", false
	}
	fields := strings.Split(string(payload), "|")
	if len(fields) != 2 {
		return "", false
	}
	var exp int64
	if _, err := fmt.Sscan(fields[1], &exp); err != nil || time.Now().Unix() > exp {
		return "", false
	}
	acctKey := strings.ToLower(strings.TrimSpace(fields[0]))
	if acctKey == "" {
		return "", false
	}
	// Resolve canonical name & ensure account exists and is not banned.
	data, err := os.ReadFile(filepath.Join(portalDir, "portal-data", "accounts.json"))
	if err != nil {
		return "", false
	}
	var accounts []struct {
		Name   string `json:"name"`
		Banned bool   `json:"banned"`
	}
	if json.Unmarshal(data, &accounts) != nil {
		return "", false
	}
	for _, a := range accounts {
		if strings.EqualFold(a.Name, acctKey) {
			if a.Banned {
				return "", false
			}
			return a.Name, true
		}
	}
	return "", false
}

func safeRelativeRedirect(next string) string {
	next = strings.TrimSpace(next)
	if next == "" || !strings.HasPrefix(next, "/") || strings.HasPrefix(next, "//") || strings.ContainsAny(next, "\r\n\\") {
		return "/"
	}
	return next
}

// POST /api/auth/handoff — accepts either an existing ds1mmo_session cookie or a valid
// SiegePortal Bearer token and issues a short-lived, single-use handoff code so the desktop
// launcher can open a browser URL that signs the player in cleanly without exposing tokens.
func handleAuthHandoffCreate(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		http.Error(w, `{"status":"error","message":"Method not allowed"}`, http.StatusMethodNotAllowed)
		return
	}
	username := ""
	if sess, ok := getSession(r); ok && sess.Username != "" {
		username = sess.Username
	} else if u, ok := verifyPortalBearerToken(r); ok {
		username = u
	}
	if username == "" {
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(http.StatusUnauthorized)
		_ = json.NewEncoder(w).Encode(map[string]any{
			"status":  "error",
			"message": "Authentication required",
		})
		return
	}

	code := generateToken(24)
	now := time.Now()
	handoffMu.Lock()
	for k, v := range handoffCodes {
		if now.After(v.ExpiresAt) {
			delete(handoffCodes, k)
		}
	}
	handoffCodes[code] = handoffEntry{
		Username:  username,
		ExpiresAt: now.Add(60 * time.Second),
	}
	handoffMu.Unlock()

	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	_ = json.NewEncoder(w).Encode(map[string]any{
		"status":     "ok",
		"code":       code,
		"expires_in": 60,
	})
}

// GET /auth/handoff?code=<id>&next=/account/... — atomically consumes the one-time code,
// sets the real ds1mmo_session cookie, and redirects to the requested path cleanly.
func handleAuthHandoffRedeem(w http.ResponseWriter, r *http.Request) {
	code := strings.TrimSpace(r.URL.Query().Get("code"))
	dest := safeRelativeRedirect(r.URL.Query().Get("next"))
	w.Header().Set("Cache-Control", "no-store")

	if code == "" {
		http.Redirect(w, r, dest, http.StatusFound)
		return
	}

	handoffMu.Lock()
	entry, ok := handoffCodes[code]
	delete(handoffCodes, code) // single-use: always consume immediately
	handoffMu.Unlock()

	if ok && time.Now().Before(entry.ExpiresAt) && entry.Username != "" {
		createSession(w, entry.Username)
	}
	http.Redirect(w, r, dest, http.StatusFound)
}
