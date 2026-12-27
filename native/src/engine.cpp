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
constexpr size_t hostSwitchReserve = 7 * jitter;
constexpr size_t maxSwitchReserve = sampleRate / 4;
constexpr size_t switchScratch = 2 * sampleRate + maxSwitchReserve;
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
                float gain, size_t batch, size_t margin, size_t& written, OutputProcessor& fx) noexcept {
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
            out[written] = fx.sample((a + (b - a) * static_cast<float>(pos - index)) * gain);
            pos += ratio;
        }
        if (written < frames) return source.count;
        const auto consumed = std::min(source.count, static_cast<size_t>(pos));
        phase_ = pos - consumed;
        return consumed;
    }
};

// Change the playout lead without resampling the voice or dropping capture.
// Only the inference thread touches this scratch space. Preserve the two
// edges of every block. Join the most similar neighbouring periods with a
// short raised-cosine overlap. Exact silence can absorb a whole pause.
size_t retime(const float* input, size_t frames, float* out, int& remaining, int& slew) noexcept {
    if (std::all_of(input, input+frames, [](float x){return x==0.f;})) {
        const int change = std::max(-static_cast<int>(frames/2), remaining);
        const auto length = size_t(static_cast<int>(frames) + change);
        std::fill_n(out, length, 0.f);
        remaining -= change;
        slew = 0;
        return length;
    }
    size_t written = 0;
    while (remaining && frames >= 1920) {
        // Average 10% or less. Even a 40 ms packet can contain a low
        // voice with a 12 ms period. Borrow one period, then skip splices
        // until the budget recovers rather than crossfading out of phase.
        const size_t n = frames < 6720 ? frames : 4800;
        const int quota = static_cast<int>(n/10);
        slew = std::min(slew+quota, 600);
        if (slew < quota/2) {
            std::copy_n(input, n, out+written);
            written += n;
            frames -= n;
            input += n;
            continue;
        }
        const size_t maxShift = std::min(size_t(600), size_t(std::abs(remaining)));
        const size_t desired = std::min(maxShift, size_t(slew));
        const size_t width = std::min(n/4, size_t(480));
        size_t shift = maxShift, start = (n-width-maxShift)/2;
        double best = -2;
        for (size_t center : {n/3, n/2, 2*n/3}) {
            const auto left = center - (width+maxShift)/2;
            for (size_t offset = desired-desired/3; offset <= maxShift; ++offset) {
                double cross = 0, energy = 1e-15;
                for (size_t j=0; j<width; j+=4) {
                    const float a = input[left+j], b = input[left+j+offset];
                    cross += a*b;
                    energy += a*a + b*b;
                }
                const auto score = 2*cross/energy - .08*std::abs(double(offset)-desired)/desired;
                if (score > best) {
                    best = score;
                    shift = offset;
                    start = left;
                }
            }
        }
        const size_t before = start + (remaining > 0 ? shift : 0);
        const size_t after = start + (remaining < 0 ? shift : 0);
        std::copy_n(input, before, out+written);
        for (size_t j=0; j<width; ++j) {
            const auto t = .5f - .5f*std::cos(3.14159265f*float(j)/float(width-1));
            out[written+before+j] = input[before+j]*(1-t) + input[after+j]*t;
        }
        std::copy(input+after+width, input+n, out+written+before+width);
        written += n + before - after;
        slew -= int(shift);
        remaining += remaining > 0 ? -int(shift) : int(shift);
        frames -= n;
        input += n;
    }
    std::copy_n(input, frames, out+written);
    return written + frames;
}

class Output {
    // Wet writes arrive in blocks. Dry writes follow the capture device
    // period, approximated by the playback period for the target depth.
    // Publish all three values in one snapshot. The block is at most one
    // second and the temporary handover lead is under half a second.
    static_assert(sampleRate <= UINT16_MAX && maxSwitchReserve + sampleRate/5 <= UINT16_MAX);
    static uint64_t layout(size_t block, size_t limit, size_t lead = 0) noexcept {
        return (uint64_t(limit)<<32) | (uint64_t(lead)<<16) | block;
    }
    std::atomic<uint64_t> layout_;
    size_t batch_, limit_;
    const bool recover_;
    const size_t initial_;
    const bool shortLocal_;
    bool firstPacket_ = true; // producer only, reset with endpoints quiescent
    std::atomic<size_t> credit_{0};
    size_t startup_;
    size_t stable_ = 0, measured_ = 0, minimum_ = 0, late_ = 0;
    DriftResampler drift_;
    OutputProcessor fx_;
    std::atomic<size_t> quiet_{0};
    std::atomic<uint64_t> trimThrough_{0};

public:
    Fifo queue;
    std::atomic<uint64_t> underruns{0};
    std::atomic<uint64_t> trimmed{0};
    std::atomic<size_t> margin;
    std::atomic<float> gain{1};

    explicit Output(size_t batch, size_t limit, PlaybackPolicy policy)
        : layout_(layout(batch, limit)), batch_(batch), limit_(limit), recover_(batch && limit && policy.autoClear),
          // CPU replies can vary by 90 ms. Only a dedicated local CUDA
          // stream gets the shorter startup reserve. Dry stays at 20 ms.
          initial_(batch && policy.profile == PlaybackPolicy::cpu ? maxJitter :
                   std::clamp(batch / 2, jitter,
                              policy.profile == PlaybackPolicy::localCuda ? jitter * 3 / 2 : jitter * 3)),
          shortLocal_(policy.profile == PlaybackPolicy::localCuda &&
                      batch >= sampleRate / 25 && batch <= sampleRate * 80 / 1000),
          startup_(initial_),
          fx_(batch ? policy.effects : Effects{}),
          queue(limit_ ? 3 * sampleRate + batch : 3 * batch + 4 * jitter), margin(initial_) {}

    double ppm() const noexcept { return drift_.ppm(); }

    void resize(size_t block, size_t limit, size_t lead) noexcept {
        firstPacket_ = false;
        layout_.store(layout(block, limit, lead));
    }

    void publish(const float* samples, size_t frames, double roundtripMs) noexcept {
        if (shortLocal_ && firstPacket_ && frames) {
            firstPacket_ = false;
            // The first conversion already covered part of the wait for the
            // next packet. Fast silent replies must keep the full cushion.
            // Retain at least 15 ms on 40 ms blocks: one 10 ms callback
            // alone has no slack for clock drift or a late capture period.
            if (roundtripMs > 0 && roundtripMs < frames / 96.) {
                const auto cap = std::min(jitter / 2, frames / 8);
                credit_.store(std::min(cap, static_cast<size_t>(roundtripMs * 48)));
            }
        }
        queue.push(samples, frames, 1);
    }

    void restart() noexcept {
        fx_.reset();
        quiet_.store(0);
        startup_ = initial_;
        margin.store(initial_);
        stable_ = measured_ = late_ = 0;
        drift_.reset();
    }

    void reset(bool clearCounters) noexcept {
        firstPacket_ = true;
        credit_.store(0);
        trimThrough_.store(0);
        queue.reset(clearCounters);
        if (clearCounters) {
            underruns.store(0);
            trimmed.store(0);
        }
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
            n = std::abs(out[i]) > quietPeak ? 0 : std::min(inputPause, n + 1);
        quiet_.store(n);
    }

private:
    // Measure the trough, not the peak just after a batched write. A late
    // packet followed by a burst can leave both sinks hundreds of ms behind
    // even when neither queue ever reaches the user's reset threshold.
    void recoverSilence(Fifo::View& view, size_t& reserve) noexcept {
        if (measured_ < std::max(sampleRate, 2 * batch_)) return;
        // Inference can return nearly immediately for silence, then take
        // the full jitter budget again on the next consonant. Leave such
        // variations alone. Hold a sustained excess until the next pause.
        const auto depth = std::min(minimum_, view.count);
        // A 40 ms stream can lose an entire block and still never cross the
        // CPU's 100 ms threshold. Require a full extra 20 ms beyond the raised
        // reserve for local short blocks. Only reclaim inserted silence below.
        const auto guard = shortLocal_ ? jitter : maxJitter;
        const bool excess = late_ && depth > reserve + guard;
        if (!excess) measured_ = 0;
        // Snapshot first. Even if another packet arrives after silentTail(),
        // the reader can only skip frames from this already silent view.
        if (quiet_.load() < inputPause || !queue.silentTail()) return;
        if (stable_ >= 10 * sampleRate && reserve > initial_) {
            reserve = std::max(initial_, reserve - jitter / 2);
            margin.store(reserve, std::memory_order_relaxed);
            stable_ = 0;
        }
        if (!excess) return;
        measured_ = 0;
        // The trough also includes the head start of faster silent replies.
        // Reclaim only time actually inserted by starvation and re-prefill.
        // The next voiced packet still needs that extra inference time.
        const auto skip = std::min(depth - reserve, late_);
        late_ = 0;
        view.start += skip;
        view.count -= skip;
        trimmed.fetch_add(skip, std::memory_order_relaxed);
        drift_.reset();
    }

    void read(float* out, size_t frames) noexcept {
        const auto bounds = layout_.load();
        const size_t batchSize = uint16_t(bounds);
        const size_t handover = uint16_t(bounds >> 16);
        limit_ = size_t(bounds >> 32);
        if (batchSize != batch_) {
            batch_ = batchSize;
            // A partial measurement may already exceed the new block.
            drift_.reset();
            stable_ = measured_ = late_ = 0;
        }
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
        auto reserve = margin.load(std::memory_order_relaxed);
        // Each sink can catch up independently. Keep the newest packet and its cushion.
        if (view.count > (limit_ ? std::max(limit_, batch + reserve) : 2 * batch + 2 * reserve)) {
            size_t skip = view.count - batch - reserve;
            // In live mode only shorten an established pause. Stop at the
            // first consonant, including any speech not yet rendered.
            if (limit_) {
                size_t blank = 0;
                if (quiet_.load() >= quietWindow)
                    while (blank < skip && std::abs(view[blank]) <= quietPeak / maxGain) ++blank;
                // A long-block handover can settle a few samples beyond
                // the nominal limit. Keep sub-callback pauses and the drift
                // estimate intact instead of trimming right up to a consonant.
                skip = blank >= jitter / 2 ? blank : 0;
            }
            if (skip) {
                queue.dropped.fetch_add(skip, std::memory_order_relaxed);
                view.start += skip;
                view.count -= skip;
                drift_.reset();
                measured_ = late_ = 0;
                startup_ = 0;
            }
        }
        // Start a device-time delay upon first receipt. Waiting for another
        // whole packet to cross a depth threshold adds a full block of latency.
        if (startup_) {
            if (view.count == 0) {
                if (late_) late_ = std::min(limit_, late_ + frames);
                std::fill_n(out, frames, 0.f);
                return;
            }
            if (shortLocal_ && !view.start && startup_ == initial_) {
                const auto credit = credit_.exchange(0);
                startup_ -= credit;
                reserve -= credit;
                margin.store(reserve, std::memory_order_relaxed);
            }
            const size_t silence = std::min(startup_, frames);
            std::fill_n(out, silence, 0.f);
            startup_ -= silence;
            out += silence;
            frames -= silence;
            if (!frames) return;
        }
        if (recover_) recoverSilence(view, reserve);
        size_t written;
        // During a long compile, treating extra playout lead as clock drift
        // makes both sinks speed up and starves the faster device first.
        const auto consumed = drift_.read(view, out, frames, gain.load(std::memory_order_relaxed),
                                          batch_ ? batch_ : frames, reserve + handover, written, fx_);
        queue.consume(view, consumed);
        if (written < frames) {
            std::fill(out + written, out + frames, 0.f);
            underruns.fetch_add(1, std::memory_order_relaxed);
            drift_.reset();
            // Include the old prefill but retain the new 10 ms protection.
            if (recover_) late_ = std::min(limit_, late_ + (frames - written) + reserve);
            // Increase the wet cushion by 10 ms per interruption.
            if (batch_) reserve = std::min(std::min(maxJitter, batch_ + 3 * jitter), reserve + jitter / 2);
            margin.store(reserve, std::memory_order_relaxed);
            startup_ = reserve;
            stable_ = measured_ = 0;
        } else if (recover_) {
            if (consumed > written) late_ -= std::min(late_, consumed - written);
            const auto depth = view.count - consumed;
            minimum_ = measured_ ? std::min(minimum_, depth) : depth;
            measured_ = std::min(2 * sampleRate, measured_ + frames);
            stable_ = std::min(10 * sampleRate, stable_ + frames);
        }
    }
};

} // namespace

struct AudioEngine::State {
    size_t block, limit, target;
    int remaining = 0, protection = 0, advance = 0, slew = 0;
    bool hostCompute = false, lastBlockSilent = false;
    size_t settling = 0;
    std::vector<float> adjusted;
    void publishLayout() noexcept {
        // Do not let silence cleanup reclaim the same latency twice.
        const auto threshold = (remaining || protection) ? 3*sampleRate : limit;
        const size_t lead = static_cast<size_t>(protection + advance);
        main.resize(target, threshold, lead);
        if (monitorEnabled && !dry) monitor.resize(target, threshold, lead);
    }
    const bool monitorEnabled;
    const bool dry;
    const bool passthrough;
    const PlaybackPolicy policy;
    Fifo input;
    Output main, monitor;
    std::atomic<float> inputGain{1};
    State(size_t frames, bool enabled, bool dryMonitor, size_t threshold = 0, bool pass = false,
          PlaybackPolicy playback = {})
        : block(frames), limit(threshold), target(frames), monitorEnabled(enabled), dry(enabled && dryMonitor), passthrough(pass),
          policy(playback), input(limit ? 3 * sampleRate + maxJitter : std::max(3 * frames, 3 * jitter)),
          main(pass ? 0 : frames, limit, policy),
          monitor(dry || !enabled ? 0 : frames, limit, policy) {}
};

AudioEngine::AudioEngine(size_t blockFrames, bool monitor, bool dryMonitor) {
    if (blockFrames < 128 || blockFrames > sampleRate)
        throw std::invalid_argument("AudioEngine block size must be 128..48000 frames");
    state_ = std::make_unique<State>(blockFrames, monitor, dryMonitor);
}

AudioEngine::~AudioEngine() = default;

AudioEngine::AudioEngine(size_t frames, bool monitor, bool dry, StreamControl& control,
                         size_t limitFrames, std::function<void(const float*,size_t)> recordOutput, PlaybackPolicy policy)
    : control_(&control), recordOutput_(std::move(recordOutput)) {
    validateLayout(frames, limitFrames);
    state_ = std::make_unique<State>(frames, monitor, dry, limitFrames, false, policy);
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

void AudioEngine::reserveSwitch(bool active, size_t nextFrames, bool hostCompute, double load) {
    auto& s = *state_;
    if (!control_ || !s.limit || s.passthrough) return;
    if (s.adjusted.empty()) s.adjusted.resize(switchScratch);
    // Keep two extra callback periods plus a local round trip while a new
    // graph is being loaded. Repay only the part that was actually inserted.
    // OpenVINO and CPU providers share memory bandwidth with the builder.
    // Keep additional headroom only while a handover is outstanding.
    if (active) s.hostCompute=hostCompute;
    // A near-saturated split CPU/GPU route can spend most of another
    // packet waiting for a warmup kernel. Leave fast routes and short
    // packets alone, and use the same bounded repayment after the switch.
    const auto longest = std::max(s.block, nextFrames);
    const auto cpuReserve = std::clamp(load >= .8 ? longest*2/3 : longest/4,
                                       hostSwitchReserve, maxSwitchReserve);
    const int protection = active ? int(hostCompute ? cpuReserve : (s.block < 4800 ? 4 : 2)*jitter) : 0;
    // Retiring the previous CPU graphs can take three further packets.
    // Protect that tail as well, then let the normal overlap repay the lead.
    s.settling = !active && s.hostCompute && s.protection ? std::min(3*s.block, sampleRate) : 0;
    // Build up to 200 ms of a longer packet while compilation is under
    // way. Count that lead once on success and unwind it on rejection.
    const int advance = active && nextFrames>s.block ?
        int(std::min(nextFrames-s.block, sampleRate/5)) : 0;
    s.remaining += protection - s.protection + advance - s.advance;
    s.advance = advance;
    s.protection = protection;
    if (!s.remaining) s.slew=0;
    s.publishLayout();
    // A switch can be requested immediately after the last idle packet.
    // Put the temporary lead in that exact silence, before the first slow
    // onset packet arrives. Never extend a breath or an unvoiced consonant.
    if (active && hostCompute && s.lastBlockSilent && s.remaining > 0 &&
        !control_->pending() && !captureOnly_.load()) {
        const int pad = std::min(s.remaining, protection);
        const auto limit = 3 * sampleRate - size_t(pad);
        if (s.main.queue.view().count <= limit &&
            (!s.monitorEnabled || s.dry || s.monitor.queue.view().count <= limit)) {
            std::fill_n(s.adjusted.data(), pad, 0.f);
            publishWet(s.adjusted.data(), size_t(pad), 0.);
            s.remaining -= pad;
            if (!s.remaining) s.slew=0;
        }
    }
}

bool AudioEngine::resizeLive(size_t frames, size_t limit) {
    validateLayout(frames, limit);
    auto& s = *state_;
    if (!control_ || !s.limit || !limit || s.passthrough)
        throw std::logic_error("A running wet stream is required");
    if (s.target != frames || s.limit != limit) {
        if (s.adjusted.empty()) s.adjusted.resize(switchScratch);
        s.remaining += static_cast<int>(frames) - static_cast<int>(s.target) - s.advance;
        s.advance = 0;
        s.target = frames;
        s.limit = limit;
        s.publishLayout();
    }
    if (s.remaining > 0) return false;
    s.block = frames;
    return true;
}

bool AudioEngine::take(float* block, size_t prefix) noexcept {
    auto& s = *state_;
    if (control_ && control_->pending()) return false;
    auto view = s.input.view();
    if (prefix > s.block || view.count < s.block - prefix) return false;
    // The live scheduler advances the epoch before discarding stale input.
    if (!s.limit && view.count > std::max(2 * s.block, 2 * jitter)) {
        const auto skip = (view.count / s.block - 1) * s.block;
        s.input.dropped.fetch_add(skip, std::memory_order_relaxed);
        view.start += skip;
    }
    for (size_t i = prefix; i < s.block; ++i) block[i] = view[i-prefix];
    s.input.consume(view, s.block-prefix);
    return true;
}

void AudioEngine::publish(const float* converted, size_t frames, double roundtripMs) noexcept {
    auto& s = *state_;
    if (control_ && control_->pending()) return;
    if (captureOnly_.load()) captureOnly_.store(false);
    s.lastBlockSilent = frames == s.block &&
        std::all_of(converted, converted+frames, [](float x){return x==0.f;});
    if (s.settling && s.remaining < 0) {
        s.settling -= std::min(s.settling, frames);
    } else if (s.remaining && frames == s.block) {
        if (s.remaining < 0) {
            // Playback clocks can differ by several callbacks. Don't repay
            // a loan that a late packet already used up on either wet sink.
            size_t lead = s.main.queue.view().count;
            if (s.monitorEnabled && !s.dry) lead = std::min(lead, s.monitor.queue.view().count);
            lead += s.input.view().count;
            // If a slower tier consumed part of the lead, paying it all
            // back would starve the next callback. Keep a small jitter margin.
            const size_t reserve = std::max(jitter, std::min(s.block/2, s.hostCompute ? 3*jitter : 3*jitter/2));
            s.remaining = std::max(s.remaining, -int(lead>reserve ? lead-reserve : 0));
        }
        if (s.remaining) {
            frames = retime(converted, frames, s.adjusted.data(), s.remaining, s.slew);
            converted = s.adjusted.data();
        }
        if (!s.remaining) {
            s.slew=0;
            s.publishLayout();
        }
    }
    publishWet(converted, frames, roundtripMs);
}

void AudioEngine::publishWet(const float* converted, size_t frames, double roundtripMs) noexcept {
    auto& s = *state_;
    if (!s.passthrough) s.main.publish(converted, frames, roundtripMs);
    if (s.monitorEnabled && !s.dry) {
        if (monitorWriters_.enter()) s.monitor.publish(converted, frames, roundtripMs);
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
            s.main.ppm(), s.monitor.ppm(), s.main.margin.load(), s.monitor.margin.load(),
            s.main.trimmed.load(), s.monitor.trimmed.load()};
}

void AudioEngine::reset() noexcept {
    state_->lastBlockSilent = false;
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
    if (s.remaining || s.protection || s.target != s.block) {
        s.remaining = s.protection = s.advance = s.slew = 0;
        s.settling = 0;
        s.target = s.block;
        s.publishLayout();
    }
    s.lastBlockSilent = false;
    s.input.reset(false);
    s.main.reset(false);
    s.monitor.reset(false);
}

void AudioEngine::reconfigure(size_t frames, size_t limit, bool passthrough, PlaybackPolicy policy) {
    validateLayout(frames, limit);
    flush();
    const auto& old = *state_;
    if (old.block == frames && old.limit == limit && old.passthrough == passthrough &&
        old.policy.profile == policy.profile && old.policy.autoClear == policy.autoClear) return;
    auto next = std::make_unique<State>(frames, old.monitorEnabled, old.dry, limit, passthrough, policy);
    std::lock_guard lock(layout_);
    next->inputGain.store(old.inputGain.load());
    next->input.dropped.store(old.input.dropped.load());
    const auto carry = [](Output& to, const Output& from) {
        to.gain.store(from.gain.load());
        to.queue.dropped.store(from.queue.dropped.load());
        to.underruns.store(from.underruns.load());
        to.trimmed.store(from.trimmed.load());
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
