#pragma once
// ability_keys.h — Configurable keyboard hotkeys for Character Abilities (1.5.45).
// Pure C++17 parser & matcher shared between characterabilities.cpp and unit tests.

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace abilitykeys {

constexpr uint8_t kModCtrl  = 1 << 0;
constexpr uint8_t kModAlt   = 1 << 1;
constexpr uint8_t kModShift = 1 << 2;

struct KeyBind {
    uint16_t vk = 0;         // Win32 VK_* code; 0 = unbound / disabled
    uint8_t  mods = 0;       // bitmask of kModCtrl | kModAlt | kModShift
    char     hudLabel[8] = "";   // compact label for 16px HUD keycap (e.g. "Q", "F1", "AQ", "")
    char     display[24] = "Off"; // readable label for logs (e.g. "Alt+Q", "Off")
};

inline std::string TrimUpper(const std::string& raw) {
    size_t a = 0;
    while (a < raw.size() && std::isspace((unsigned char)raw[a])) ++a;
    size_t b = raw.size();
    while (b > a && std::isspace((unsigned char)raw[b - 1])) --b;
    std::string out;
    out.reserve(b - a);
    for (size_t i = a; i < b; ++i) {
        out.push_back((char)std::toupper((unsigned char)raw[i]));
    }
    return out;
}

inline bool ParseBaseKey(const std::string& tok, uint16_t& outVk, std::string& outShort, std::string& outName) {
    if (tok.empty()) return false;
    if (tok.size() == 1) {
        char c = tok[0];
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            outVk = (uint16_t)(unsigned char)c;
            outShort = tok;
            outName = tok;
            return true;
        }
        switch (c) {
            case '-':  outVk = 0xBD; outShort = "-";  outName = "-";  return true;
            case '=':  outVk = 0xBB; outShort = "=";  outName = "=";  return true;
            case '[':  outVk = 0xDB; outShort = "[";  outName = "[";  return true;
            case ']':  outVk = 0xDD; outShort = "]";  outName = "]";  return true;
            case ';':  outVk = 0xBA; outShort = ";";  outName = ";";  return true;
            case '\'': outVk = 0xDE; outShort = "'";  outName = "'";  return true;
            case ',':  outVk = 0xBC; outShort = ",";  outName = ",";  return true;
            case '.':  outVk = 0xBE; outShort = ".";  outName = ".";  return true;
            case '/':  outVk = 0xBF; outShort = "/";  outName = "/";  return true;
            case '`':  outVk = 0xC0; outShort = "`";  outName = "`";  return true;
            case '\\': outVk = 0xDC; outShort = "\\"; outName = "\\"; return true;
            default: return false;
        }
    }

    // Function keys F1..F12
    if (tok[0] == 'F' && tok.size() >= 2 && tok.size() <= 3) {
        bool digits = true;
        for (size_t i = 1; i < tok.size(); ++i) {
            if (!std::isdigit((unsigned char)tok[i])) { digits = false; break; }
        }
        if (digits) {
            int n = std::atoi(tok.c_str() + 1);
            if (n >= 1 && n <= 12) {
                outVk = (uint16_t)(0x70 + (n - 1));
                outShort = tok;
                outName = tok;
                return true;
            }
        }
    }

    // Numpad 0..9 (NUM0..NUM9 or NUMPAD0..NUMPAD9)
    if ((tok.rfind("NUM", 0) == 0 && tok.size() == 4 && std::isdigit((unsigned char)tok[3])) ||
        (tok.rfind("NUMPAD", 0) == 0 && tok.size() == 7 && std::isdigit((unsigned char)tok[6]))) {
        char d = tok.back();
        outVk = (uint16_t)(0x60 + (d - '0'));
        outShort = std::string("N") + d;
        outName = std::string("Num") + d;
        return true;
    }

    if (tok == "TAB")                         { outVk = 0x09; outShort = "TB"; outName = "Tab";   return true; }
    if (tok == "SPACE" || tok == "SPC")       { outVk = 0x20; outShort = "SP"; outName = "Space"; return true; }
    if (tok == "INS" || tok == "INSERT")      { outVk = 0x2D; outShort = "IN"; outName = "Ins";   return true; }
    if (tok == "DEL" || tok == "DELETE")      { outVk = 0x2E; outShort = "DL"; outName = "Del";   return true; }
    if (tok == "HOME")                        { outVk = 0x24; outShort = "HM"; outName = "Home";  return true; }
    if (tok == "END")                         { outVk = 0x23; outShort = "EN"; outName = "End";   return true; }
    if (tok == "PGUP" || tok == "PAGEUP")     { outVk = 0x21; outShort = "PU"; outName = "PgUp";  return true; }
    if (tok == "PGDN" || tok == "PAGEDOWN")   { outVk = 0x22; outShort = "PD"; outName = "PgDn";  return true; }
    if (tok == "MINUS")                       { outVk = 0xBD; outShort = "-";  outName = "-";     return true; }
    if (tok == "EQUALS" || tok == "PLUS")     { outVk = 0xBB; outShort = "=";  outName = "=";     return true; }
    if (tok == "TILDE" || tok == "GRAVE")     { outVk = 0xC0; outShort = "`";  outName = "`";     return true; }
    return false;
}

// ParseKeyBind parses a key spec like "Q", "F1", "Alt+W", "Ctrl+Shift+1", or "Off"/"None".
// If invalid or empty, falls back to defaultSpec (e.g. "Q").
inline bool TryParseKeyBind(const std::string& raw, KeyBind& out) {
    out = KeyBind{};
    std::string s = TrimUpper(raw);
    if (s.empty()) return false;
    if (s == "OFF" || s == "NONE" || s == "UNBOUND" || s == "DISABLED") {
        out.vk = 0;
        out.mods = 0;
        out.hudLabel[0] = '\0';
        std::snprintf(out.display, sizeof(out.display), "Off");
        return true;
    }

    uint8_t mods = 0;
    size_t pos = 0;
    std::string base;
    for (;;) {
        size_t plus = s.find('+', pos);
        if (plus == std::string::npos) {
            base = TrimUpper(s.substr(pos));
            break;
        }
        // Handle literal '+' key if nothing follows (unlikely, fall back)
        std::string part = TrimUpper(s.substr(pos, plus - pos));
        if (part == "CTRL" || part == "CONTROL") {
            mods |= kModCtrl;
        } else if (part == "ALT") {
            mods |= kModAlt;
        } else if (part == "SHIFT") {
            mods |= kModShift;
        } else {
            return false;
        }
        pos = plus + 1;
    }

    uint16_t vk = 0;
    std::string shortTok, nameTok;
    if (!ParseBaseKey(base, vk, shortTok, nameTok)) {
        return false;
    }

    out.vk = vk;
    out.mods = mods;

    std::string disp;
    std::string hud;
    if (mods & kModCtrl)  { disp += "Ctrl+";  hud += "C"; }
    if (mods & kModAlt)   { disp += "Alt+";   hud += "A"; }
    if (mods & kModShift) { disp += "Shift+"; hud += "S"; }
    disp += nameTok;
    hud  += shortTok;

    std::snprintf(out.display, sizeof(out.display), "%s", disp.c_str());
    std::snprintf(out.hudLabel, sizeof(out.hudLabel), "%s", hud.c_str());
    return true;
}

inline KeyBind ParseKeyBindOrDefault(const std::string& raw, const char* defaultSpec) {
    KeyBind kb;
    if (TryParseKeyBind(raw, kb)) return kb;
    if (defaultSpec && TryParseKeyBind(defaultSpec, kb)) return kb;
    return KeyBind{};
}

// MatchKeyDown returns true if a keydown with (vk, activeMods) triggers bind.
// Ctrl and Alt must match strictly; Shift matches strictly when required, and when a binding
// has no Shift specified, Shift does not accidentally block plain single-letter abilities
// unless another binding explicitly requires Shift+vk (caller checks modifier-exact bindings first).
inline bool MatchesExactly(const KeyBind& kb, uint16_t vk, uint8_t activeMods) {
    return kb.vk != 0 && kb.vk == vk && kb.mods == activeMods;
}

inline int FindMatchingSlot(const KeyBind binds[4], uint16_t vk, uint8_t activeMods) {
    // Pass 1: exact modifier match (Ctrl/Alt/Shift all match)
    for (int i = 0; i < 4; ++i) {
        if (MatchesExactly(binds[i], vk, activeMods)) return i;
    }
    // Pass 2: allow Shift held while pressing an unmodified key (e.g. Shift+Q while holding Shift to stand-still attack)
    // as long as Ctrl and Alt are NOT held.
    if ((activeMods & (kModCtrl | kModAlt)) == 0 && (activeMods & kModShift) != 0) {
        for (int i = 0; i < 4; ++i) {
            if (binds[i].vk != 0 && binds[i].vk == vk && binds[i].mods == 0) return i;
        }
    }
    return -1;
}

}  // namespace abilitykeys
