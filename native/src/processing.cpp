#include "processing.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <stdexcept>

namespace vc {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr int rate = 48000;

// Second-order Butterworth with transposed direct form II. Double precision
// keeps the poles well behaved even at the 20 Hz high-pass setting.
class Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double z1 = 0, z2 = 0;
public:
    Biquad(int hz, bool highPass) {
        if (!hz) return;
        const double w = 2 * pi * hz / rate;
        const double c = std::cos(w), alpha = std::sin(w) / std::sqrt(2.);
        const double norm = 1 / (1 + alpha);
        b2 = b0 = (highPass ? 1+c : 1-c) * .5 * norm;
        b1 = (highPass ? -2 : 2) * b0;
        a1 = -2 * c * norm;
        a2 = (1 - alpha) * norm;
    }
    double filter(double x) noexcept {
        const double y = b0*x + z1;
        z1 = b1*x - a1*y + z2;
        z2 = b2*x - a2*y;
        return y;
    }
    void reset() noexcept { z1 = z2 = 0; }
};

// Spectral subtraction on smoothed power. Each frequency tracks the lower
// envelope of six ~170 ms intervals, so speech in one band doesn't switch
// off noise reduction elsewhere. A gain floor and smoothing in time and
// frequency limit isolated tones and rapid pumping.
class Suppressor {
    using Complex = std::complex<float>;
public:
    static constexpr int size = 512;
private:
    static constexpr int hop = size/2, intervals = 6, steps = 32;
    struct Bin {
        std::array<float, intervals> minima{};
        float power = 0, gain = 1;
    };
    std::array<Bin, hop+1> bins{};
    std::array<Complex, size> spectrum{};
    std::array<Complex, hop> roots{};
    std::array<int, size> reversed{};
    std::array<float, size> window{}, input{};
    std::array<float, hop> output{}, overlap{};
    int offset = 0, step = 0, interval = 0, age = 0;

    void fft(bool inverse) noexcept {
        for (int i = 0; i < size; ++i)
            if (i < reversed[i]) std::swap(spectrum[i], spectrum[reversed[i]]);
        for (int width = 2; width <= size; width *= 2) {
            for (int j = 0; j < width/2; ++j) {
                const auto root = roots[j * (size/width)];
                const auto factor = inverse ? std::conj(root) : root;
                for (int k = j; k < size; k += width) {
                    const auto t = spectrum[k + width/2] * factor;
                    spectrum[k + width/2] = spectrum[k] - t;
                    spectrum[k] += t;
                }
            }
        }
    }

    void transform() noexcept {
        for (int i = 0; i < size; ++i) spectrum[i] = window[i] * input[i];
        fft(false);
        // Skip floor learning on the initial half-padded frame. Ramp up
        // suppression over ~210 ms while acquiring the first estimate.
        if (age) {
            for (int i = 0; i <= hop; ++i) {
                auto& b = bins[i];
                const float power = std::norm(spectrum[i]);
                b.power = age == 1 ? power : b.power + .18f * (power - b.power);
                if (age == 1) b.minima.fill(b.power);
                auto& current = b.minima[interval];
                current = step ? std::min(current, b.power) : b.power;
                const auto floor = *std::min_element(b.minima.begin(), b.minima.end());
                const float noise = 2.8f * floor / (b.power + 1.e-12f);
                const float target = 1 - std::min(.82f, noise) * (age / 40.f);
                b.gain += (target > b.gain ? .7f : .2f) * (target - b.gain);
            }
            if (++step == steps) {
                step = 0;
                interval = (interval+1) % intervals;
            }
            for (int i = 0; i <= hop; ++i) {
                const float smooth = .6f * bins[i].gain +
                    .2f * (bins[std::max(0,i-1)].gain + bins[std::min(hop,i+1)].gain);
                spectrum[i] *= smooth;
                if (i > 0 && i < hop) spectrum[size-i] = std::conj(spectrum[i]);
            }
        }
        age = std::min(age+1, 40);
        fft(true);
        // The squared sine windows sum to unity at 50% overlap.
        for (int i = 0; i < hop; ++i) {
            output[i] = age == 1 ? 0 : overlap[i] + window[i]*spectrum[i].real()/size;
            overlap[i] = window[i+hop] * spectrum[i+hop].real()/size;
            input[i] = input[i+hop];
        }
    }

public:
    Suppressor() {
        for (int i = 0; i < hop; ++i)
            roots[i] = std::polar(1.f, float(-2*pi*i/size));
        for (int i = 0; i < size; ++i) {
            window[i] = float(std::sin(pi * (i+.5) / size));
            reversed[i] = reversed[i/2]/2 + (i%2)*hop;
        }
    }
    void reset() noexcept {
        offset = step = interval = age = 0;
        bins.fill({});
        input.fill(0);
        output.fill(0);
        overlap.fill(0);
    }
    float filter(float x) noexcept {
        const float result = output[offset];
        input[hop+offset] = x;
        if (++offset == hop) {
            transform();
            offset = 0;
        }
        return result;
    }
};
} // namespace

void validateProcessing(const Processing& p) {
    if (!std::isfinite(p.gate) || p.gate < 0 || p.gate > .5f)
        throw std::invalid_argument("Invalid gate threshold (0..0.5)");
    if (p.highPassHz && (p.highPassHz < 20 || p.highPassHz > 2000))
        throw std::invalid_argument("Invalid high-pass frequency (0 or 20..2000 Hz)");
    if (p.lowPassHz && (p.lowPassHz < 1000 || p.lowPassHz > 20000))
        throw std::invalid_argument("Invalid low-pass frequency (0 or 1000..20000 Hz)");
    if (p.lowPassHz && p.highPassHz >= p.lowPassHz)
        throw std::invalid_argument("High-pass frequency must be lower than low-pass frequency");
}

struct InputProcessor::State {
    Biquad high, low;
    std::unique_ptr<Suppressor> suppressor;
    ProcessingStats status;
    float gain = 1;
    double detector = 0, energy = 0;
    int hold = 0, frames = 0, windows = 0;
    std::size_t skip = 0;
    std::array<float,100> levels{};

    explicit State(const Processing& p)
        : high(p.highPassHz, true), low(p.lowPassHz, false),
          suppressor(p.denoise ? std::make_unique<Suppressor>() : nullptr) {
        status.threshold = p.gate;
        status.gateOpen = p.gate == 0;
        gain = status.gateOpen ? 1.f : 0.f;
    }

    void measure(double square) noexcept {
        if (skip) {
            --skip;
            return;
        }
        energy += square;
        if (++frames < rate/100) return;
        levels[windows++] = float(std::sqrt(energy / frames));
        frames = 0;
        energy = 0;
        if (windows < int(levels.size())) return;
        // +6 dB above the upper quartile of 100 consecutive 10 ms levels.
        // Isolated bumps during the quiet interval don't raise the gate.
        std::sort(levels.begin(), levels.end());
        status.threshold = std::clamp(2*levels[74], .0001f, .5f);
        status.calibrating = false;
        status.calibrated = true;
    }

    float applyGate(float x, double square) noexcept {
        if (status.calibrating) measure(square);
        if (!status.threshold) return x;
        // 5 ms power envelope, 25% hysteresis, 80 ms hold. Always send
        // closed intervals as zeros to preserve the backend timeline.
        detector += (square - detector) / (rate * .005);
        const double threshold = status.threshold * (hold ? .75 : 1.);
        if (detector >= threshold * threshold) hold = rate * 80/1000;
        else if (hold) --hold;
        gain = hold ? std::min(1.f, gain + 1.f/(rate * 3/1000))
                    : std::max(0.f, gain - 1.f/(rate * 60/1000));
        status.gateOpen = gain > 0;
        return x * gain;
    }
};

InputProcessor::InputProcessor(const Processing& p) {
    validateProcessing(p);
    state_ = std::make_unique<State>(p);
}
InputProcessor::~InputProcessor() = default;

void InputProcessor::process(float* samples, std::size_t count) noexcept {
    auto& s = *state_;
    double sum = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const float in = std::isfinite(samples[i]) ? std::clamp(samples[i], -1.f, 1.f) : 0.f;
        float x = float(s.low.filter(s.high.filter(in)));
        if (s.suppressor) x = s.suppressor->filter(x);
        x = std::clamp(x, -1.f, 1.f);
        const double square = double(x)*x;
        sum += square;
        samples[i] = s.applyGate(x, square);
    }
    if (count) s.status.inputRms = float(std::sqrt(sum/count));
}

void InputProcessor::calibrate(std::size_t queuedFrames) noexcept {
    auto& s = *state_;
    s.status.calibrating = true;
    s.status.calibrated = false;
    s.skip = queuedFrames + delayFrames();
    s.energy = 0;
    s.frames = s.windows = 0;
}

void InputProcessor::reset() noexcept {
    auto& s = *state_;
    s.high.reset();
    s.low.reset();
    if (s.suppressor) s.suppressor->reset();
    s.detector = s.energy = 0;
    s.hold = s.frames = s.windows = 0;
    s.skip = 0;
    s.status.inputRms = 0;
    s.status.gateOpen = s.status.threshold == 0;
    s.status.calibrating = false;
    s.gain = s.status.gateOpen ? 1.f : 0.f;
}

ProcessingStats InputProcessor::stats() const noexcept { return state_->status; }
std::size_t InputProcessor::delayFrames() const noexcept {
    return state_->suppressor ? Suppressor::size : 0;
}

} // namespace vc
