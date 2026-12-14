#pragma once

#include <memory>
#include <string>
#include <vector>

namespace vc {

class AudioEngine;

struct Endpoint {
    std::string id, name;
    bool capture;
};

// Create, use and destroy on the same management thread. Keep the engine
// alive through stop(). A failed poll requires a fresh session.
class Devices {
public:
    // Watch for suspend/resume from before warm-up until stream shutdown.
    explicit Devices(bool watchPower = false);
    ~Devices();
    Devices(const Devices&) = delete;
    Devices& operator=(const Devices&) = delete;

    std::vector<Endpoint> list();
    // Use an endpoint ID or "default". The monitor must resolve to a
    // different endpoint from the main output. Leave it empty to disable.
    void start(AudioEngine& engine, const std::string& input, const std::string& output,
               const std::string& monitor);
    // True while the optional monitor is offline. Critical faults throw.
    bool poll();
    std::string describe() const;
    void stop() noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace vc
