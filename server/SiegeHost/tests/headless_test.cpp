// headless_test.cpp — unit tests for headless_logic.h (render-skip & 60 FPS pacer).
#include "../src/headless_logic.h"
#include <cstdio>

static int g_pass = 0, g_fail = 0;

#define CHECK(expr) do { \
    if (expr) { ++g_pass; } \
    else { ++g_fail; std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); } \
} while (0)

static void TestDisabledAndFrontend() {
    headless::Config cfg;
    cfg.enabled = false;
    headless::Controller c(cfg);
    auto a = c.OnFrameBoundary(10000000ULL, true);
    CHECK(!a.active);
    CHECK(!a.shouldSkipRender);
    CHECK(a.sleepMs == 0);

    cfg.enabled = true;
    cfg.settleMs = 3000;
    c.Configure(cfg);
    // Out of game -> inactive
    a = c.OnFrameBoundary(1000000ULL, false);
    CHECK(!a.active && !a.shouldSkipRender && a.sleepMs == 0);
    // First in-game frame starts settle timer
    a = c.OnFrameBoundary(2000000ULL, true);
    CHECK(!a.active && !a.shouldSkipRender && a.sleepMs == 0);
    // 2.9s later -> still settling
    a = c.OnFrameBoundary(4900000ULL, true);
    CHECK(!a.active && !a.shouldSkipRender && a.sleepMs == 0);
    // 3.0s later -> activates! First active frame renders (lastRenderUs == 0) and sleepMs == 0
    a = c.OnFrameBoundary(5000000ULL, true);
    CHECK(a.active);
    CHECK(!a.shouldSkipRender);
    CHECK(a.sleepMs == 0);
    CHECK(c.IsActive());
    // Leaving in-game resets settle cleanly
    a = c.OnFrameBoundary(5016000ULL, false);
    CHECK(!a.active && !c.IsActive());
}

static void TestRenderSkipCadence() {
    headless::Config cfg;
    cfg.renderSkip = true;
    cfg.renderIntervalMs = 5000;
    cfg.targetFps = 60;
    cfg.settleMs = 0;

    headless::Controller c(cfg);
    uint64_t t = 1000000ULL;
    // Frame 0: sets inGameStartUs_
    auto a0 = c.OnFrameBoundary(t, true);
    CHECK(!a0.active);
    c.RecordAfterSleep(t);

    // Run 600 simulated frames (~10 seconds at 60 FPS, 2 ms work per frame)
    int rendered = 0, skipped = 0;
    for (int i = 0; i < 600; ++i) {
        t += 2000ULL;  // 2 ms sim work
        auto a = c.OnFrameBoundary(t, true);
        CHECK(a.active);
        if (a.shouldSkipRender) ++skipped;
        else ++rendered;
        t += (uint64_t)a.sleepMs * 1000ULL;
        c.RecordAfterSleep(t);
    }
    // Over ~10s with 5000ms render interval: should render ~2-3 frames and skip ~597-598 frames!
    CHECK(rendered >= 2 && rendered <= 3);
    CHECK(skipped >= 597 && skipped <= 598);
    CHECK(c.GetStats().renderedFrames == (uint64_t)rendered);
    CHECK(c.GetStats().skippedFrames == (uint64_t)skipped);
}

static void TestPacerSteady60FpsNoAliasing() {
    headless::Config cfg;
    cfg.renderSkip = true;
    cfg.renderIntervalMs = 5000;
    cfg.targetFps = 60;  // 16667 us/frame (> 15625 us 64 Hz send delay)
    cfg.settleMs = 0;

    headless::Controller c(cfg);
    uint64_t t = 10000000ULL;
    c.OnFrameBoundary(t, true);
    c.RecordAfterSleep(t);

    // Prime first active frame
    t += 2000ULL;
    auto first = c.OnFrameBoundary(t, true);
    CHECK(first.active && first.sleepMs == 0);
    c.RecordAfterSleep(t);

    uint64_t startT = t;
    uint64_t minDt = 9999999ULL, maxDt = 0;
    const int N = 120;  // 2 full seconds
    for (int i = 0; i < N; ++i) {
        uint64_t frameStart = t;
        t += 2500ULL;  // 2.5 ms simulation work
        auto a = c.OnFrameBoundary(t, true);
        CHECK(a.sleepMs >= 13 && a.sleepMs <= 15);
        // Simulate Linux nanosleep (+150 us overhead)
        t += (uint64_t)a.sleepMs * 1000ULL + 150ULL;
        c.RecordAfterSleep(t);
        uint64_t dt = t - frameStart;
        if (dt < minDt) minDt = dt;
        if (dt > maxDt) maxDt = dt;
    }
    uint64_t elapsedUs = t - startT;
    double avgFps = (double)N * 1000000.0 / (double)elapsedUs;
    // Must lock tightly onto 60 FPS and NEVER drop below 15625 us (64 Hz send delay)!
    CHECK(avgFps >= 59.0 && avgFps <= 61.0);
    CHECK(minDt >= 15625ULL);
    CHECK(maxDt <= 18000ULL);
    CHECK(c.GetStats().overBudgetFrames == 0);
}

static void TestOverBudgetNoSleepNoCatchupBurst() {
    headless::Config cfg;
    cfg.targetFps = 60;
    cfg.settleMs = 0;

    headless::Controller c(cfg);
    uint64_t t = 5000000ULL;
    c.OnFrameBoundary(t, true);
    c.RecordAfterSleep(t);

    t += 1000ULL;
    c.OnFrameBoundary(t, true);
    c.RecordAfterSleep(t);

    // Heavy 45 ms spike frame (e.g., JIP or periodic llvmpipe render)
    t += 45000ULL;
    auto aHeavy = c.OnFrameBoundary(t, true);
    CHECK(aHeavy.sleepMs == 0);
    CHECK(c.GetStats().overBudgetFrames == 1);
    c.RecordAfterSleep(t);

    // Next frame only takes 2 ms -> must immediately resume normal ~14 ms sleep (NO catch-up burst!)
    t += 2000ULL;
    auto aNext = c.OnFrameBoundary(t, true);
    CHECK(aNext.sleepMs >= 13 && aNext.sleepMs <= 15);
    c.RecordAfterSleep(t);

    auto win = c.TakeWindow();
    CHECK(win.frames >= 2);
    CHECK(win.maxWorkMs >= 44.5);
}

static void TestZeroRenderIntervalSkipsAll() {
    headless::Config cfg;
    cfg.renderSkip = true;
    cfg.renderIntervalMs = 0;
    cfg.targetFps = 0;
    cfg.settleMs = 0;

    headless::Controller c(cfg);
    uint64_t t = 1000000ULL;
    c.OnFrameBoundary(t, true);
    for (int i = 0; i < 20; ++i) {
        t += 5000ULL;
        auto a = c.OnFrameBoundary(t, true);
        CHECK(a.active && a.shouldSkipRender && a.sleepMs == 0);
    }
    CHECK(c.GetStats().skippedFrames == 20);
    CHECK(c.GetStats().renderedFrames == 0);
}

int main() {
    TestDisabledAndFrontend();
    TestRenderSkipCadence();
    TestPacerSteady60FpsNoAliasing();
    TestOverBudgetNoSleepNoCatchupBurst();
    TestZeroRenderIntervalSkipsAll();
    std::printf("headless_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
