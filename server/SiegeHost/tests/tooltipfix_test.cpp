#include <cassert>
#include <cstdio>
#include "../src/tooltipfix.h"

struct MockGo {
    const char* name;
    bool isSpellBook;
    bool isBackpack;
    MockGo* parent;
};

static MockGo* Unwrap(MockGo* start) {
    return tooltipfix::UnwrapContainerOwner(
        start,
        [](MockGo* g) { return g->isSpellBook || g->isBackpack; },
        [](MockGo* g) { return g->parent; });
}

int main() {
    MockGo hero      { "hero",      false, false, nullptr };
    MockGo backpack  { "backpack",  false, true,  &hero };
    MockGo spellbook { "spellbook", true,  false, &backpack };
    MockGo eqBook    { "eqBook",    true,  false, &hero };
    MockGo groundBk  { "groundBk",  true,  false, nullptr };
    MockGo groundBp  { "groundBp",  false, true,  nullptr };
    MockGo groundSub { "groundSub", true,  false, &groundBp };
    MockGo shopNpc   { "shopNpc",   false, false, nullptr };
    MockGo shopBook  { "shopBook",  true,  false, &shopNpc };

    // 1. Direct child of hero (spell directly in main inventory)
    assert(Unwrap(&hero) == &hero);

    // 2. Spell directly in backpack (1 hop)
    assert(Unwrap(&backpack) == &hero);

    // 3. Spell in equipped / main-inventory spellbook (1 hop)
    assert(Unwrap(&eqBook) == &hero);

    // 4. Spell in spellbook inside backpack (2 hops: the vanilla LoA bug!)
    assert(Unwrap(&spellbook) == &hero);

    // 5. Deeply nested container chain (3 hops)
    MockGo innerBp { "innerBp", false, true, &backpack };
    MockGo deepBk  { "deepBk",  true,  false, &innerBp };
    assert(Unwrap(&deepBk) == &hero);

    // 6. Null / ground containers
    assert(Unwrap(nullptr) == nullptr);
    assert(Unwrap(&groundBk) == nullptr);
    assert(Unwrap(&groundSub) == nullptr);

    // 7. Spellbook inside a shopkeeper
    assert(Unwrap(&shopBook) == &shopNpc);

    // 8. Cycle guard: corrupted cyclic container chain must terminate
    MockGo cycA { "cycA", false, true, nullptr };
    MockGo cycB { "cycB", true,  false, &cycA };
    cycA.parent = &cycB;
    MockGo* res = Unwrap(&cycA);
    assert(res == &cycA || res == &cycB);

    printf("tooltipfix_test: ALL PASSED\n");
    return 0;
}
