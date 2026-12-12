#include "wav.hpp"
#include "wav_header.hpp"
#include "ma_config.hpp"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace vc {
namespace fs = std::filesystem;
namespace {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
struct Header {
    char riff[4] = {'R','I','F','F'};
    std::uint32_t size;
    char format[8] = {'W','A','V','E','f','m','t',' '};
    std::uint32_t fmt = 16;
    std::uint16_t encoding = 1, channels = 1;
    std::uint32_t rate = 48000, bytesPerSecond = 96000;
    std::uint16_t align = 2, bits = 16;
    char data[4] = {'d','a','t','a'};
    std::uint32_t bytes;
};
static_assert(sizeof(Header) == 44);
}

struct Wav::State {
    ma_decoder decoder{};
    bool open = false;
    fs::path target, partial;
    HANDLE file = INVALID_HANDLE_VALUE;
    std::uint32_t bytes = 0;
    ~State() {
        if (open) ma_decoder_uninit(&decoder);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        if (!partial.empty()) DeleteFileW(partial.c_str());
    }
    void write(const void* data, DWORD size) {
        DWORD written = 0;
        check(WriteFile(file, data, size, &written, nullptr) && written == size, "Cannot write WAV");
    }
};

Wav::Wav(const fs::path& source, const fs::path& destination) : s(std::make_unique<State>()) {
    check(fs::is_regular_file(source) && fs::file_size(source) > 44, "Select a nonempty WAV file");
    check(!destination.empty() && !fs::exists(destination), "Choose a new output file");
    check(_wcsicmp(destination.extension().c_str(), L".wav") == 0, "Output must end in .wav");
    validateWav(source);
    auto cfg = ma_decoder_config_init(ma_format_f32, 1, 48000);
    cfg.encodingFormat = ma_encoding_format_wav;
    s->open = ma_decoder_init_file_w(source.c_str(), &cfg, &s->decoder) == MA_SUCCESS;
    check(s->open, "Cannot decode WAV");
    s->target = destination;
    auto staging = destination;
    staging += L".part";
    s->file = CreateFileW(staging.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
    check(s->file != INVALID_HANDLE_VALUE, "Cannot create new .part file");
    s->partial = std::move(staging);
    Header h{};
    s->write(&h, sizeof h);
}
Wav::~Wav() = default;

std::uint64_t Wav::length() const {
    ma_uint64 frames = 0;
    return ma_decoder_get_length_in_pcm_frames(&s->decoder, &frames) == MA_SUCCESS ? frames : 0;
}

std::size_t Wav::read(float* mono, std::size_t count) {
    ma_uint64 frames = 0;
    const auto status = ma_decoder_read_pcm_frames(&s->decoder, mono, count, &frames);
    check(status == MA_SUCCESS || status == MA_AT_END, "WAV read error");
    for (std::size_t i = 0; i < frames; ++i)
        check(std::isfinite(mono[i]), "Non-finite input sample");
    return static_cast<std::size_t>(frames);
}
void Wav::append(const float* mono, std::size_t count) {
    check(count <= (UINT32_MAX - 36 - s->bytes) / 2, "WAV exceeds RIFF size limit");
    std::vector<std::int16_t> pcm(count);
    for (std::size_t i = 0; i < count; ++i) {
        check(std::isfinite(mono[i]), "Non-finite output sample");
        pcm[i] = static_cast<std::int16_t>(std::lround(std::clamp(mono[i] * 32768.f, -32768.f, 32767.f)));
    }
    s->write(pcm.data(), static_cast<DWORD>(count * 2));
    s->bytes += static_cast<std::uint32_t>(count * 2);
}
void Wav::commit() {
    check(s->bytes > 0, "Empty output");
    Header h{};
    h.size = 36 + s->bytes;
    h.bytes = s->bytes;
    check(SetFilePointerEx(s->file, {}, nullptr, FILE_BEGIN) != 0, "Cannot seek WAV");
    s->write(&h, sizeof h);
    check(FlushFileBuffers(s->file) != 0, "Cannot flush WAV");
    CloseHandle(s->file);
    s->file = INVALID_HANDLE_VALUE;
    check(MoveFileExW(s->partial.c_str(), s->target.c_str(), MOVEFILE_WRITE_THROUGH) != 0,
          "Cannot publish output without overwriting a file");
    s->partial.clear();
}
}
