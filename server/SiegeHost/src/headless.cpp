// headless.cpp — 1.5.60: Server-only headless 3D render suppression & steady frame-rate pacing.
//
// Why: On headless Linux/Wine EC2 shards (c7i-flex.large, 2 vCPU), DSLOA.exe runs software OpenGL
// (Mesa llvmpipe + wined3d_cs) at ~112% CPU drawing an invisible 800x600 Xvfb window, plus ~67% CPU
// spinning the main loop with MPSleep=0. That pins both vCPUs at ~180%, triggers continuous 10-18%
// AWS c7i-flex hypervisor steal, starves the main simulation thread in the OS runqueue for ~25% of
// wall time, and causes 50-93 ms server-side send freezes ~5.5x/sec.
//
// How (verified in DSLOA.exe v1.50 Ghidra decompilation of TattooGame::OnFrame @ 0x00477118):
//   1. TattooGame+0x21C is the engine's own m_SkipRenderFrames counter (used natively by the engine
//      at 0x004C64C5 and 0x00477118). When non-zero, TattooGame::OnFrame skips Rapi::Begin3D(),
//      3D/UI rendering, and Rapi::End3D()/Present and decrements the counter by 1, while STILL
//      running 100% of world simulation, AI, combat, NetFuBiSend/Receive, DirectPlay, camera
//      updates (0x0066D42B/0x0066D559), and world frustum streaming (0x00670E62).
//      We write 1 on skipped frames and let 1 full frame render every RenderIntervalMs (default 5s)
//      so Xvfb/screenshots stay healthy while eliminating ~99.5% of llvmpipe/wined3d CPU.
//   2. High-resolution QPC deadline pacer (with timeBeginPeriod(1)) paces the server main loop to
//      TargetFps (default 60 FPS -> 16.667 ms/frame). Because 16.667 ms > 15.625 ms (64 Hz
//      NetFuBiSend delay at 0x00594C17), 100% of frames flush network packets with zero aliasing,
//      while sleeping idle milliseconds drops total VM CPU well below c7i-flex's 40% baseline.
//
// Strictly Role::Server only. Completely dormant on Role::Client / Role::None.

#include "headless.h"
#include "headless_logic.h"
#include "siegehost.h"
#include "engine.h"

#include <mmsystem.h>
#include <cstdio>

namespace {

constexpr DWORD  kExpectedImageBase   = 0x00400000;
constexpr size_t kSkipRenderOffset    = 0x21C;  // TattooGame::m_SkipRenderFrames (int)
constexpr int    kMaxSaneSkipCount    = 16;

bool                 g_inited         = false;
bool                 g_enabled        = false;
bool                 g_baseChecked    = false;
bool                 g_baseOk         = false;
bool                 g_activatedLog   = false;
bool                 g_refusedSkipLog = false;
LARGE_INTEGER        g_qpcFreq        = {};
headless::Controller g_ctrl;

bool IsWritableField(const void* field, size_t len) {
    if (!field || (uintptr_t)field < 0x10000) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(field, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD writable = PAGE_READWRITE | PAGE_WRITECOPY |
                           PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & writable)) return false;
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    return (const BYTE*)field + len <= (const BYTE*)mbi.BaseAddress + mbi.RegionSize;
}

uint64_t NowUs() {
    if (g_qpcFreq.QuadPart > 0) {
        LARGE_INTEGER ctr{};
        if (QueryPerformanceCounter(&ctr)) {
            // Avoid 64-bit overflow for long uptimes: split seconds and remainder ticks.
            uint64_t freq = (uint64_t)g_qpcFreq.QuadPart;
            uint64_t val  = (uint64_t)ctr.QuadPart;
            uint64_t sec  = val / freq;
            uint64_t rem  = val % freq;
            return sec * 1000000ULL + (rem * 1000000ULL) / freq;
        }
    }
    return (uint64_t)GetTickCount() * 1000ULL;
}

bool IsWorldInGame() {
    void* wsObj = *(void**)0x007ACF44;
    if (!wsObj || (uintptr_t)wsObj < 0x10000) return false;
    // Read-only probe via engine singleton accessor
    int ws = eng::WorldState_GetCurrentState(wsObj);
    return ws == eng::WS_MP_INGAME || ws == eng::WS_MP_INGAME_JIP;
}

int* SkipRenderCounterPtr() {
    if (!g_baseChecked) {
        g_baseChecked = true;
        g_baseOk = ((DWORD)(ULONG_PTR)GetModuleHandleA(nullptr) == kExpectedImageBase);
        if (!g_baseOk) {
            Log("Headless: unexpected exe image base %p (expected 0x%08lX) - render-skip disabled.",
                GetModuleHandleA(nullptr), kExpectedImageBase);
        }
    }
    if (!g_baseOk) return nullptr;

    void* tg = eng::TattooGame_Singleton();
    if (!tg) return nullptr;
    int* p = (int*)((BYTE*)tg + kSkipRenderOffset);
    if (!IsWritableField(p, sizeof(int))) return nullptr;
    int val = *p;
    if (val < 0 || val > kMaxSaneSkipCount) {
        if (!g_refusedSkipLog) {
            g_refusedSkipLog = true;
            Log("Headless: TattooGame+0x%X reads %d (outside 0..%d) - not writing render-skip.",
                (unsigned)kSkipRenderOffset, val, kMaxSaneSkipCount);
        }
        return nullptr;
    }
    return p;
}

}  // namespace

void Headless_Init() {
    if (g_inited) return;
    g_inited = true;

    const Config& c = Cfg();
    if (c.role != Role::Server) return;

    QueryPerformanceFrequency(&g_qpcFreq);

    headless::Config hc;
    hc.enabled          = (c.headlessEnabled != 0);
    hc.renderSkip       = (c.headlessRenderSkip != 0);
    hc.renderIntervalMs = (c.headlessRenderIntervalMs >= 0) ? (uint32_t)c.headlessRenderIntervalMs : 5000u;
    hc.targetFps        = (c.headlessTargetFps >= 0) ? (uint32_t)c.headlessTargetFps : 60u;
    hc.settleMs         = 3000;

    // If debug snapshots are enabled, render at least 1x/sec so screenshots are never stale.
    if (c.snapshots != 0 && hc.renderIntervalMs > 1000) {
        hc.renderIntervalMs = 1000;
    }

    g_ctrl.Configure(hc);
    g_enabled = hc.enabled;

    if (g_enabled && hc.targetFps > 0) {
        timeBeginPeriod(1);
    }

    Log("Headless: %s (RenderSkip=%s, RenderIntervalMs=%u, TargetFps=%u, SettleMs=%u).",
        g_enabled ? "ENABLED" : "disabled",
        hc.renderSkip ? "ON" : "off",
        (unsigned)hc.renderIntervalMs,
        (unsigned)hc.targetFps,
        (unsigned)hc.settleMs);
}

void Headless_OnFrameBoundary() {
    if (!g_enabled) return;

    const bool inGame = IsWorldInGame();
    const uint64_t nowUs = NowUs();
    const headless::FrameAction act = g_ctrl.OnFrameBoundary(nowUs, inGame);

    if (!act.active) {
        return;
    }

    if (!g_activatedLog) {
        g_activatedLog = true;
        const auto& hc = g_ctrl.GetConfig();
        Log("Headless: active in-game (TattooGame+0x%X render-skip=%s every %u ms, pacer=%u FPS).",
            (unsigned)kSkipRenderOffset,
            hc.renderSkip ? "ON" : "off",
            (unsigned)hc.renderIntervalMs,
            (unsigned)hc.targetFps);
    }

    if (act.sleepMs > 0) {
        Sleep(act.sleepMs);
    }
    g_ctrl.RecordAfterSleep(NowUs());

    if (act.shouldSkipRender) {
        if (int* p = SkipRenderCounterPtr()) {
            // Only write 1 if currently 0 so we never clobber a larger engine-requested skip count.
            if (*p == 0) {
                *p = 1;
            }
        }
    }
}

std::string Headless_HeartbeatLines() {
    if (!g_enabled) return "headless=off\n";

    const auto& hc = g_ctrl.GetConfig();
    const auto& st = g_ctrl.GetStats();
    const auto win = g_ctrl.TakeWindow();

    char buf[512];
    snprintf(buf, sizeof(buf),
             "headless=%s\n"
             "headless_render_skip=%d\n"
             "headless_target_fps=%u\n"
             "headless_skipped=%llu\n"
             "headless_rendered=%llu\n"
             "headless_over_budget=%llu\n"
             "headless_work_ms=%.2f\n"
             "headless_max_work_ms=%.2f\n"
             "headless_sleep_ms=%.2f\n",
             g_ctrl.IsActive() ? "active" : "settling",
             hc.renderSkip ? 1 : 0,
             (unsigned)hc.targetFps,
             (unsigned long long)st.skippedFrames,
             (unsigned long long)st.renderedFrames,
             (unsigned long long)st.overBudgetFrames,
             win.avgWorkMs,
             win.maxWorkMs,
             win.avgSleepMs);
    return buf;
}
