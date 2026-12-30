package main

import (
	"bytes"
	"net/http"
	"net/http/httptest"
	"testing"
)

func TestSettingsLockedWhileInGame(t *testing.T) {
	app := newGUIApp()
	app.ready = true
	app.loggedIn = true
	app.servers = []serverStatusItem{{ID: "eu", Name: "Central Europe"}}

	endpoints := []struct {
		name    string
		handler func(http.ResponseWriter, *http.Request)
		body    string
	}{
		{"resolution", app.handleSetResolution, `{"resolution":"1920x1080"}`},
		{"ability-keys", app.handleSetAbilityKeys, `{"keys":["Q","W","E","R"]}`},
		{"language", app.handleSetLanguage, `{"language":"en"}`},
		{"password", app.handleChangePassword, `{"password":"newpass123","confirm":"newpass123"}`},
		{"rename", app.handleRenameAccount, `{"new_name":"NewHero"}`},
		{"select-server", app.handleSelectServer, `{"server_id":"eu"}`},
		{"logout", app.handleLogout, `{}`},
	}

	for _, phase := range []string{"waking", "syncing", "launching", "playing", "saving"} {
		app.mu.Lock()
		app.phase = phase
		app.busy = true
		app.mu.Unlock()

		snap := app.snapshot()
		if locked, _ := snap["settings_locked"].(bool); !locked {
			t.Fatalf("expected snapshot settings_locked=true during phase %q", phase)
		}

		for _, ep := range endpoints {
			req := httptest.NewRequest(http.MethodPost, "/api/test", bytes.NewBufferString(ep.body))
			rr := httptest.NewRecorder()
			ep.handler(rr, req)
			if rr.Code != http.StatusConflict {
				t.Fatalf("phase=%q endpoint=%s: expected 409 Conflict, got %d (%s)", phase, ep.name, rr.Code, rr.Body.String())
			}
		}
	}

	// Once game exits (phase=idle), settings_locked becomes false and settings handlers unlock
	app.mu.Lock()
	app.phase = "idle"
	app.busy = false
	app.mu.Unlock()

	snap := app.snapshot()
	if locked, _ := snap["settings_locked"].(bool); locked {
		t.Fatal("expected snapshot settings_locked=false when phase=idle")
	}

	origDir := gameDir
	gameDir = t.TempDir()
	defer func() { gameDir = origDir }()

	req := httptest.NewRequest(http.MethodPost, "/api/settings/resolution", bytes.NewBufferString(`{"resolution":"1920x1080"}`))
	rr := httptest.NewRecorder()
	app.handleSetResolution(rr, req)
	if rr.Code != http.StatusOK {
		t.Fatalf("expected resolution change to succeed after game closes, got %d (%s)", rr.Code, rr.Body.String())
	}
}
