// netpace_logic.h — pure, Win32-free per-player DirectPlay8 send-queue backpressure logic
// (SiegeHost 1.5.61).
//
// Why: Native Microsoft dpnet.dll uses a small packet-based sliding window (observed live on EU
// at CWND ≈ 2 reliable frames in flight). On a steady 60 FPS server, flushing tiny non-coalesced
// DPNSEND_GUARANTEED packets faster than CWND / RTT causes DirectPlay8's FIFO send queue to grow
// unboundedly during combat (e.g., at 75 ms RTT, CWND=2 drains ~26.7 pps; pushing 60 pps grows
// the queue by +33 packets/sec -> 6-8 seconds of pure input/response delay).
//
// How: Before NetFuBiSend::PackMachineQueue packs a remote player's pending RPCs into a single
// NetPipe::Send call, query IDirectPlay8Server::GetSendQueueInfo(dpnid, &numMsgs, &numBytes, 0).
// If DirectPlay8 already has >= limit messages pending for that player, defer the flush cleanly
// inside NetFuBiSend so all newly generated RPCs accumulate and coalesce into ONE compressed
// FuBi packet the moment an ACK frees a window slot.
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace netpace {

struct Config {
    bool     enabled            = true;
    uint32_t maxQueuedMsgs      = 2;     // normal gameplay: match DP8 CWND ≈ 2 (zero backlog, full pipe)
    uint32_t bulkQueuedMsgs     = 4;     // bulk/JIP (> bulkThresholdBytes): allow deeper pipe for fast load
    size_t   bulkThresholdBytes = 4096;  // pending NetFuBiSend RPC bytes considered bulk transfer
    uint32_t maxDeferMs         = 2000;  // starvation safety valve (ms)
};

struct Input {
    uint32_t dpnid           = 0;
    uint64_t nowMs           = 0;
    bool     isForcedFlush   = false;
    bool     isLocalMachine  = false;
    bool     queueHasData    = false;
    size_t   pendingRpcBytes = 0;
    bool     dpQueryOk       = false;
    uint32_t dpQueuedMsgs    = 0;
    uint32_t dpQueuedBytes   = 0;
};

enum class Action {
    SendNow,
    Defer,
};

struct Stats {
    uint64_t sent           = 0;
    uint64_t deferred       = 0;
    uint64_t forcedSent     = 0;
    uint64_t safetySent     = 0;
    uint64_t queryFails     = 0;
    uint32_t maxDpMsgs      = 0;
    uint32_t maxDpBytes     = 0;
    size_t   maxPendingBytes = 0;
};

struct WindowStats {
    uint64_t sent       = 0;
    uint64_t deferred   = 0;
    uint32_t maxDpMsgs  = 0;
    uint32_t maxDpBytes = 0;
};

class Controller {
public:
    explicit Controller(const Config& cfg = Config{}) : cfg_(cfg) {}

    void Configure(const Config& cfg) {
        cfg_ = cfg;
        deferStartMs_.clear();
    }

    const Config& GetConfig() const { return cfg_; }
    const Stats&  GetStats()  const { return stats_; }

    WindowStats PeekWindow() const { return win_; }

    WindowStats TakeWindow() {
        WindowStats w = win_;
        win_ = WindowStats{};
        return w;
    }

    void ForgetPeer(uint32_t dpnid) {
        deferStartMs_.erase(dpnid);
    }

    void PruneStalePeers(uint64_t nowMs, uint64_t staleAfterMs = 60000) {
        for (auto it = deferStartMs_.begin(); it != deferStartMs_.end(); ) {
            if (nowMs >= it->second && (nowMs - it->second) >= staleAfterMs) {
                it = deferStartMs_.erase(it);
            } else {
                ++it;
            }
        }
    }

    Action Decide(const Input& in) {
        if (!cfg_.enabled) {
            return Action::SendNow;
        }
        if (in.isLocalMachine || !in.queueHasData) {
            if (!in.queueHasData && in.dpnid != 0) {
                deferStartMs_.erase(in.dpnid);
            }
            return Action::SendNow;
        }

        if (in.pendingRpcBytes > stats_.maxPendingBytes) {
            stats_.maxPendingBytes = in.pendingRpcBytes;
        }

        if (in.isForcedFlush) {
            deferStartMs_.erase(in.dpnid);
            stats_.sent++;
            stats_.forcedSent++;
            win_.sent++;
            return Action::SendNow;
        }

        if (!in.dpQueryOk) {
            deferStartMs_.erase(in.dpnid);
            stats_.sent++;
            stats_.queryFails++;
            win_.sent++;
            return Action::SendNow;
        }

        if (in.dpQueuedMsgs > stats_.maxDpMsgs)   stats_.maxDpMsgs   = in.dpQueuedMsgs;
        if (in.dpQueuedBytes > stats_.maxDpBytes) stats_.maxDpBytes  = in.dpQueuedBytes;
        if (in.dpQueuedMsgs > win_.maxDpMsgs)     win_.maxDpMsgs     = in.dpQueuedMsgs;
        if (in.dpQueuedBytes > win_.maxDpBytes)   win_.maxDpBytes    = in.dpQueuedBytes;

        const uint32_t limit = (in.pendingRpcBytes >= cfg_.bulkThresholdBytes)
                                   ? cfg_.bulkQueuedMsgs
                                   : cfg_.maxQueuedMsgs;

        if (limit == 0 || in.dpQueuedMsgs < limit) {
            deferStartMs_.erase(in.dpnid);
            stats_.sent++;
            win_.sent++;
            return Action::SendNow;
        }

        // DirectPlay8 queue is at or above limit for this peer.
        auto it = deferStartMs_.find(in.dpnid);
        if (it == deferStartMs_.end()) {
            // Keep map bounded in case of churn.
            if (deferStartMs_.size() >= 128) {
                PruneStalePeers(in.nowMs, 10000);
            }
            deferStartMs_[in.dpnid] = in.nowMs;
        } else if (cfg_.maxDeferMs > 0 && in.nowMs >= it->second &&
                   (in.nowMs - it->second) >= cfg_.maxDeferMs) {
            // Starvation safety valve: force 1 flush and reset hold timer.
            deferStartMs_.erase(it);
            stats_.sent++;
            stats_.safetySent++;
            win_.sent++;
            return Action::SendNow;
        }

        stats_.deferred++;
        win_.deferred++;
        return Action::Defer;
    }

private:
    Config                              cfg_;
    Stats                               stats_{};
    WindowStats                         win_{};
    std::unordered_map<uint32_t, uint64_t> deferStartMs_;
};

// Map [Net] SendFrequency INI setting to the effective NetFuBiSend Hz written to NetFuBiSend+0x40.
// On a steady 60 FPS server (16.667 ms/frame), 32 Hz (31.25 ms) flushes cleanly on every 2nd frame
// (exact 30.0 Hz effective rate, zero aliasing) instead of the old 64 Hz override that saturated
// DirectPlay8's 2-frame sliding window for players above ~33 ms RTT.
inline int EffectiveSendFrequency(int configuredHz) {
    if (configuredHz == 30) return 32;
    return configuredHz;
}

}  // namespace netpace
