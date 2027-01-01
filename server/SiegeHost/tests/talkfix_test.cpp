// talkfix_test.cpp — Unit tests for talkfix_logic.h (1.5.63 stuck-NPC busy fix).
#include "../src/talkfix_logic.h"
#include <cstdio>
#include <cstdlib>

static int g_pass = 0, g_fail = 0;

#define CHECK(expr) do { \
    if (expr) { ++g_pass; } \
    else { ++g_fail; std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); } \
} while (0)

static talkfix::TalkSample MakeHealthyShopSample(uint32_t npc = 0x1001, uintptr_t job = 0xDEAD0001, uint32_t player = 0x2002) {
    talkfix::TalkSample s{};
    s.npcGoid              = npc;
    s.jobPtr               = job;
    s.talkerGoid           = player;
    s.npcHasStore          = true;
    s.talkerExists         = true;
    s.talkerAlive          = true;
    s.talkerDeleting       = false;
    s.talkerHumanConnected = true;
    s.talkerHasListenJob   = true;
    s.talkerListenTarget   = npc;
    s.inRange              = true;
    return s;
}

int main() {
    const talkfix::Config cfg{};

    // 1. Healthy active talk stays active up to maxShopTalkMs, then releases cleanly.
    {
        talkfix::TrackedTalk rec{};
        auto s = MakeHealthyShopSample();
        auto d0 = talkfix::EvaluateTalk(rec, s, 1000, cfg);
        CHECK(d0.action == talkfix::Action::None);
        CHECK(d0.reason == talkfix::StaleReason::Active);

        auto d1 = talkfix::EvaluateTalk(rec, s, 15999, cfg);
        CHECK(d1.action == talkfix::Action::None);

        auto d2 = talkfix::EvaluateTalk(rec, s, 16000, cfg);
        CHECK(d2.action == talkfix::Action::SendReqTalkEnd);
        CHECK(d2.reason == talkfix::StaleReason::MaxDurationExceeded);
        CHECK(d2.elapsedMs == 15000);

        // Immediately after sending WE_REQ_TALK_END, wait for retry window before force delete.
        auto d3 = talkfix::EvaluateTalk(rec, s, 16500, cfg);
        CHECK(d3.action == talkfix::Action::None);

        // If same Job* survives >= 1000 ms after WE_REQ_TALK_END, escalate once to ForceMarkForDeletion.
        auto d4 = talkfix::EvaluateTalk(rec, s, 17000, cfg);
        CHECK(d4.action == talkfix::Action::ForceMarkForDeletion);

        // Do not spam ForceMarkForDeletion on subsequent ticks for the same Job*.
        auto d5 = talkfix::EvaluateTalk(rec, s, 18000, cfg);
        CHECK(d5.action == talkfix::Action::None);
    }

    // 2. Non-shop NPC gets longer maxNpcTalkMs (30s) before AFK timeout.
    {
        talkfix::TrackedTalk rec{};
        auto s = MakeHealthyShopSample();
        s.npcHasStore = false;
        CHECK(talkfix::EvaluateTalk(rec, s, 5000, cfg).action == talkfix::Action::None);
        CHECK(talkfix::EvaluateTalk(rec, s, 25000, cfg).action == talkfix::Action::None);
        auto d = talkfix::EvaluateTalk(rec, s, 35000, cfg);
        CHECK(d.action == talkfix::Action::SendReqTalkEnd);
        CHECK(d.reason == talkfix::StaleReason::MaxDurationExceeded);
    }

    // 3. Disconnected / deleted talker releases IMMEDIATELY (0ms grace).
    {
        talkfix::TrackedTalk rec{};
        auto s = MakeHealthyShopSample();
        s.talkerExists = false;
        auto d = talkfix::EvaluateTalk(rec, s, 1000, cfg);
        CHECK(d.action == talkfix::Action::SendReqTalkEnd);
        CHECK(d.reason == talkfix::StaleReason::InvalidOrMissingTalker);
    }

    // 4. Dead or deleting talker releases IMMEDIATELY (0ms grace).
    {
        talkfix::TrackedTalk rec{};
        auto s = MakeHealthyShopSample();
        s.talkerAlive = false;
        auto d = talkfix::EvaluateTalk(rec, s, 1000, cfg);
        CHECK(d.action == talkfix::Action::SendReqTalkEnd);
        CHECK(d.reason == talkfix::StaleReason::DeadOrDeletingTalker);
    }

    // 5. Player disconnected (Player* invalid/non-human) releases IMMEDIATELY.
    {
        talkfix::TrackedTalk rec{};
        auto s = MakeHealthyShopSample();
        s.talkerHumanConnected = false;
        auto d = talkfix::EvaluateTalk(rec, s, 1000, cfg);
        CHECK(d.action == talkfix::Action::SendReqTalkEnd);
        CHECK(d.reason == talkfix::StaleReason::DisconnectedOrNonHumanTalker);
    }

    // 6. Player stopped listening (walked away / cast / took damage / opened store) -> 2s grace, then release.
    {
        talkfix::TrackedTalk rec{};
        auto s = MakeHealthyShopSample();
        CHECK(talkfix::EvaluateTalk(rec, s, 1000, cfg).action == talkfix::Action::None);

        s.talkerHasListenJob = false;
        CHECK(talkfix::EvaluateTalk(rec, s, 2000, cfg).action == talkfix::Action::None);
        CHECK(talkfix::EvaluateTalk(rec, s, 3999, cfg).action == talkfix::Action::None);
        auto d = talkfix::EvaluateTalk(rec, s, 4000, cfg);
        CHECK(d.action == talkfix::Action::SendReqTalkEnd);
        CHECK(d.reason == talkfix::StaleReason::TalkerNotListening);
    }

    // 7. Player started listening to a DIFFERENT NPC -> counts as not listening to THIS NPC.
    {
        talkfix::TrackedTalk rec{};
        auto s = MakeHealthyShopSample(0x1001, 0xDEAD0001, 0x2002);
        s.talkerListenTarget = 0x9999;  // different NPC!
        CHECK(talkfix::EvaluateTalk(rec, s, 1000, cfg).action == talkfix::Action::None);
        auto d = talkfix::EvaluateTalk(rec, s, 3000, cfg);
        CHECK(d.action == talkfix::Action::SendReqTalkEnd);
        CHECK(d.reason == talkfix::StaleReason::TalkerNotListening);
    }

    // 8. Transient 1s flicker of not-listening resets grace timer if player resumes listening.
    {
        talkfix::TrackedTalk rec{};
        auto s = MakeHealthyShopSample();
        CHECK(talkfix::EvaluateTalk(rec, s, 1000, cfg).action == talkfix::Action::None);
        s.talkerHasListenJob = false;
        CHECK(talkfix::EvaluateTalk(rec, s, 2000, cfg).action == talkfix::Action::None);
        s.talkerHasListenJob = true;
        CHECK(talkfix::EvaluateTalk(rec, s, 3000, cfg).action == talkfix::Action::None);
        s.talkerHasListenJob = false;
        CHECK(talkfix::EvaluateTalk(rec, s, 4000, cfg).action == talkfix::Action::None);
        CHECK(talkfix::EvaluateTalk(rec, s, 5500, cfg).action == talkfix::Action::None);
        auto d = talkfix::EvaluateTalk(rec, s, 6000, cfg);
        CHECK(d.action == talkfix::Action::SendReqTalkEnd);
        CHECK(d.reason == talkfix::StaleReason::TalkerNotListening);
    }

    // 9. Talker out of range (e.g. teleported/recalled) -> 2s grace, then release.
    {
        talkfix::TrackedTalk rec{};
        auto s = MakeHealthyShopSample();
        s.inRange = false;
        CHECK(talkfix::EvaluateTalk(rec, s, 1000, cfg).action == talkfix::Action::None);
        CHECK(talkfix::EvaluateTalk(rec, s, 2999, cfg).action == talkfix::Action::None);
        auto d = talkfix::EvaluateTalk(rec, s, 3000, cfg);
        CHECK(d.action == talkfix::Action::SendReqTalkEnd);
        CHECK(d.reason == talkfix::StaleReason::TalkerOutOfRange);
    }

    // 10. New JAT_TALK Job* on the same NPC resets timer & sentTalkEnd cleanly.
    {
        talkfix::TrackedTalk rec{};
        auto s1 = MakeHealthyShopSample(0x1001, 0xDEAD0001, 0x2002);
        s1.talkerExists = false;
        CHECK(talkfix::EvaluateTalk(rec, s1, 1000, cfg).action == talkfix::Action::SendReqTalkEnd);

        auto s2 = MakeHealthyShopSample(0x1001, 0xDEAD0002, 0x3003);
        auto d = talkfix::EvaluateTalk(rec, s2, 2000, cfg);
        CHECK(d.action == talkfix::Action::None);
        CHECK(d.elapsedMs == 0);
        CHECK(!rec.sentTalkEnd);
    }

    // 11. 32-bit GetTickCount() wraparound safety.
    {
        talkfix::TrackedTalk rec{};
        auto s = MakeHealthyShopSample();
        const uint32_t start = 0xFFFFE000u;
        CHECK(talkfix::EvaluateTalk(rec, s, start, cfg).action == talkfix::Action::None);
        CHECK(talkfix::EvaluateTalk(rec, s, start + 14000u, cfg).action == talkfix::Action::None);
        auto d = talkfix::EvaluateTalk(rec, s, start + 15000u, cfg);
        CHECK(d.action == talkfix::Action::SendReqTalkEnd);
        CHECK(d.reason == talkfix::StaleReason::MaxDurationExceeded);
        CHECK(d.elapsedMs == 15000u);
    }

    std::printf("talkfix_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
