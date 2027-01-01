// talkfix.cpp — 1.5.63: Prevents vendors & quest NPCs from becoming permanently "busy" (stuck JAT_TALK).
//
// ROOT CAUSE (verified in DSLOA.exe v1.50 + Logic.dsres job_talk*.skrit):
//   1. UICommands::RSTalk (0x00512900) rejects any click on an NPC whose front JQ_ACTION job is
//      JAT_TALK (0x1F) with UICommands::RCTalkBusy ("<MSG>%s is currently busy.") unless the
//      clicking player already holds JAT_LISTEN (0x19).
//   2. Every job_talk*.skrit (including job_talk_mp.skrit used by Wern Silverforge in Meren) waits
//      indefinitely in state Talk$ for WE_REQ_TALK_END (0x43) with no timeout or disconnect check.
//   3. UIDialogueHandler::RSSendReqTalkEnd (0x004FA6FD) is the ONLY RPC that sends WE_REQ_TALK_END
//      to the server, and is skipped whenever a player disconnects/crashes, dies/teleports out of
//      frustum, cancels JAT_LISTEN early, or hits the client-side LOS failure bug in FUN_005d0773
//      (0x005D07BA), which posts WE_REQ_TALK_END locally via PostWorldMessage instead of over FuBi.
//
// FIX (two independent layers):
//   - Server (Role::Server): 1 Hz main-loop watchdog scans GoDb for any non-human NPC in JAT_TALK
//     whose talker is missing/dead/disconnected/out-of-range/not-listening or past the AFK cap
//     (15 s shops, 30 s other NPCs) and cleanly sends WE_REQ_TALK_END (0x43), escalating to
//     Job::MarkForDeletion if a custom skrit ignores WE_REQ_TALK_END. Works even for old clients.
//   - Client (Role::Client): Hooks the vanilla LOS-fail PostWorldMessage call at 0x005D07D0 inside
//     FUN_005d0773 and queues a clean main-loop UIDialogueHandler::RSSendReqTalkEnd RPC on the next
//     frame (outside the RCActivateDialogue FuBi scope) so LOS aborts free the NPC immediately.

#include "talkfix.h"
#include "talkfix_logic.h"
#include "siegehost.h"
#include "engine.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr DWORD  kScanIntervalMs    = 1000;
constexpr DWORD  kWalkCap           = 200000;
constexpr int    kGoDbGoList        = 0x338;
constexpr int    kGoNext            = 0x70;
constexpr int    kJobQAction        = 1;
constexpr int    kLifeAliveConsc    = 1;
constexpr DWORD  kLosFailCallSite   = 0x005D07D0;
constexpr DWORD  kPostWorldMsgVA    = 0x00596EE2;

// ---- Verified DSLOA.exe v1.50 engine bindings ----
const auto GoDb_FindGo          = (void* (__thiscall*)(void* godb, DWORD goid))0x00550A6B;
const auto Go_TemplateName      = (const char* (__thiscall*)(void* go))0x005390A3;
const auto Go_HasStore          = (bool (__thiscall*)(void* go))0x0047C280;
const auto Go_GetLifeState      = (int (__thiscall*)(void* go))0x00539405;
const auto GoMind_GetFrontJob   = (void* (__thiscall*)(void* mind, int jobQ))0x005DBF4E;
const auto Job_MarkForDeletion  = (void (__thiscall*)(void* job))0x005F8606;
const auto Player_IsValid       = (BYTE (__cdecl*)(void* pl))0x00569054;
const auto Player_IsHuman       = (BYTE (__thiscall*)(void* pl))0x00487EE0;
const auto AIQuery_IsInRangeGo  = (bool (__thiscall*)(void* aiq, void* a, void* b, float range))0x005EADDF;
const auto SendWorldMessage     = (void (__cdecl*)(DWORD evt, DWORD fromGoid, DWORD toGoid))0x00596E6E;
const auto PostWorldMessage     = (void (__cdecl*)(DWORD evt, DWORD fromGoid, DWORD toGoid, float delay))0x00596EE2;
const auto UIDialogue_SendEnd   = (void (__thiscall*)(void* ui, DWORD fromGoid, DWORD toGoid))0x004FA6FD;
const auto Server_ScreenHero    = (void* (__thiscall*)(void* srv))0x00570565;

bool MemReadable(const void* ptr, size_t len) {
    if (!ptr || (uintptr_t)ptr < 0x10000) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(ptr, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD ok = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                     PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & ok)) return false;
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    uintptr_t end = (uintptr_t)ptr + len;
    uintptr_t regEnd = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    return end <= regEnd;
}

template <typename T>
bool ReadVal(const void* base, size_t off, T* out) {
    const void* p = (const BYTE*)base + off;
    if (!MemReadable(p, sizeof(T))) return false;
    memcpy(out, p, sizeof(T));
    return true;
}

bool IsHumanOwnedGo(const void* go) {
    void* owner = nullptr;
    if (!ReadVal(go, 0x78, &owner) || !owner) return false;
    int ctrl = 0;
    if (!ReadVal(owner, 0x14, &ctrl)) return false;
    return ctrl == 1;
}

bool IsInGameState() {
    const char* ws = eng::CurrentWorldState();
    return ws && strstr(ws, "_ingame") != nullptr;
}

// ---- State ----
bool                        g_installedServer  = false;
bool                        g_installedClient  = false;
DWORD                       g_nextScanTick     = 0;
DWORD                       g_freedCount       = 0;
DWORD                       g_forceFreedCount  = 0;
DWORD                       g_lastActiveCount  = 0;
DWORD                       g_clientLosSent    = 0;
std::vector<talkfix::TrackedTalk> g_tracked;

// Pending NPC GOID captured from FUN_005d0773 LOS-fail branch on client, flushed on next main tick.
volatile LONG               g_pendingClientTalkEndNpc = 0;

talkfix::TrackedTalk* FindOrAddTracked(uint32_t npcGoid) {
    for (auto& t : g_tracked) {
        if (t.npcGoid == npcGoid) return &t;
    }
    talkfix::TrackedTalk rec{};
    rec.npcGoid = npcGoid;
    g_tracked.push_back(rec);
    return &g_tracked.back();
}

talkfix::Config MakeRuntimeConfig() {
    talkfix::Config c{};
    const auto& sc = Cfg();
    if (sc.talkFixShopMaxSeconds > 0)    c.maxShopTalkMs       = (uint32_t)sc.talkFixShopMaxSeconds * 1000u;
    if (sc.talkFixNpcMaxSeconds > 0)     c.maxNpcTalkMs        = (uint32_t)sc.talkFixNpcMaxSeconds * 1000u;
    if (sc.talkFixGraceMs > 0) {
        c.notListeningGraceMs = (uint32_t)sc.talkFixGraceMs;
        c.outOfRangeGraceMs   = (uint32_t)sc.talkFixGraceMs;
    }
    if (sc.talkFixMaxRange > 1.0f)       c.maxTalkRangeM       = sc.talkFixMaxRange;
    return c;
}

// ---- Client LOS-fail hook (0x005D07D0 inside FUN_005d0773) ----
void __cdecl Hook_ClientTalkLosPostWorldMessage(DWORD evt, DWORD fromGoid, DWORD toGoid, float delay) {
    PostWorldMessage(evt, fromGoid, toGoid, delay);
    if (evt == talkfix::kWorldEventReqTalkEnd && toGoid != 0 && toGoid != talkfix::kGoidInvalid) {
        InterlockedExchange(&g_pendingClientTalkEndNpc, (LONG)toGoid);
    }
}

bool InstallClientLosHook() {
    BYTE* site = (BYTE*)kLosFailCallSite;
    // Expected: E8 0D 67 FC FF  (call 0x00596EE2 = PostWorldMessage)
    static const BYTE kExpect[5] = { 0xE8, 0x0D, 0x67, 0xFC, 0xFF };
    if (!MemReadable(site, 5) || memcmp(site, kExpect, 5) != 0) {
        Log("TalkFix[CLI]: unexpected bytes at 0x%08lX, client LOS hook skipped.", kLosFailCallSite);
        return false;
    }
    DWORD old = 0;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        Log("TalkFix[CLI]: VirtualProtect failed at 0x%08lX (%lu).", kLosFailCallSite, GetLastError());
        return false;
    }
    int32_t rel = (int32_t)((uintptr_t)&Hook_ClientTalkLosPostWorldMessage - (uintptr_t)(site + 5));
    memcpy(site + 1, &rel, 4);
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    Log("TalkFix[CLI]: hooked RCActivateDialogue LOS-fail PostWorldMessage at 0x%08lX.", kLosFailCallSite);
    return true;
}

}  // namespace

void TalkFix_Init() {
    const auto& sc = Cfg();
    if (!sc.talkFixEnabled) {
        Log("TalkFix: disabled ([TalkFix] Enabled=0).");
        return;
    }
    if (sc.role == Role::Server) {
        g_installedServer = true;
        g_tracked.clear();
        g_freedCount = 0;
        g_forceFreedCount = 0;
        g_lastActiveCount = 0;
        g_nextScanTick = GetTickCount() + 2000;
        talkfix::Config cfg = MakeRuntimeConfig();
        Log("TalkFix[SRV]: armed (shopMax=%us, npcMax=%us, grace=%ums, maxRange=%.1fm).",
            cfg.maxShopTalkMs / 1000u, cfg.maxNpcTalkMs / 1000u,
            cfg.notListeningGraceMs, cfg.maxTalkRangeM);
    } else if (sc.role == Role::Client) {
        g_installedClient = InstallClientLosHook();
    }
}

void TalkFix_ServerTick() {
    if (!g_installedServer) return;
    DWORD now = GetTickCount();
    if ((int32_t)(now - g_nextScanTick) < 0) return;
    g_nextScanTick = now + kScanIntervalMs;

    if (!IsInGameState()) return;

    void* godb = nullptr;
    if (!ReadVal((void*)0x007ACF4C, 0, &godb) || !godb) return;
    void* head = nullptr;
    if (!ReadVal(godb, kGoDbGoList, &head) || !head) return;
    void* go = nullptr;
    if (!ReadVal(head, kGoNext, &go) || !go) return;

    void* aiq = nullptr;
    ReadVal((void*)0x007AD268, 0, &aiq);

    const talkfix::Config cfg = MakeRuntimeConfig();
    std::vector<uint32_t> seenTalkingNpcs;
    DWORD walked = 0;
    DWORD activeTalks = 0;

    while (go && go != head && walked < kWalkCap) {
        ++walked;
        void* nextGo = nullptr;
        if (!ReadVal(go, kGoNext, &nextGo)) break;

        BYTE f96 = 0;
        if (!ReadVal(go, 0x96, &f96) || (f96 & 0x88u) != 0) {
            go = nextGo;
            continue;
        }
        if (IsHumanOwnedGo(go)) {
            go = nextGo;
            continue;
        }
        void* mind = nullptr;
        if (!ReadVal(go, 0x34, &mind) || !mind || !MemReadable(mind, 0x78)) {
            go = nextGo;
            continue;
        }

        void* job = GoMind_GetFrontJob(mind, kJobQAction);
        if (!job || !MemReadable(job, 0x24)) {
            go = nextGo;
            continue;
        }
        DWORD jat = 0;
        BYTE jobFlags = 0;
        ReadVal(job, 0x00, &jat);
        ReadVal(job, 0x10, &jobFlags);
        if (jat != talkfix::kJobTypeTalk || (jobFlags & 0x02u) != 0) {
            go = nextGo;
            continue;
        }

        // Found an NPC currently running JAT_TALK (0x1F).
        DWORD npcGoid = 0, npcScid = 0, talkerGoid = 0;
        ReadVal(go, 0x4C, &npcGoid);
        ReadVal(go, 0x50, &npcScid);
        ReadVal(job, 0x1C, &talkerGoid);
        if (npcGoid == 0 || npcGoid == talkfix::kGoidInvalid) {
            go = nextGo;
            continue;
        }

        ++activeTalks;
        seenTalkingNpcs.push_back(npcGoid);

        talkfix::TalkSample sample{};
        sample.npcGoid     = npcGoid;
        sample.jobPtr      = (uintptr_t)job;
        sample.talkerGoid  = talkerGoid;
        sample.npcHasStore = Go_HasStore(go);

        void* talkerGo = nullptr;
        if (talkerGoid != 0 && talkerGoid != talkfix::kGoidInvalid) {
            talkerGo = GoDb_FindGo(godb, talkerGoid);
        }
        if (talkerGo && MemReadable(talkerGo, 0x9C)) {
            sample.talkerExists = true;
            BYTE tf96 = 0;
            ReadVal(talkerGo, 0x96, &tf96);
            sample.talkerDeleting = (tf96 & 0x88u) != 0;
            if (!sample.talkerDeleting) {
                sample.talkerAlive = (Go_GetLifeState(talkerGo) == kLifeAliveConsc);
            }

            void* owner = nullptr;
            if (ReadVal(talkerGo, 0x78, &owner) && owner && MemReadable(owner, 0x20)) {
                sample.talkerHumanConnected = (Player_IsValid(owner) != 0) && (Player_IsHuman(owner) != 0);
            }

            void* tmind = nullptr;
            if (ReadVal(talkerGo, 0x34, &tmind) && tmind && MemReadable(tmind, 0x78)) {
                void* tjob = GoMind_GetFrontJob(tmind, kJobQAction);
                if (tjob && MemReadable(tjob, 0x24)) {
                    DWORD tjat = 0;
                    BYTE tflags = 0;
                    DWORD tgoal = 0;
                    ReadVal(tjob, 0x00, &tjat);
                    ReadVal(tjob, 0x10, &tflags);
                    ReadVal(tjob, 0x1C, &tgoal);
                    if (tjat == talkfix::kJobTypeListen && (tflags & 0x02u) == 0) {
                        sample.talkerHasListenJob = true;
                        sample.talkerListenTarget = tgoal;
                    }
                }
            }

            if (aiq && !sample.talkerDeleting) {
                sample.inRange = AIQuery_IsInRangeGo(aiq, go, talkerGo, cfg.maxTalkRangeM);
            }
        }

        talkfix::TrackedTalk* rec = FindOrAddTracked(npcGoid);
        talkfix::Decision dec = talkfix::EvaluateTalk(*rec, sample, now, cfg);
        if (dec.action == talkfix::Action::SendReqTalkEnd) {
            const char* tpl = Go_TemplateName(go);
            if (!tpl || !MemReadable(tpl, 1)) tpl = "?";
            DWORD fromGoid = sample.talkerExists ? talkerGoid : talkfix::kGoidInvalid;
            SendWorldMessage(talkfix::kWorldEventReqTalkEnd, fromGoid, npcGoid);
            ++g_freedCount;
            Log("TalkFix[SRV]: released stuck JAT_TALK on '%s' (scid=0x%08lX goid=0x%08lX shop=%d) "
                "talker=0x%08lX reason=%s elapsed=%lums",
                tpl, npcScid, npcGoid, sample.npcHasStore ? 1 : 0,
                talkerGoid, talkfix::StaleReasonName(dec.reason), (unsigned long)dec.elapsedMs);
        } else if (dec.action == talkfix::Action::ForceMarkForDeletion) {
            const char* tpl = Go_TemplateName(go);
            if (!tpl || !MemReadable(tpl, 1)) tpl = "?";
            Job_MarkForDeletion(job);
            ++g_forceFreedCount;
            Log("TalkFix[SRV]: force-deleted unresponsive JAT_TALK on '%s' (scid=0x%08lX goid=0x%08lX shop=%d) "
                "talker=0x%08lX elapsed=%lums",
                tpl, npcScid, npcGoid, sample.npcHasStore ? 1 : 0,
                talkerGoid, (unsigned long)dec.elapsedMs);
        }

        go = nextGo;
    }

    g_lastActiveCount = activeTalks;

    // Prune tracked entries for NPCs no longer in JAT_TALK.
    for (size_t i = 0; i < g_tracked.size();) {
        bool stillSeen = false;
        for (uint32_t id : seenTalkingNpcs) {
            if (id == g_tracked[i].npcGoid) { stillSeen = true; break; }
        }
        if (!stillSeen) {
            g_tracked[i] = g_tracked.back();
            g_tracked.pop_back();
        } else {
            ++i;
        }
    }
}

void TalkFix_ClientTick() {
    if (!g_installedClient) return;
    LONG pending = InterlockedExchange(&g_pendingClientTalkEndNpc, 0);
    if (pending == 0) return;
    if (!IsInGameState()) return;

    DWORD npcGoid = (DWORD)pending;
    void* ui = nullptr;
    if (!ReadVal((void*)0x007ACF88, 0, &ui) || !ui) return;

    DWORD fromGoid = talkfix::kGoidInvalid;
    void* srv = nullptr;
    if (ReadVal((void*)0x007ACF70, 0, &srv) && srv && MemReadable(srv, 0x20)) {
        void* hero = Server_ScreenHero(srv);
        if (hero && MemReadable(hero, 0x54)) {
            DWORD hg = 0;
            if (ReadVal(hero, 0x4C, &hg) && hg != 0 && hg != talkfix::kGoidInvalid) {
                fromGoid = hg;
            }
        }
    }

    UIDialogue_SendEnd(ui, fromGoid, npcGoid);
    ++g_clientLosSent;
    Log("TalkFix[CLI]: LOS rejected dialogue for npc goid=0x%08lX -> sent RSSendReqTalkEnd (from=0x%08lX, count=%lu).",
        npcGoid, fromGoid, (unsigned long)g_clientLosSent);
}

std::string TalkFix_HeartbeatLines() {
    char buf[160];
    snprintf(buf, sizeof(buf),
             "talkfix=%s\ntalkfix_active=%lu\ntalkfix_freed=%lu\ntalkfix_forced=%lu\n",
             g_installedServer ? "on" : "off",
             (unsigned long)g_lastActiveCount,
             (unsigned long)g_freedCount,
             (unsigned long)g_forceFreedCount);
    return buf;
}
