// netrate.cpp — measure the game's main-loop rate and the engine's multiplayer send rate,
// tune NetFuBiSend / NetFuBiReceive cadence, and (1.5.61, server-only) pace per-player
// NetFuBiSend flushes against DirectPlay8's send queue via IDirectPlay8Server::GetSendQueueInfo.
//
// Reverse engineering (see 03-analysis/RE-05-mp-send-rate.md & DSLOA.exe v1.50 Ghidra):
//   ?SetMPSendFrequency@TattooGame@@QAEXH@Z  0x00475C53  -> NetFuBiSend[0x40] = 1.0f / (float)freq
//   ?SetSendDelay@NetFuBiSend@@QAEXM@Z       0x00471D98  -> NetFuBiSend[0x40] = delay (seconds)
//   ?FUBI_GetClassSingleton@NetFuBiSend@@    0x004781E2  -> returns *(void**)0x007ACF68
//   NetFuBiSend::Update                      0x00594C17  __thiscall(bool forceFlush)
//   NetFuBiSend::PackMachineQueue            0x00594D28  __thiscall(DWORD dpnid, void* outBuf)
//   NetFuBiSend::m_Map::find                 0x0059660E  __thiscall(void** outIter, const DWORD* key)
//   g_DirectPlay8Server                      *(void**)0x007B3E2C  (vtable +0x18 = GetSendQueueInfo)
//   g_LocalRpcMachineId                      *(DWORD**)0x007ACB68

#include "siegehost.h"
#include "netpace_logic.h"
#include "engine.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

// The exe is not ASLR-relocated (image base 0x400000); every address in engine.h is absolute.
const DWORD  kExpectedImageBase            = 0x00400000;
void** const kNetPipeSlot                  = (void**)0x007ACF64;
void** const kNetFuBiSendSlot              = (void**)0x007ACF68;
void** const kNetFuBiReceiveSlot           = (void**)0x007ACF6C;
void** const kDP8ServerSlot                = (void**)0x007B3E2C;
DWORD** const kLocalMachineIdPtrSlot       = (DWORD**)0x007ACB68;

const size_t kSendDelayOffset              = 0x40;
const size_t kRecvRetryDelayOffset         = 0x60;
const size_t kNetPipeBackupThresholdOffset = 0x168;
const DWORD  kTargetBackupThreshold        = 0x20000;  // 128 KB (replaces 1 KB dial-up slownet pause threshold)
const float  kRecvRetryTargetDelay         = 1.0f / 64.0f;  // keep incoming RPC retry responsive at 64 Hz

// A send delay outside this range means the field is not what we think it is: never write then.
const float kMinSaneDelay = 0.001f;  // 1000 Hz
const float kMaxSaneDelay = 1.000f;  //    1 Hz

volatile LONG g_frames = 0;   // incremented from the main pump
DWORD g_windowStart = 0;
DWORD g_windowFrames = 0;
float g_fps = 0.0f;

bool g_baseChecked = false;
bool g_baseOk = false;
bool g_loggedDefault = false;
bool g_refusedOnce = false;
bool g_loggedRecvRetry = false;
bool g_loggedBackupThreshold = false;
float g_defaultDelay = 0.0f;
float g_curDelay = 0.0f;
long g_reapplied = 0;

// TattooGame+0x248 is the argument of a Sleep() in the game's main loop:
//   ?SetMPSleep@TattooGame@@QAEXH@Z  0x00401C3F  -> TattooGame[0x248] = ms
//   FUN_00477118                                 -> Sleep(TattooGame[0x248])
const size_t kMpSleepOffset = 0x248;
int g_mpSleep = -1;

// ---- 1.5.61: Per-player DirectPlay8 send-queue backpressure (server-only) ----
typedef void (__fastcall* NetFuBiUpdateFn)(void* self, void* edx, DWORD forceFlush);
typedef BYTE (__fastcall* PackMachineQueueFn)(void* self, void* edx, DWORD dpnid, void* outBuf);
typedef void** (__thiscall* MapFindFn)(void* mapThis, void** outIter, const DWORD* key);
typedef HRESULT (__stdcall* DP8GetSendQueueInfoFn)(void* dp8Srv, DWORD dpnid, DWORD* pdwNumMsgs, DWORD* pdwNumBytes, DWORD dwFlags);

static NetFuBiUpdateFn     g_origFubiUpdate       = nullptr;
static PackMachineQueueFn  g_origPackMachineQueue = nullptr;
static bool                g_paceInstalled        = false;
static netpace::Controller g_paceCtrl;
static thread_local int    g_forcedFlushDepth     = 0;
static DWORD               g_lastPaceLogMs        = 0;
static uint64_t            g_lastPaceLogDeferred  = 0;
static uint64_t            g_lastPaceLogSent      = 0;

bool IsReadableMem(const void* ptr, size_t len) {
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

bool IsWritableField(const void* field) {
    if (!field || (uintptr_t)field < 0x10000) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(field, &mbi, sizeof mbi)) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD writable = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & writable) != 0;
}

bool InstallDetourNR(DWORD va, const BYTE* expect, size_t len, void* hook, void** outOrig, const char* name) {
    BYTE* src = (BYTE*)va;
    if (!IsReadableMem(src, len) || len < 5 || memcmp(src, expect, len) != 0) {
        Log("NetPace: detour verify failed for %s at 0x%08lX", name, va);
        return false;
    }
    BYTE* tramp = (BYTE*)VirtualAlloc(nullptr, len + 5, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) {
        Log("NetPace: VirtualAlloc failed for %s", name);
        return false;
    }
    memcpy(tramp, src, len);
    tramp[len] = 0xE9;
    *(int32_t*)(tramp + len + 1) = (int32_t)((va + len) - (DWORD)(tramp + len + 5));
    FlushInstructionCache(GetCurrentProcess(), tramp, len + 5);

    DWORD old = 0;
    if (!VirtualProtect(src, len, PAGE_EXECUTE_READWRITE, &old)) {
        Log("NetPace: VirtualProtect failed for %s (%lu)", name, GetLastError());
        return false;
    }
    src[0] = 0xE9;
    *(int32_t*)(src + 1) = (int32_t)((DWORD)hook - (va + 5));
    for (size_t i = 5; i < len; ++i) src[i] = 0x90;
    VirtualProtect(src, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), src, len);

    *outOrig = tramp;
    Log("NetPace: hooked %s at 0x%08lX (len=%u)", name, va, (unsigned)len);
    return true;
}

uint64_t PaceMonotonicNowMs() {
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

bool IsLocalHostMachineId(DWORD dpnid) {
    if (dpnid == 0) return true;
    DWORD* p = *kLocalMachineIdPtrSlot;
    if (!p || !IsReadableMem(p, sizeof(DWORD))) return false;
    return (*p == dpnid);
}

// Read-only inspection of a machine's NetFuBiSend queue to know whether any RPCs are pending
// and whether the pending payload exceeds bulkThresholdBytes (without mutating the queue).
void InspectMachineQueue(void* fubiSend, DWORD dpnid, size_t stopAtBytes,
                         bool& outHasData, size_t& outBytes) {
    outHasData = false;
    outBytes   = 0;
    if (!fubiSend || !IsReadableMem(fubiSend, 0x60)) return;

    void* mapEnd = *(void* const*)((const BYTE*)fubiSend + 0x58);
    if (!mapEnd) return;

    void* iter = nullptr;
    auto mapFind = (MapFindFn)0x0059660E;
    mapFind((BYTE*)fubiSend + 0x54, &iter, &dpnid);
    if (!iter || iter == mapEnd || !IsReadableMem(iter, 0x14)) return;

    void* queue = *(void* const*)((const BYTE*)iter + 0x10);
    if (!queue || !IsReadableMem(queue, 0x0C)) return;

    struct ListNode {
        ListNode* next;
        ListNode* prev;
        BYTE*     rpc;
    };
    ListNode* head = *(ListNode* const*)((const BYTE*)queue + 4);
    if (!head || !IsReadableMem(head, sizeof(ListNode))) return;

    ListNode* cur = head->next;
    if (!cur || cur == head) return;

    outHasData = true;
    size_t total = 5;  // outer FuBi frame header
    int safety = 0;
    while (cur && cur != head && ++safety <= 512) {
        if (!IsReadableMem(cur, sizeof(ListNode))) break;
        total += 5;
        BYTE* rpc = cur->rpc;
        if (rpc && IsReadableMem(rpc, 0x10)) {
            const BYTE* b = *(const BYTE* const*)(rpc + 0x08);
            const BYTE* e = *(const BYTE* const*)(rpc + 0x0C);
            if (b && e >= b) total += (size_t)(e - b);
        }
        if (total >= stopAtBytes) break;
        cur = cur->next;
    }
    outBytes = total;
}

bool QueryDP8SendQueue(DWORD dpnid, uint32_t& outMsgs, uint32_t& outBytes) {
    outMsgs  = 0;
    outBytes = 0;
    void* dpSrv = *kDP8ServerSlot;
    if (!dpSrv || !IsReadableMem(dpSrv, sizeof(void*))) return false;
    void** vtbl = *(void***)dpSrv;
    if (!vtbl || !IsReadableMem(vtbl, 7 * sizeof(void*))) return false;
    auto fn = (DP8GetSendQueueInfoFn)vtbl[6];  // +0x18: IDirectPlay8Server::GetSendQueueInfo
    if (!fn) return false;
    DWORD msgs = 0, bytes = 0;
    HRESULT hr = fn(dpSrv, dpnid, &msgs, &bytes, 0);
    if (FAILED(hr)) return false;
    outMsgs  = (uint32_t)msgs;
    outBytes = (uint32_t)bytes;
    return true;
}

void __fastcall Hook_NetFuBiSend_Update(void* self, void* edx, DWORD forceFlush) {
    const bool forced = ((forceFlush & 0xFFu) != 0);
    if (forced) ++g_forcedFlushDepth;
    g_origFubiUpdate(self, edx, forceFlush);
    if (forced) --g_forcedFlushDepth;
}

BYTE __fastcall Hook_NetFuBiSend_PackMachineQueue(void* self, void* edx, DWORD dpnid, void* outBuf) {
    if (!g_paceInstalled || !g_paceCtrl.GetConfig().enabled) {
        return g_origPackMachineQueue(self, edx, dpnid, outBuf);
    }

    netpace::Input in;
    in.dpnid          = dpnid;
    in.nowMs          = PaceMonotonicNowMs();
    in.isForcedFlush  = (g_forcedFlushDepth > 0);
    in.isLocalMachine = IsLocalHostMachineId(dpnid);

    if (in.isLocalMachine) {
        return g_origPackMachineQueue(self, edx, dpnid, outBuf);
    }

    InspectMachineQueue(self, dpnid, g_paceCtrl.GetConfig().bulkThresholdBytes,
                        in.queueHasData, in.pendingRpcBytes);
    if (!in.queueHasData) {
        // Queue is empty: tell controller so any prior defer timer clears, and avoid DirectPlay query.
        g_paceCtrl.Decide(in);
        return 0;
    }

    if (!in.isForcedFlush) {
        in.dpQueryOk = QueryDP8SendQueue(dpnid, in.dpQueuedMsgs, in.dpQueuedBytes);
    }

    if (g_paceCtrl.Decide(in) == netpace::Action::Defer) {
        // Leave RPCs intact inside NetFuBiSend's per-machine queue so they coalesce on the next flush.
        return 0;
    }

    return g_origPackMachineQueue(self, edx, dpnid, outBuf);
}

int* MpSleepPtr() {
    if (!g_baseOk) return nullptr;
    void* tg = eng::TattooGame_Singleton();
    if (!tg) return nullptr;
    char* field = (char*)tg + kMpSleepOffset;
    return IsWritableField(field) ? (int*)field : nullptr;
}

float* SendDelayPtr() {
    if (!g_baseChecked) {
        g_baseChecked = true;
        g_baseOk = ((DWORD)(ULONG_PTR)GetModuleHandleA(nullptr) == kExpectedImageBase);
        if (!g_baseOk)
            Log("NetRate: exe image base is %p, expected 0x%08lX - send-rate control disabled.",
                GetModuleHandleA(nullptr), kExpectedImageBase);
    }
    if (!g_baseOk) return nullptr;

    void* obj = *kNetFuBiSendSlot;  // null until the network singleton exists
    if (!obj) return nullptr;

    char* field = (char*)obj + kSendDelayOffset;
    return IsWritableField(field) ? (float*)field : nullptr;
}

float* RecvRetryDelayPtr() {
    if (!g_baseOk) return nullptr;
    void* obj = *kNetFuBiReceiveSlot;
    if (!obj) return nullptr;
    char* field = (char*)obj + kRecvRetryDelayOffset;
    return IsWritableField(field) ? (float*)field : nullptr;
}

DWORD* NetPipeBackupThresholdPtr() {
    if (!g_baseOk) return nullptr;
    void* obj = *kNetPipeSlot;
    if (!obj) return nullptr;
    char* field = (char*)obj + kNetPipeBackupThresholdOffset;
    return IsWritableField(field) ? (DWORD*)field : nullptr;
}

}  // namespace

void NR_Install() {
    if (Cfg().role != Role::Server) return;
    if ((DWORD)(ULONG_PTR)GetModuleHandleA(nullptr) != kExpectedImageBase) {
        Log("NetPace: unexpected exe image base %p - send-queue backpressure disabled.",
            GetModuleHandleA(nullptr));
        return;
    }

    netpace::Config nc;
    nc.enabled        = (Cfg().sendQueuePace != 0);
    nc.maxQueuedMsgs  = (Cfg().maxSendQueueMsgs > 0) ? (uint32_t)Cfg().maxSendQueueMsgs : 2u;
    nc.bulkQueuedMsgs = (Cfg().bulkSendQueueMsgs > 0) ? (uint32_t)Cfg().bulkSendQueueMsgs : 4u;
    if (nc.bulkQueuedMsgs < nc.maxQueuedMsgs) nc.bulkQueuedMsgs = nc.maxQueuedMsgs;
    g_paceCtrl.Configure(nc);

    if (!nc.enabled) {
        Log("NetPace: disabled by [Net] SendQueuePace=0.");
        return;
    }

    static const BYTE kUpdatePrologue[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18};
    static const BYTE kPackPrologue[]   = {0x55, 0x8B, 0xEC, 0x51, 0x53, 0x56};

    bool okUpdate = InstallDetourNR(0x00594C17, kUpdatePrologue, sizeof(kUpdatePrologue),
                                    (void*)&Hook_NetFuBiSend_Update, (void**)&g_origFubiUpdate,
                                    "NetFuBiSend::Update");
    bool okPack   = InstallDetourNR(0x00594D28, kPackPrologue, sizeof(kPackPrologue),
                                    (void*)&Hook_NetFuBiSend_PackMachineQueue, (void**)&g_origPackMachineQueue,
                                    "NetFuBiSend::PackMachineQueue");

    g_paceInstalled = okUpdate && okPack;
    if (g_paceInstalled) {
        Log("NetPace: armed (MaxSendQueueMsgs=%u, BulkSendQueueMsgs=%u at >=%uB, MaxDeferMs=%u) - "
            "per-player DP8 send-queue backpressure coalesces RPCs inside NetFuBiSend.",
            (unsigned)nc.maxQueuedMsgs, (unsigned)nc.bulkQueuedMsgs,
            (unsigned)nc.bulkThresholdBytes, (unsigned)nc.maxDeferMs);
    }
}

// Called from the PeekMessageA hook on the main thread, once per frame. Must stay trivial.
void NR_PumpTick() { InterlockedIncrement(&g_frames); }

// Called from AutoHostTick / AutoJoinTick (every 250 ms).
void NR_Tick() {
    DWORD now = GetTickCount();
    if (!g_windowStart) {
        g_windowStart = now;
        g_windowFrames = (DWORD)g_frames;
    } else if (now - g_windowStart >= 1000) {
        DWORD frames = (DWORD)g_frames;
        g_fps = (float)(frames - g_windowFrames) * 1000.0f / (float)(now - g_windowStart);
        g_windowStart = now;
        g_windowFrames = frames;
    }

    if (g_paceInstalled && (now - g_lastPaceLogMs >= 60000)) {
        g_lastPaceLogMs = now;
        const auto& st = g_paceCtrl.GetStats();
        uint64_t dDef  = st.deferred - g_lastPaceLogDeferred;
        uint64_t dSent = st.sent     - g_lastPaceLogSent;
        g_lastPaceLogDeferred = st.deferred;
        g_lastPaceLogSent     = st.sent;
        if (dDef > 0) {
            Log("NetPace: last minute sent=%llu deferred=%llu (total sent=%llu deferred=%llu safety=%llu max_dp_msgs=%u max_dp_bytes=%u)",
                (unsigned long long)dSent, (unsigned long long)dDef,
                (unsigned long long)st.sent, (unsigned long long)st.deferred,
                (unsigned long long)st.safetySent,
                (unsigned)st.maxDpMsgs, (unsigned)st.maxDpBytes);
        }
        g_paceCtrl.PruneStalePeers(PaceMonotonicNowMs(), 60000);
    }

    float* p = SendDelayPtr();
    if (!p) return;

    float cur = *p;
    if (!(cur >= kMinSaneDelay && cur <= kMaxSaneDelay)) {
        if (!g_refusedOnce) {
            g_refusedOnce = true;
            Log("NetRate: send delay at NetFuBiSend+0x%02X reads %g, outside the sane range %g..%g - "
                "not touching it.", (unsigned)kSendDelayOffset, cur, kMinSaneDelay, kMaxSaneDelay);
        }
        return;
    }

    if (!g_loggedDefault) {
        g_loggedDefault = true;
        g_defaultDelay = cur;
        Log("NetRate: engine multiplayer send delay = %.5f s (%.2f Hz) [engine default]", cur, 1.0f / cur);
    }

    if (int* ms = MpSleepPtr()) {
        if (*ms >= 0 && *ms <= 1000) {
            if (g_mpSleep < 0) Log("NetRate: main-loop MPSleep = %d ms [engine default]", *ms);
            int wantSleep = Cfg().mpSleep;
            if (wantSleep >= 0 && *ms != wantSleep) {
                Log("NetRate: main-loop MPSleep %d -> %d ms", *ms, wantSleep);
                *ms = wantSleep;
            }
            g_mpSleep = *ms;
        }
    }

    int want = netpace::EffectiveSendFrequency(Cfg().sendFrequency);
    if (want > 0) {
        float want_delay = 1.0f / (float)want;
        if (fabsf(cur - want_delay) > 1e-6f) {
            *p = want_delay;
            ++g_reapplied;
            if (g_reapplied <= 3 || (g_reapplied % 400) == 0)
                Log("NetRate: send frequency set to %d Hz (delay %.5f s) [apply #%ld]", want, want_delay,
                    g_reapplied);
        }
        cur = *p;

        if (float* pr = RecvRetryDelayPtr()) {
            float curRetry = *pr;
            float targetRetry = (want_delay < kRecvRetryTargetDelay) ? want_delay : kRecvRetryTargetDelay;
            if (curRetry >= kMinSaneDelay && curRetry <= kMaxSaneDelay && fabsf(curRetry - targetRetry) > 1e-6f) {
                *pr = targetRetry;
                if (!g_loggedRecvRetry) {
                    g_loggedRecvRetry = true;
                    Log("NetRate: NetFuBiReceive retry delay %.5f s -> %.5f s (%.1f Hz)", curRetry, targetRetry,
                        1.0f / targetRetry);
                }
            }
        }
    }
    if (DWORD* pt = NetPipeBackupThresholdPtr()) {
        DWORD curThresh = *pt;
        if (curThresh >= 0x100 && curThresh < kTargetBackupThreshold) {
            *pt = kTargetBackupThreshold;
            if (!g_loggedBackupThreshold) {
                g_loggedBackupThreshold = true;
                Log("NetRate: NetPipe outbound backup threshold %lu -> %lu bytes", (unsigned long)curThresh,
                    (unsigned long)kTargetBackupThreshold);
            }
        }
    }
    g_curDelay = cur;
}

std::string NR_HeartbeatLines() {
    char buf[512];
    int n = 0;
    if (g_curDelay > 0.0f)
        n = snprintf(buf, sizeof buf, "fps=%.1f\nsend_hz=%.2f\nsend_delay_ms=%.2f\nsend_hz_default=%.2f\nmp_sleep_ms=%d\n",
                     g_fps, 1.0f / g_curDelay, g_curDelay * 1000.0f,
                     g_defaultDelay > 0.0f ? 1.0f / g_defaultDelay : 0.0f, g_mpSleep);
    else
        n = snprintf(buf, sizeof buf, "fps=%.1f\nmp_sleep_ms=%d\n", g_fps, g_mpSleep);

    if (g_paceInstalled && n > 0 && (size_t)n < sizeof(buf)) {
        const auto& st = g_paceCtrl.GetStats();
        const auto  w  = g_paceCtrl.TakeWindow();
        snprintf(buf + n, sizeof(buf) - (size_t)n,
                 "netpace=on\n"
                 "netpace_max_msgs=%u\n"
                 "netpace_sent=%llu\n"
                 "netpace_deferred=%llu\n"
                 "netpace_max_dp_msgs=%u\n"
                 "netpace_max_dp_bytes=%u\n"
                 "netpace_win_sent=%llu\n"
                 "netpace_win_deferred=%llu\n"
                 "netpace_win_max_dp_msgs=%u\n",
                 (unsigned)g_paceCtrl.GetConfig().maxQueuedMsgs,
                 (unsigned long long)st.sent,
                 (unsigned long long)st.deferred,
                 (unsigned)st.maxDpMsgs,
                 (unsigned)st.maxDpBytes,
                 (unsigned long long)w.sent,
                 (unsigned long long)w.deferred,
                 (unsigned)w.maxDpMsgs);
    }
    return buf;
}
