#pragma once

#include <cstddef>
#include <memory>
#include <algorithm>
#include <cmath>

namespace vc {

struct Effects {
    bool limiter=false, compressor=false, deEsser=false;
};

// One independent, allocation-free envelope per wet sink. No look-ahead
// or gate. Unity below the knee, including the first sample after a pause.
class OutputProcessor {
    Effects fx;
    float low=0, highLevel=0, level=0;
    static void follow(float& envelope,float peak,float attack,float release) noexcept {
        envelope+=(peak-envelope)*(peak>envelope?attack:release);
        if (envelope<1e-15f) envelope=0;
    }
public:
    explicit OutputProcessor(Effects settings={}) noexcept : fx(settings) {}
    void reset() noexcept { low=highLevel=level=0; }
    float sample(float x) noexcept {
        if (!std::isfinite(x)) return 0;
        if (fx.deEsser) {
            // A first-order split around 5.5 kHz. Reduce only the upper band.
            low+=.513f*(x-low);
            if (std::abs(low)<1e-15f) low=0;
            const float high=x-low;
            follow(highLevel,std::abs(high),.04f,.0005f);
            if (highLevel>.045f) x-=high*(.65f*(1-.045f/highLevel));
        }
        if (fx.compressor) {
            follow(level,std::abs(x),.0042f,.00021f);
            if (level>.25f) x*=.25f+.75f*(.25f/level);
        }
        if (fx.limiter && std::abs(x)>.8f) {
            const float excess=std::abs(x)-.8f;
            return std::copysign(.8f+.18f*(excess/(.18f+excess)),x);
        }
        return std::clamp(x,-1.f,1.f);
    }
};

// Mono 48 kHz. Zero disables the corresponding gate or cutoff.
struct Processing {
    bool denoise = false;
    float gate = 0;
    int highPassHz = 0, lowPassHz = 0;
};

struct ProcessingStats {
    float inputRms = 0, threshold = 0;
    bool gateOpen = true, calibrating = false, calibrated = false;
};

void validateProcessing(const Processing&);

// Single owner, invoked by the inference worker after capture and dry routing.
// process() replaces each sample in order, regardless of packet boundaries.
class InputProcessor {
public:
    explicit InputProcessor(const Processing&);
    ~InputProcessor();
    void process(float* samples, std::size_t count) noexcept;
    void calibrate(std::size_t queuedFrames = 0) noexcept;
    void reset() noexcept; // Drop history, keep a completed calibration.
    ProcessingStats stats() const noexcept;
    std::size_t delayFrames() const noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace vc
