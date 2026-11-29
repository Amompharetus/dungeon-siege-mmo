#include "../src/ability_keys.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    using namespace abilitykeys;

    // 1. Basic single keys
    KeyBind q = ParseKeyBindOrDefault("q", "Q");
    assert(q.vk == 'Q' && q.mods == 0 && strcmp(q.hudLabel, "Q") == 0 && strcmp(q.display, "Q") == 0);

    // 2. Function key, numpad, and special keys
    KeyBind f1 = ParseKeyBindOrDefault("f1", "Q");
    assert(f1.vk == 0x70 && f1.mods == 0 && strcmp(f1.hudLabel, "F1") == 0);
    KeyBind num3 = ParseKeyBindOrDefault("NumPad3", "W");
    assert(num3.vk == 0x63 && strcmp(num3.hudLabel, "N3") == 0 && strcmp(num3.display, "Num3") == 0);

    // 3. Modifiers
    KeyBind altW = ParseKeyBindOrDefault("alt+w", "W");
    assert(altW.vk == 'W' && altW.mods == kModAlt && strcmp(altW.hudLabel, "AW") == 0 && strcmp(altW.display, "Alt+W") == 0);

    // 4. Off / None disables keybind
    KeyBind off = ParseKeyBindOrDefault("Off", "W");
    assert(off.vk == 0 && off.mods == 0 && off.hudLabel[0] == '\0' && strcmp(off.display, "Off") == 0);

    // 5. Invalid falls back to default
    KeyBind bad = ParseKeyBindOrDefault("NotAKey", "E");
    assert(bad.vk == 'E' && strcmp(bad.hudLabel, "E") == 0);

    // 6. Matching: plain W must NOT trigger Alt+W, and Off must NEVER match
    KeyBind binds[4] = {
        ParseKeyBindOrDefault("Z", "Q"),
        ParseKeyBindOrDefault("Alt+W", "W"),
        ParseKeyBindOrDefault("Off", "E"),
        ParseKeyBindOrDefault("F4", "R"),
    };
    assert(FindMatchingSlot(binds, 'W', 0) == -1);           // plain W free for camera_rotate_up!
    assert(FindMatchingSlot(binds, 'W', kModAlt) == 1);      // Alt+W triggers slot 1
    assert(FindMatchingSlot(binds, 'Z', 0) == 0);            // Z triggers slot 0
    assert(FindMatchingSlot(binds, 'Z', kModShift) == 0);    // Shift+Z still triggers plain Z (stand-still attack)
    assert(FindMatchingSlot(binds, 'Z', kModCtrl) == -1);    // Ctrl+Z does NOT trigger plain Z
    assert(FindMatchingSlot(binds, 'E', 0) == -1);           // Off slot never intercepts E
    assert(FindMatchingSlot(binds, 0x73, 0) == 3);           // F4 triggers slot 3

    std::printf("test_ability_keys: ALL PASSED\n");
    return 0;
}
