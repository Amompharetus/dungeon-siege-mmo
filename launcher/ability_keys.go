package main

import (
	"bufio"
	"fmt"
	"strconv"
	"strings"
)

var defaultAbilityKeys = [4]string{"Q", "W", "E", "R"}

var abilitySlotNames = [4]string{
	"Melee (Whirling Cleave)",
	"Ranged (Shrapnel Blast)",
	"Nature Magic (Aegis of Renewal)",
	"Combat Magic (Flame Nova)",
}

// canonicalizeAbilityKey validates and normalizes a key spec so SiegeLauncher and SiegeHost
// (ability_keys.h) always agree on the exact syntax. Returns ("", false) if invalid.
func canonicalizeAbilityKey(raw string) (string, bool) {
	s := strings.ToUpper(strings.TrimSpace(raw))
	if s == "" {
		return "", false
	}
	switch s {
	case "OFF", "NONE", "UNBOUND", "DISABLED":
		return "Off", true
	}

	parts := strings.Split(s, "+")
	var hasCtrl, hasAlt, hasShift bool
	for i := 0; i < len(parts)-1; i++ {
		switch strings.TrimSpace(parts[i]) {
		case "CTRL", "CONTROL":
			hasCtrl = true
		case "ALT":
			hasAlt = true
		case "SHIFT":
			hasShift = true
		default:
			return "", false
		}
	}
	base := strings.TrimSpace(parts[len(parts)-1])
	canonBase, ok := canonicalizeBaseKey(base)
	if !ok {
		return "", false
	}

	var b strings.Builder
	if hasCtrl {
		b.WriteString("Ctrl+")
	}
	if hasAlt {
		b.WriteString("Alt+")
	}
	if hasShift {
		b.WriteString("Shift+")
	}
	b.WriteString(canonBase)
	return b.String(), true
}

func canonicalizeBaseKey(tok string) (string, bool) {
	if len(tok) == 1 {
		c := tok[0]
		if (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') {
			return tok, true
		}
		switch c {
		case '-', '=', '[', ']', ';', '\'', ',', '.', '/', '`', '\\':
			return tok, true
		}
		return "", false
	}
	if strings.HasPrefix(tok, "F") && len(tok) >= 2 && len(tok) <= 3 {
		if n, err := strconv.Atoi(tok[1:]); err == nil && n >= 1 && n <= 12 {
			return fmt.Sprintf("F%d", n), true
		}
	}
	if strings.HasPrefix(tok, "NUM") && len(tok) == 4 && tok[3] >= '0' && tok[3] <= '9' {
		return "Num" + tok[3:4], true
	}
	if strings.HasPrefix(tok, "NUMPAD") && len(tok) == 7 && tok[6] >= '0' && tok[6] <= '9' {
		return "Num" + tok[6:7], true
	}
	switch tok {
	case "TAB":
		return "Tab", true
	case "SPACE", "SPC":
		return "Space", true
	case "INS", "INSERT":
		return "Ins", true
	case "DEL", "DELETE":
		return "Del", true
	case "HOME":
		return "Home", true
	case "END":
		return "End", true
	case "PGUP", "PAGEUP":
		return "PgUp", true
	case "PGDN", "PAGEDOWN":
		return "PgDn", true
	case "MINUS":
		return "-", true
	case "EQUALS", "PLUS":
		return "=", true
	case "TILDE", "GRAVE":
		return "`", true
	}
	return "", false
}

func effectiveAbilityKeys() [4]string {
	out := defaultAbilityKeys
	for i := 0; i < 4 && i < len(settings.AbilityKeys); i++ {
		if c, ok := canonicalizeAbilityKey(settings.AbilityKeys[i]); ok {
			out[i] = c
		}
	}
	return out
}

func abilityKeysLabel() string {
	k := effectiveAbilityKeys()
	if k == [4]string{"Off", "Off", "Off", "Off"} {
		return "Off"
	}
	if k == defaultAbilityKeys {
		return "Q / W / E / R (default)"
	}
	return fmt.Sprintf("%s / %s / %s / %s", k[0], k[1], k[2], k[3])
}

func formatAbilityKeysIni(keys [4]string) string {
	return fmt.Sprintf("[CharacterAbilities]\r\nKey0=%s\r\nKey1=%s\r\nKey2=%s\r\nKey3=%s\r\n",
		keys[0], keys[1], keys[2], keys[3])
}

func chooseAbilityKeys(in *bufio.Reader) {
	cur := effectiveAbilityKeys()
	fmt.Println()
	fmt.Printf("Character ability hotkeys (current: %s):\n", abilityKeysLabel())
	for i := 0; i < 4; i++ {
		fmt.Printf("  Slot %d - %-32s: %s\n", i+1, abilitySlotNames[i], cur[i])
	}
	fmt.Println()
	fmt.Println("  1) Default: Q / W / E / R")
	fmt.Println("  2) Function keys: F1 / F2 / F3 / F4  (frees WASD for camera)")
	fmt.Println("  3) Shift + 1 / 2 / 3 / 4             (frees WASD for camera)")
	fmt.Println("  4) Shift + Q / W / E / R             (frees WASD for camera)")
	fmt.Println("  5) Custom (set each slot individually)")
	fmt.Println("  6) Off (disable keyboard hotkeys; click icons or use controller)")
	fmt.Println("  Press Enter to keep current")
	fmt.Print("Choice: ")
	line, _ := in.ReadString('\n')
	switch strings.TrimSpace(line) {
	case "1":
		settings.AbilityKeys = nil // nil = default Q/W/E/R
		saveSettings()
		say("Ability hotkeys set to %s. Applies the next time the game starts.", abilityKeysLabel())
	case "2":
		settings.AbilityKeys = []string{"F1", "F2", "F3", "F4"}
		saveSettings()
		say("Ability hotkeys set to %s. Applies the next time the game starts.", abilityKeysLabel())
	case "3":
		settings.AbilityKeys = []string{"Shift+1", "Shift+2", "Shift+3", "Shift+4"}
		saveSettings()
		say("Ability hotkeys set to %s. Applies the next time the game starts.", abilityKeysLabel())
	case "4":
		settings.AbilityKeys = []string{"Shift+Q", "Shift+W", "Shift+E", "Shift+R"}
		saveSettings()
		say("Ability hotkeys set to %s. Applies the next time the game starts.", abilityKeysLabel())
	case "6":
		settings.AbilityKeys = []string{"Off", "Off", "Off", "Off"}
		saveSettings()
		say("Ability hotkeys disabled (click the HUD icons or use a controller). Applies the next time the game starts.")
	case "5":
		fmt.Println()
		fmt.Println("Enter a key for each slot (examples: Q, Z, 1, F1, Num1, Alt+W, Shift+Q, or Off).")
		fmt.Println("Press Enter to keep a slot's current key.")
		next := cur
		for i := 0; i < 4; i++ {
			for {
				fmt.Printf("  Slot %d - %s [%s]: ", i+1, abilitySlotNames[i], next[i])
				raw, _ := in.ReadString('\n')
				raw = strings.TrimSpace(raw)
				if raw == "" {
					break
				}
				if c, ok := canonicalizeAbilityKey(raw); ok {
					next[i] = c
					break
				}
				fmt.Println("    Not a recognized key. Try a letter (A-Z), digit (0-9), F1-F12, Num0-Num9, Tab/Space/Ins/Del/Home/End/PgUp/PgDn, optional Ctrl+/Alt+/Shift+, or Off.")
			}
		}
		if next == defaultAbilityKeys {
			settings.AbilityKeys = nil
		} else {
			settings.AbilityKeys = []string{next[0], next[1], next[2], next[3]}
		}
		saveSettings()
		say("Ability hotkeys set to %s. Applies the next time the game starts.", abilityKeysLabel())
	default:
		say("Ability hotkeys kept as %s.", abilityKeysLabel())
	}
}
