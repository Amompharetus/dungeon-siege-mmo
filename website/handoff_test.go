package main

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func makeTestPortalToken(secret []byte, account string, exp time.Time) string {
	payload := account + "|" + fmt.Sprint(exp.Unix())
	m := hmac.New(sha256.New, secret)
	m.Write([]byte(payload))
	return base64.RawURLEncoding.EncodeToString([]byte(payload)) + "." + base64.RawURLEncoding.EncodeToString(m.Sum(nil))
}

func TestAuthHandoffOneTimeAutoLoginAndRedirectSafety(t *testing.T) {
	tmp := t.TempDir()
	pd := filepath.Join(tmp, "portal-data")
	_ = os.MkdirAll(pd, 0o755)
	secret := []byte("0123456789abcdef0123456789abcdef")
	_ = os.WriteFile(filepath.Join(pd, "secret.key"), secret, 0o600)
	_ = os.WriteFile(filepath.Join(pd, "accounts.json"), []byte(`[{"name":"Amompharetus","banned":false},{"name":"BannedUser","banned":true}]`), 0o644)

	oldPortalDir := portalDir
	oldSessionsFile := sessionsFile
	portalDir = tmp
	sessionsFile = filepath.Join(tmp, "sessions.json")
	defer func() {
		portalDir = oldPortalDir
		sessionsFile = oldSessionsFile
	}()

	// 1. Unauthenticated handoff request rejected
	rec := httptest.NewRecorder()
	handleAuthHandoffCreate(rec, httptest.NewRequest("POST", "/api/auth/handoff", nil))
	if rec.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 unauth, got %d", rec.Code)
	}

	// 2. Banned account bearer token rejected
	bannedTok := makeTestPortalToken(secret, "banneduser", time.Now().Add(time.Hour))
	reqBan := httptest.NewRequest("POST", "/api/auth/handoff", nil)
	reqBan.Header.Set("Authorization", "Bearer "+bannedTok)
	rec = httptest.NewRecorder()
	handleAuthHandoffCreate(rec, reqBan)
	if rec.Code != http.StatusUnauthorized {
		t.Fatalf("expected 401 for banned token, got %d", rec.Code)
	}

	// 3. Valid SiegePortal bearer token creates single-use handoff code
	validTok := makeTestPortalToken(secret, "amompharetus", time.Now().Add(time.Hour))
	reqOK := httptest.NewRequest("POST", "/api/auth/handoff", nil)
	reqOK.Header.Set("Authorization", "Bearer "+validTok)
	rec = httptest.NewRecorder()
	handleAuthHandoffCreate(rec, reqOK)
	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200 handoff create, got %d: %s", rec.Code, rec.Body.String())
	}
	var created struct {
		Code string `json:"code"`
	}
	_ = json.Unmarshal(rec.Body.Bytes(), &created)
	if created.Code == "" {
		t.Fatal("expected non-empty handoff code")
	}

	// 4. First redemption sets ds1mmo_session cookie and redirects to /account/Nikita
	recRedeem := httptest.NewRecorder()
	handleAuthHandoffRedeem(recRedeem, httptest.NewRequest("GET", "/auth/handoff?code="+created.Code+"&next=/account/Nikita", nil))
	if recRedeem.Code != http.StatusFound {
		t.Fatalf("expected 302 redirect, got %d", recRedeem.Code)
	}
	if loc := recRedeem.Header().Get("Location"); loc != "/account/Nikita" {
		t.Fatalf("Location=%q want /account/Nikita", loc)
	}
	var gotCookie *http.Cookie
	for _, c := range recRedeem.Result().Cookies() {
		if c.Name == "ds1mmo_session" {
			gotCookie = c
		}
	}
	if gotCookie == nil || gotCookie.Value == "" {
		t.Fatal("expected ds1mmo_session cookie to be set")
	}

	// Verify session is actually valid for canonical Amompharetus
	checkReq := httptest.NewRequest("GET", "/api/auth/status", nil)
	checkReq.AddCookie(gotCookie)
	sess, ok := getSession(checkReq)
	if !ok || sess.Username != "Amompharetus" {
		t.Fatalf("redeemed session invalid: ok=%v sess=%+v", ok, sess)
	}

	// 5. Replaying same code does NOT issue a new cookie (single-use!)
	recReplay := httptest.NewRecorder()
	handleAuthHandoffRedeem(recReplay, httptest.NewRequest("GET", "/auth/handoff?code="+created.Code+"&next=/account/Nikita", nil))
	if len(recReplay.Result().Cookies()) != 0 {
		t.Fatal("replayed handoff code must not set a session cookie")
	}

	// 6. Open redirect protection
	if safeRelativeRedirect("https://evil.example/x") != "/" || safeRelativeRedirect("//evil.example") != "/" {
		t.Fatal("safeRelativeRedirect failed to block external URL")
	}
}
