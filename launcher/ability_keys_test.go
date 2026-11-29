package main

import (
	"strings"
	"testing"
)

func TestCanonicalizeAbilityKey(t *testing.T) {
	valid := map[string]string{
		"q":           "Q",
		" W ":         "W",
		"f1":          "F1",
		"F12":         "F12",
		"numpad3":     "Num3",
		"num0":        "Num0",
		"alt+w":       "Alt+W",
		"Shift+Ctrl+1": "Ctrl+Shift+1",
		"none":        "Off",
		"off":         "Off",
		"space":       "Space",
		"pgdn":        "PgDn",
		"-":           "-",
		"tilde":       "`",
	}
	for in, want := range valid {
		got, ok := canonicalizeAbilityKey(in)
		if !ok || got != want {
			t.Errorf("canonicalizeAbilityKey(%q) = (%q, %v), want (%q, true)", in, got, ok, want)
		}
	}

	invalid := []string{"", "F13", "F0", "Alt+", "Meta+Q", "hello", "Num10"}
	for _, in := range invalid {
		if got, ok := canonicalizeAbilityKey(in); ok {
			t.Errorf("canonicalizeAbilityKey(%q) unexpectedly accepted as %q", in, got)
		}
	}
}

func TestEffectiveAbilityKeysAndIni(t *testing.T) {
	old := settings
	defer func() { settings = old }()

	settings = Settings{}
	if got := effectiveAbilityKeys(); got != [4]string{"Q", "W", "E", "R"} {
		t.Fatalf("default keys = %v", got)
	}
	if !strings.Contains(abilityKeysLabel(), "default") {
		t.Fatalf("unexpected default label: %s", abilityKeysLabel())
	}

	settings = Settings{AbilityKeys: []string{"z", "off", "alt+e", "bogus"}}
	got := effectiveAbilityKeys()
	want := [4]string{"Z", "Off", "Alt+E", "R"}
	if got != want {
		t.Fatalf("effectiveAbilityKeys = %v, want %v", got, want)
	}
	ini := formatAbilityKeysIni(got)
	for _, needle := range []string{"[CharacterAbilities]", "Key0=Z", "Key1=Off", "Key2=Alt+E", "Key3=R"} {
		if !strings.Contains(ini, needle) {
			t.Fatalf("ini missing %q:\n%s", needle, ini)
		}
	}
}
