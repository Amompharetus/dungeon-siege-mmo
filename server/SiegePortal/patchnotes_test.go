package main

import (
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestPatchNotesFullChannelPaginationAndParsing(t *testing.T) {
	// Simulate 105 messages across 2 Discord pages (100 + 5) so we verify pagination from newest down to the very first message.
	var page1 []map[string]any
	for i := 0; i < 100; i++ {
		id := fmt.Sprintf("%d", 2000-i)
		content := fmt.Sprintf("# Patch 1.%d @everyone\n**(ADDED) Feature %d:** Thanks <@999>!", 105-i, 105-i)
		page1 = append(page1, map[string]any{
			"id":        id,
			"type":      0,
			"content":   content,
			"timestamp": "2026-12-30T10:00:00Z",
			"author":    map[string]any{"username": "Amompharetus", "global_name": "Amom"},
			"mentions":  []map[string]any{{"id": "999", "username": "modder", "global_name": "ModAuthor"}},
		})
	}
	var page2 []map[string]any
	for i := 0; i < 5; i++ {
		id := fmt.Sprintf("%d", 1900-i)
		page2 = append(page2, map[string]any{
			"id":        id,
			"type":      0,
			"content":   fmt.Sprintf("# Patch 1.%d\nInitial launch note %d.", 5-i, 5-i),
			"timestamp": "2026-09-01T10:00:00Z",
			"author":    map[string]any{"username": "Amompharetus"},
		})
	}
	// Also include a system pin message (type 6) that must be ignored
	page2 = append(page2, map[string]any{
		"id":        "1890",
		"type":      6,
		"content":   "",
		"timestamp": "2026-09-01T09:00:00Z",
	})

	requests := 0
	mockDiscord := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Authorization") != "Bot secret-bot-token" {
			w.WriteHeader(401)
			return
		}
		requests++
		before := r.URL.Query().Get("before")
		w.Header().Set("Content-Type", "application/json")
		if before == "" {
			_ = json.NewEncoder(w).Encode(page1)
		} else if before == "1901" {
			_ = json.NewEncoder(w).Encode(page2)
		} else {
			_ = json.NewEncoder(w).Encode([]any{})
		}
	}))
	defer mockDiscord.Close()

	dir := t.TempDir()
	p := &Portal{
		cfg: Config{
			DataDir: dir,
			Discord: &DiscordConfig{
				BotToken:            "secret-bot-token",
				PatchNotesChannelID: "1234567890",
				APIBase:             mockDiscord.URL,
			},
		},
		discordClient: mockDiscord.Client(),
		patchNotes:    &patchNotesStore{},
	}

	if err := p.syncPatchNotesFromDiscord(); err != nil {
		t.Fatalf("syncPatchNotesFromDiscord failed: %v", err)
	}
	if requests != 2 {
		t.Fatalf("expected 2 Discord pagination requests, got %d", requests)
	}

	rec := httptest.NewRecorder()
	p.handlePatchNotes(rec, httptest.NewRequest("GET", "/api/patchnotes", nil))
	if rec.Code != 200 {
		t.Fatalf("GET /api/patchnotes got %d", rec.Code)
	}
	var got PatchNotesResponse
	if err := json.Unmarshal(rec.Body.Bytes(), &got); err != nil {
		t.Fatalf("decode response: %v", err)
	}
	if !got.Configured || len(got.Notes) != 105 {
		t.Fatalf("expected configured=true and 105 notes, got configured=%v len=%d", got.Configured, len(got.Notes))
	}
	first := got.Notes[0]
	last := got.Notes[len(got.Notes)-1]
	if first.Title != "Patch 1.105" {
		t.Fatalf("first title=%q want Patch 1.105", first.Title)
	}
	if strings.Contains(first.Title, "@everyone") || strings.Contains(first.Content, "@everyone") {
		t.Fatalf("@everyone was not stripped: %+v", first)
	}
	if !strings.Contains(first.Content, "@ModAuthor") {
		t.Fatalf("mention was not resolved: %q", first.Content)
	}
	if last.Title != "Patch 1.1" {
		t.Fatalf("oldest (first channel message) title=%q want Patch 1.1", last.Title)
	}

	// Verify disk cache survives portal restart
	p2 := &Portal{cfg: p.cfg, patchNotes: &patchNotesStore{}}
	p2.loadPatchNotesCache()
	if len(p2.patchNotes.notes) != 105 {
		t.Fatalf("cache reload got %d notes, want 105", len(p2.patchNotes.notes))
	}
}
