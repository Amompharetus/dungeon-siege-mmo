// netpace_test.cpp — unit tests & discrete-event DirectPlay8 bufferbloat simulation
// for src/netpace_logic.h (SiegeHost 1.5.61).
#include "../src/netpace_logic.h"
#include <cstdio>
#include <deque>
#include <vector>

static int g_pass = 0, g_fail = 0;

#define CHECK(expr) do { \
    if (expr) { ++g_pass; } \
    else { ++g_fail; std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); } \
} while (0)

static void TestEffectiveSendFrequency() {
    // 30 Hz default upgrades to 32 Hz (31.25 ms -> exact 30.0 Hz on 60 FPS server, zero aliasing)
    CHECK(netpace::EffectiveSendFrequency(30) == 32);
    // Custom frequencies and 0 (engine default) pass through untouched
    CHECK(netpace::EffectiveSendFrequency(0) == 0);
    CHECK(netpace::EffectiveSendFrequency(20) == 20);
    CHECK(netpace::EffectiveSendFrequency(60) == 60);
}

static void TestFailOpenAndBypassCases() {
    netpace::Config cfg;
    cfg.enabled = true;
    cfg.maxQueuedMsgs = 2;
    netpace::Controller c(cfg);

    // Local machine always sends even if dpQueuedMsgs is high
    netpace::Input in;
    in.dpnid = 1;
    in.nowMs = 1000;
    in.isLocalMachine = true;
    in.queueHasData = true;
    in.dpQueryOk = true;
    in.dpQueuedMsgs = 99;
    CHECK(c.Decide(in) == netpace::Action::SendNow);
    CHECK(c.GetStats().deferred == 0);

    // Empty queue never counts as deferred
    in.isLocalMachine = false;
    in.queueHasData = false;
    CHECK(c.Decide(in) == netpace::Action::SendNow);
    CHECK(c.GetStats().deferred == 0);

    // Forced flush (disconnect/state transition) never defers
    in.queueHasData = true;
    in.isForcedFlush = true;
    CHECK(c.Decide(in) == netpace::Action::SendNow);
    CHECK(c.GetStats().forcedSent == 1);
    CHECK(c.GetStats().deferred == 0);

    // GetSendQueueInfo failure fails open
    in.isForcedFlush = false;
    in.dpQueryOk = false;
    CHECK(c.Decide(in) == netpace::Action::SendNow);
    CHECK(c.GetStats().queryFails == 1);

    // Disabled config always sends
    cfg.enabled = false;
    c.Configure(cfg);
    in.dpQueryOk = true;
    in.dpQueuedMsgs = 50;
    CHECK(c.Decide(in) == netpace::Action::SendNow);
}

static void TestNormalAndBulkLimitsAndPerPeerIsolation() {
    netpace::Config cfg;
    cfg.maxQueuedMsgs = 2;
    cfg.bulkQueuedMsgs = 4;
    cfg.bulkThresholdBytes = 4096;
    cfg.maxDeferMs = 2000;
    netpace::Controller c(cfg);

    // Peer A (Andreou, 75 ms RTT): dpQueuedMsgs = 0 -> send, 1 -> send, 2 -> defer!
    netpace::Input a;
    a.dpnid = 0xAA;
    a.nowMs = 1000;
    a.queueHasData = true;
    a.pendingRpcBytes = 120;
    a.dpQueryOk = true;

    a.dpQueuedMsgs = 0; CHECK(c.Decide(a) == netpace::Action::SendNow);
    a.dpQueuedMsgs = 1; CHECK(c.Decide(a) == netpace::Action::SendNow);
    a.dpQueuedMsgs = 2; CHECK(c.Decide(a) == netpace::Action::Defer);
    a.nowMs = 1033;
    a.dpQueuedMsgs = 2; CHECK(c.Decide(a) == netpace::Action::Defer);

    // Meanwhile Peer B (local low-ping player) has dpQueuedMsgs=0 -> NOT blocked by Peer A!
    netpace::Input b = a;
    b.dpnid = 0xBB;
    b.dpQueuedMsgs = 0;
    CHECK(c.Decide(b) == netpace::Action::SendNow);

    // Peer A enters bulk transfer (JIP / region stream >= 4096 bytes) -> limit lifts to 4
    a.pendingRpcBytes = 5000;
    a.dpQueuedMsgs = 2; CHECK(c.Decide(a) == netpace::Action::SendNow);
    a.dpQueuedMsgs = 3; CHECK(c.Decide(a) == netpace::Action::SendNow);
    a.dpQueuedMsgs = 4; CHECK(c.Decide(a) == netpace::Action::Defer);

    // When Peer A's ACK drops queue back to 1, normal gameplay resumes immediately
    a.pendingRpcBytes = 80;
    a.dpQueuedMsgs = 1;
    CHECK(c.Decide(a) == netpace::Action::SendNow);

    // Window telemetry tracks sent/deferred cleanly and resets on TakeWindow()
    auto w = c.TakeWindow();
    CHECK(w.sent == 6);
    CHECK(w.deferred == 3);
    CHECK(w.maxDpMsgs == 4);
    auto w2 = c.TakeWindow();
    CHECK(w2.sent == 0 && w2.deferred == 0 && w2.maxDpMsgs == 0);
}

static void TestStarvationSafetyValve() {
    netpace::Config cfg;
    cfg.maxQueuedMsgs = 2;
    cfg.maxDeferMs = 2000;
    netpace::Controller c(cfg);

    netpace::Input in;
    in.dpnid = 0xCC;
    in.queueHasData = true;
    in.pendingRpcBytes = 64;
    in.dpQueryOk = true;
    in.dpQueuedMsgs = 2;

    in.nowMs = 10000; CHECK(c.Decide(in) == netpace::Action::Defer);
    in.nowMs = 11999; CHECK(c.Decide(in) == netpace::Action::Defer);
    in.nowMs = 12000; CHECK(c.Decide(in) == netpace::Action::SendNow);
    CHECK(c.GetStats().safetySent == 1);
    // Timer resets after safety send
    in.nowMs = 12033; CHECK(c.Decide(in) == netpace::Action::Defer);
}

// Simulate a DirectPlay8 guaranteed FIFO channel with CWND = 2 frames in flight and fixed RTT,
// under 10 seconds of active dungeon combat on a 60 FPS server (16.667 ms/frame).
// Measures peak end-to-end delivery latency (queue delay + RTT/2) for newly generated RPCs.
struct SimResult {
    double   maxDeliveryDelayMs = 0.0;
    uint32_t maxDpQueueMsgs     = 0;
    uint32_t totalPacketsSent   = 0;
    uint64_t totalDeferred      = 0;
};

static SimResult RunCombatSim(double rttMs, int sendHz, bool enableBackpressure) {
    const double frameMs = 1000.0 / 60.0;   // 16.667 ms (60 FPS Headless server)
    const double sendDelayMs = 1000.0 / (double)sendHz;
    const uint32_t kCwnd = 2;               // Live-measured DP8 sliding window

    netpace::Config cfg;
    cfg.enabled = enableBackpressure;
    cfg.maxQueuedMsgs = 2;
    netpace::Controller ctrl(cfg);

    struct WireFrame {
        double oldestRpcCreatedMs;
        double ackAtMs;
    };
    struct QueuedFrame {
        double oldestRpcCreatedMs;
    };

    std::deque<WireFrame>   inFlight;
    std::deque<QueuedFrame> dpBacklog;
    bool   fubiHasData = false;
    double fubiOldestMs = 0.0;
    size_t fubiBytes = 0;
    double lastFlushMs = -1000.0;

    SimResult res;
    for (int f = 0; f < 600; ++f) {  // 10 full seconds of combat
        double now = f * frameMs;

        // 1. Process ACKs arriving from client -> free CWND slots and pump DP8 backlog
        while (!inFlight.empty() && inFlight.front().ackAtMs <= now) {
            inFlight.pop_front();
        }
        while (inFlight.size() < kCwnd && !dpBacklog.empty()) {
            auto q = dpBacklog.front();
            dpBacklog.pop_front();
            double deliverAt = now + rttMs * 0.5;
            double delay = deliverAt - q.oldestRpcCreatedMs;
            if (delay > res.maxDeliveryDelayMs) res.maxDeliveryDelayMs = delay;
            inFlight.push_back({q.oldestRpcCreatedMs, now + rttMs});
        }

        // 2. Active combat produces 34 bytes of world/entity RPCs every frame
        if (!fubiHasData) {
            fubiHasData = true;
            fubiOldestMs = now;
        }
        fubiBytes += 34;

        // 3. NetFuBiSend::Update periodic flush check
        if ((now - lastFlushMs) >= sendDelayMs) {
            lastFlushMs = now;
            uint32_t dpTotalMsgs = (uint32_t)(inFlight.size() + dpBacklog.size());
            netpace::Input in;
            in.dpnid = 1;
            in.nowMs = (uint64_t)now;
            in.queueHasData = fubiHasData;
            in.pendingRpcBytes = fubiBytes;
            in.dpQueryOk = true;
            in.dpQueuedMsgs = dpTotalMsgs;
            in.dpQueuedBytes = dpTotalMsgs * 40;

            if (ctrl.Decide(in) == netpace::Action::SendNow) {
                // Pack all accumulated RPCs into 1 compressed DirectPlay8 message
                if (inFlight.size() < kCwnd) {
                    double deliverAt = now + rttMs * 0.5;
                    double delay = deliverAt - fubiOldestMs;
                    if (delay > res.maxDeliveryDelayMs) res.maxDeliveryDelayMs = delay;
                    inFlight.push_back({fubiOldestMs, now + rttMs});
                } else {
                    dpBacklog.push_back({fubiOldestMs});
                }
                res.totalPacketsSent++;
                fubiHasData = false;
                fubiBytes = 0;
            }
            uint32_t afterMsgs = (uint32_t)(inFlight.size() + dpBacklog.size());
            if (afterMsgs > res.maxDpQueueMsgs) res.maxDpQueueMsgs = afterMsgs;
        }
    }
    res.totalDeferred = ctrl.GetStats().deferred;
    return res;
}

static void TestBufferbloatEliminationSimulation() {
    // Reproduces Andreou's exact incident (75 ms RTT, CWND=2, 10s combat on 60 FPS server):
    auto oldAndreou = RunCombatSim(75.0, 64, false);
    auto newAndreou = RunCombatSim(75.0, 32, true);
    std::printf("  Sim Andreou (75ms RTT): OLD 64Hz no-pace -> maxDelay=%.0fms maxDPQ=%u pkts=%u | NEW 32Hz+pace -> maxDelay=%.0fms maxDPQ=%u pkts=%u def=%llu\n",
                oldAndreou.maxDeliveryDelayMs, oldAndreou.maxDpQueueMsgs, oldAndreou.totalPacketsSent,
                newAndreou.maxDeliveryDelayMs, newAndreou.maxDpQueueMsgs, newAndreou.totalPacketsSent,
                (unsigned long long)newAndreou.totalDeferred);
    // OLD blows up to > 5,000 ms (over 250+ queued packets!)
    CHECK(oldAndreou.maxDpQueueMsgs > 200);
    // NEW caps DP8 queue strictly at <= 2 frames and delivery delay < 150 ms!
    CHECK(newAndreou.maxDpQueueMsgs <= 2);
    CHECK(newAndreou.maxDeliveryDelayMs < 150.0);

    // Coolkat (42 ms RTT): NEW has zero backlog and steady 30 Hz
    auto newCoolkat = RunCombatSim(42.0, 32, true);
    std::printf("  Sim Coolkat (42ms RTT): NEW 32Hz+pace -> maxDelay=%.0fms maxDPQ=%u pkts=%u def=%llu\n",
                newCoolkat.maxDeliveryDelayMs, newCoolkat.maxDpQueueMsgs, newCoolkat.totalPacketsSent,
                (unsigned long long)newCoolkat.totalDeferred);
    CHECK(newCoolkat.maxDpQueueMsgs <= 2);
    CHECK(newCoolkat.maxDeliveryDelayMs < 80.0);
    CHECK(newCoolkat.totalPacketsSent >= 280);  // steady ~30 pps over 10s!

    // High-ping cross-region player (160 ms RTT): still <= 2 frames in DP8 queue, zero runaway bloat!
    auto newCrossRegion = RunCombatSim(160.0, 32, true);
    std::printf("  Sim Cross-Region (160ms RTT): NEW 32Hz+pace -> maxDelay=%.0fms maxDPQ=%u pkts=%u def=%llu\n",
                newCrossRegion.maxDeliveryDelayMs, newCrossRegion.maxDpQueueMsgs, newCrossRegion.totalPacketsSent,
                (unsigned long long)newCrossRegion.totalDeferred);
    CHECK(newCrossRegion.maxDpQueueMsgs <= 2);
    CHECK(newCrossRegion.maxDeliveryDelayMs < 260.0);
}

int main() {
    TestEffectiveSendFrequency();
    TestFailOpenAndBypassCases();
    TestNormalAndBulkLimitsAndPerPeerIsolation();
    TestStarvationSafetyValve();
    TestBufferbloatEliminationSimulation();

    std::printf("netpace_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
