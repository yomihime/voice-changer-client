#include "recorder.hpp"
#include "wav_header.hpp"

#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <thread>

namespace vc {
namespace fs = std::filesystem;
namespace {

struct Header {
    char riff[4] = {'R','I','F','F'};
    std::uint32_t size = 36;
    char format[8] = {'W','A','V','E','f','m','t',' '};
    std::uint32_t fmt = 16;
    std::uint16_t encoding = 1, channels = 1;
    std::uint32_t rate = 48000, bytesPerSecond = 96000;
    std::uint16_t align = 2, bits = 16;
    char data[4] = {'d','a','t','a'};
    std::uint32_t bytes = 0;
};
static_assert(sizeof(Header) == 44);
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
static_assert(std::atomic<const char*>::is_always_lock_free);

bool writeAll(HANDLE file, const void* data, DWORD size) noexcept {
    DWORD written = 0;
    return WriteFile(file, data, size, &written, nullptr) && written == size;
}

} // namespace

struct Recorder::State {
    // Low bits combine admission and in-flight status. A paused callback
    // cannot acquire the next session with a stale compare-exchange.
    static constexpr std::uint64_t enabled = 1, busy = 2;
    std::uint64_t generation = 0;
    std::atomic<std::uint64_t> gate{0};
    std::atomic<const char*> failure{nullptr};
    static constexpr std::size_t capacity = 48000 * 2;
    std::array<float, capacity> ring{};
    std::atomic<std::uint64_t> head{0}, tail{0};

    std::mutex control, published;
    std::thread writer;
    HANDLE file = INVALID_HANDLE_VALUE;
    fs::path target, partial, last;

    bool open(const fs::path& directory) {
        if (directory.empty()) return false;
        const auto root = fs::absolute(directory);
        fs::create_directories(root);
        SYSTEMTIME t{};
        GetLocalTime(&t);
        for (int n = 0; n < 1000; ++n) {
            wchar_t name[80];
            swprintf_s(name, L"VoiceChanger-%04d%02d%02d-%02d%02d%02d-%03d-%03d.wav",
                       t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, n);
            target = root / name;
            if (fs::exists(target)) continue;
            partial = target;
            partial += L".part";
            file = CreateFileW(partial.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                Header header;
                return writeAll(file, &header, sizeof header);
            }
            if (GetLastError() != ERROR_FILE_EXISTS) return false;
        }
        return false;
    }

    void fail(const char* reason) noexcept {
        const char* expected = nullptr;
        failure.compare_exchange_strong(expected, reason);
        gate.fetch_and(~enabled);
    }

    void closeEmpty() noexcept {
        if (file != INVALID_HANDLE_VALUE) {
            // Delete only the exact file we created, while still exclusive.
            FILE_DISPOSITION_INFO disposition{TRUE};
            SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof disposition);
            CloseHandle(file);
            file = INVALID_HANDLE_VALUE;
        }
    }

    void drain() noexcept {
        std::array<std::int16_t, 4096> pcm;
        for (;;) {
            // Test quiescence before loading head so the final accepted
            // callback's release store is visible before deciding to exit.
            const bool done = !(gate.load() & (enabled | busy));
            const auto pos = tail.load();
            const auto available = head.load() - pos;
            if (!available) {
                if (done) break;
                Sleep(10);
                continue;
            }
            const auto count = std::min<std::size_t>(available, pcm.size());
            for (std::size_t i = 0; i < count; ++i) {
                const float x = ring[(pos + i) % capacity];
                pcm[i] = std::isfinite(x)
                    ? static_cast<std::int16_t>(std::lround(std::clamp(x * 32768.f, -32768.f, 32767.f)))
                    : 0;
            }
            if (!writeAll(file, pcm.data(), static_cast<DWORD>(count * 2))) {
                fail("recording_write");
                break;
            }
            tail.store(pos + count);
        }

        if (!tail.load()) {
            fail("recording_empty");
            closeEmpty();
            return;
        }
        // A short write can leave a partial block. Keep only complete
        // blocks and preserve the .part file if finalization fails.
        Header header;
        header.bytes = static_cast<std::uint32_t>(tail.load() * 2);
        header.size += header.bytes;
        LARGE_INTEGER end{};
        end.QuadPart = sizeof header + header.bytes;
        const bool finished = SetFilePointerEx(file, end, nullptr, FILE_BEGIN) && SetEndOfFile(file)
            && SetFilePointerEx(file, {}, nullptr, FILE_BEGIN) && writeAll(file, &header, sizeof header)
            && FlushFileBuffers(file);
        const bool closed = CloseHandle(file) != 0;
        file = INVALID_HANDLE_VALUE;
        if (!finished || !closed) {
            failure.store("recording_write");
        } else if (!MoveFileExW(partial.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
            failure.store("recording_publish");
        } else {
            std::lock_guard lock(published);
            last.swap(target);
        }
    }

    void finish() {
        gate.fetch_and(~enabled);
        if (writer.joinable()) writer.join();
        // The writer can exit early on a disk error. Never recycle the
        // ring until the producer that was already admitted has left.
        while (gate.load() & busy) std::this_thread::yield();
    }
};

Recorder::Recorder() : state_(std::make_unique<State>()) {}
Recorder::~Recorder() { stop(); }

void Recorder::start(const fs::path& directory) {
    auto& s = *state_;
    std::lock_guard lock(s.control);
    if (active()) return;
    s.finish();
    s.head.store(0);
    s.tail.store(0);
    s.failure.store(nullptr);
    try {
        if (s.open(directory)) {
            s.generation += 4;
            s.gate.store(s.generation | State::enabled);
            s.writer = std::thread(&State::drain, &s);
            return;
        }
    } catch (...) {
        s.finish();
    }
    s.closeEmpty();
    s.failure.store("recording_open");
}

void Recorder::push(const float* mono, std::size_t count) noexcept {
    auto& s = *state_;
    auto token = s.gate.load();
    if (!(token & State::enabled) || (token & State::busy) || !count || !mono ||
        !s.gate.compare_exchange_strong(token, token | State::busy)) return;
    const auto pos = s.head.load();
    if (count > State::capacity - (pos - s.tail.load())) {
        s.fail("recording_overflow");
    } else if (count > (UINT32_MAX - 36) / 2 - pos) {
        s.fail("recording_limit");
    } else {
        const auto start = pos % State::capacity;
        const auto first = std::min(count, State::capacity - start);
        std::memcpy(s.ring.data() + start, mono, first * sizeof(float));
        if (first < count) std::memcpy(s.ring.data(), mono + first, (count - first) * sizeof(float));
        s.head.store(pos + count);
    }
    s.gate.fetch_and(~State::busy);
}

void Recorder::stop() {
    std::lock_guard lock(state_->control);
    state_->finish();
}

bool Recorder::active() const noexcept { return (state_->gate.load() & State::enabled) != 0; }
std::uint64_t Recorder::frames() const noexcept { return state_->tail.load(); }
std::string Recorder::error() const {
    const auto reason = state_->failure.load();
    return reason ? reason : "";
}
fs::path Recorder::lastFile() const {
    std::lock_guard lock(state_->published);
    return state_->last;
}

bool Recorder::exportFile(const fs::path& source, const fs::path& dest) {
    try {
        if (_wcsicmp(dest.extension().c_str(), L".wav") != 0) return false;
        validateWav(source);
        return CopyFileW(source.c_str(), dest.c_str(), TRUE) != 0;
    } catch (...) {
        return false;
    }
}

} // namespace vc
