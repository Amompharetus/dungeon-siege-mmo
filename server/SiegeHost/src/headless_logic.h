// headless_logic.h — pure, Win32-free logic for server-only headless render suppression
// and steady frame-rate pacing (SiegeHost 1.5.60).
#pragma once

#include <cstdint>

namespace headless {

struct Config {
    bool     enabled          = true;
    bool     renderSkip       = true;
    uint32_t renderIntervalMs = 5000;  // allow 1 full render frame every 5s (keeps Xvfb/screenshots alive)
    uint32_t targetFps        = 60;    // 60 FPS -> 16.667 ms/frame (> 15.625 ms 64 Hz send delay -> zero aliasing)
    uint32_t settleMs         = 3000;  // wait 3s in-game before activating so AutoHost/initial load run stock
};

struct FrameAction {
    bool     active           = false;
    bool     shouldSkipRender = false;
    uint32_t sleepMs          = 0;
};

struct Stats {
    uint64_t skippedFrames    = 0;
    uint64_t renderedFrames   = 0;
    uint64_t overBudgetFrames = 0;
    uint64_t totalWorkUs      = 0;
    uint64_t totalSleepMs     = 0;
    uint64_t sampledFrames    = 0;
    uint32_t maxWorkUs        = 0;
};

// Pure decision & deadline-based pacer controller.
// Call OnFrameBoundary(nowUs, inGame) once per frame right before TattooGame::OnFrame(),
// sleep for action.sleepMs if > 0, then call RecordAfterSleep(afterSleepUs).
class Controller {
public:
    explicit Controller(const Config& cfg = Config{}) : cfg_(cfg) {}

    void Configure(const Config& cfg) {
        cfg_ = cfg;
        Reset();
    }

    void Reset() {
        inGameStartUs_  = 0;
        nextFrameUs_    = 0;
        lastRenderUs_   = 0;
        lastWakeUs_     = 0;
        active_         = false;
    }

    bool IsActive() const { return active_; }
    const Config& GetConfig() const { return cfg_; }
    const Stats& GetStats() const { return stats_; }

    // Rolling window averages (reset every heartbeat/summary if desired via TakeWindowStats).
    struct WindowStats {
        double   avgWorkMs  = 0.0;
        double   avgSleepMs = 0.0;
        double   maxWorkMs  = 0.0;
        uint64_t frames     = 0;
    };

    WindowStats PeekWindow() const {
        WindowStats w;
        w.frames = winFrames_;
        if (winFrames_ > 0) {
            w.avgWorkMs  = (double)winWorkUs_ / (double)winFrames_ / 1000.0;
            w.avgSleepMs = (double)winSleepMs_ / (double)winFrames_;
            w.maxWorkMs  = (double)winMaxWorkUs_ / 1000.0;
        }
        return w;
    }

    WindowStats TakeWindow() {
        WindowStats w = PeekWindow();
        winFrames_    = 0;
        winWorkUs_    = 0;
        winSleepMs_   = 0;
        winMaxWorkUs_ = 0;
        return w;
    }

    FrameAction OnFrameBoundary(uint64_t nowUs, bool inGame) {
        FrameAction act{};
        if (!cfg_.enabled || !inGame) {
            Reset();
            return act;
        }

        if (inGameStartUs_ == 0) {
            inGameStartUs_ = nowUs;
            lastWakeUs_    = nowUs;
            return act;
        }

        if ((nowUs - inGameStartUs_) < (uint64_t)cfg_.settleMs * 1000ULL) {
            lastWakeUs_ = nowUs;
            return act;
        }

        active_    = true;
        act.active = true;

        // Measure pure work time of the previous frame (between previous wake and now).
        if (lastWakeUs_ != 0 && nowUs >= lastWakeUs_) {
            uint64_t workUs = nowUs - lastWakeUs_;
            // Ignore huge spikes (e.g., JIP pause or debugger stall > 5s) for rolling avg
            if (workUs < 5000000ULL) {
                stats_.totalWorkUs += workUs;
                stats_.sampledFrames++;
                if (workUs > stats_.maxWorkUs) stats_.maxWorkUs = (uint32_t)workUs;
                winWorkUs_ += workUs;
                winFrames_++;
                if (workUs > winMaxWorkUs_) winMaxWorkUs_ = (uint32_t)workUs;
            }
        }

        // 1. Frame pacing sleep (deadline-based with anti-burst clamping).
        if (cfg_.targetFps > 0) {
            const uint64_t periodUs = (1000000ULL + (cfg_.targetFps / 2)) / cfg_.targetFps;
            if (nextFrameUs_ == 0) {
                nextFrameUs_ = nowUs + periodUs;
                act.sleepMs  = 0;
            } else if (nowUs >= nextFrameUs_) {
                // Frame ran over budget: do NOT sleep, reset deadline to avoid catch-up bursts.
                act.sleepMs  = 0;
                nextFrameUs_ = nowUs + periodUs;
                stats_.overBudgetFrames++;
            } else {
                uint64_t remUs = nextFrameUs_ - nowUs;
                // Cap sleep to 1 full period so clock anomalies can never stall the server.
                if (remUs > periodUs) {
                    remUs        = periodUs;
                    nextFrameUs_ = nowUs + periodUs;
                }
                uint32_t ms = (uint32_t)(remUs / 1000ULL);
                act.sleepMs = ms;
                nextFrameUs_ += periodUs;
                if (nextFrameUs_ > nowUs + periodUs * 2ULL) {
                    nextFrameUs_ = nowUs + periodUs;
                }
            }
        }

        stats_.totalSleepMs += act.sleepMs;
        winSleepMs_         += act.sleepMs;

        // 2. Render-skip decision (skip 3D/UI rasterization on all frames except 1 periodic frame).
        if (!cfg_.renderSkip) {
            act.shouldSkipRender = false;
            stats_.renderedFrames++;
        } else if (cfg_.renderIntervalMs == 0) {
            act.shouldSkipRender = true;
            stats_.skippedFrames++;
        } else if (lastRenderUs_ == 0 || (nowUs - lastRenderUs_) >= (uint64_t)cfg_.renderIntervalMs * 1000ULL) {
            act.shouldSkipRender = false;
            lastRenderUs_        = nowUs;
            stats_.renderedFrames++;
        } else {
            act.shouldSkipRender = true;
            stats_.skippedFrames++;
        }

        return act;
    }

    void RecordAfterSleep(uint64_t afterSleepUs) {
        lastWakeUs_ = afterSleepUs;
    }

private:
    Config   cfg_;
    Stats    stats_{};
    uint64_t inGameStartUs_ = 0;
    uint64_t nextFrameUs_   = 0;
    uint64_t lastRenderUs_  = 0;
    uint64_t lastWakeUs_    = 0;
    bool     active_        = false;

    uint64_t winWorkUs_     = 0;
    uint64_t winSleepMs_    = 0;
    uint64_t winFrames_     = 0;
    uint32_t winMaxWorkUs_  = 0;
};

}  // namespace headless
