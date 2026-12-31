#include "../src/respawn_logic.h"
#include <cassert>
#include <cstdio>

using namespace respawn;

static void TestTemplateClassification() {
    auto bosses   = ParseTemplateList("chicken_white_super, chicken_red_super , Colonel_Norick ");
    auto excludes = ParseTemplateList("custom_dummy_01, Quest_Npc_Evil");

    assert(bosses.size() == 3);
    assert(excludes.size() == 2);

    // Normal monsters
    assert(ClassifyMonster("krug_scavenger", false, bosses, excludes) == Category::Normal);
    assert(ClassifyMonster("skeleton_archer", false, bosses, excludes) == Category::Normal);
    assert(ClassifyMonster("bear", false, bosses, excludes) == Category::Normal);

    // Bosses via immune_control, _boss, bigboss, or explicit BossTemplates
    assert(ClassifyMonster("dragon", true, bosses, excludes) == Category::Boss);
    assert(ClassifyMonster("krug_grunt_boss_01", false, bosses, excludes) == Category::Boss);
    assert(ClassifyMonster("mmo_loa_dsx_shadow_bigboss", false, bosses, excludes) == Category::Boss);
    assert(ClassifyMonster("chicken_white_super", false, bosses, excludes) == Category::Boss);
    assert(ClassifyMonster("chicken_red_super", false, bosses, excludes) == Category::Boss);
    assert(ClassifyMonster("colonel_norick", false, bosses, excludes) == Category::Boss);

    // Excludes (explicit + defense-in-depth spell/orb/generator/darkgenerator prefixes)
    assert(ClassifyMonster("custom_dummy_01", false, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster("quest_npc_evil", true, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster("orb_fire", false, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster("spell_summon_bear", false, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster("generator_advanced_a2", false, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster("gen_bush_krug", false, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster("mmo_loa_dsx_darkgenerator_clockroom", true, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster("2W_mmo_loa_dsx_darkgenerator_clockroom", true, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster("3W_mmo_loa_dsx_darkgenerator_1", true, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster("dsx_darkgenerator_2", true, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster("", false, bosses, excludes) == Category::Exclude);
    assert(ClassifyMonster(nullptr, false, bosses, excludes) == Category::Exclude);

    // Container classification
    assert(ClassifyContainer("chest_csl_01", excludes));
    assert(ClassifyContainer("barrel_glb_01", excludes));
    assert(ClassifyContainer("mmo_loa_crate_dsx_a9_r3-spec_earth", excludes));
    assert(ClassifyContainer("mmo_loa_crate_dsx_a8_r1-02", excludes));
    assert(!ClassifyContainer("sarcophagus_stone_use_toggle", excludes));
    assert(!ClassifyContainer("base_chest_use_toggle", excludes));
    assert(!ClassifyContainer("mmo_loa_dsx_darkgenerator_clockroom", excludes));
    assert(!ClassifyContainer("custom_dummy_01", excludes));
    assert(!ClassifyContainer("generator_breakable_01", excludes));
    assert(!ClassifyContainer("", excludes));
    assert(!ClassifyContainer(nullptr, excludes));
}

static void TestStaticMonsterLifecycleAndProximity() {
    Manager mgr;
    const uint64_t kNorm = 1800000;
    const uint64_t kBoss = 3600000;

    Pos home{ 1.5f, 0.0f, -2.5f, 0x11111111u };
    Quat orient{ 0.0f, 0.707f, 0.0f, 0.707f };

    // 1. Track static monster at homePos
    size_t s0 = mgr.TrackAlive(0x1001, 0xABCD0001u, "krug_grunt", false, home, orient, 1000);
    assert(s0 == 0);
    assert(mgr.Slots().size() == 1);

    // 2. Monster chases player to another node — homePos MUST stay original, lastSeenNode updates
    Pos chased{ 10.0f, 0.0f, 15.0f, 0x22222222u };
    size_t s0Again = mgr.TrackAlive(0x1001, 0xABCD0001u, "krug_grunt", false, chased, orient, 2000);
    assert(s0Again == 0);
    assert(mgr.Slots()[0].homePos.node == 0x11111111u);
    assert(mgr.Slots()[0].homePos.x == 1.5f);
    assert(mgr.Slots()[0].lastSeenNode == 0x22222222u);

    // 3. Monster dies at t=5000 -> Pending until 5000 + kNorm
    assert(mgr.MarkDead(0, 5000, kNorm, kBoss));
    assert(!mgr.MarkDead(0, 5100, kNorm, kBoss));  // idempotent
    assert(mgr.Slots()[0].state == SlotState::Pending);
    assert(mgr.Slots()[0].respawnAtMs == 5000 + kNorm);

    // 4. Before timer expires: no candidates
    auto c = mgr.CollectSpawnCandidates(5000 + kNorm - 1, [](uint32_t) { return true; }, [](const Pos&) { return false; }, 4);
    assert(c.empty());

    // 5. Timer expires, node loaded, BUT player is within MinPlayerDistance -> promoted to Ready, held!
    c = mgr.CollectSpawnCandidates(5000 + kNorm, [](uint32_t) { return true; }, [](const Pos&) { return true; }, 4);
    assert(c.empty());
    assert(mgr.Slots()[0].state == SlotState::Ready);

    // 6. Player steps >22m away -> candidate returned immediately!
    c = mgr.CollectSpawnCandidates(5000 + kNorm + 250, [](uint32_t) { return true; }, [](const Pos&) { return false; }, 4);
    assert(c.size() == 1 && c[0] == 0);

    // 7. Spawn succeeds with newGoid (scid=INVALID on clones) -> AliveRespawned, 1-to-1 slot count!
    assert(mgr.OnSpawnSucceeded(0, 0x2002, 5000 + kNorm + 250));
    assert(mgr.Slots()[0].state == SlotState::AliveRespawned);
    assert(mgr.Slots()[0].respawnCount == 1);
    assert(mgr.FindByGoid(0x2002) == 0);

    // Next scan sees the respawned clone (scid=0xFFFFFFFF) -> reuses slot 0, zero duplicate!
    size_t seenClone = mgr.TrackAlive(0x2002, kInvalidScid, "krug_grunt", false, home, orient, 5000 + kNorm + 500);
    assert(seenClone == 0);
    assert(mgr.Slots().size() == 1);

    // 8. Second kill reuses the same slot cleanly
    assert(mgr.MarkDead(0, 5000 + kNorm + 10000, kNorm, kBoss));
    assert(mgr.Slots().size() == 1);
    assert(mgr.GetStats().totalDeaths == 2);
}

static void TestFrustumUnloadVsGibbing() {
    Manager mgr;
    const uint64_t kNorm = 1800000;
    const uint64_t kBoss = 3600000;
    Pos pos{ 0, 0, 0, 0x33333333u };
    Quat q{};

    // Case A: Static alive original unloads -> stays AliveOriginal (liveGoid=0), NO duplicate respawn!
    size_t sStatic = mgr.TrackAlive(0x101, 0xAAA1u, "wolf_gray", false, pos, q, 1000);
    mgr.OnMissingFromGoDb(sStatic, /*lastNodeInAnyFrustum=*/false, 2000, kNorm, kBoss);
    assert(mgr.Slots()[sStatic].state == SlotState::AliveOriginal);
    assert(mgr.Slots()[sStatic].liveGoid == 0);
    auto due = mgr.CollectSpawnCandidates(99999999ULL, [](uint32_t) { return true; }, [](const Pos&) { return false; }, 4);
    assert(due.empty());

    // When DS1 reloads static scid with a new goid -> rebinds slot cleanly
    size_t rebound = mgr.TrackAlive(0x102, 0xAAA1u, "wolf_gray", false, pos, q, 3000);
    assert(rebound == sStatic);
    assert(mgr.Slots().size() == 1);

    // Case B: Static alive disappears while node IS STILL LOADED -> exploded/gibbed -> Pending!
    mgr.OnMissingFromGoDb(sStatic, /*lastNodeInAnyFrustum=*/true, 4000, kNorm, kBoss);
    assert(mgr.Slots()[sStatic].state == SlotState::Pending);
    assert(mgr.Slots()[sStatic].respawnAtMs == 4000 + kNorm);

    // Case C: Respawned clone unloads while alive (after grace window) -> Ready immediately so it returns on visit!
    assert(mgr.OnSpawnSucceeded(sStatic, 0x103, 5000 + kNorm));
    // Within 2s grace window -> ignored
    mgr.OnMissingFromGoDb(sStatic, false, 5000 + kNorm + 500, kNorm, kBoss);
    assert(mgr.Slots()[sStatic].state == SlotState::AliveRespawned);
    // After 2s grace window -> Ready!
    mgr.OnMissingFromGoDb(sStatic, false, 5000 + kNorm + 2500, kNorm, kBoss);
    assert(mgr.Slots()[sStatic].state == SlotState::Ready);

    // Case D: Generator-spawned mob (scid=0) unloads while alive -> Ready immediately so region stays populated!
    Pos pos2{ 4.0f, 0.0f, 4.0f, 0x44444444u };
    size_t sGen = mgr.TrackAlive(0x201, 0, "krug_scout", false, pos2, q, 10000);
    assert(sGen == 1);
    mgr.OnMissingFromGoDb(sGen, false, 15000, kNorm, kBoss);
    assert(mgr.Slots()[sGen].state == SlotState::Ready);
}

static void TestBossTimerAndUnloadedLazyRespawn() {
    Manager mgr;
    const uint64_t kNorm = 8000;
    const uint64_t kBoss = 16000;
    Pos pos{ 2.0f, 0.0f, 2.0f, 0x55555555u };
    Quat q{};

    size_t sBoss = mgr.TrackAlive(0x301, 0xBBB1u, "chicken_white_super", true, pos, q, 1000);
    assert(mgr.MarkDead(sBoss, 2000, kNorm, kBoss));
    assert(mgr.Slots()[sBoss].respawnAtMs == 2000 + kBoss);

    // At t = 2000 + kNorm (normal timer), boss is NOT ready!
    auto c = mgr.CollectSpawnCandidates(2000 + kNorm, [](uint32_t) { return true; }, [](const Pos&) { return false; }, 4);
    assert(c.empty());
    assert(mgr.Slots()[sBoss].state == SlotState::Pending);

    // At t = 2000 + kBoss, node is UNLOADED -> promoted to Ready, NOT spawned!
    c = mgr.CollectSpawnCandidates(2000 + kBoss, [](uint32_t) { return false; }, [](const Pos&) { return false; }, 4);
    assert(c.empty());
    assert(mgr.Slots()[sBoss].state == SlotState::Ready);

    // Later, a real player's frustum loads the node (outside MinPlayerDistance) -> spawns immediately!
    c = mgr.CollectSpawnCandidates(2000 + kBoss + 60000, [](uint32_t) { return true; }, [](const Pos&) { return false; }, 4);
    assert(c.size() == 1 && c[0] == sBoss);
}

static void TestRepeatingGeneratorAdoptionAndCaps() {
    Manager mgr;
    const uint64_t kNorm = 1800000;
    const uint64_t kBoss = 3600000;
    Pos pos{ 5.0f, 0.0f, 5.0f, 0x66666666u };
    Quat q{};

    size_t s0 = mgr.TrackAlive(0x401, 0, "skeleton", false, pos, q, 1000);
    assert(mgr.MarkDead(s0, 2000, kNorm, kBoss));
    assert(mgr.Slots()[s0].state == SlotState::Pending);

    // Repeating generator spawns a fresh skeleton 1m away on the same node while Pending -> adopts slot 0!
    Pos nearPos{ 5.5f, 0.0f, 5.5f, 0x66666666u };
    size_t adopted = mgr.TrackAlive(0x402, kSpawnedScid, "skeleton", false, nearPos, q, 5000);
    assert(adopted == s0);
    assert(mgr.Slots().size() == 1);
    assert(mgr.Slots()[s0].state == SlotState::AliveOriginal);
    assert(mgr.GetStats().totalAdopted == 1);

    // Two distinct SCID_SPAWNED (0xFFFFFFFE) generator actors MUST get distinct slots (never collide on scidIndex_)!
    Pos genA{ 1.0f, 0.0f, 1.0f, 0x66666667u };
    Pos genB{ 8.0f, 0.0f, 8.0f, 0x66666667u };
    size_t sa = mgr.TrackAlive(0x410, kSpawnedScid, "krug_scout", false, genA, q, 6000);
    size_t sb = mgr.TrackAlive(0x411, kSpawnedScid, "krug_grunt", false, genB, q, 6000);
    assert(sa != sb && sa != kNoSlot && sb != kNoSlot);
    assert(mgr.Slots()[sa].scid == 0 && mgr.Slots()[sb].scid == 0);

    // Per-node cap check (kMaxSlotsPerNode = 32)
    Pos capNode{ 0.0f, 0.0f, 0.0f, 0x77777777u };
    for (uint32_t i = 0; i < kMaxSlotsPerNode; ++i) {
        size_t s = mgr.TrackAlive(0x5000 + i, 0, "krug_dog", false, capNode, q, 1000);
        assert(s != kNoSlot);
    }
    size_t over = mgr.TrackAlive(0x6000, 0, "krug_dog", false, capNode, q, 1000);
    assert(over == kNoSlot);
    assert(mgr.GetStats().totalCapped == 1);
}

static void TestRateLimitAndFailureBackoff() {
    Manager mgr;
    const uint64_t kNorm = 1000;
    Pos p{ 0, 0, 0, 0x88888888u };
    Quat q{};

    for (uint32_t i = 0; i < 10; ++i) {
        size_t s = mgr.TrackAlive(0x7000 + i, 0xC000 + i, "krug_grunt", false, p, q, 100);
        mgr.MarkDead(s, 200, kNorm, kNorm * 2);
    }
    // Rate limited to 4 per tick
    auto c = mgr.CollectSpawnCandidates(2000, [](uint32_t) { return true; }, [](const Pos&) { return false; }, 4);
    assert(c.size() == 4);

    // Failed clone backs off 5s
    mgr.OnSpawnFailed(c[0], 2000);
    assert(mgr.Slots()[c[0]].state == SlotState::Ready);
    assert(mgr.Slots()[c[0]].respawnAtMs == 2000 + kFailedRetryMs);
    assert(mgr.GetStats().totalCloneFails == 1);
}

static void TestContainerLifecycleAndDeleteBeforeClone() {
    ContainerManager cm;
    const uint64_t kDelay = 1800000;
    Pos chestPos{ 1.0f, 0.5f, 2.0f, 0x99990001u };
    Pos barrelPos{ 4.0f, 0.0f, 5.0f, 0x99990001u };
    Quat q{ 0.0f, 1.0f, 0.0f, 0.0f };

    // Dynamic / non-static container is ignored on first discovery (prevents tracking player backpacks/items)
    assert(cm.TrackIntact(0x9001, kSpawnedScid, "chest_csl_01", ContainerKind::Usable, chestPos, q, 1000) == kNoSlot);
    assert(cm.TrackIntact(0x9002, 0, "barrel_glb_01", ContainerKind::Breakable, barrelPos, q, 1000) == kNoSlot);

    // 1. Track static usable chest + static breakable barrel
    size_t sChest  = cm.TrackIntact(0xA001, 0x0B800210u, "mmo_loa_crate_dsx_a9_r3-spec_earth", ContainerKind::Usable, chestPos, q, 1000);
    size_t sBarrel = cm.TrackIntact(0xA002, 0x0B800211u, "barrel_glb_01", ContainerKind::Breakable, barrelPos, q, 1000);
    assert(sChest == 0 && sBarrel == 1 && cm.Slots().size() == 2);

    // 2. Player opens chest -> stays visually open (openedGoid=0xA001) during 30m countdown
    assert(cm.MarkLooted(sChest, 5000, kDelay, 0xA001));
    assert(cm.Slots()[sChest].state == ContainerState::Pending);
    assert(cm.Slots()[sChest].openedGoid == 0xA001);

    // Player leaves and returns before 30m: DS1 reloads opened static chest with new goid 0xA099
    cm.TrackOpenedReloaded(0xA099, 0x0B800210u);
    assert(cm.Slots()[sChest].openedGoid == 0xA099);

    // Player smashes barrel (deleted while node loaded) -> Pending with openedGoid=0
    assert(cm.OnMissingFromGoDb(sBarrel, /*lastNodeInAnyFrustum=*/true, 6000, kDelay));
    assert(cm.Slots()[sBarrel].state == ContainerState::Pending);
    assert(cm.Slots()[sBarrel].openedGoid == 0);

    // 3. At t = 5000 + kDelay, chest is due (barrel not due yet until 6000 + kDelay)
    auto c = cm.CollectSpawnCandidates(5000 + kDelay, [](uint32_t) { return true; }, [](const Pos&) { return false; }, 4);
    assert(c.size() == 1 && c[0] == sChest);

    // Chest MUST delete old opened Go + static SCID before cloning!
    assert(cm.NeedsOldDeleteBeforeSpawn(sChest));
    cm.MarkDeletingOld(sChest, 5000 + kDelay, /*scidDeletedNow=*/true);
    assert(cm.Slots()[sChest].state == ContainerState::DeletingOld);
    assert(cm.Slots()[sChest].staticScidDeleted);

    // Before kDeleteSettleMs -> still DeletingOld
    cm.UpdateDeletingOld(5000 + kDelay + 100, [](uint32_t) { return true; });
    assert(cm.Slots()[sChest].state == ContainerState::DeletingOld);

    // After kDeleteSettleMs AND old Go gone -> Ready with NeedsOldDeleteBeforeSpawn == false!
    cm.UpdateDeletingOld(5000 + kDelay + 250, [](uint32_t) { return true; });
    assert(cm.Slots()[sChest].state == ContainerState::Ready);
    assert(!cm.NeedsOldDeleteBeforeSpawn(sChest));

    // Spawn succeeds -> AliveRespawned, respawnCount == 1
    assert(cm.OnSpawnSucceeded(sChest, 0xB001, 5000 + kDelay + 250));
    assert(cm.Slots()[sChest].state == ContainerState::AliveRespawned);
    assert(cm.Slots()[sChest].respawnCount == 1);

    // Unlooted cloned chest unloads on frustum exit (after grace window) -> Ready immediately!
    assert(!cm.OnMissingFromGoDb(sChest, /*lastNodeInAnyFrustum=*/false, 5000 + kDelay + 3000, kDelay));
    assert(cm.Slots()[sChest].state == ContainerState::Ready);
    assert(!cm.NeedsOldDeleteBeforeSpawn(sChest));

    // Re-spawned chest is opened a second time -> NeedsOldDeleteBeforeSpawn is true (deletes clone 0xB002)
    assert(cm.OnSpawnSucceeded(sChest, 0xB002, 5000 + kDelay + 4000));
    assert(cm.MarkLooted(sChest, 5000 + kDelay + 10000, kDelay, 0xB002));
    assert(cm.NeedsOldDeleteBeforeSpawn(sChest));

    // 4. Breakable barrel does NOT need old delete before cloning
    c = cm.CollectSpawnCandidates(6000 + kDelay, [](uint32_t) { return true; }, [](const Pos&) { return false; }, 4);
    assert(c.size() == 1 && c[0] == sBarrel);
    assert(!cm.NeedsOldDeleteBeforeSpawn(sBarrel));
    assert(cm.OnSpawnSucceeded(sBarrel, 0xB010, 6000 + kDelay));
    assert(cm.GetStats().totalRespawns == 3);
}

static void TestShadowjumperArenaGateAndWakeLifecycle() {
    // 1. Template & node helpers (Regular / Veteran / Elite)
    assert(IsShadowjumperTemplate(ToLowerTrim("mmo_loa_dsx_shadow_bigboss")));
    assert(IsShadowjumperTemplate(ToLowerTrim("2W_mmo_loa_dsx_shadow_bigboss")));
    assert(IsShadowjumperTemplate(ToLowerTrim("3W_mmo_loa_dsx_shadow_bigboss")));
    assert(!IsShadowjumperTemplate(ToLowerTrim("mmo_loa_dsx_elemental_air")));

    assert(IsStaleShadowjumperDropTemplate("mmo_loa_st_stars"));
    assert(IsStaleShadowjumperDropTemplate("2W_mmo_loa_st_stars"));
    assert(IsStaleShadowjumperDropTemplate("3W_mmo_loa_st_stars"));
    assert(!IsStaleShadowjumperDropTemplate("st_ra_g_c_s_fin"));
    assert(!IsStaleShadowjumperDropTemplate(nullptr));

    // Byte-swapped in-memory SiegeGuids (matching DSLOA.exe memory representation of .gas hex literals)
    assert(SiegeGuidMem(0xFB29A2C7u) == 0xC7A229FBu);
    assert(SiegeGuidMem(0x553A0FB2u) == 0xB20F3A55u);
    assert(SiegeGuidMem(0x66FB9782u) == 0x8297FB66u);
    assert(SiegeGuidMem(0x23135DFBu) == 0xFB5D1323u);
    assert(SiegeGuidMem(0x33BB9AD9u) == 0xD99ABB33u);

    // Unswapped .gas literals must NOT match in-memory checks (regression guard for 1.5.61 bug)
    assert(!IsClockroomFloorNode(0xFB29A2C7u));
    assert(!IsClockroomFloorNode(0x553A0FB2u));
    assert(!IsClockroomFloorNode(0x66FB9782u));
    assert(!IsClockroomFloorNode(0x23135DFBu));

    assert(IsClockroomFloorNode(0xC7A229FBu));
    assert(IsClockroomFloorNode(0xB20F3A55u));
    assert(IsClockroomFloorNode(0x8297FB66u));
    assert(IsClockroomFloorNode(0xFB5D1323u));
    assert(!IsClockroomFloorNode(0xD99ABB33u));       // boss entry stair ramp, not lower floor
    assert(IsClockroomBossArenaNode(0xD99ABB33u));    // still part of arena for anchor & Staff cleanup
    assert(!IsClockroomBossArenaNode(SiegeGuidMem(0x9FE2E888u)));  // upper catwalk
    assert(!IsClockroomBossArenaNode(SiegeGuidMem(0xF081318Du)));  // upper catwalk
    assert(!IsClockroomBossArenaNode(SiegeGuidMem(0x00E4C470u)));  // upper catwalk
    assert(!IsClockroomBossArenaNode(SiegeGuidMem(0x2E8F489Du)));  // upper catwalk

    // 2. Shadowjumper first seen mid-chase on another floor quadrant or stair ramp -> anchored to canonical in-memory pos
    Manager mgr;
    const uint64_t kDelay = 1800000;
    Pos chasedPos{ 5.0f, 0.0f, 12.0f, 0x8297FB66u };
    Quat chasedOrient{ 0.0f, 1.0f, 0.0f, 0.0f };
    size_t sSj = mgr.TrackAlive(0xD001, 0x0B8000BBu, "mmo_loa_dsx_shadow_bigboss", true, chasedPos, chasedOrient, 1000);
    assert(sSj == 0);
    assert(mgr.Slots()[sSj].homePos.node == 0xC7A229FBu);
    assert(mgr.Slots()[sSj].homePos.x < -8.0f && mgr.Slots()[sSj].homePos.x > -8.5f);
    assert(mgr.Slots()[sSj].lastSeenNode == 0x8297FB66u);

    // 3. Killed -> Ready after 30 min -> blocked while players are on upper catwalk OR top of stair ramp!
    assert(mgr.MarkDead(sSj, 5000, kDelay, kDelay));
    std::vector<uint32_t> playerNodes = {
        SiegeGuidMem(0x9FE2E888u),
        SiegeGuidMem(0xF081318Du),
        SiegeGuidMem(0x33BB9AD9u),  // stair ramp — must NOT spawn Shadowjumper while clearing catwalk!
    };
    auto gate = [&](const Slot& s) {
        if (IsShadowjumperTemplate(s.templateLower) && IsClockroomFloorNode(s.homePos.node)) {
            return AnyPlayerOnClockroomFloor(playerNodes);
        }
        return true;
    };
    auto c = mgr.CollectSpawnCandidates(5000 + kDelay, [](uint32_t) { return true; }, [](const Pos&) { return false; }, 4, gate);
    assert(c.empty());
    assert(mgr.Slots()[sSj].state == SlotState::Ready);

    // 4. Player steps onto lower floor quadrant (0x66FB9782 -> mem 0x8297FB66) -> Shadowjumper immediately eligible!
    playerNodes.push_back(SiegeGuidMem(0x66FB9782u));
    c = mgr.CollectSpawnCandidates(5000 + kDelay + 250, [](uint32_t) { return true; }, [](const Pos&) { return false; }, 4, gate);
    assert(c.size() == 1 && c[0] == sSj);

    // 5. OnSpawnSucceeded arms needsWakeCheck; ClearWakeCheck / MarkDead clear it cleanly
    assert(mgr.OnSpawnSucceeded(sSj, 0xD002, 5000 + kDelay + 250));
    assert(mgr.Slots()[sSj].needsWakeCheck);
    assert(!mgr.Slots()[sSj].wokeStartupReveal);
    assert(mgr.Slots()[sSj].wakeFixCount == 0);
    mgr.MarkWokeStartupReveal(sSj);
    assert(mgr.Slots()[sSj].wokeStartupReveal);
    assert(mgr.Slots()[sSj].wakeFixCount == 1);
    mgr.ClearWakeCheck(sSj);
    assert(!mgr.Slots()[sSj].needsWakeCheck);

    // 6. Continuous startup-reveal wake decision (Air Elemental frustum re-entry bug vs legit boss/spell phases)
    // Healthy alive monster -> no fix needed in either window
    assert(!ShouldFixStartupReveal(true,  0, false, true, true, false, 2, true, true));
    assert(!ShouldFixStartupReveal(false, 0, false, true, true, false, 2, true, true));
    // mind+0x15 bit0 pending startup re-entry flag -> ALWAYS triggers fix even after initial window!
    assert(ShouldFixStartupReveal(false, 0, true, true, true, false, 2, true, true));
    // JAT_STARTUP == 29 -> ALWAYS triggers fix even after initial window!
    assert(ShouldFixStartupReveal(false, 29, false, true, true, false, 2, true, true));
    // Stuck untargetable Air Elemental (jat=0, sel=0, inv=1, atk=0/0) after initial window -> triggers fix!
    assert(ShouldFixStartupReveal(false, 0, false, true, false, true, 2, false, false));
    // Legit Shadowjumper heal shield (sel=1, inv=1, mayBeAtk=0) after initial window -> must NOT interfere!
    assert(!ShouldFixStartupReveal(false, 0, false, true, true, true, 2, true, false));
    // Legit Water Elemental submerge / Freeze spell (vis=0, sel=1, mayBeAtk=0) after initial window -> must NOT interfere!
    assert(!ShouldFixStartupReveal(false, 0, false, false, true, false, 2, true, false));
}

int main() {
    TestTemplateClassification();
    TestStaticMonsterLifecycleAndProximity();
    TestFrustumUnloadVsGibbing();
    TestBossTimerAndUnloadedLazyRespawn();
    TestRepeatingGeneratorAdoptionAndCaps();
    TestRateLimitAndFailureBackoff();
    TestContainerLifecycleAndDeleteBeforeClone();
    TestShadowjumperArenaGateAndWakeLifecycle();
    std::printf("respawn_test: ALL PASS\n");
    return 0;
}
