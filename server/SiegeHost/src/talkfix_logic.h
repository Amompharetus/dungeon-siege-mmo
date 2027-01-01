// talkfix_logic.h — Pure, unit-testable state machine for SiegeHost TalkFix (1.5.63).
//
// Prevents NPCs & shopkeepers (e.g. Wern Silverforge in Meren) from becoming permanently stuck
// in JAT_TALK (0x1F) when a player disconnects, crashes, dies, walks away, loses client LOS
// (vanilla FUN_005d0773 local PostWorldMessage bug), leaves frustum, or sits AFK in dialogue.
#pragma once

#include <cstdint>

namespace talkfix {

constexpr uint32_t kJobTypeTalk          = 0x1Fu;       // JAT_TALK
constexpr uint32_t kJobTypeListen        = 0x19u;       // JAT_LISTEN
constexpr uint32_t kWorldEventReqTalkEnd = 0x43u;       // WE_REQ_TALK_END
constexpr uint32_t kGoidInvalid          = 0xFFFFFFFFu;

struct Config {
    uint32_t notListeningGraceMs  = 2000;   // grace when talker is alive but not running JAT_LISTEN on this NPC
    uint32_t outOfRangeGraceMs    = 2000;   // grace when talker is out of range or in another frustum
    uint32_t maxShopTalkMs        = 15000;  // hard cap for shopkeepers (dialogue stays open client-side!)
    uint32_t maxNpcTalkMs         = 30000;  // hard cap for non-shop quest/town NPCs
    uint32_t forceDeleteRetryMs   = 1000;   // fallback to Job::MarkForDeletion if WE_REQ_TALK_END didn't end it
    float    maxTalkRangeM        = 16.0f;  // max distance between talker and NPC
};

enum class StaleReason {
    Active = 0,
    InvalidOrMissingTalker,
    DeadOrDeletingTalker,
    DisconnectedOrNonHumanTalker,
    TalkerOutOfRange,
    TalkerNotListening,
    MaxDurationExceeded,
};

inline const char* StaleReasonName(StaleReason r) {
    switch (r) {
        case StaleReason::Active:                       return "active";
        case StaleReason::InvalidOrMissingTalker:       return "missing_talker";
        case StaleReason::DeadOrDeletingTalker:         return "dead_or_deleting";
        case StaleReason::DisconnectedOrNonHumanTalker: return "disconnected_player";
        case StaleReason::TalkerOutOfRange:             return "out_of_range";
        case StaleReason::TalkerNotListening:           return "not_listening";
        case StaleReason::MaxDurationExceeded:          return "max_duration";
    }
    return "unknown";
}

struct TalkSample {
    uint32_t  npcGoid               = 0;
    uintptr_t jobPtr                = 0;
    uint32_t  talkerGoid            = 0;
    bool      npcHasStore           = false;

    bool      talkerExists          = false;
    bool      talkerAlive           = false;
    bool      talkerDeleting        = false;
    bool      talkerHumanConnected  = false;

    bool      talkerHasListenJob    = false;   // front JQ_ACTION job is JAT_LISTEN (0x19)
    uint32_t  talkerListenTarget    = 0;       // talker's JAT_LISTEN GoalObject GOID
    bool      inRange               = false;   // AIQuery::IsInRange(npc, talker, maxTalkRangeM)
};

struct TrackedTalk {
    uint32_t  npcGoid               = 0;
    uintptr_t jobPtr                = 0;
    uint32_t  talkerGoid            = 0;
    uint32_t  firstSeenTick         = 0;
    uint32_t  notListeningSinceTick = 0;
    uint32_t  outOfRangeSinceTick   = 0;
    uint32_t  sentTalkEndTick       = 0;
    bool      hasNotListeningSince  = false;
    bool      hasOutOfRangeSince    = false;
    bool      sentTalkEnd           = false;
    bool      forceDeleteIssued     = false;
    bool      active                = false;
};

enum class Action {
    None = 0,
    SendReqTalkEnd,        // Attempt 1: SendWorldMessage(WE_REQ_TALK_END, fromGoid, npcGoid)
    ForceMarkForDeletion,  // Attempt 2: Job::MarkForDeletion(job) if skrit ignored WE_REQ_TALK_END (e.g. Face$)
};

struct Decision {
    Action      action    = Action::None;
    StaleReason reason    = StaleReason::Active;
    uint32_t    elapsedMs = 0;
};

inline Decision EvaluateTalk(TrackedTalk& rec, const TalkSample& s, uint32_t nowTick, const Config& cfg) {
    Decision out{};
    if (s.npcGoid == 0 || s.npcGoid == kGoidInvalid || s.jobPtr == 0) {
        return out;
    }

    // Start tracking whenever we see a fresh JAT_TALK job on this NPC.
    if (!rec.active || rec.npcGoid != s.npcGoid || rec.jobPtr != s.jobPtr || rec.talkerGoid != s.talkerGoid) {
        rec = TrackedTalk{};
        rec.npcGoid       = s.npcGoid;
        rec.jobPtr        = s.jobPtr;
        rec.talkerGoid    = s.talkerGoid;
        rec.firstSeenTick = nowTick;
        rec.active        = true;
    }

    const uint32_t elapsed = static_cast<uint32_t>(nowTick - rec.firstSeenTick);
    out.elapsedMs = elapsed;

    // If WE_REQ_TALK_END was already sent for this exact Job* and it is STILL alive after
    // forceDeleteRetryMs (e.g. a custom skrit stuck in state Face$), escalate once to MarkForDeletion.
    if (rec.sentTalkEnd) {
        if (!rec.forceDeleteIssued &&
            static_cast<uint32_t>(nowTick - rec.sentTalkEndTick) >= cfg.forceDeleteRetryMs) {
            rec.forceDeleteIssued = true;
            out.action = Action::ForceMarkForDeletion;
            out.reason = StaleReason::MaxDurationExceeded;
        }
        return out;
    }

    // 1. Immediate release: talker GOID invalid, missing, dead, deleting, or disconnected.
    if (s.talkerGoid == 0 || s.talkerGoid == kGoidInvalid || !s.talkerExists) {
        rec.sentTalkEnd     = true;
        rec.sentTalkEndTick = nowTick;
        out.action          = Action::SendReqTalkEnd;
        out.reason          = StaleReason::InvalidOrMissingTalker;
        return out;
    }
    if (s.talkerDeleting || !s.talkerAlive) {
        rec.sentTalkEnd     = true;
        rec.sentTalkEndTick = nowTick;
        out.action          = Action::SendReqTalkEnd;
        out.reason          = StaleReason::DeadOrDeletingTalker;
        return out;
    }
    if (!s.talkerHumanConnected) {
        rec.sentTalkEnd     = true;
        rec.sentTalkEndTick = nowTick;
        out.action          = Action::SendReqTalkEnd;
        out.reason          = StaleReason::DisconnectedOrNonHumanTalker;
        return out;
    }

    // 2. Grace-guarded release: talker left range/frustum.
    if (!s.inRange) {
        if (!rec.hasOutOfRangeSince) {
            rec.hasOutOfRangeSince = true;
            rec.outOfRangeSinceTick = nowTick;
        }
        if (static_cast<uint32_t>(nowTick - rec.outOfRangeSinceTick) >= cfg.outOfRangeGraceMs) {
            rec.sentTalkEnd     = true;
            rec.sentTalkEndTick = nowTick;
            out.action          = Action::SendReqTalkEnd;
            out.reason          = StaleReason::TalkerOutOfRange;
            return out;
        }
    } else {
        rec.hasOutOfRangeSince = false;
    }

    // 3. Grace-guarded release: talker is no longer running JAT_LISTEN targeting this NPC
    // (walked away, attacked, cast, took damage, clicked Shop and missed RSSendReqTalkEnd, etc.).
    const bool listeningToThisNpc = s.talkerHasListenJob && (s.talkerListenTarget == s.npcGoid);
    if (!listeningToThisNpc) {
        if (!rec.hasNotListeningSince) {
            rec.hasNotListeningSince = true;
            rec.notListeningSinceTick = nowTick;
        }
        if (static_cast<uint32_t>(nowTick - rec.notListeningSinceTick) >= cfg.notListeningGraceMs) {
            rec.sentTalkEnd     = true;
            rec.sentTalkEndTick = nowTick;
            out.action          = Action::SendReqTalkEnd;
            out.reason          = StaleReason::TalkerNotListening;
            return out;
        }
    } else {
        rec.hasNotListeningSince = false;
    }

    // 4. Hard cap: prevents AFK players or client-side LOS drops from holding an NPC busy indefinitely.
    // Note: Ending JAT_TALK on the server does NOT close a player's already-open dialogue or store UI.
    const uint32_t maxMs = s.npcHasStore ? cfg.maxShopTalkMs : cfg.maxNpcTalkMs;
    if (maxMs > 0 && elapsed >= maxMs) {
        rec.sentTalkEnd     = true;
        rec.sentTalkEndTick = nowTick;
        out.action          = Action::SendReqTalkEnd;
        out.reason          = StaleReason::MaxDurationExceeded;
        return out;
    }

    return out;
}

}  // namespace talkfix
