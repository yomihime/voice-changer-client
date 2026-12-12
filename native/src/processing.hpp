#pragma once

#include <cstddef>
#include <memory>

namespace vc {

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
