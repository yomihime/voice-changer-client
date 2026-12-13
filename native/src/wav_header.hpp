#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace vc {
// Reject truncated RIFF input before claiming a session. Some decoders treat
// truncated chunks as a clean EOF and would silently produce partial results.
inline void validateWav(const std::filesystem::path& path, bool calibration = false) {
    const auto check = [calibration](bool ok, const char* message) {
        if (!ok) throw std::runtime_error(calibration ? "invalid_calibration" : message);
    };
    std::ifstream f(path, std::ios::binary);
    auto u32 = [&] {
        std::uint32_t word = 0;
        check(bool(f.read(reinterpret_cast<char*>(&word), 4)), "Truncated WAV");
        return word;
    };
    check(u32() == 0x46464952, "Expected RIFF WAV");
    const auto end = std::uint64_t(u32()) + 8;
    const auto length = std::filesystem::file_size(path);
    check((calibration ? end == length : end <= length) && u32() == 0x45564157, "Invalid WAV size or format");
    unsigned align = 0, rate = 0;
    bool audio = false;
    int chunks = 0;
    for (std::uint64_t pos = 12; pos < end;) {
        if (calibration) check(++chunks <= 128, "invalid_calibration");
        check(pos + 8 <= end, "Truncated WAV chunk");
        f.seekg(pos);
        const auto id = u32(), size = u32();
        pos += 8ull + size;
        check(pos <= end, "WAV chunk out of bounds");
        if (id == 0x20746d66) { // fmt
            check(!align && size >= 16, "Invalid WAV format chunk");
            const auto desc = u32();
            auto format = desc & 65535;
            const auto channels = desc >> 16;
            rate = u32();
            const auto bytesPerSecond = u32();
            const auto layout = u32();
            align = layout & 65535;
            const auto bits = layout >> 16;
            if (format == 65534) { // WAVE_FORMAT_EXTENSIBLE
                check(size >= 40, "Truncated WAV extension");
                const auto extra = u32();
                if (calibration) check(size == 40 && extra == 0x00100016, "invalid_calibration");
                check((extra & 65535) >= 22 && (extra & 65535) + 18 <= size
                      && (extra >> 16) <= bits, "Invalid WAV extension");
                u32(); // channel mask
                format = u32();
                check(u32() == 0x00100000 && u32() == 0xaa000080 && u32() == 0x719b3800,
                      "Unsupported WAV subtype");
            }
            if (calibration) check(format == 1 && channels <= 2 && bits == 16
                                   && rate >= 16000 && rate <= 96000 && bytesPerSecond == rate * align,
                                   "invalid_calibration");
            const bool valid = (format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32))
                            || (format == 3 && (bits == 32 || bits == 64));
            check(valid && channels && channels <= 32
                  && rate >= 8000 && rate <= 384000
                  && align == channels * (bits / 8), "Unsupported PCM WAV format");
        } else if (id == 0x61746164) { // data
            check(!audio && align && size && size % align == 0, "Invalid WAV audio payload");
            if (calibration) check(size / align >= rate * 3 && size / align <= rate * 30, "invalid_calibration");
            audio = true;
        }
        if (pos < end) pos += size % 2;
        else if (calibration) check(size % 2 == 0, "invalid_calibration");
    }
    check(audio, "WAV has no audio");
}
} // namespace vc
