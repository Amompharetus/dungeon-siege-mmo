package main

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"strings"
	"testing"
	"time"
)

func TestJoinGuardRecordsAndTicket(t *testing.T) {
	p := &Portal{cfg: Config{JoinTicketMinutes: 20, JoinNewCharMaxXP: 500, JoinToleranceXP: 1000, JoinTolerancePct: 5,
		Servers: []ServerEntry{{ID: "eu", ShardKey: "k123"}}, DataDir: t.TempDir()},
		accounts: map[string]*Account{}, refusals: map[string]refusal{}}
	a := &Account{Name: "Amom", CharsInit: true, Chars: map[string]*CharRec{"oldhero": {Name: "Old Hero", XP: -1, AcceptOnce: true}}}
	p.accounts["amom"] = a
	hexName := func(s string) string { return hex.EncodeToString([]byte(s)) }
	fields := map[string]string{"phase": "ingame",
		"pc0":  "Amom|" + hexName("Old Hero") + "|5000",
		"pc1":  "Amom|" + hexName("New_Guy") + "|12",
		"pc2":  "Nobody|" + hexName("X") + "|1",
		"ref0": "1|-|no-ticket",
		"ref1": strings.Join([]string{"9999999999", "amom", "character:Character 'Z' is not an MMO character"}, "|")}
	p.shardReportLocked("eu", fields)
	if len(fields) != 1 {
		t.Fatalf("pc/ref lines must be removed from public fields: %v", fields)
	}
	if r := a.Chars["oldhero"]; r.AcceptOnce || r.XP != 5000 {
		t.Fatalf("accept-once not converted: %+v", r)
	}
	if r := a.Chars["newguy"]; r == nil || r.XP != 12 {
		t.Fatalf("new character not recorded: %+v", a.Chars)
	}
	p.shardReportLocked("eu", map[string]string{"pc0": "Amom|" + hexName("Old Hero") + "|4000"})
	if a.Chars["oldhero"].XP != 5000 {
		t.Fatal("record must never go down")
	}
	if txt := p.refusalTextLocked(a, time.Now().Add(-time.Minute)); txt != "Character 'Z' is not an MMO character" {
		t.Fatalf("refusal text %q", txt)
	}
	tk := p.ticketLocked(a, "EU")
	i := strings.LastIndex(tk, "|")
	m := hmac.New(sha256.New, joinKey("k123"))
	m.Write([]byte(tk[:i]))
	if hex.EncodeToString(m.Sum(nil)) != tk[i+1:] || !strings.HasPrefix(tk, "DSMT1|Amom|eu|") ||
		!strings.Contains(tk, hexName("Old Hero")+":5000") || !strings.HasSuffix(tk[:i], "|500|1000|5") {
		t.Fatalf("bad ticket %s", tk)
	}
	if p.ticketLocked(a, "na") != "" {
		t.Fatal("server without key must give no ticket")
	}
	if charKey("Old Hero!") != "oldhero" || charKey("ÄB") != "\xc3\x84b" {
		t.Fatal("charKey")
	}
}

func TestJoinGuardCharacterNameLengthCap(t *testing.T) {
	p := &Portal{cfg: Config{JoinTicketMinutes: 20, JoinNewCharMaxXP: 500, JoinToleranceXP: 1000, JoinTolerancePct: 5,
		Servers: []ServerEntry{{ID: "na", ShardKey: "k123"}}, DataDir: t.TempDir()},
		accounts: map[string]*Account{}, refusals: map[string]refusal{}}
	a := &Account{Name: "nikita", CharsInit: true, Chars: map[string]*CharRec{}}
	p.accounts["nikita"] = a
	hexName := func(s string) string { return hex.EncodeToString([]byte(s)) }

	name20 := strings.Repeat("W", 20)
	name20Utf8 := strings.Repeat("Ä", 20) // 40 bytes, 20 runes
	name21 := strings.Repeat("I", 21)

	p.shardReportLocked("na", map[string]string{
		"pc0": "nikita|" + hexName(name20) + "|483388",
		"pc1": "nikita|" + hexName(name20Utf8) + "|1234",
		"pc2": "nikita|" + hexName(name21) + "|9999",
	})

	if r := a.Chars[strings.ToLower(name20)]; r == nil || r.XP != 483388 || r.Name != name20 {
		t.Fatalf("20-char name should be recorded, got %+v", r)
	}
	if r := a.Chars[charKey(name20Utf8)]; r == nil || r.XP != 1234 {
		t.Fatalf("20-rune UTF-8 name should be recorded, got %+v", r)
	}
	if r := a.Chars[strings.ToLower(name21)]; r != nil {
		t.Fatalf(">20-char name should be rejected, got %+v", r)
	}
	tk := p.ticketLocked(a, "na")
	if !strings.Contains(tk, hexName(name20)+":483388") {
		t.Fatalf("ticket missing 20-char character: %s", tk)
	}
}
