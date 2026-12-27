#pragma once

#include "processing.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

namespace vc {

inline constexpr int maxGainPercent = 1000;
inline constexpr float maxGain = maxGainPercent / 100.f;

// Drops and queue depths count 48 kHz mono frames. Underruns count
// interruptions after prefill. Queue snapshots are approximate during I/O.
struct EngineStats {
    std::uint64_t inputDropped, mainDropped, monitorDropped;
    std::uint64_t mainUnderruns, monitorUnderruns;
    std::size_t inputQueued, mainQueued, monitorQueued;
    double mainPpm, monitorPpm;
    std::size_t mainMargin, monitorMargin; // Current target reserves in frames.
    std::uint64_t mainTrimmed, monitorTrimmed; // Silence recovered below the hard limit.
};

struct PlaybackPolicy {
    enum Profile { standard, localCuda, cpu } profile = standard;
    bool autoClear = true;
    Effects effects{};
};

// One per live stream. Requests coalesce while muted. The owner must keep
// this object alive until the stream has stopped.
class StreamControl {
public:
    bool requestReset() noexcept { return !(state_.fetch_or(muted) & muted); }
    bool pending() const noexcept { return (state_.load() & muted) != 0; }
    // Measure only as part of an already running live stream. Coalesce
    // duplicate requests until the worker accepts the next packet.
    void requestCalibration() noexcept { calibration_.store(true); }
    bool takeCalibration() noexcept { return calibration_.exchange(false); }
private:
    friend class AudioEngine;
    // Capture and render register entry and observe the mute in one atomic
    // operation. Even a callback paused across resume keeps its entry state.
    static constexpr std::uint64_t muted = std::uint64_t{1} << 63;
    std::atomic<std::uint64_t> state_{0};
    std::atomic<bool> calibration_{false};
    bool enter() noexcept { return !(state_.fetch_add(1) & muted); }
    bool leave() noexcept { return !(state_.fetch_sub(1) & muted); }
};

// One caller per endpoint: capture, take, publish, render(false), render(true).
// Each may run on a separate thread. All buffers are mono float at 48 kHz.
class AudioEngine {
public:
    AudioEngine(std::size_t blockFrames, bool monitor, bool dryMonitor = false);
    AudioEngine(std::size_t blockFrames, bool monitor, bool dryMonitor, StreamControl&,
                std::size_t limitFrames = 0,
                std::function<void(const float*,std::size_t)> recordOutput = {},
                PlaybackPolicy policy = {});
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    void capture(const float* input, std::size_t frames) noexcept;
    // Inference thread only. A prefix may already have passed through the
    // input DSP if the Worker explicitly declined a provisional packet.
    bool take(float* block, std::size_t prefix = 0) noexcept;
    // Call between packets until true. Grow the wet lead before changing
    // capture size, or pay it back gradually after switching to shorter blocks.
    bool resizeLive(std::size_t blockFrames, std::size_t limitFrames);
    // Temporary protection during graph transfer/confirmation. The load is
    // the previous request's round trip divided by its audio duration.
    void reserveSwitch(bool active, std::size_t nextFrames = 0, bool hostCompute = false, double load = 0.);
    void publish(const float* converted, std::size_t frames, double roundtripMs = 0) noexcept;
    void render(bool monitor, float* output, std::size_t frames) noexcept;
    // After closing the monitor, suspend its producer until the next render
    // can discard the old queue. Capture and main playback remain live.
    void detachMonitor() noexcept;
    // Worker only, between packets. Trim confirmed silence without muting capture.
    bool trimQuietBacklog() noexcept;
    void setGains(float input, float main, float monitor) noexcept;
    EngineStats stats() const noexcept;

    // With endpoints stopped, clear queued audio, clock state and counters.
    void reset() noexcept;

    // Worker only, between take/publish pairs. Call after requestReset(),
    // then resume only once the backend has confirmed a fresh stream.
    void flush();
    // Worker only, while muted. Endpoints stay open. Preserve session counters and gains.
    void reconfigure(std::size_t blockFrames, std::size_t limitFrames, bool passthrough,
                     PlaybackPolicy policy = {});
    // After a provisional model switch, allow capture for inference but
    // suppress direct routes until the first validated publish.
    void resume(bool captureOnly=false) noexcept;

private:
    struct State;
    void publishWet(const float* converted, std::size_t frames, double roundtripMs) noexcept;
    // Register callback entry before dereferencing state_, even on a muted callback.
    StreamControl* control_ = nullptr;
    std::atomic<bool> captureOnly_{false};
    StreamControl monitorWriters_;
    std::function<void(const float*,std::size_t)> recordOutput_;
    mutable std::mutex layout_; // Stats/gains vs. replacement only. Never used by audio callbacks.
    std::unique_ptr<State> state_;
};

} // namespace vc
