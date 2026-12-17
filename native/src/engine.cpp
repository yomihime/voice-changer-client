#include "engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace vc {
namespace {

using std::size_t;
using std::uint64_t;
static_assert(std::atomic<uint64_t>::is_always_lock_free);
static_assert(std::atomic<float>::is_always_lock_free);
static_assert(std::atomic<double>::is_always_lock_free);

constexpr size_t sampleRate = 48000;
constexpr size_t jitter = sampleRate / 50; // 20 ms, independent of network block size
constexpr size_t maxJitter = 5 * jitter;
constexpr size_t quietWindow = sampleRate / 20; // 50 ms, not a zero crossing
constexpr size_t inputPause = sampleRate * 3 / 10; // 300 ms past the last spoken sample
constexpr float quietPeak = .001f; // -60 dBFS

void validateLayout(size_t frames, size_t limit) {
    if (frames < 128 || frames > sampleRate ||
        (limit && (limit < frames + maxJitter || limit > 3 * sampleRate)))
        throw std::invalid_argument("Invalid live buffer size");
}

float scale(float value, float gain) noexcept {
    const float sample = value * gain;
    return std::isfinite(sample) ? std::clamp(sample, -1.f, 1.f) : 0.f;
}

// Each endpoint advances only its own cursor. A full ring rejects the tail
// of a write; only the reader can discard old audio when catching up.
class Fifo {
    static size_t storageSize(size_t limit) {
        size_t size = 1;
        while (size < limit) size *= 2;
        return size;
    }
    const size_t capacity_;
    std::vector<float> data_;
    const size_t mask_;
    std::atomic<uint64_t> write_{0};
    std::atomic<uint64_t> read_{0}, lastSound_{0};

public:
    std::atomic<uint64_t> dropped{0};

    explicit Fifo(size_t limit)
        : capacity_(limit), data_(storageSize(limit)), mask_(data_.size() - 1) {}

    void push(const float* samples, size_t frames, float gain, bool capture = false) noexcept {
        const auto start = write_.load(std::memory_order_relaxed);
        const auto used = start - read_.load(std::memory_order_acquire);
        const auto count = std::min(frames, capacity_ - static_cast<size_t>(used));
        uint64_t audible = 0;
        for (size_t i = 0; i < count; ++i) {
            const float sample = scale(samples[i], gain);
            data_[(start + i) & mask_] = sample;
            if (std::abs(sample) > (capture ? quietPeak : quietPeak / maxGain)) audible = start + i + 1;
        }
        // Even when full, do not interpret rejected speech as a pause.
        if (capture) {
            for (size_t i = count; i < frames; ++i) {
                if (std::abs(scale(samples[i], gain)) > quietPeak) {
                    audible = start + count;
                    break;
                }
            }
        }
        if (audible) lastSound_.store(audible);
        write_.store(start + count, std::memory_order_release);
        if (count < frames) dropped.fetch_add(frames - count, std::memory_order_relaxed);
    }

    struct View {
        const Fifo& owner;
        uint64_t start;
        size_t count;
        float operator[](size_t index) const noexcept {
            return owner.data_[(start + index) & owner.mask_];
        }
    };

    View view() const noexcept {
        const auto start = read_.load(std::memory_order_acquire);
        const auto end = write_.load(std::memory_order_acquire);
        // A stats reader can observe writes made after its read snapshot.
        return {*this, start, std::min(capacity_, static_cast<size_t>(end - start))};
    }

    void consume(const View& view, size_t frames) noexcept {
        read_.store(view.start + frames, std::memory_order_release);
    }

    bool silentTail(size_t processedPause = 0) const noexcept {
        return read_.load() >= lastSound_.load() + processedPause;
    }

    void reset(bool clearCounters) noexcept {
        lastSound_.store(0);
        std::fill(data_.begin(), data_.end(), 0.f);
        write_.store(0);
        read_.store(0);
        if (clearCounters) dropped.store(0);
    }
};

// A variable-rate stage after fixed format conversion. Integrate the depth
// over one packet before smoothing (~5 s) so the controller doesn't follow
// the large sawtooth from batched writes, especially at 1 s block sizes.
// 1 ppm/frame gives a ~21 s correction time constant at 48 kHz.
class DriftResampler {
    double error_ = 0;
    double phase_ = 0;
    double area_ = 0;
    size_t interval_ = 0;
    std::atomic<double> ppm_{0};

    void measure(double level, size_t frames, size_t batch) noexcept {
        const auto n = std::min(frames, batch - interval_);
        area_ += (level - n * 0.5) * n;
        interval_ += n;
        if (interval_ < batch) return;
        // Include any leftover samples if the packet is smaller than the
        // callback. Otherwise carry the partial next window forward.
        const auto tail = frames - n;
        const double remainder = (level - n - tail * 0.5) * tail;
        if (frames >= batch) {
            area_ += remainder;
            interval_ += tail;
        }
        error_ += (area_ - error_ * interval_) / (5 * sampleRate + interval_);
        area_ = frames >= batch ? 0 : remainder;
        interval_ = frames >= batch ? 0 : tail;
    }

public:
    double ppm() const noexcept { return ppm_.load(std::memory_order_relaxed); }

    void reset() noexcept {
        error_ = phase_ = area_ = 0;
        interval_ = 0;
        ppm_.store(0, std::memory_order_relaxed);
    }

    size_t read(const Fifo::View& source, float* out, size_t frames,
                float gain, size_t batch, size_t margin, size_t& written) noexcept {
        constexpr double maxPpm = 500;
        constexpr double slewPerSecond = 50;
        const double seconds = static_cast<double>(frames) / sampleRate;
        measure(static_cast<double>(source.count) - (margin + batch * 0.5), frames, batch);
        const double step = slewPerSecond * seconds;
        const double previous = ppm();
        const double next = std::clamp(std::clamp(error_, -maxPpm, maxPpm),
                                       previous - step, previous + step);
        ppm_.store(next, std::memory_order_relaxed);
        const double ratio = 1 + next * 1e-6;

        double pos = phase_;
        for (written = 0; written < frames; ++written) {
            const auto index = static_cast<size_t>(pos);
            if (index >= source.count) break;
            // Don't replay an isolated last sample when its interpolation
            // partner never arrived. A starvation event drains the old tail.
            if (index + 1 == source.count && pos > index) break;
            const float a = source[index];
            const float b = index + 1 < source.count ? source[index + 1] : a;
            out[written] = scale(a + (b - a) * static_cast<float>(pos - index), gain);
            pos += ratio;
        }
        if (written < frames) return source.count;
        const auto consumed = std::min(source.count, static_cast<size_t>(pos));
        phase_ = pos - consumed;
        return consumed;
    }
};

class Output {
    // Wet writes arrive in blocks. Dry writes follow the capture device
    // period, approximated by the playback period for the target depth.
    const size_t batch_;
    const size_t limit_;
    // CPU inference occasionally arrives 90 ms later than the preceding
    // block. Reserve the existing 100 ms ceiling only on that wet route.
    const size_t initial_;
    size_t margin_;
    size_t startup_;
    DriftResampler drift_;
    std::atomic<size_t> quiet_{0};
    std::atomic<uint64_t> trimThrough_{0};

public:
    Fifo queue;
    std::atomic<uint64_t> underruns{0};
    std::atomic<float> gain{1};

    explicit Output(size_t batch, size_t limit = 0, bool cpuJitter = false)
        : batch_(batch), limit_(limit),
          initial_(batch && cpuJitter ? maxJitter : std::clamp(batch / 2, jitter, 3 * jitter)),
          margin_(initial_), startup_(initial_),
          queue(limit_ ? 3 * sampleRate + batch : 3 * batch + 4 * jitter) {}

    double ppm() const noexcept { return drift_.ppm(); }

    void restart() noexcept {
        quiet_.store(0);
        startup_ = margin_ = initial_;
        drift_.reset();
    }

    void reset(bool clearCounters) noexcept {
        trimThrough_.store(0);
        queue.reset(clearCounters);
        if (clearCounters) underruns.store(0);
        restart();
    }

    bool quiet() const noexcept { return queue.silentTail() && quiet_.load() >= quietWindow; }

    // Only the render callback can move its read cursor. A new phrase
    // published after this snapshot must survive a delayed device callback.
    void trimSilence(const Fifo::View& snapshot) noexcept {
        if (snapshot.count) trimThrough_.store(snapshot.start + snapshot.count);
    }

    void render(float* out, size_t frames) noexcept {
        read(out, frames);
        size_t n = quiet_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < frames; ++i)
            n = std::abs(out[i]) > quietPeak ? 0 : std::min(quietWindow, n + 1);
        quiet_.store(n);
    }

private:
    void read(float* out, size_t frames) noexcept {
        const auto through = trimThrough_.exchange(0);
        auto view = queue.view();
        if (through > view.start) {
            const auto skip = std::min(view.count, size_t(through - view.start));
            queue.consume(view, skip);
            view.start += skip;
            view.count -= skip;
            restart();
        }
        const size_t batch = batch_ ? batch_ : frames;
        // Each sink can catch up independently. Keep the newest packet and its cushion.
        if (view.count > (limit_ ? std::max(limit_, batch + margin_) : 2 * batch + 2 * margin_)) {
            size_t skip = view.count - batch - margin_;
            // In live mode only shorten an established pause. Stop at the
            // first consonant, including any speech not yet rendered.
            if (limit_) {
                size_t blank = 0;
                if (quiet_.load() >= quietWindow)
                    while (blank < skip && std::abs(view[blank]) <= quietPeak / maxGain) ++blank;
                skip = blank;
            }
            if (skip) {
                queue.dropped.fetch_add(skip, std::memory_order_relaxed);
                view.start += skip;
                view.count -= skip;
                drift_.reset();
                startup_ = 0;
            }
        }
        // Start a device-time delay upon first receipt. Waiting for another
        // whole packet to cross a depth threshold adds a full block of latency.
        if (startup_) {
            if (view.count == 0) {
                std::fill_n(out, frames, 0.f);
                return;
            }
            const size_t silence = std::min(startup_, frames);
            std::fill_n(out, silence, 0.f);
            startup_ -= silence;
            out += silence;
            frames -= silence;
            if (!frames) return;
        }
        size_t written;
        const auto consumed = drift_.read(view, out, frames, gain.load(std::memory_order_relaxed),
                                          batch_ ? batch_ : frames, margin_, written);
        queue.consume(view, consumed);
        if (written < frames) {
            std::fill(out + written, out + frames, 0.f);
            underruns.fetch_add(1, std::memory_order_relaxed);
            drift_.reset();
            // Increase the network cushion by 10 ms per interruption, never
            // the dry path. Reopening the stream restores minimum latency.
            if (batch_) margin_ = std::min(std::min(maxJitter, batch_ + 3 * jitter), margin_ + jitter / 2);
            startup_ = margin_;
        }
    }
};

} // namespace

struct AudioEngine::State {
    const size_t block;
    const size_t limit;
    const bool monitorEnabled;
    const bool dry;
    const bool passthrough;
    const bool cpuJitter;
    Fifo input;
    Output main, monitor;
    std::atomic<float> inputGain{1};
    State(size_t frames, bool enabled, bool dryMonitor, size_t threshold = 0, bool pass = false,
          bool extraJitter = false)
        : block(frames), limit(threshold), monitorEnabled(enabled), dry(enabled && dryMonitor), passthrough(pass),
          cpuJitter(extraJitter), input(limit ? 3 * sampleRate + maxJitter : std::max(3 * frames, 3 * jitter)),
          main(pass ? 0 : frames, limit, cpuJitter),
          monitor(dry || !enabled ? 0 : frames, limit, cpuJitter) {}
};

AudioEngine::AudioEngine(size_t blockFrames, bool monitor, bool dryMonitor) {
    if (blockFrames < 128 || blockFrames > sampleRate)
        throw std::invalid_argument("AudioEngine block size must be 128..48000 frames");
    state_ = std::make_unique<State>(blockFrames, monitor, dryMonitor);
}

AudioEngine::~AudioEngine() = default;

AudioEngine::AudioEngine(size_t frames, bool monitor, bool dry, StreamControl& control,
                         size_t limitFrames, std::function<void(const float*,size_t)> recordOutput, bool cpuJitter)
    : control_(&control), recordOutput_(std::move(recordOutput)) {
    validateLayout(frames, limitFrames);
    state_ = std::make_unique<State>(frames, monitor, dry, limitFrames, false, cpuJitter);
    control.takeCalibration(); // Never carry a pending request across sessions.
    resume(); // A previous session may have been stopped while muted.
}

void AudioEngine::capture(const float* input, size_t frames) noexcept {
    if (!control_ || control_->enter()) {
        auto& s = *state_;
        const float gain = s.inputGain.load(std::memory_order_relaxed);
        const bool direct = !captureOnly_.load();
        s.input.push(input, frames, gain, true);
        if (direct && s.passthrough) s.main.queue.push(input, frames, gain);
        if (direct && s.dry) {
            if (monitorWriters_.enter()) s.monitor.queue.push(input, frames, gain);
            monitorWriters_.leave();
        }
    }
    if (control_) control_->leave();
}

bool AudioEngine::take(float* block) noexcept {
    auto& s = *state_;
    if (control_ && control_->pending()) return false;
    auto view = s.input.view();
    if (view.count < s.block) return false;
    // The live scheduler advances the epoch before discarding stale input.
    if (!s.limit && view.count > std::max(2 * s.block, 2 * jitter)) {
        const auto skip = (view.count / s.block - 1) * s.block;
        s.input.dropped.fetch_add(skip, std::memory_order_relaxed);
        view.start += skip;
    }
    for (size_t i = 0; i < s.block; ++i) block[i] = view[i];
    s.input.consume(view, s.block);
    return true;
}

void AudioEngine::publish(const float* converted, size_t frames) noexcept {
    auto& s = *state_;
    if (control_ && control_->pending()) return;
    if (captureOnly_.load()) captureOnly_.store(false);
    if (!s.passthrough) s.main.queue.push(converted, frames, 1);
    if (s.monitorEnabled && !s.dry) {
        if (monitorWriters_.enter()) s.monitor.queue.push(converted, frames, 1);
        monitorWriters_.leave();
    }
}

bool AudioEngine::trimQuietBacklog() noexcept {
    auto& s = *state_;
    if (!control_ || control_->pending() || captureOnly_.load()) return false;
    const auto input = s.input.view();
    const auto main = s.main.queue.view();
    const auto monitor = s.monitor.queue.view();
    const bool attached = s.monitorEnabled && !monitorWriters_.pending();
    // Take all bounds before checking the last audible sample. Capture may
    // continue while the Worker resets its history, even over a slow LAN.
    if (!s.input.silentTail(inputPause) || !s.main.quiet() ||
        (attached && !s.monitor.quiet()) || control_->state_.load() != 0) return false;
    s.input.consume(input, input.count);
    s.main.trimSilence(main);
    if (attached) s.monitor.trimSilence(monitor);
    return true;
}

void AudioEngine::detachMonitor() noexcept {
    monitorWriters_.requestReset();
}

void AudioEngine::render(bool monitor, float* output, size_t frames) noexcept {
    if (!frames) return;
    bool enabled = (!control_ || control_->enter()) && (!monitor || state_->monitorEnabled);
    if (enabled && monitor && monitorWriters_.pending()) {
        // A capture/publish may have been interrupted in the middle of a
        // write. Never wait for it, nor play the previous attachment's tail.
        if (monitorWriters_.state_.load() == StreamControl::muted) {
            auto& sink = state_->monitor;
            const auto stale = sink.queue.view();
            sink.queue.consume(stale, stale.count);
            sink.restart();
            monitorWriters_.state_.fetch_and(~StreamControl::muted);
        }
        enabled = false;
    }
    if (enabled) (monitor ? state_->monitor : state_->main).render(output, frames);
    const bool unmuted = !control_ || control_->leave();
    if (!enabled || !unmuted) std::fill_n(output, frames, 0.f);
    if (!monitor && recordOutput_) recordOutput_(output, frames);
}

void AudioEngine::setGains(float input, float main, float monitor) noexcept {
    std::lock_guard lock(layout_);
    const auto bounded = [](float g) {
        return std::isfinite(g) ? std::clamp(g, 0.f, maxGain) : 0.f;
    };
    state_->inputGain.store(bounded(input), std::memory_order_relaxed);
    state_->main.gain.store(bounded(main), std::memory_order_relaxed);
    state_->monitor.gain.store(bounded(monitor), std::memory_order_relaxed);
}

EngineStats AudioEngine::stats() const noexcept {
    std::lock_guard lock(layout_);
    const auto& s = *state_;
    return {s.input.dropped.load(), s.main.queue.dropped.load(), s.monitor.queue.dropped.load(),
            s.main.underruns.load(), s.monitor.underruns.load(),
            s.input.view().count, s.main.queue.view().count, s.monitor.queue.view().count,
            s.main.ppm(), s.monitor.ppm()};
}

void AudioEngine::reset() noexcept {
    state_->input.reset(true);
    state_->main.reset(true);
    state_->monitor.reset(true);
}

void AudioEngine::flush() {
    auto& s = *state_;
    if (!control_ || !control_->pending()) throw std::logic_error("Mute the live stream before flushing");
    // Never wait on an audio thread. New callbacks can run but cannot enter
    // the rings again until resume() publishes the newly initialized state.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (control_->state_.load() != StreamControl::muted) {
        if (std::chrono::steady_clock::now() >= deadline)
            throw std::runtime_error("Audio callback stalled during reset");
        std::this_thread::yield();
    }
    s.input.reset(false);
    s.main.reset(false);
    s.monitor.reset(false);
}

void AudioEngine::reconfigure(size_t frames, size_t limit, bool passthrough, bool cpuJitter) {
    validateLayout(frames, limit);
    flush();
    const auto& old = *state_;
    if (old.block == frames && old.limit == limit && old.passthrough == passthrough &&
        old.cpuJitter == cpuJitter) return;
    auto next = std::make_unique<State>(frames, old.monitorEnabled, old.dry, limit, passthrough, cpuJitter);
    std::lock_guard lock(layout_);
    next->inputGain.store(old.inputGain.load());
    next->input.dropped.store(old.input.dropped.load());
    const auto carry = [](Output& to, const Output& from) {
        to.gain.store(from.gain.load());
        to.queue.dropped.store(from.queue.dropped.load());
        to.underruns.store(from.underruns.load());
    };
    carry(next->main, old.main);
    carry(next->monitor, old.monitor);
    state_.swap(next);
}

void AudioEngine::resume(bool captureOnly) noexcept {
    captureOnly_.store(captureOnly);
    if (control_) control_->state_.fetch_and(~StreamControl::muted);
}

} // namespace vc
