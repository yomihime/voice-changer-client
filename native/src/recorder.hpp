#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace vc {

// One live main-output producer. Stop the audio endpoint before destruction.
// start/stop may race with push and are serialized on the control side.
class Recorder {
public:
    Recorder();
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    void start(const std::filesystem::path& directory);
    void push(const float* mono, std::size_t count) noexcept;
    void stop();
    bool active() const noexcept;
    std::uint64_t frames() const noexcept;
    std::string error() const;
    // Most recently finalized recording, even if a later attempt failed.
    std::filesystem::path lastFile() const;
    static bool exportFile(const std::filesystem::path& source,
                           const std::filesystem::path& dest);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace vc
