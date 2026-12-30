package main

import (
	"encoding/json"
	"fmt"
	"io"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
)

type PatchNoteAttachment struct {
	URL         string `json:"url"`
	Filename    string `json:"filename,omitempty"`
	ContentType string `json:"content_type,omitempty"`
}

type PatchNoteEntry struct {
	ID          string                `json:"id"`
	Title       string                `json:"title"`
	Summary     string                `json:"summary,omitempty"`
	Content     string                `json:"content"`
	Author      string                `json:"author,omitempty"`
	Timestamp   string                `json:"timestamp"`
	EditedAt    string                `json:"edited_at,omitempty"`
	Attachments []PatchNoteAttachment `json:"attachments,omitempty"`
}

type PatchNotesResponse struct {
	Configured bool             `json:"configured"`
	UpdatedAt  string           `json:"updated_at,omitempty"`
	Notes      []PatchNoteEntry `json:"notes"`
}

type patchNotesStore struct {
	mu        sync.RWMutex
	notes     []PatchNoteEntry
	updatedAt time.Time
	lastSync  time.Time
	syncing   bool
}

type discordRawMessage struct {
	ID              string `json:"id"`
	Type            int    `json:"type"`
	Content         string `json:"content"`
	Timestamp       string `json:"timestamp"`
	EditedTimestamp string `json:"edited_timestamp"`
	Author          struct {
		Username   string `json:"username"`
		GlobalName string `json:"global_name"`
	} `json:"author"`
	Mentions []struct {
		ID         string `json:"id"`
		Username   string `json:"username"`
		GlobalName string `json:"global_name"`
	} `json:"mentions"`
	Attachments []struct {
		URL         string `json:"url"`
		Filename    string `json:"filename"`
		ContentType string `json:"content_type"`
	} `json:"attachments"`
}

var (
	pnEveryoneRe = regexp.MustCompile(`(?i)@(?:everyone|here)\b`)
	pnMentionRe  = regexp.MustCompile(`<@!?(\d+)>`)
	pnRoleRe     = regexp.MustCompile(`<@&\d+>`)
	pnChannelRe  = regexp.MustCompile(`<#\d+>`)
	pnEmojiRe    = regexp.MustCompile(`<a?:([A-Za-z0-9_]+):\d+>`)
	pnHeadingRe  = regexp.MustCompile(`^\s{0,3}#{1,3}\s+(.+?)\s*$`)
	pnBoldLineRe = regexp.MustCompile(`^\s*\*\*(.+?)\*\*\s*$`)
	pnTagStartRe = regexp.MustCompile(`^(?:\*\*)?\([A-Za-z0-9 _/-]+\)`)
)

func (p *Portal) patchNotesCachePath() string {
	return filepath.Join(p.cfg.DataDir, "patchnotes_cache.json")
}

func (p *Portal) initPatchNotes() {
	if p.patchNotes == nil {
		p.patchNotes = &patchNotesStore{}
	}
	p.loadPatchNotesCache()
	if !p.cfg.Discord.patchNotesEnabled() {
		return
	}
	log.Printf("patchnotes: enabled (channel %s), syncing full channel history", p.cfg.Discord.effectivePatchNotesChannelID())
	go func() {
		if err := p.syncPatchNotesFromDiscord(); err != nil {
			log.Printf("patchnotes: initial sync failed: %v", err)
		}
		t := time.NewTicker(5 * time.Minute)
		defer t.Stop()
		for range t.C {
			if err := p.syncPatchNotesFromDiscord(); err != nil {
				log.Printf("patchnotes: periodic sync failed: %v", err)
			}
		}
	}()
}

func (p *Portal) loadPatchNotesCache() {
	b, err := os.ReadFile(p.patchNotesCachePath())
	if err != nil {
		return
	}
	var cached PatchNotesResponse
	if err := json.Unmarshal(b, &cached); err != nil {
		return
	}
	p.patchNotes.mu.Lock()
	p.patchNotes.notes = cached.Notes
	if cached.UpdatedAt != "" {
		if ts, err := time.Parse(time.RFC3339, cached.UpdatedAt); err == nil {
			p.patchNotes.updatedAt = ts
		}
	}
	p.patchNotes.mu.Unlock()
	log.Printf("patchnotes: loaded %d cached patch note(s)", len(cached.Notes))
}

func (p *Portal) savePatchNotesCache(notes []PatchNoteEntry, updated time.Time) {
	payload := PatchNotesResponse{
		Configured: p.cfg.Discord.patchNotesEnabled(),
		UpdatedAt:  updated.UTC().Format(time.RFC3339),
		Notes:      notes,
	}
	b, err := json.MarshalIndent(payload, "", "  ")
	if err != nil {
		return
	}
	_ = writeAtomic(p.patchNotesCachePath(), b)
}

func (p *Portal) discordHTTPClient() *http.Client {
	if p.discordClient != nil {
		return p.discordClient
	}
	return &http.Client{Timeout: 20 * time.Second}
}

func (p *Portal) discordAPIBase() string {
	if p.cfg.Discord != nil && strings.TrimSpace(p.cfg.Discord.APIBase) != "" {
		return strings.TrimRight(strings.TrimSpace(p.cfg.Discord.APIBase), "/")
	}
	return defaultDiscordAPIBase
}

// syncPatchNotesFromDiscord paginates through the entire configured Discord patch notes channel
// from newest back to the very first message, so all historical and newly posted patch notes stay
// automatically in sync (including edits and removals).
func (p *Portal) syncPatchNotesFromDiscord() error {
	if !p.cfg.Discord.patchNotesEnabled() {
		return nil
	}
	if p.patchNotes == nil {
		p.patchNotes = &patchNotesStore{}
	}
	p.patchNotes.mu.Lock()
	if p.patchNotes.syncing {
		p.patchNotes.mu.Unlock()
		return nil
	}
	p.patchNotes.syncing = true
	p.patchNotes.mu.Unlock()
	defer func() {
		p.patchNotes.mu.Lock()
		p.patchNotes.syncing = false
		p.patchNotes.lastSync = time.Now()
		p.patchNotes.mu.Unlock()
	}()

	token := strings.TrimSpace(p.cfg.Discord.BotToken)
	channelID := p.cfg.Discord.effectivePatchNotesChannelID()
	base := p.discordAPIBase()
	hc := p.discordHTTPClient()

	var rawAll []discordRawMessage
	beforeID := ""
	const maxPages = 50 // up to 5,000 messages safety ceiling

	for page := 0; page < maxPages; page++ {
		u := fmt.Sprintf("%s/channels/%s/messages?limit=100", base, channelID)
		if beforeID != "" {
			u += "&before=" + beforeID
		}
		req, err := http.NewRequest("GET", u, nil)
		if err != nil {
			return err
		}
		req.Header.Set("Authorization", "Bot "+token)
		req.Header.Set("User-Agent", "DungeonSiegeMMO-Portal (https://dungeonsiegemmo.online, 1.0)")

		resp, err := hc.Do(req)
		if err != nil {
			return err
		}
		body, readErr := io.ReadAll(io.LimitReader(resp.Body, 4<<20))
		resp.Body.Close()
		if readErr != nil {
			return readErr
		}
		if resp.StatusCode == http.StatusTooManyRequests {
			var rl struct {
				RetryAfter float64 `json:"retry_after"`
			}
			_ = json.Unmarshal(body, &rl)
			wait := time.Duration(rl.RetryAfter*1000+250) * time.Millisecond
			if wait < 500*time.Millisecond {
				wait = time.Second
			}
			if wait > 10*time.Second {
				wait = 10 * time.Second
			}
			time.Sleep(wait)
			page--
			continue
		}
		if resp.StatusCode != http.StatusOK {
			return fmt.Errorf("discord HTTP %d: %s", resp.StatusCode, strings.TrimSpace(string(body)))
		}
		var batch []discordRawMessage
		if err := json.Unmarshal(body, &batch); err != nil {
			return fmt.Errorf("decode discord messages: %w", err)
		}
		if len(batch) == 0 {
			break
		}
		rawAll = append(rawAll, batch...)
		if len(batch) < 100 {
			break
		}
		beforeID = batch[len(batch)-1].ID
	}

	notes := buildPatchNotes(rawAll)
	now := time.Now().UTC()

	p.patchNotes.mu.Lock()
	p.patchNotes.notes = notes
	p.patchNotes.updatedAt = now
	p.patchNotes.mu.Unlock()

	p.savePatchNotesCache(notes, now)
	log.Printf("patchnotes: synced %d patch note(s) from Discord channel %s", len(notes), channelID)
	return nil
}

func buildPatchNotes(raw []discordRawMessage) []PatchNoteEntry {
	seen := map[string]bool{}
	out := make([]PatchNoteEntry, 0, len(raw))
	for _, m := range raw {
		if m.ID == "" || seen[m.ID] {
			continue
		}
		seen[m.ID] = true
		// Keep standard messages (0) and replies (19); skip system pin/join notices.
		if m.Type != 0 && m.Type != 19 {
			continue
		}

		mentionMap := make(map[string]string, len(m.Mentions))
		for _, u := range m.Mentions {
			name := strings.TrimSpace(u.GlobalName)
			if name == "" {
				name = strings.TrimSpace(u.Username)
			}
			if name != "" {
				mentionMap[u.ID] = name
			}
		}

		cleaned := cleanDiscordPatchText(m.Content, mentionMap)
		var atts []PatchNoteAttachment
		for _, att := range m.Attachments {
			if strings.HasPrefix(strings.ToLower(att.ContentType), "image/") ||
				strings.HasSuffix(strings.ToLower(att.Filename), ".png") ||
				strings.HasSuffix(strings.ToLower(att.Filename), ".jpg") ||
				strings.HasSuffix(strings.ToLower(att.Filename), ".jpeg") ||
				strings.HasSuffix(strings.ToLower(att.Filename), ".webp") {
				atts = append(atts, PatchNoteAttachment{
					URL:         att.URL,
					Filename:    att.Filename,
					ContentType: att.ContentType,
				})
			}
		}
		if cleaned == "" && len(atts) == 0 {
			continue
		}

		title, body := splitPatchTitleAndBody(cleaned, m.Timestamp)
		summary := extractPatchSummary(body)
		author := strings.TrimSpace(m.Author.GlobalName)
		if author == "" {
			author = strings.TrimSpace(m.Author.Username)
		}

		out = append(out, PatchNoteEntry{
			ID:          m.ID,
			Title:       title,
			Summary:     summary,
			Content:     body,
			Author:      author,
			Timestamp:   m.Timestamp,
			EditedAt:    m.EditedTimestamp,
			Attachments: atts,
		})
	}

	// Sort newest-first by Discord snowflake ID (64-bit monotonic timestamp ID)
	sort.Slice(out, func(i, j int) bool {
		a, errA := strconv.ParseUint(out[i].ID, 10, 64)
		b, errB := strconv.ParseUint(out[j].ID, 10, 64)
		if errA == nil && errB == nil {
			return a > b
		}
		return out[i].Timestamp > out[j].Timestamp
	})
	return out
}

func cleanDiscordPatchText(raw string, mentions map[string]string) string {
	s := strings.ReplaceAll(raw, "\r\n", "\n")
	s = pnEveryoneRe.ReplaceAllString(s, "")
	s = pnRoleRe.ReplaceAllString(s, "")
	s = pnChannelRe.ReplaceAllString(s, "")
	s = pnEmojiRe.ReplaceAllString(s, "")
	s = pnMentionRe.ReplaceAllStringFunc(s, func(match string) string {
		sub := pnMentionRe.FindStringSubmatch(match)
		if len(sub) == 2 {
			if name, ok := mentions[sub[1]]; ok {
				return "@" + name
			}
		}
		return ""
	})
	// Trim trailing whitespace on each line and collapse excess leading/trailing blanks
	lines := strings.Split(s, "\n")
	for i := range lines {
		lines[i] = strings.TrimRight(lines[i], " \t")
	}
	return strings.TrimSpace(strings.Join(lines, "\n"))
}

func extractPatchSummary(body string) string {
	for _, blk := range strings.Split(body, "\n\n") {
		line := strings.TrimSpace(blk)
		if line == "" {
			continue
		}
		if strings.HasPrefix(line, "#") || pnTagStartRe.MatchString(line) || strings.HasPrefix(line, "- ") || strings.HasPrefix(line, "* ") {
			return ""
		}
		if len(line) > 260 {
			return line[:257] + "..."
		}
		return line
	}
	return ""
}

func splitPatchTitleAndBody(cleaned, timestamp string) (string, string) {
	lines := strings.Split(cleaned, "\n")
	firstIdx := -1
	for i, ln := range lines {
		if strings.TrimSpace(ln) != "" {
			firstIdx = i
			break
		}
	}
	if firstIdx < 0 {
		return formatFallbackPatchTitle(timestamp), ""
	}
	first := strings.TrimSpace(lines[firstIdx])
	if m := pnHeadingRe.FindStringSubmatch(first); len(m) == 2 {
		title := strings.TrimSpace(m[1])
		body := strings.TrimSpace(strings.Join(lines[firstIdx+1:], "\n"))
		if title != "" {
			return title, body
		}
	}
	if m := pnBoldLineRe.FindStringSubmatch(first); len(m) == 2 && len(m[1]) <= 90 {
		title := strings.TrimSpace(m[1])
		body := strings.TrimSpace(strings.Join(lines[firstIdx+1:], "\n"))
		if title != "" {
			return title, body
		}
	}
	// If first line begins with "Patch " or "Hotfix " or "Update " without markdown heading
	low := strings.ToLower(first)
	if len(first) <= 80 && (strings.HasPrefix(low, "patch ") || strings.HasPrefix(low, "hotfix ") || strings.HasPrefix(low, "update ")) {
		return first, strings.TrimSpace(strings.Join(lines[firstIdx+1:], "\n"))
	}
	return formatFallbackPatchTitle(timestamp), cleaned
}

func formatFallbackPatchTitle(ts string) string {
	if t, err := time.Parse(time.RFC3339, ts); err == nil {
		return "Update - " + t.Format("Jan 2, 2006")
	}
	return "Patch Notes"
}

// GET /api/patchnotes — returns all synced Discord patch notes from newest down to the first message.
func (p *Portal) handlePatchNotes(w http.ResponseWriter, r *http.Request) {
	if p.patchNotes == nil {
		p.patchNotes = &patchNotesStore{}
	}
	if r.URL.Query().Get("refresh") == "1" && p.cfg.Discord.patchNotesEnabled() {
		p.patchNotes.mu.RLock()
		stale := time.Since(p.patchNotes.lastSync) > 30*time.Second
		p.patchNotes.mu.RUnlock()
		if stale {
			if err := p.syncPatchNotesFromDiscord(); err != nil {
				log.Printf("patchnotes: on-demand refresh failed: %v", err)
			}
		}
	}

	p.patchNotes.mu.RLock()
	notes := make([]PatchNoteEntry, len(p.patchNotes.notes))
	copy(notes, p.patchNotes.notes)
	updatedAt := ""
	if !p.patchNotes.updatedAt.IsZero() {
		updatedAt = p.patchNotes.updatedAt.UTC().Format(time.RFC3339)
	}
	p.patchNotes.mu.RUnlock()

	jsonOut(w, PatchNotesResponse{
		Configured: p.cfg.Discord.patchNotesEnabled(),
		UpdatedAt:  updatedAt,
		Notes:      notes,
	})
}
