// respawn_logic.h — pure, engine-independent state machine for server-side monster respawning.
// Unit-tested directly in tests/respawn_test.cpp without Win32 or DSLOA dependencies.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace respawn {

struct Pos {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    uint32_t node = 0;
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

enum class Category : uint8_t {
    Exclude = 0,
    Normal  = 1,
    Boss    = 2,
};

enum class SlotState : uint8_t {
    AliveOriginal  = 0,  // First sighting from map or generator (not yet killed by a player)
    AliveRespawned = 1,  // Live monster spawned by our RespawnManager
    Pending        = 2,  // Dead; waiting for respawnAtMs
    Ready          = 3,  // Timer elapsed (or unloaded clone); spawns once real player frustum loads node & > minDist
};

static constexpr uint32_t kInvalidScid = 0xFFFFFFFFu;
static constexpr uint32_t kSpawnedScid = 0xFFFFFFFEu;  // DS1 SCID_SPAWNED for generator & SCloneGo actors
static constexpr uint32_t kInvalidGoid = 0xFFFFFFFFu;
static constexpr size_t   kNoSlot      = (size_t)-1;

inline bool IsStaticMapScid(uint32_t scid) {
    return scid != 0 && scid != kInvalidScid && scid != kSpawnedScid;
}

static constexpr size_t   kMaxSlotsPerNode      = 32;
static constexpr size_t   kMaxTotalSlots        = 16384;
static constexpr uint64_t kSpawnGraceMs         = 2000;
static constexpr uint64_t kFailedRetryMs        = 5000;
static constexpr uint64_t kWakeCheckMinMs       = 1500;
static constexpr uint64_t kWakeCheckWindowMs    = 5000;
static constexpr float    kAdoptSameNodeRadSq   = 3.0f * 3.0f;
static constexpr float    kShadowjumperMinDist  = 8.0f;

inline std::string ToLowerTrim(const std::string& in) {
    size_t b = 0;
    while (b < in.size() && std::isspace((unsigned char)in[b])) ++b;
    size_t e = in.size();
    while (e > b && std::isspace((unsigned char)in[e - 1])) --e;
    std::string out;
    out.reserve(e - b);
    for (size_t i = b; i < e; ++i) {
        out.push_back((char)std::tolower((unsigned char)in[i]));
    }
    return out;
}

inline std::unordered_set<std::string> ParseTemplateList(const std::string& csv) {
    std::unordered_set<std::string> out;
    size_t i = 0;
    while (i < csv.size()) {
        size_t comma = csv.find(',', i);
        if (comma == std::string::npos) comma = csv.size();
        std::string tok = ToLowerTrim(csv.substr(i, comma - i));
        if (!tok.empty()) out.insert(std::move(tok));
        i = comma + 1;
    }
    return out;
}

inline bool StartsWith(const std::string& s, const char* prefix) {
    size_t i = 0;
    while (prefix[i]) {
        if (i >= s.size() || s[i] != prefix[i]) return false;
        ++i;
    }
    return true;
}

// DSLOA.exe stores SiegeGuid values byte-swapped (big-endian bytes in uint32_t) in memory
// compared to their .gas hex literals (e.g. .gas 0xFB29A2C7 == in-memory 0xC7A229FB).
constexpr uint32_t SiegeGuidMem(uint32_t gasGuid) {
    return ((gasGuid & 0x000000FFu) << 24) |
           ((gasGuid & 0x0000FF00u) << 8)  |
           ((gasGuid & 0x00FF0000u) >> 8)  |
           ((gasGuid & 0xFF000000u) >> 24);
}

// Great Clock boss room (a9_r3_clockroom) node geometry (in-memory byte-swapped SiegeGuids):
//   - Lower arena floor quadrants (y ~= 0.0): .gas 0xFB29A2C7, 0x553A0FB2, 0x66FB9782, 0x23135DFB
//   - Boss entry stair ramp from upper catwalk: .gas 0x33BB9AD9 (top joins catwalk at y ~= -0.54)
//   - Upper catwalk ring (y ~= 4.51): .gas 0x9FE2E888, 0xF081318D, 0x00E4C470, 0x2E8F489D
inline bool IsClockroomFloorNode(uint32_t node) {
    return node == SiegeGuidMem(0xFB29A2C7u) || node == SiegeGuidMem(0x553A0FB2u) ||
           node == SiegeGuidMem(0x66FB9782u) || node == SiegeGuidMem(0x23135DFBu);
}

inline bool IsClockroomBossArenaNode(uint32_t node) {
    return IsClockroomFloorNode(node) || node == SiegeGuidMem(0x33BB9AD9u);
}

inline bool IsShadowjumperTemplate(const std::string& tplLower) {
    return tplLower.find("dsx_shadow_bigboss") != std::string::npos;
}

inline bool IsStaleShadowjumperDropTemplate(const char* templateName) {
    if (!templateName || !*templateName) return false;
    std::string tpl = ToLowerTrim(templateName);
    return tpl.find("st_stars") != std::string::npos;
}

inline Pos CanonicalShadowjumperPos() {
    return Pos{ -8.23819f, -0.00215f, 7.37837f, SiegeGuidMem(0xFB29A2C7u) };
}

inline Quat CanonicalShadowjumperOrient() {
    return Quat{ 0.0f, -0.92388f, 0.0f, -0.382683f };
}

// Strict lower-floor trigger for Shadowjumper respawn: excludes upper catwalk AND stair ramp
// 0x33BB9AD9 (whose top reaches catwalk height), so players clearing the catwalk never trigger
// Shadowjumper from below; stepping onto the bottom floor quadrant (0x66FB9782, ~25m away) spawns him.
inline bool AnyPlayerOnClockroomFloor(const std::vector<uint32_t>& alivePlayerNodes) {
    for (uint32_t n : alivePlayerNodes) {
        if (IsClockroomFloorNode(n)) return true;
    }
    return false;
}

inline bool AnyPlayerInClockroomBossArena(const std::vector<uint32_t>& alivePlayerNodes) {
    for (uint32_t n : alivePlayerNodes) {
        if (IsClockroomBossArenaNode(n)) return true;
    }
    return false;
}

// Startup-reveal wake decision for AliveRespawned monsters:
//   - Initial post-spawn window: heal any combat-readiness defect (vis/sel/invinc/align/atk/JAT_STARTUP).
//   - Continuous lifetime guard (after initial window): heal ONLY the exact job_startup_reveal.skrit
//     signature (JAT_STARTUP, pending mind+0x15 bit0 re-entry flag, or unselectable+invincible/passive),
//     which never collides with Shadowjumper's heal shield (sel=1), Water Elemental hide (sel=1),
//     Freeze (sel=1), or Charm (skipped separately via generic state).
inline bool ShouldFixStartupReveal(bool inInitialWakeWindow,
                                   int frontJat,
                                   bool pendingStartupFlag,
                                   bool vis,
                                   bool sel,
                                   bool invinc,
                                   int align,
                                   bool mayAtk,
                                   bool mayBeAtk,
                                   int jatStartup = 29,
                                   int alignEvil = 2) {
    if (frontJat == jatStartup || pendingStartupFlag) return true;
    if (inInitialWakeWindow) {
        return !vis || !sel || invinc || (align != alignEvil) || !mayAtk || !mayBeAtk;
    }
    return !sel && (invinc || !mayAtk || !mayBeAtk);
}

inline Category ClassifyMonster(const char* templateName,
                                bool hasImmuneControl,
                                const std::unordered_set<std::string>& bossSet,
                                const std::unordered_set<std::string>& excludeSet) {
    if (!templateName || !*templateName) return Category::Exclude;
    std::string tpl = ToLowerTrim(templateName);
    if (tpl.empty()) return Category::Exclude;
    if (excludeSet.count(tpl) != 0) return Category::Exclude;
    // Defense-in-depth: never treat spell orbs, spell helpers, generators, or dark generator props
    // (e.g. mmo_loa_dsx_darkgenerator_clockroom in Shadowjumper's room) as respawnable monsters.
    if (StartsWith(tpl, "orb_") || StartsWith(tpl, "spell_") ||
        StartsWith(tpl, "generator_") || StartsWith(tpl, "gen_") ||
        tpl.find("darkgenerator") != std::string::npos ||
        tpl.find("dark_gen") != std::string::npos) {
        return Category::Exclude;
    }
    if (hasImmuneControl || bossSet.count(tpl) != 0 ||
        tpl.find("_boss") != std::string::npos ||
        tpl.find("bigboss") != std::string::npos) {
        return Category::Boss;
    }
    return Category::Normal;
}

struct Slot {
    uint32_t    scid         = 0;  // 0 for generator-spawned actors; map scid for static actors
    uint32_t    liveGoid     = 0;  // 0 when dead or unloaded
    std::string templateName;      // exact case preserved for GoDb::SCloneGo
    std::string templateLower;
    bool        isBoss       = false;
    Pos         homePos;
    Quat        homeOrient;
    uint32_t    lastSeenNode = 0;
    SlotState   state        = SlotState::AliveOriginal;
    uint64_t    respawnAtMs       = 0;
    uint64_t    spawnedAtMs       = 0;
    uint32_t    respawnCount      = 0;
    bool        needsWakeCheck    = false;  // initial strict post-spawn wake-guard window
    bool        wokeStartupReveal = false;
    uint8_t     wakeFixCount      = 0;      // rate-limits wake-heal logs across frustum re-entries
};

struct Stats {
    size_t   totalSlots        = 0;
    size_t   aliveOriginal     = 0;
    size_t   aliveRespawned    = 0;
    size_t   pending           = 0;
    size_t   ready             = 0;
    uint64_t totalDeaths       = 0;
    uint64_t totalRespawns     = 0;
    uint64_t totalAdopted      = 0;
    uint64_t totalCapped       = 0;
    uint64_t totalCloneFails   = 0;
};

class Manager {
public:
    size_t TrackAlive(uint32_t goid,
                      uint32_t scid,
                      const char* templateName,
                      bool isBoss,
                      const Pos& pos,
                      const Quat& orient,
                      uint64_t nowMs) {
        if (!goid || goid == kInvalidGoid || !pos.node || !templateName || !*templateName) {
            return kNoSlot;
        }
        if (!IsStaticMapScid(scid)) scid = 0;

        // 1. Already tracked by liveGoid -> update lastSeenNode and return.
        auto git = goidIndex_.find(goid);
        if (git != goidIndex_.end()) {
            Slot& s = slots_[git->second];
            s.lastSeenNode = pos.node;
            return git->second;
        }

        // 2. Static map actor (scid != 0): match existing slot by scid.
        if (scid != 0) {
            auto sit = scidIndex_.find(scid);
            if (sit != scidIndex_.end()) {
                size_t idx = sit->second;
                Slot& s = slots_[idx];
                if (s.liveGoid != 0) goidIndex_.erase(s.liveGoid);
                s.liveGoid     = goid;
                s.lastSeenNode = pos.node;
                goidIndex_[goid] = idx;
                if (s.state == SlotState::Pending || s.state == SlotState::Ready) {
                    // Engine reloaded or resurrected the static actor alive; adopt instead of duplicating.
                    s.state       = SlotState::AliveOriginal;
                    s.respawnAtMs = 0;
                    ++totalAdopted_;
                }
                return idx;
            }
        }

        std::string tplLower = ToLowerTrim(templateName);

        // 3. Generator-spawned actor (scid == 0): if a repeating generator replaced a Pending/Ready
        //    generator slot of the same template at essentially the same spot on the same node, adopt it.
        if (scid == 0) {
            for (size_t i = 0; i < slots_.size(); ++i) {
                Slot& s = slots_[i];
                if (s.scid != 0) continue;
                if (s.state != SlotState::Pending && s.state != SlotState::Ready) continue;
                if (s.homePos.node != pos.node) continue;
                if (s.templateLower != tplLower) continue;
                float dx = s.homePos.x - pos.x;
                float dy = s.homePos.y - pos.y;
                float dz = s.homePos.z - pos.z;
                if (dx * dx + dy * dy + dz * dz <= kAdoptSameNodeRadSq) {
                    s.liveGoid     = goid;
                    s.lastSeenNode = pos.node;
                    s.state        = SlotState::AliveOriginal;
                    s.respawnAtMs  = 0;
                    goidIndex_[goid] = i;
                    ++totalAdopted_;
                    return i;
                }
            }
        }

        // 4. Create new slot (subject to anti-runaway global and per-node caps).
        Pos  homePos    = pos;
        Quat homeOrient = orient;
        if (IsShadowjumperTemplate(tplLower) && IsClockroomBossArenaNode(pos.node)) {
            // Anchor Shadowjumper to his canonical map spawn point even if first seen mid-chase.
            homePos    = CanonicalShadowjumperPos();
            homeOrient = CanonicalShadowjumperOrient();
        }

        if (slots_.size() >= kMaxTotalSlots || nodeCounts_[homePos.node] >= kMaxSlotsPerNode) {
            ++totalCapped_;
            return kNoSlot;
        }

        size_t idx = slots_.size();
        Slot s;
        s.scid          = scid;
        s.liveGoid      = goid;
        s.templateName  = templateName;
        s.templateLower = std::move(tplLower);
        s.isBoss        = isBoss;
        s.homePos       = homePos;
        s.homeOrient    = homeOrient;
        s.lastSeenNode  = pos.node;
        s.state         = SlotState::AliveOriginal;
        s.spawnedAtMs   = nowMs;
        slots_.push_back(std::move(s));

        goidIndex_[goid] = idx;
        if (scid != 0) scidIndex_[scid] = idx;
        nodeCounts_[homePos.node]++;
        return idx;
    }

    bool MarkDead(size_t idx, uint64_t nowMs, uint64_t normalDelayMs, uint64_t bossDelayMs) {
        if (idx >= slots_.size()) return false;
        Slot& s = slots_[idx];
        if (s.state != SlotState::AliveOriginal && s.state != SlotState::AliveRespawned) {
            return false;
        }
        if (s.liveGoid != 0) {
            goidIndex_.erase(s.liveGoid);
            s.liveGoid = 0;
        }
        uint64_t delay = s.isBoss ? bossDelayMs : normalDelayMs;
        s.state             = SlotState::Pending;
        s.respawnAtMs       = nowMs + delay;
        s.needsWakeCheck    = false;
        s.wokeStartupReveal = false;
        s.wakeFixCount      = 0;
        ++totalDeaths_;
        return true;
    }

    // Called when FindGo(slot.liveGoid) returns null for a slot we thought was alive.
    // Distinguishes normal frustum unloading from in-place deletion/gibbing while loaded.
    void OnMissingFromGoDb(size_t idx,
                           bool lastNodeInAnyFrustum,
                           uint64_t nowMs,
                           uint64_t normalDelayMs,
                           uint64_t bossDelayMs) {
        if (idx >= slots_.size()) return;
        Slot& s = slots_[idx];
        if (s.state != SlotState::AliveOriginal && s.state != SlotState::AliveRespawned) {
            return;
        }
        if (s.liveGoid == 0) return;

        // Grace window right after SCloneGo in case pending commit hasn't run yet.
        if (s.state == SlotState::AliveRespawned && nowMs >= s.spawnedAtMs &&
            (nowMs - s.spawnedAtMs) < kSpawnGraceMs) {
            return;
        }

        if (lastNodeInAnyFrustum) {
            // Node stayed loaded in a frustum, yet the live monster vanished (gibbed/exploded/deleted).
            MarkDead(idx, nowMs, normalDelayMs, bossDelayMs);
            return;
        }

        // Terrain node unloaded because all frustums left the region.
        goidIndex_.erase(s.liveGoid);
        s.liveGoid       = 0;
        s.needsWakeCheck = false;

        if (s.state == SlotState::AliveRespawned || s.scid == 0) {
            // Cloned actors and one-shot generator actors are NOT reloaded from disk by DS1 when
            // players return, so queue them Ready immediately to re-populate on next player visit.
            s.state       = SlotState::Ready;
            s.respawnAtMs = nowMs;
        }
        // Else: AliveOriginal static actor (scid != 0): DS1 itself reloads it when players return,
        // so keep AliveOriginal with liveGoid=0 (do NOT duplicate).
    }

    void PromoteDueToReady(uint64_t nowMs) {
        for (Slot& s : slots_) {
            if (s.state == SlotState::Pending && nowMs >= s.respawnAtMs) {
                s.state = SlotState::Ready;
            }
        }
    }

    std::vector<size_t> CollectSpawnCandidates(
        uint64_t nowMs,
        const std::function<bool(uint32_t node)>& isRealPlayerNodeLoaded,
        const std::function<bool(const Pos& pos)>& isPlayerTooClose,
        size_t maxPerTick,
        const std::function<bool(const Slot& slot)>& extraSpawnGate = nullptr) {
        PromoteDueToReady(nowMs);
        std::vector<size_t> out;
        const size_t n = slots_.size();
        if (n == 0 || maxPerTick == 0) return out;
        if (spawnCursor_ >= n) spawnCursor_ = 0;

        for (size_t step = 0; step < n && out.size() < maxPerTick; ++step) {
            size_t idx = (spawnCursor_ + step) % n;
            const Slot& s = slots_[idx];
            if (s.state != SlotState::Ready) continue;
            if (nowMs < s.respawnAtMs) continue;  // retry backoff after a failed clone
            if (!isRealPlayerNodeLoaded(s.homePos.node)) continue;
            if (extraSpawnGate && !extraSpawnGate(s)) continue;
            if (isPlayerTooClose(s.homePos)) continue;
            out.push_back(idx);
        }

        spawnCursor_ = (spawnCursor_ + 1) % n;
        return out;
    }

    bool OnSpawnSucceeded(size_t idx, uint32_t newGoid, uint64_t nowMs) {
        if (idx >= slots_.size() || !newGoid || newGoid == kInvalidGoid) return false;
        Slot& s = slots_[idx];
        if (s.liveGoid != 0) goidIndex_.erase(s.liveGoid);
        s.state             = SlotState::AliveRespawned;
        s.liveGoid          = newGoid;
        s.lastSeenNode      = s.homePos.node;
        s.spawnedAtMs       = nowMs;
        s.respawnAtMs       = 0;
        s.needsWakeCheck    = true;
        s.wokeStartupReveal = false;
        s.wakeFixCount      = 0;
        ++s.respawnCount;
        goidIndex_[newGoid] = idx;
        ++totalRespawns_;
        return true;
    }

    void MarkWokeStartupReveal(size_t idx) {
        if (idx < slots_.size()) {
            slots_[idx].wokeStartupReveal = true;
            if (slots_[idx].wakeFixCount < 255u) ++slots_[idx].wakeFixCount;
        }
    }

    void ClearWakeCheck(size_t idx) {
        if (idx < slots_.size()) slots_[idx].needsWakeCheck = false;
    }

    void OnSpawnFailed(size_t idx, uint64_t nowMs) {
        if (idx >= slots_.size()) return;
        Slot& s = slots_[idx];
        s.state       = SlotState::Ready;
        s.respawnAtMs = nowMs + kFailedRetryMs;
        ++totalCloneFails_;
    }

    void Reset() {
        slots_.clear();
        scidIndex_.clear();
        goidIndex_.clear();
        nodeCounts_.clear();
        spawnCursor_ = 0;
    }

    const std::vector<Slot>& Slots() const { return slots_; }

    void UpdateLastSeenNode(size_t idx, uint32_t node) {
        if (idx < slots_.size() && node != 0) {
            slots_[idx].lastSeenNode = node;
        }
    }

    size_t FindByGoid(uint32_t goid) const {
        auto it = goidIndex_.find(goid);
        return it == goidIndex_.end() ? kNoSlot : it->second;
    }

    size_t FindByScid(uint32_t scid) const {
        auto it = scidIndex_.find(scid);
        return it == scidIndex_.end() ? kNoSlot : it->second;
    }

    Stats GetStats() const {
        Stats st;
        st.totalSlots      = slots_.size();
        st.totalDeaths     = totalDeaths_;
        st.totalRespawns   = totalRespawns_;
        st.totalAdopted    = totalAdopted_;
        st.totalCapped     = totalCapped_;
        st.totalCloneFails = totalCloneFails_;
        for (const Slot& s : slots_) {
            switch (s.state) {
                case SlotState::AliveOriginal:  ++st.aliveOriginal;  break;
                case SlotState::AliveRespawned: ++st.aliveRespawned; break;
                case SlotState::Pending:        ++st.pending;        break;
                case SlotState::Ready:          ++st.ready;          break;
            }
        }
        return st;
    }

private:
    std::vector<Slot> slots_;
    std::unordered_map<uint32_t, size_t> scidIndex_;
    std::unordered_map<uint32_t, size_t> goidIndex_;
    std::unordered_map<uint32_t, size_t> nodeCounts_;
    size_t   spawnCursor_     = 0;
    uint64_t totalDeaths_     = 0;
    uint64_t totalRespawns_   = 0;
    uint64_t totalAdopted_    = 0;
    uint64_t totalCapped_     = 0;
    uint64_t totalCloneFails_ = 0;
};

// ----------------------------------------------------------------------------------------------
// Container & Chest Respawn Manager (1.5.57)
//
// Tracks static map-placed breakable containers (barrels, crates, urns, vases, pots) and usable
// containers (chests, sarcophagi, weapon racks, Great Clock elemental chests).
//   - Breakables enter Pending when destroyed/missing while loaded.
//   - Usables enter Pending when Go::IsUsable() flips true -> false (leaving the opened chest
//     visually intact until respawn time, then cleanly deleting the old opened Go + static SCID
//     one tick before cloning a fresh closed replacement so there is zero overlap or Z-fighting).
// ----------------------------------------------------------------------------------------------

enum class ContainerKind : uint8_t {
    Breakable = 0,
    Usable    = 1,
};

enum class ContainerState : uint8_t {
    AliveOriginal  = 0,  // Untouched original map container
    AliveRespawned = 1,  // Untouched cloned container spawned by Respawn
    Pending        = 2,  // Broken or opened; waiting for respawnAtMs
    Ready          = 3,  // Timer elapsed (or unloaded clone); ready once node loaded & > minDist
    DeletingOld    = 4,  // SMarkForDeletion sent on opened chest/scid; waiting 1 tick before SCloneGo
};

static constexpr size_t   kMaxContainersPerNode = 48;
static constexpr size_t   kMaxContainerSlots    = 12288;
static constexpr uint64_t kDeleteSettleMs       = 200;
static constexpr uint64_t kDeleteTimeoutMs      = 5000;

inline bool ClassifyContainer(const char* templateName,
                              const std::unordered_set<std::string>& excludeSet) {
    if (!templateName || !*templateName) return false;
    std::string tpl = ToLowerTrim(templateName);
    if (tpl.empty()) return false;
    if (excludeSet.count(tpl) != 0) return false;
    // Exclude scripted quest toggle chests (base_chest_use_toggle / sarcophagus_stone_use_toggle)
    // and non-container helpers/generators/dark generators.
    if (tpl.find("use_toggle") != std::string::npos ||
        tpl.find("darkgenerator") != std::string::npos ||
        tpl.find("dark_gen") != std::string::npos ||
        StartsWith(tpl, "orb_") || StartsWith(tpl, "spell_") ||
        StartsWith(tpl, "generator_") || StartsWith(tpl, "gen_")) {
        return false;
    }
    return true;
}

struct ContainerSlot {
    uint32_t       scid              = 0;  // Original static map SCID
    uint32_t       liveGoid          = 0;  // Live intact container GOID (0 when looted/broken/unloaded)
    uint32_t       openedGoid        = 0;  // Live opened chest GOID awaiting deletion before respawn
    bool           staticScidDeleted = false;
    std::string    templateName;
    ContainerKind  kind              = ContainerKind::Breakable;
    Pos            homePos;
    Quat           homeOrient;
    uint32_t       lastSeenNode      = 0;
    ContainerState state             = ContainerState::AliveOriginal;
    uint64_t       respawnAtMs       = 0;
    uint64_t       spawnedAtMs       = 0;
    uint64_t       deleteRequestedAtMs = 0;
    uint32_t       respawnCount      = 0;
};

struct ContainerStats {
    size_t   totalSlots      = 0;
    size_t   aliveOriginal   = 0;
    size_t   aliveRespawned  = 0;
    size_t   pending         = 0;
    size_t   ready           = 0;
    size_t   deletingOld     = 0;
    uint64_t totalLooted     = 0;
    uint64_t totalRespawns   = 0;
    uint64_t totalCapped     = 0;
    uint64_t totalCloneFails = 0;
};

class ContainerManager {
public:
    size_t TrackIntact(uint32_t goid,
                       uint32_t scid,
                       const char* templateName,
                       ContainerKind kind,
                       const Pos& pos,
                       const Quat& orient,
                       uint64_t nowMs) {
        if (!goid || goid == kInvalidGoid || !pos.node || !templateName || !*templateName) {
            return kNoSlot;
        }
        auto git = goidIndex_.find(goid);
        if (git != goidIndex_.end()) {
            slots_[git->second].lastSeenNode = pos.node;
            return git->second;
        }

        if (!IsStaticMapScid(scid)) {
            // Only static map containers are newly registered; cloned containers are already in goidIndex_.
            return kNoSlot;
        }

        auto sit = scidIndex_.find(scid);
        if (sit != scidIndex_.end()) {
            size_t idx = sit->second;
            ContainerSlot& s = slots_[idx];
            if (s.state == ContainerState::AliveOriginal) {
                if (s.liveGoid != 0) goidIndex_.erase(s.liveGoid);
                s.liveGoid     = goid;
                s.lastSeenNode = pos.node;
                goidIndex_[goid] = idx;
            }
            return idx;
        }

        if (slots_.size() >= kMaxContainerSlots || nodeCounts_[pos.node] >= kMaxContainersPerNode) {
            ++totalCapped_;
            return kNoSlot;
        }

        size_t idx = slots_.size();
        ContainerSlot s;
        s.scid         = scid;
        s.liveGoid     = goid;
        s.templateName = templateName;
        s.kind         = kind;
        s.homePos      = pos;
        s.homeOrient   = orient;
        s.lastSeenNode = pos.node;
        s.state        = ContainerState::AliveOriginal;
        s.spawnedAtMs  = nowMs;
        slots_.push_back(std::move(s));

        goidIndex_[goid] = idx;
        scidIndex_[scid] = idx;
        nodeCounts_[pos.node]++;
        return idx;
    }

    // When DS1 reloads an already-opened static chest (is_usable==false via ScidBit 0) before its
    // timer expires, remember its new live GOID so we delete it cleanly when it's time to respawn.
    void TrackOpenedReloaded(uint32_t goid, uint32_t scid) {
        if (!goid || goid == kInvalidGoid || !IsStaticMapScid(scid)) return;
        auto sit = scidIndex_.find(scid);
        if (sit == scidIndex_.end()) return;
        ContainerSlot& s = slots_[sit->second];
        if (s.state == ContainerState::Pending || s.state == ContainerState::Ready) {
            s.openedGoid = goid;
        }
    }

    bool MarkLooted(size_t idx, uint64_t nowMs, uint64_t delayMs, uint32_t openedGoid) {
        if (idx >= slots_.size()) return false;
        ContainerSlot& s = slots_[idx];
        if (s.state != ContainerState::AliveOriginal && s.state != ContainerState::AliveRespawned) {
            return false;
        }
        if (s.liveGoid != 0) {
            goidIndex_.erase(s.liveGoid);
            s.liveGoid = 0;
        }
        s.openedGoid  = openedGoid;
        s.state       = ContainerState::Pending;
        s.respawnAtMs = nowMs + delayMs;
        ++totalLooted_;
        return true;
    }

    bool OnMissingFromGoDb(size_t idx, bool lastNodeInAnyFrustum, uint64_t nowMs, uint64_t delayMs) {
        if (idx >= slots_.size()) return false;
        ContainerSlot& s = slots_[idx];
        if (s.state != ContainerState::AliveOriginal && s.state != ContainerState::AliveRespawned) {
            return false;
        }
        if (s.liveGoid == 0) return false;

        if (s.state == ContainerState::AliveRespawned && nowMs >= s.spawnedAtMs &&
            (nowMs - s.spawnedAtMs) < kSpawnGraceMs) {
            return false;
        }

        if (lastNodeInAnyFrustum) {
            // Broken/exploded/deleted while loaded.
            return MarkLooted(idx, nowMs, delayMs, 0);
        }

        // Terrain node unloaded because all frustums left the region.
        goidIndex_.erase(s.liveGoid);
        s.liveGoid = 0;
        if (s.state == ContainerState::AliveRespawned) {
            // Unlooted cloned container isn't persisted by DS1 on unload -> re-populate on next visit.
            s.state       = ContainerState::Ready;
            s.respawnAtMs = nowMs;
        }
        return false;
    }

    void UpdateDeletingOld(uint64_t nowMs, const std::function<bool(uint32_t goid)>& isGoidGone) {
        for (ContainerSlot& s : slots_) {
            if (s.state != ContainerState::DeletingOld) continue;
            bool settled  = (nowMs >= s.deleteRequestedAtMs + kDeleteSettleMs);
            bool timedOut = (nowMs >= s.deleteRequestedAtMs + kDeleteTimeoutMs);
            bool gone     = (s.openedGoid == 0) || isGoidGone(s.openedGoid);
            if ((settled && gone) || timedOut) {
                s.openedGoid  = 0;
                s.state       = ContainerState::Ready;
                s.respawnAtMs = nowMs;
            }
        }
    }

    bool NeedsOldDeleteBeforeSpawn(size_t idx) const {
        if (idx >= slots_.size()) return false;
        const ContainerSlot& s = slots_[idx];
        return (s.openedGoid != 0) ||
               (s.kind == ContainerKind::Usable && s.scid != 0 && !s.staticScidDeleted);
    }

    void MarkDeletingOld(size_t idx, uint64_t nowMs, bool scidDeletedNow) {
        if (idx >= slots_.size()) return;
        ContainerSlot& s = slots_[idx];
        if (scidDeletedNow) s.staticScidDeleted = true;
        s.state               = ContainerState::DeletingOld;
        s.deleteRequestedAtMs = nowMs;
    }

    void PromoteDueToReady(uint64_t nowMs) {
        for (ContainerSlot& s : slots_) {
            if (s.state == ContainerState::Pending && nowMs >= s.respawnAtMs) {
                s.state = ContainerState::Ready;
            }
        }
    }

    std::vector<size_t> CollectSpawnCandidates(
        uint64_t nowMs,
        const std::function<bool(uint32_t node)>& isRealPlayerNodeLoaded,
        const std::function<bool(const Pos& pos)>& isPlayerTooClose,
        size_t maxPerTick) {
        PromoteDueToReady(nowMs);
        std::vector<size_t> out;
        const size_t n = slots_.size();
        if (n == 0 || maxPerTick == 0) return out;
        if (spawnCursor_ >= n) spawnCursor_ = 0;

        for (size_t step = 0; step < n && out.size() < maxPerTick; ++step) {
            size_t idx = (spawnCursor_ + step) % n;
            const ContainerSlot& s = slots_[idx];
            if (s.state != ContainerState::Ready) continue;
            if (nowMs < s.respawnAtMs) continue;
            if (!isRealPlayerNodeLoaded(s.homePos.node)) continue;
            if (isPlayerTooClose(s.homePos)) continue;
            out.push_back(idx);
        }

        spawnCursor_ = (spawnCursor_ + 1) % n;
        return out;
    }

    bool OnSpawnSucceeded(size_t idx, uint32_t newGoid, uint64_t nowMs) {
        if (idx >= slots_.size() || !newGoid || newGoid == kInvalidGoid) return false;
        ContainerSlot& s = slots_[idx];
        if (s.liveGoid != 0) goidIndex_.erase(s.liveGoid);
        s.state        = ContainerState::AliveRespawned;
        s.liveGoid     = newGoid;
        s.openedGoid   = 0;
        s.lastSeenNode = s.homePos.node;
        s.spawnedAtMs  = nowMs;
        s.respawnAtMs  = 0;
        ++s.respawnCount;
        goidIndex_[newGoid] = idx;
        ++totalRespawns_;
        return true;
    }

    void OnSpawnFailed(size_t idx, uint64_t nowMs) {
        if (idx >= slots_.size()) return;
        ContainerSlot& s = slots_[idx];
        s.state       = ContainerState::Ready;
        s.respawnAtMs = nowMs + kFailedRetryMs;
        ++totalCloneFails_;
    }

    void Reset() {
        slots_.clear();
        scidIndex_.clear();
        goidIndex_.clear();
        nodeCounts_.clear();
        spawnCursor_ = 0;
    }

    const std::vector<ContainerSlot>& Slots() const { return slots_; }

    size_t FindByGoid(uint32_t goid) const {
        auto it = goidIndex_.find(goid);
        return it == goidIndex_.end() ? kNoSlot : it->second;
    }

    size_t FindByScid(uint32_t scid) const {
        auto it = scidIndex_.find(scid);
        return it == scidIndex_.end() ? kNoSlot : it->second;
    }

    ContainerStats GetStats() const {
        ContainerStats st;
        st.totalSlots      = slots_.size();
        st.totalLooted     = totalLooted_;
        st.totalRespawns   = totalRespawns_;
        st.totalCapped     = totalCapped_;
        st.totalCloneFails = totalCloneFails_;
        for (const ContainerSlot& s : slots_) {
            switch (s.state) {
                case ContainerState::AliveOriginal:  ++st.aliveOriginal;  break;
                case ContainerState::AliveRespawned: ++st.aliveRespawned; break;
                case ContainerState::Pending:        ++st.pending;        break;
                case ContainerState::Ready:          ++st.ready;          break;
                case ContainerState::DeletingOld:    ++st.deletingOld;    break;
            }
        }
        return st;
    }

private:
    std::vector<ContainerSlot> slots_;
    std::unordered_map<uint32_t, size_t> scidIndex_;
    std::unordered_map<uint32_t, size_t> goidIndex_;
    std::unordered_map<uint32_t, size_t> nodeCounts_;
    size_t   spawnCursor_     = 0;
    uint64_t totalLooted_     = 0;
    uint64_t totalRespawns_   = 0;
    uint64_t totalCapped_     = 0;
    uint64_t totalCloneFails_ = 0;
};

}  // namespace respawn
