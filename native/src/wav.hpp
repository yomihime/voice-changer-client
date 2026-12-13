#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>

namespace vc {
// Streaming WAV I/O only. No device context is created by this class.
class Wav {
    struct State;
    std::unique_ptr<State> s;
public:
    Wav(const std::filesystem::path& source, const std::filesystem::path& destination);
    ~Wav();
    std::uint64_t length() const;
    std::size_t read(float* mono, std::size_t count);
    void append(const float* mono, std::size_t count);
    void commit();
};
}
