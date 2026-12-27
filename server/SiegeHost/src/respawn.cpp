// respawn.cpp — 1.5.57: Server-side monster and container/chest respawn timer between world resets.
//
// Monsters: tracks both static map-placed (scid != 0) and generator-spawned (scid == 0) evil actors
// on the dedicated server, remembers each monster's initial home SiegePos + orientation, and clones
// a fresh replacement via GoDb::SCloneGo once its timer expires (default 30 min for all monsters) —
// only when at least one real player's world frustum covers the home terrain node AND no alive real
// player hero is within MinPlayerDistance.
//
// Containers & Chests: tracks static map-placed breakable containers (barrels, crates, urns, vases,
// pots) and usable containers (chests, sarcophagi, weapon racks, Great Clock chests). When broken or
// opened (Go::IsUsable flips true -> false), waits ContainerSeconds (default 30 min), cleanly deletes
// the old opened chest + static SCID one tick beforehand (zero overlap/Z-fighting), and clones a
// fresh closed/intact replacement with fresh loot at the exact original position and orientation.
//
// Strictly excludes:
//   - Human players, pack mules, and non-computer actors (Player+0x14 != 2)
//   - Friendly/neutral actors and shops (alignment != AA_EVIL, Go::HasStore)
//   - Player- and enemy-summoned creatures (GoActor::HasGenericState("summoned"))
//   - Charmed actors (GoActor::HasGenericState("charmed"))
//   - Invincible/script-dummy actors (GoAspect::GetIsInvincible, maxLife <= 0)
//   - Dark generator props (e.g. mmo_loa_dsx_darkgenerator_clockroom)
//   - Scripted quest toggle chests (*use_toggle*) and any template in [Respawn] ExcludeTemplates
//   - Any inventory/ground item with GoGui or a parent Go (backpacks, spellbooks, shared stash, loot)
//
// Completely dormant on clients (Role::Client / Role::None).

#include "respawn.h"
#include "respawn_logic.h"
#include "siegehost.h"
#include "engine.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

static constexpr DWORD  kScanIntervalMs    = 250;
static constexpr DWORD  kStartupSettleMs   = 3000;
static constexpr size_t kMaxSpawnsPerTick  = 4;
static constexpr int    kAlignEvil         = 2;   // eActorAlignment: 0=AA_GOOD, 1=AA_NEUTRAL, 2=AA_EVIL
static constexpr int    kLifeAliveConsc    = 1;   // eLifeState: 1=LS_ALIVE_CONSCIOUS

// ---- Verified DSLOA.exe v1.50 engine bindings ----
const auto Go_IsActor                  = (bool(__thiscall*)(void* go))0x00539442;
const auto Go_IsBreakable              = (bool(__thiscall*)(void* go))0x005394AA;
const auto Go_IsContainer              = (bool(__thiscall*)(void* go))0x0053952E;
const auto Go_IsUsable                 = (bool(__thiscall*)(void* go))0x005397C4;
const auto Go_HasStore                 = (bool(__thiscall*)(void* go))0x0047C280;
const auto Go_GetLifeState             = (int(__thiscall*)(void* go))0x00539405;
const auto Go_TemplateName             = (const char*(__thiscall*)(void* go))0x005390A3;
const auto Go_GetScid                  = (uint32_t(__thiscall*)(void* go))0x00470BA3;

const auto GoActor_GetAlignment        = (int(__thiscall*)(void* actor))0x005E4E72;
const auto GoActor_HasGenericState     = (bool(__thiscall*)(void* actor, const char* name))0x005BD57A;

const auto GoAspect_GetIsInvincible    = (bool(__thiscall*)(void* aspect))0x00471131;
const auto GoAspect_GetIsSelectable    = (bool(__thiscall*)(void* aspect))0x0047113B;

const auto GoCommon_GetMembership      = (const void*(__thiscall*)(void* common))0x00498AAA;
const auto Membership_Contains         = (bool(__thiscall*)(const void* mem, const eng::gpstring* s))0x0053F60D;

const auto GoPlacement_GetPosition     = (const respawn::Pos*(__thiscall*)(void* placement))0x00540DFE;
const auto GoPlacement_GetOrientation  = (const respawn::Quat*(__thiscall*)(void* placement))0x00540E19;

const auto GoDb_FindGo                 = (void*(__thiscall*)(void* godb, DWORD goid))0x00550A6B;
const auto GoDb_SCloneGo               = (uint32_t(__thiscall*)(void* godb, const void* req, const char* tmpl))0x0054A356;
const auto GoDb_SMarkForDeletionScid   = (void(__thiscall*)(void* godb, uint32_t scid))0x00471520;
const auto GoDb_SMarkForDeletionGoid   = (void(__thiscall*)(void* godb, uint32_t goid))0x00471532;

const auto MakeCloneReq                = (void*(__cdecl*)())0x005459B2;
const auto CloneReq_SetStartingPos     = (void(__thiscall*)(void* req, const void* pos))0x00544F77;
const auto CloneReq_SetStartingOrient  = (void(__thiscall*)(void* req, const void* quat))0x0047BC53;
const auto CloneReq_SetSnapToTerrain   = (void(__thiscall*)(void* req, bool snap))0x0047BC75;
const auto CloneReq_SetFadeIn          = (void(__thiscall*)(void* req, bool fadeIn))0x0047BC8C;
const auto CloneReq_SetForcePosition   = (void(__thiscall*)(void* req, bool force))0x0047BCA3;
const auto CloneReq_SetForceClient     = (void(__thiscall*)(void* req, bool allowed))0x0047BCD1;

const auto SiegeEngine_NodeLookup      = (void*(__thiscall*)(void* engine, const uint32_t* nodeGuid))0x006711C9;
const auto NodeGuid_IsInAnyFrustum     = (bool(__thiscall*)(const uint32_t* nodeGuid))0x006841F3;
const auto AIQuery_IsInRange           = (bool(__thiscall*)(void* aiq, const respawn::Pos* a, const respawn::Pos* b, float range))0x005EADB7;
const auto Player_GetParty             = (void*(__thiscall*)(void* pl))0x0056C31A;

bool MemReadable(const void* ptr, size_t len) {
    if (!ptr || (uintptr_t)ptr < 0x10000) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(ptr, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD ok = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                     PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & ok)) return false;
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    return (const BYTE*)ptr + len <= (const BYTE*)mbi.BaseAddress + mbi.RegionSize;
}

uint64_t MonotonicNowMs() {
    static bool     s_init = false;
    static DWORD    s_last = 0;
    static uint64_t s_mono = 0;
    DWORD cur = GetTickCount();
    if (!s_init) {
        s_init = true;
        s_last = cur;
        return 0;
    }
    s_mono += (uint32_t)(cur - s_last);
    s_last = cur;
    return s_mono;
}

bool IsWorldInGame() {
    void* wsObj = *(void**)0x007ACF44;
    if (!MemReadable(wsObj, 0x24)) return false;
    int ws = *(const int*)((const BYTE*)wsObj + 0x20);
    return ws == eng::WS_MP_INGAME || ws == eng::WS_MP_INGAME_JIP;
}

// ---- Module state ----
bool                            g_inited            = false;
bool                            g_enabled           = false;
bool                            g_containersEnabled = false;
bool                            g_diag              = false;
uint64_t                        g_normalDelayMs     = 1800000ULL;
uint64_t                        g_bossDelayMs       = 1800000ULL;
uint64_t                        g_containerDelayMs  = 1800000ULL;
float                           g_minPlayerDist     = 22.0f;
std::unordered_set<std::string> g_bossTemplates;
std::unordered_set<std::string> g_excludeTemplates;
wchar_t                         g_hostNameW[64]     = L"ServerHost";

respawn::Manager                g_mgr;
respawn::ContainerManager       g_containerMgr;
uint64_t                        g_inGameSinceMs     = 0;
uint64_t                        g_lastTickMs        = 0;
uint64_t                        g_lastSummaryMs     = 0;
bool                            g_wasInGame         = false;

struct LivePlayerSnap {
    DWORD                     frustumMask = 0;
    std::vector<respawn::Pos> aliveMemberPositions;
};

void AppendAlivePos(void* go, std::vector<respawn::Pos>& outPositions) {
    if (!go || !MemReadable(go, 0x98)) return;
    if ((*((const BYTE*)go + 0x96) & 8) != 0) return;
    if (Go_GetLifeState(go) != kLifeAliveConsc) return;
    void* place = *(void**)((BYTE*)go + 0x40);
    if (!place || !MemReadable(place, 0x34)) return;
    const respawn::Pos* hp = GoPlacement_GetPosition(place);
    if (hp && MemReadable(hp, sizeof(respawn::Pos)) && hp->node != 0) {
        outPositions.push_back(*hp);
    }
}

void CollectRealPlayers(std::vector<LivePlayerSnap>& out, DWORD& outCombinedFrustumMask) {
    out.clear();
    outCombinedFrustumMask = 0;
    void* srv = *(void**)0x007ACF70;
    if (!srv || !MemReadable(srv, 0x10)) return;
    void** b = *(void***)((BYTE*)srv + 0x04);
    void** e = *(void***)((BYTE*)srv + 0x08);
    if (!b || !e || e < b || (e - b) > 64) return;

    void* godb = *(void**)0x007ACF4C;
    uint32_t invalidGoid = *(uint32_t*)0x007ADC88;

    for (void** it = b; it < e; ++it) {
        void* pl = *it;
        if (!pl || !MemReadable(pl, 0xB8)) continue;
        if (!eng::Player_IsValid(pl)) continue;
        if (*(const int*)((const BYTE*)pl + 0x14) != 1) continue;  // human players only

        const wchar_t* wn = *(const wchar_t* const*)((const BYTE*)pl + 0x58);
        if (!wn || !MemReadable(wn, sizeof(wchar_t)) || !*wn) continue;
        if (_wcsicmp(wn, g_hostNameW) == 0) continue;  // skip ServerHost

        LivePlayerSnap snap;
        snap.frustumMask = *(const DWORD*)((const BYTE*)pl + 0x18);
        outCombinedFrustumMask |= snap.frustumMask;

        // Check party members (hero + pack mules/companions) AND direct Player+0x60 hero fallback.
        bool addedAny = false;
        void* party = Player_GetParty(pl);
        if (party && MemReadable(party, 0x94)) {
            void** cb = *(void***)((BYTE*)party + 0x88);
            void** ce = *(void***)((BYTE*)party + 0x8C);
            if (cb && ce && ce > cb && (ce - cb) <= 16 && MemReadable(cb, (size_t)((ce - cb) * sizeof(void*)))) {
                for (void** m = cb; m < ce; ++m) {
                    size_t prev = snap.aliveMemberPositions.size();
                    AppendAlivePos(*m, snap.aliveMemberPositions);
                    if (snap.aliveMemberPositions.size() > prev) addedAny = true;
                }
            }
        }
        if (!addedAny && godb && MemReadable(godb, 0x40)) {
            uint32_t heroGoid = *(const uint32_t*)((const BYTE*)pl + 0x60);
            if (heroGoid && heroGoid != invalidGoid) {
                AppendAlivePos(GoDb_FindGo(godb, heroGoid), snap.aliveMemberPositions);
            }
        }
        out.push_back(std::move(snap));
    }
}

bool IsNodeLoadedForRealPlayers(uint32_t nodeGuid, DWORD realPlayersFrustumMask) {
    if (!nodeGuid || !realPlayersFrustumMask) return false;
    void* se = *(void**)0x007ACF80;
    if (!se || !MemReadable(se, 0x40)) return false;
    void* node = SiegeEngine_NodeLookup(se, &nodeGuid);
    if (!node || !MemReadable(node, 0x10C)) return false;
    DWORD nodeMask = *(const DWORD*)((const BYTE*)node + 0x108);
    return (nodeMask & realPlayersFrustumMask) != 0;
}

bool IsNodeInAnyWorldFrustum(uint32_t nodeGuid) {
    if (!nodeGuid) return false;
    return NodeGuid_IsInAnyFrustum(&nodeGuid);
}

bool IsAnyRealPlayerTooClose(const respawn::Pos& targetPos,
                             const std::vector<LivePlayerSnap>& players,
                             float minDist) {
    if (minDist <= 0.0f) return false;
    void* aiq = *(void**)0x007AD268;
    if (!aiq || !MemReadable(aiq, 0x10)) return false;
    for (const auto& p : players) {
        for (const auto& mp : p.aliveMemberPositions) {
            if (AIQuery_IsInRange(aiq, &targetPos, &mp, minDist)) {
                return true;
            }
        }
    }
    return false;
}

bool HasImmuneControl(void* go) {
    void* common = *(void**)((BYTE*)go + 0x10);
    if (!common || !MemReadable(common, 0x40)) return false;
    const void* mem = GoCommon_GetMembership(common);
    if (!mem || !MemReadable(mem, 0x10)) return false;
    eng::GpStr key("immune_control");
    return Membership_Contains(mem, &key.s);
}

// Lock-safe single-pass snapshot of currently loaded computer-controlled actor GOIDs and
// world-placed container/chest GOIDs from GoDb+0xBC.
void SnapshotLoadedWorldGoids(void* godb,
                              std::vector<uint32_t>& outActorGoids,
                              std::vector<uint32_t>& outContainerGoids) {
    outActorGoids.clear();
    outContainerGoids.clear();
    if (!godb || !MemReadable(godb, 0x100)) return;

    auto readLock   = (void(__thiscall*)(void*))(*(void**)0x007AC398);
    auto readUnlock = (void(__thiscall*)(void*))(*(void**)0x007AC394);
    if (!readLock || !readUnlock) return;

    void* rwLock = (BYTE*)godb + 0xF0;
    readLock(rwLock);
    BYTE* begin = *(BYTE**)((BYTE*)godb + 0xCC);
    BYTE* end   = *(BYTE**)((BYTE*)godb + 0xD0);
    if (begin && end > begin) {
        size_t bytes = (size_t)(end - begin);
        if (bytes % 0x1Cu == 0 && bytes <= 0x1Cu * 65536u && MemReadable(begin, bytes)) {
            for (BYTE* cur = begin; cur < end; cur += 0x1Cu) {
                DWORD magic = *(const DWORD*)(cur + 0x10);
                if (!magic) continue;
                void* go = *(void* const*)(cur + 0x00);
                if (!go || !MemReadable(go, 0x9C)) continue;
                if ((*((const BYTE*)go + 0x96) & 8) != 0) continue;  // marked for deletion
                uint32_t goid = *(const uint32_t*)((const BYTE*)go + 0x4C);
                if (!goid || goid == respawn::kInvalidGoid || (goid & 0xC0000000u) != 0) continue;
                void* owner = *(void* const*)((const BYTE*)go + 0x78);
                if (!owner || !MemReadable(owner, 0x18)) continue;
                if (*(const int*)((const BYTE*)owner + 0x14) != 2) continue;  // computer/world-owned only

                if (*(void* const*)go != nullptr) {
                    // Actor
                    outActorGoids.push_back(goid);
                } else if (g_containersEnabled &&
                           *(void* const*)((const BYTE*)go + 0x2C) != nullptr &&  // HasInventory
                           *(void* const*)((const BYTE*)go + 0x28) == nullptr &&  // !HasGui (rules out items/backpacks/spellbooks)
                           *(void* const*)((const BYTE*)go + 0x6C) == nullptr) {  // GetParent() == nullptr (world-placed)
                    outContainerGoids.push_back(goid);
                }
            }
        }
    }
    readUnlock(rwLock);
}

void InspectAndTrackActors(void* godb, const std::vector<uint32_t>& actorGoids, uint64_t nowMs) {
    for (uint32_t goid : actorGoids) {
        void* go = GoDb_FindGo(godb, goid);
        if (!go || !MemReadable(go, 0x9C)) continue;
        if ((*((const BYTE*)go + 0x96) & 8) != 0) continue;
        if (!Go_IsActor(go)) continue;
        if (Go_GetLifeState(go) != kLifeAliveConsc) continue;

        void* actor = *(void**)go;
        if (!actor || !MemReadable(actor, 0x58)) continue;

        // Fast path: already tracked by liveGoid -> just keep lastSeenNode fresh.
        size_t existingIdx = g_mgr.FindByGoid(goid);
        if (existingIdx != respawn::kNoSlot) {
            void* place = *(void**)((BYTE*)go + 0x40);
            if (place && MemReadable(place, 0x34)) {
                const respawn::Pos* p = GoPlacement_GetPosition(place);
                if (p && MemReadable(p, sizeof(respawn::Pos)) && p->node != 0) {
                    g_mgr.UpdateLastSeenNode(existingIdx, p->node);
                }
            }
            continue;
        }

        // Eligibility checks for newly discovered alive computer-controlled actors:
        if (Go_HasStore(go)) continue;
        if (GoActor_GetAlignment(actor) != kAlignEvil) continue;
        if (GoActor_HasGenericState(actor, "summoned")) continue;
        if (GoActor_HasGenericState(actor, "charmed")) continue;

        void* aspect = *(void**)((BYTE*)go + 0x04);
        if (!aspect || !MemReadable(aspect, 0xB8)) continue;
        if (GoAspect_GetIsInvincible(aspect)) continue;
        float maxLife = *(const float*)((const BYTE*)aspect + 0xAC);
        if (!(maxLife > 0.0f)) continue;

        const char* tpl = Go_TemplateName(go);
        if (!tpl || !MemReadable(tpl, 1) || !*tpl) continue;

        bool immuneCtrl = HasImmuneControl(go);
        respawn::Category cat = respawn::ClassifyMonster(tpl, immuneCtrl, g_bossTemplates, g_excludeTemplates);
        if (cat == respawn::Category::Exclude) continue;

        void* place = *(void**)((BYTE*)go + 0x40);
        if (!place || !MemReadable(place, 0x34)) continue;
        const respawn::Pos* pos = GoPlacement_GetPosition(place);
        if (!pos || !MemReadable(pos, sizeof(respawn::Pos)) || pos->node == 0) continue;
        const respawn::Quat* orientPtr = GoPlacement_GetOrientation(place);
        respawn::Quat orient = (orientPtr && MemReadable(orientPtr, sizeof(respawn::Quat)))
                                   ? *orientPtr
                                   : respawn::Quat{};

        uint32_t scid = Go_GetScid(go);
        size_t before = g_mgr.Slots().size();
        size_t idx = g_mgr.TrackAlive(goid, scid, tpl, cat == respawn::Category::Boss, *pos, orient, nowMs);
        if (g_diag && idx != respawn::kNoSlot && g_mgr.Slots().size() > before) {
            Log("RESPAWN-TRACK: slot=%u '%s' %s scid=0x%08lX goid=0x%08lX home=(%.2f,%.2f,%.2f @0x%08lX)",
                (unsigned)idx, tpl, (cat == respawn::Category::Boss) ? "BOSS" : "normal",
                (unsigned long)scid, (unsigned long)goid, pos->x, pos->y, pos->z, (unsigned long)pos->node);
        }
    }
}

void InspectAndTrackContainers(void* godb, const std::vector<uint32_t>& containerGoids, uint64_t nowMs) {
    for (uint32_t goid : containerGoids) {
        if (g_containerMgr.FindByGoid(goid) != respawn::kNoSlot) continue;

        void* go = GoDb_FindGo(godb, goid);
        if (!go || !MemReadable(go, 0x9C)) continue;
        if ((*((const BYTE*)go + 0x96) & 8) != 0) continue;
        if (Go_IsActor(go)) continue;
        if (*(void* const*)((const BYTE*)go + 0x2C) == nullptr) continue;  // HasInventory
        if (*(void* const*)((const BYTE*)go + 0x28) != nullptr) continue;  // !HasGui
        if (*(void* const*)((const BYTE*)go + 0x6C) != nullptr) continue;  // !HasParent
        if (Go_HasStore(go)) continue;

        uint32_t scid = Go_GetScid(go);

        // If DS1 reloaded an already-opened static chest (is_usable==false via ScidBit 0 -> Go_IsContainer==false)
        // before its respawn timer fired, record its reloaded GOID so we delete it cleanly on respawn.
        size_t existingByScid = respawn::IsStaticMapScid(scid) ? g_containerMgr.FindByScid(scid) : respawn::kNoSlot;
        if (existingByScid != respawn::kNoSlot) {
            const auto& slot = g_containerMgr.Slots()[existingByScid];
            if (slot.state == respawn::ContainerState::Pending || slot.state == respawn::ContainerState::Ready) {
                if (slot.kind == respawn::ContainerKind::Usable && !Go_IsUsable(go)) {
                    g_containerMgr.TrackOpenedReloaded(goid, scid);
                }
                continue;
            }
        }

        if (!respawn::IsStaticMapScid(scid)) continue;
        if (!Go_IsContainer(go)) continue;

        void* aspect = *(void**)((BYTE*)go + 0x04);
        if (!aspect || !MemReadable(aspect, 0x44)) continue;
        if (!GoAspect_GetIsSelectable(aspect)) continue;  // excludes all decorative town props

        bool usable    = Go_IsUsable(go);
        bool breakable = Go_IsBreakable(go);
        if (!usable && !breakable) continue;
        if (!usable) {
            // Breakable containers (barrels/crates/urns) have life_state == LS_ALIVE_CONSCIOUS (1)
            // and is_invincible == false when intact. Usable chests have life_state == LS_IGNORE (0)
            // and may have is_invincible == true, so we check is_usable && is_selectable instead.
            if (GoAspect_GetIsInvincible(aspect)) continue;
            if (Go_GetLifeState(go) != kLifeAliveConsc) continue;
        }

        const char* tpl = Go_TemplateName(go);
        if (!tpl || !MemReadable(tpl, 1) || !*tpl) continue;
        if (!respawn::ClassifyContainer(tpl, g_excludeTemplates)) continue;

        void* place = *(void**)((BYTE*)go + 0x40);
        if (!place || !MemReadable(place, 0x34)) continue;
        const respawn::Pos* pos = GoPlacement_GetPosition(place);
        if (!pos || !MemReadable(pos, sizeof(respawn::Pos)) || pos->node == 0) continue;
        const respawn::Quat* orientPtr = GoPlacement_GetOrientation(place);
        respawn::Quat orient = (orientPtr && MemReadable(orientPtr, sizeof(respawn::Quat)))
                                   ? *orientPtr
                                   : respawn::Quat{};

        respawn::ContainerKind kind = usable ? respawn::ContainerKind::Usable : respawn::ContainerKind::Breakable;
        size_t before = g_containerMgr.Slots().size();
        size_t idx = g_containerMgr.TrackIntact(goid, scid, tpl, kind, *pos, orient, nowMs);
        if (g_diag && idx != respawn::kNoSlot && g_containerMgr.Slots().size() > before) {
            Log("RESPAWN-CTR-TRACK: slot=%u '%s' (%s) scid=0x%08lX goid=0x%08lX home=(%.2f,%.2f,%.2f @0x%08lX)",
                (unsigned)idx, tpl, usable ? "chest/usable" : "breakable",
                (unsigned long)scid, (unsigned long)goid, pos->x, pos->y, pos->z, (unsigned long)pos->node);
        }
    }
}

void UpdateTrackedDeaths(void* godb, uint64_t nowMs) {
    const size_t n = g_mgr.Slots().size();
    for (size_t i = 0; i < n; ++i) {
        const respawn::Slot& s = g_mgr.Slots()[i];
        if (s.state != respawn::SlotState::AliveOriginal &&
            s.state != respawn::SlotState::AliveRespawned) {
            continue;
        }
        if (s.liveGoid == 0) continue;

        void* go = GoDb_FindGo(godb, s.liveGoid);
        if (!go || !MemReadable(go, 0x9C)) {
            bool nodeLoaded = IsNodeInAnyWorldFrustum(s.lastSeenNode);
            uint32_t oldGoid = s.liveGoid;
            respawn::SlotState prevState = s.state;
            g_mgr.OnMissingFromGoDb(i, nodeLoaded, nowMs, g_normalDelayMs, g_bossDelayMs);
            const auto& cur = g_mgr.Slots()[i];
            if (cur.state == respawn::SlotState::Pending && prevState != respawn::SlotState::Pending) {
                Log("Respawn: died (removed) slot=%u '%s' (%s, scid=0x%08lX, goid=0x%08lX) -> respawn in %lus",
                    (unsigned)i, cur.templateName.c_str(), cur.isBoss ? "BOSS" : "normal",
                    (unsigned long)cur.scid, (unsigned long)oldGoid,
                    (unsigned long)((cur.isBoss ? g_bossDelayMs : g_normalDelayMs) / 1000ULL));
            } else if (g_diag && cur.state != prevState) {
                Log("RESPAWN-MISSING: slot=%u '%s' oldGoid=0x%08lX lastNode=0x%08lX loaded=%d -> state=%u",
                    (unsigned)i, cur.templateName.c_str(), (unsigned long)oldGoid,
                    (unsigned long)cur.lastSeenNode, nodeLoaded ? 1 : 0, (unsigned)cur.state);
            }
            continue;
        }

        if ((*((const BYTE*)go + 0x96) & 8) != 0 || Go_GetLifeState(go) != kLifeAliveConsc) {
            uint32_t deadGoid = s.liveGoid;
            if (g_mgr.MarkDead(i, nowMs, g_normalDelayMs, g_bossDelayMs)) {
                const auto& cur = g_mgr.Slots()[i];
                Log("Respawn: died slot=%u '%s' (%s, scid=0x%08lX, goid=0x%08lX) -> respawn in %lus",
                    (unsigned)i, cur.templateName.c_str(), cur.isBoss ? "BOSS" : "normal",
                    (unsigned long)cur.scid, (unsigned long)deadGoid,
                    (unsigned long)((cur.isBoss ? g_bossDelayMs : g_normalDelayMs) / 1000ULL));
            }
        }
    }
}

void UpdateTrackedContainers(void* godb, uint64_t nowMs) {
    if (!g_containersEnabled) return;

    g_containerMgr.UpdateDeletingOld(nowMs, [godb](uint32_t goid) {
        return GoDb_FindGo(godb, goid) == nullptr;
    });

    const size_t n = g_containerMgr.Slots().size();
    for (size_t i = 0; i < n; ++i) {
        const respawn::ContainerSlot& s = g_containerMgr.Slots()[i];
        if (s.state != respawn::ContainerState::AliveOriginal &&
            s.state != respawn::ContainerState::AliveRespawned) {
            continue;
        }
        if (s.liveGoid == 0) continue;

        void* go = GoDb_FindGo(godb, s.liveGoid);
        if (!go || !MemReadable(go, 0x9C)) {
            bool nodeLoaded = IsNodeInAnyWorldFrustum(s.lastSeenNode);
            uint32_t oldGoid = s.liveGoid;
            if (g_containerMgr.OnMissingFromGoDb(i, nodeLoaded, nowMs, g_containerDelayMs)) {
                const auto& cur = g_containerMgr.Slots()[i];
                Log("Respawn: container broken/removed slot=%u '%s' (scid=0x%08lX, goid=0x%08lX) -> respawn in %lus",
                    (unsigned)i, cur.templateName.c_str(),
                    (unsigned long)cur.scid, (unsigned long)oldGoid,
                    (unsigned long)(g_containerDelayMs / 1000ULL));
            }
            continue;
        }

        if (s.kind == respawn::ContainerKind::Usable) {
            // Usable chests have life_state == LS_IGNORE (0) both closed and opened; they
            // transition is_usable true -> false (via base_chest.skrit Finished$) when looted.
            if ((*((const BYTE*)go + 0x96) & 8) != 0) {
                uint32_t openedGoid = s.liveGoid;
                if (g_containerMgr.MarkLooted(i, nowMs, g_containerDelayMs, 0)) {
                    const auto& cur = g_containerMgr.Slots()[i];
                    Log("Respawn: chest/container removed slot=%u '%s' (scid=0x%08lX, goid=0x%08lX) -> respawn in %lus",
                        (unsigned)i, cur.templateName.c_str(),
                        (unsigned long)cur.scid, (unsigned long)openedGoid,
                        (unsigned long)(g_containerDelayMs / 1000ULL));
                }
            } else if (!Go_IsUsable(go)) {
                uint32_t openedGoid = s.liveGoid;
                if (g_containerMgr.MarkLooted(i, nowMs, g_containerDelayMs, openedGoid)) {
                    const auto& cur = g_containerMgr.Slots()[i];
                    Log("Respawn: chest/container opened slot=%u '%s' (scid=0x%08lX, goid=0x%08lX) -> respawn in %lus",
                        (unsigned)i, cur.templateName.c_str(),
                        (unsigned long)cur.scid, (unsigned long)openedGoid,
                        (unsigned long)(g_containerDelayMs / 1000ULL));
                }
            }
            continue;
        }

        // Breakable containers (barrels/crates/urns): LS_ALIVE_CONSCIOUS (1) while intact.
        if ((*((const BYTE*)go + 0x96) & 8) != 0 || Go_GetLifeState(go) != kLifeAliveConsc) {
            uint32_t brokenGoid = s.liveGoid;
            if (g_containerMgr.MarkLooted(i, nowMs, g_containerDelayMs, 0)) {
                const auto& cur = g_containerMgr.Slots()[i];
                Log("Respawn: container broken slot=%u '%s' (scid=0x%08lX, goid=0x%08lX) -> respawn in %lus",
                    (unsigned)i, cur.templateName.c_str(),
                    (unsigned long)cur.scid, (unsigned long)brokenGoid,
                    (unsigned long)(g_containerDelayMs / 1000ULL));
            }
        }
    }
}

void ProcessDueRespawns(void* godb, uint64_t nowMs) {
    static std::vector<LivePlayerSnap> s_players;
    DWORD realFrustumMask = 0;
    CollectRealPlayers(s_players, realFrustumMask);

    uint32_t invalidGoid = *(uint32_t*)0x007ADC88;

    // 1. Due monster respawns
    auto candidates = g_mgr.CollectSpawnCandidates(
        nowMs,
        [realFrustumMask](uint32_t node) { return IsNodeLoadedForRealPlayers(node, realFrustumMask); },
        [&](const respawn::Pos& pos) { return IsAnyRealPlayerTooClose(pos, s_players, g_minPlayerDist); },
        kMaxSpawnsPerTick);

    for (size_t idx : candidates) {
        const respawn::Slot& s = g_mgr.Slots()[idx];
        void* req = MakeCloneReq();
        if (!req) {
            g_mgr.OnSpawnFailed(idx, nowMs);
            continue;
        }
        CloneReq_SetStartingPos(req, &s.homePos);
        CloneReq_SetStartingOrient(req, &s.homeOrient);
        CloneReq_SetSnapToTerrain(req, true);
        CloneReq_SetFadeIn(req, true);
        CloneReq_SetForceClient(req, true);

        uint32_t newGoid = GoDb_SCloneGo(godb, req, s.templateName.c_str());
        if (newGoid && newGoid != invalidGoid && newGoid != respawn::kInvalidGoid) {
            g_mgr.OnSpawnSucceeded(idx, newGoid, nowMs);
            const auto& cur = g_mgr.Slots()[idx];
            Log("Respawn: spawned slot=%u '%s' (%s, scid=0x%08lX) -> goid=0x%08lX at (%.2f,%.2f,%.2f @0x%08lX) [respawn #%lu]",
                (unsigned)idx, cur.templateName.c_str(), cur.isBoss ? "BOSS" : "normal",
                (unsigned long)cur.scid, (unsigned long)newGoid,
                cur.homePos.x, cur.homePos.y, cur.homePos.z, (unsigned long)cur.homePos.node,
                (unsigned long)cur.respawnCount);
        } else {
            g_mgr.OnSpawnFailed(idx, nowMs);
            Log("Respawn: SCloneGo FAILED for slot=%u '%s' at node 0x%08lX (will retry in 5s)",
                (unsigned)idx, s.templateName.c_str(), (unsigned long)s.homePos.node);
        }
    }

    // 2. Due container & chest respawns
    if (!g_containersEnabled) return;
    auto cCandidates = g_containerMgr.CollectSpawnCandidates(
        nowMs,
        [realFrustumMask](uint32_t node) { return IsNodeLoadedForRealPlayers(node, realFrustumMask); },
        [&](const respawn::Pos& pos) { return IsAnyRealPlayerTooClose(pos, s_players, g_minPlayerDist); },
        kMaxSpawnsPerTick);

    for (size_t idx : cCandidates) {
        const respawn::ContainerSlot& s = g_containerMgr.Slots()[idx];
        if (g_containerMgr.NeedsOldDeleteBeforeSpawn(idx)) {
            bool scidDeletedNow = false;
            if (s.scid != 0 && !s.staticScidDeleted) {
                GoDb_SMarkForDeletionScid(godb, s.scid);
                scidDeletedNow = true;
                if (s.openedGoid != 0) {
                    void* og = GoDb_FindGo(godb, s.openedGoid);
                    if (og && MemReadable(og, 0x98) && (*((const BYTE*)og + 0x96) & 8) == 0) {
                        GoDb_SMarkForDeletionGoid(godb, s.openedGoid);
                    }
                }
            } else if (s.openedGoid != 0) {
                if (GoDb_FindGo(godb, s.openedGoid) != nullptr) {
                    GoDb_SMarkForDeletionGoid(godb, s.openedGoid);
                }
            }
            g_containerMgr.MarkDeletingOld(idx, nowMs, scidDeletedNow);
            if (g_diag) {
                Log("RESPAWN-CTR-DEL: slot=%u '%s' deleted old opened chest (scid=0x%08lX, openedGoid=0x%08lX, scidDel=%d)",
                    (unsigned)idx, s.templateName.c_str(), (unsigned long)s.scid,
                    (unsigned long)s.openedGoid, scidDeletedNow ? 1 : 0);
            }
            continue;
        }

        void* req = MakeCloneReq();
        if (!req) {
            g_containerMgr.OnSpawnFailed(idx, nowMs);
            continue;
        }
        CloneReq_SetStartingPos(req, &s.homePos);
        CloneReq_SetStartingOrient(req, &s.homeOrient);
        CloneReq_SetSnapToTerrain(req, false);  // preserve exact table/ledge/stack height
        CloneReq_SetForcePosition(req, true);   // preserve exact placement next to walls
        CloneReq_SetFadeIn(req, true);
        CloneReq_SetForceClient(req, true);

        uint32_t newGoid = GoDb_SCloneGo(godb, req, s.templateName.c_str());
        if (newGoid && newGoid != invalidGoid && newGoid != respawn::kInvalidGoid) {
            g_containerMgr.OnSpawnSucceeded(idx, newGoid, nowMs);
            const auto& cur = g_containerMgr.Slots()[idx];
            Log("Respawn: spawned container slot=%u '%s' (%s, scid=0x%08lX) -> goid=0x%08lX at (%.2f,%.2f,%.2f @0x%08lX) [respawn #%lu]",
                (unsigned)idx, cur.templateName.c_str(),
                cur.kind == respawn::ContainerKind::Usable ? "chest/usable" : "breakable",
                (unsigned long)cur.scid, (unsigned long)newGoid,
                cur.homePos.x, cur.homePos.y, cur.homePos.z, (unsigned long)cur.homePos.node,
                (unsigned long)cur.respawnCount);
        } else {
            g_containerMgr.OnSpawnFailed(idx, nowMs);
            Log("Respawn: SCloneGo FAILED for container slot=%u '%s' at node 0x%08lX (will retry in 5s)",
                (unsigned)idx, s.templateName.c_str(), (unsigned long)s.homePos.node);
        }
    }
}

}  // namespace

void Respawn_Init() {
    if (g_inited) return;
    g_inited = true;

    const Config& c = Cfg();
    if (c.role != Role::Server) return;

    g_enabled           = (c.respawnEnabled != 0);
    g_containersEnabled = g_enabled && (c.respawnContainersEnabled != 0);
    int normSec         = c.respawnNormalSeconds > 0 ? c.respawnNormalSeconds : 1800;
    int bossSec         = c.respawnBossSeconds > 0 ? c.respawnBossSeconds : 1800;
    int ctrSec          = c.respawnContainerSeconds > 0 ? c.respawnContainerSeconds : 1800;
    g_normalDelayMs     = (uint64_t)normSec * 1000ULL;
    g_bossDelayMs       = (uint64_t)bossSec * 1000ULL;
    g_containerDelayMs  = (uint64_t)ctrSec * 1000ULL;
    g_minPlayerDist     = c.respawnMinPlayerDist >= 0.0f ? c.respawnMinPlayerDist : 22.0f;

    g_bossTemplates    = respawn::ParseTemplateList(c.respawnBossTemplates);
    g_excludeTemplates = respawn::ParseTemplateList(c.respawnExcludeTemplates);

    MultiByteToWideChar(CP_ACP, 0, c.hostCharacter.c_str(), -1, g_hostNameW, 63);
    g_hostNameW[63] = L'\0';

    char envDiag[8];
    g_diag = GetEnvironmentVariableA("SIEGEHOST_RESPAWNDIAG", envDiag, sizeof(envDiag)) != 0;

    Log("Respawn: %s (NormalSeconds=%d, BossSeconds=%d, Containers=%s/%ds, MinPlayerDistance=%.1fm, BossTemplates=%u, ExcludeTemplates=%u, diag=%d).",
        g_enabled ? "ENABLED" : "disabled", normSec, bossSec,
        g_containersEnabled ? "ON" : "off", ctrSec, g_minPlayerDist,
        (unsigned)g_bossTemplates.size(), (unsigned)g_excludeTemplates.size(), g_diag ? 1 : 0);
}

void Respawn_Tick() {
    if (!g_enabled) return;

    bool inGame = IsWorldInGame();
    uint64_t nowMs = MonotonicNowMs();

    if (!inGame) {
        if (g_wasInGame) {
            g_mgr.Reset();
            g_containerMgr.Reset();
            g_wasInGame = false;
            g_inGameSinceMs = 0;
        }
        return;
    }

    if (!g_wasInGame) {
        g_wasInGame = true;
        g_inGameSinceMs = nowMs;
        g_lastTickMs = nowMs;
        g_lastSummaryMs = nowMs;
        return;
    }

    if (nowMs - g_inGameSinceMs < kStartupSettleMs) return;
    if (nowMs - g_lastTickMs < kScanIntervalMs) return;
    g_lastTickMs = nowMs;

    void* godb = *(void**)0x007ACF4C;
    if (!godb || !MemReadable(godb, 0x100)) return;

    // 1. Check currently tracked monsters and containers for death/loot/unload.
    UpdateTrackedDeaths(godb, nowMs);
    UpdateTrackedContainers(godb, nowMs);
    // 2. Single lock-safe snapshot of GoDb to discover new actors and containers.
    static std::vector<uint32_t> s_actorGoids;
    static std::vector<uint32_t> s_containerGoids;
    SnapshotLoadedWorldGoids(godb, s_actorGoids, s_containerGoids);
    InspectAndTrackActors(godb, s_actorGoids, nowMs);
    if (g_containersEnabled) {
        InspectAndTrackContainers(godb, s_containerGoids, nowMs);
    }
    // 3. Respawn any due Ready monsters and containers whose home node is in a real player's frustum & > MinPlayerDistance.
    ProcessDueRespawns(godb, nowMs);

    if (nowMs - g_lastSummaryMs >= 60000ULL) {
        g_lastSummaryMs = nowMs;
        respawn::Stats st = g_mgr.GetStats();
        if (st.totalDeaths > 0 || st.totalRespawns > 0 || st.pending > 0 || st.ready > 0 || g_diag) {
            Log("Respawn: tracked=%u (orig=%u, respawned=%u, pending=%u, ready=%u) deaths=%llu respawns=%llu adopted=%llu capped=%llu fails=%llu",
                (unsigned)st.totalSlots, (unsigned)st.aliveOriginal, (unsigned)st.aliveRespawned,
                (unsigned)st.pending, (unsigned)st.ready,
                (unsigned long long)st.totalDeaths, (unsigned long long)st.totalRespawns,
                (unsigned long long)st.totalAdopted, (unsigned long long)st.totalCapped,
                (unsigned long long)st.totalCloneFails);
        }
        if (g_containersEnabled) {
            respawn::ContainerStats cst = g_containerMgr.GetStats();
            if (cst.totalLooted > 0 || cst.totalRespawns > 0 || cst.pending > 0 || cst.ready > 0 || g_diag) {
                Log("Respawn (containers): tracked=%u (orig=%u, respawned=%u, pending=%u, ready=%u, del=%u) looted=%llu respawns=%llu capped=%llu fails=%llu",
                    (unsigned)cst.totalSlots, (unsigned)cst.aliveOriginal, (unsigned)cst.aliveRespawned,
                    (unsigned)cst.pending, (unsigned)cst.ready, (unsigned)cst.deletingOld,
                    (unsigned long long)cst.totalLooted, (unsigned long long)cst.totalRespawns,
                    (unsigned long long)cst.totalCapped, (unsigned long long)cst.totalCloneFails);
            }
        }
    }
}

std::string Respawn_HeartbeatLines() {
    if (!g_enabled) return "respawn_enabled=0\n";
    respawn::Stats st = g_mgr.GetStats();
    respawn::ContainerStats cst = g_containerMgr.GetStats();
    char buf[512];
    snprintf(buf, sizeof(buf),
             "respawn_enabled=1\n"
             "respawn_slots=%u\n"
             "respawn_pending=%u\n"
             "respawn_ready=%u\n"
             "respawn_deaths=%llu\n"
             "respawn_total=%llu\n"
             "respawn_container_slots=%u\n"
             "respawn_container_pending=%u\n"
             "respawn_container_ready=%u\n"
             "respawn_container_looted=%llu\n"
             "respawn_container_total=%llu\n",
             (unsigned)st.totalSlots, (unsigned)st.pending, (unsigned)st.ready,
             (unsigned long long)st.totalDeaths, (unsigned long long)st.totalRespawns,
             (unsigned)cst.totalSlots, (unsigned)cst.pending, (unsigned)cst.ready,
             (unsigned long long)cst.totalLooted, (unsigned long long)cst.totalRespawns);
    return buf;
}
