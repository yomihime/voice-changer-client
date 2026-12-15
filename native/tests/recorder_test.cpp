#include "recorder.hpp"
#include "wav_header.hpp"

#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using vc::Recorder;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

template<class T>
T read(std::ifstream& stream) {
    T value{};
    CHECK(stream.read(reinterpret_cast<char*>(&value), sizeof value));
    return value;
}

void verify(const fs::path& path, const std::vector<std::int16_t>& expected) {
    vc::validateWav(path);
    CHECK(fs::file_size(path) == 44 + expected.size() * 2);
    std::ifstream f(path, std::ios::binary);
    f.seekg(4);
    CHECK(read<unsigned>(f) == 36 + expected.size() * 2);
    f.seekg(20);
    CHECK(read<unsigned short>(f) == 1 && read<unsigned short>(f) == 1);
    CHECK(read<unsigned>(f) == 48000 && read<unsigned>(f) == 96000);
    CHECK(read<unsigned short>(f) == 2 && read<unsigned short>(f) == 16);
    f.seekg(40);
    CHECK(read<unsigned>(f) == expected.size() * 2);
    for (auto sample : expected) CHECK(read<std::int16_t>(f) == sample);
}

void exercise(const fs::path& dir) {
    Recorder r;
    const float data[] = {-2.f, -1.f, -.5f, 0.f, .5f, 1.f, 2.f, std::numeric_limits<float>::quiet_NaN()};
    const std::vector<std::int16_t> expected{-32768,-32768,-16384,0,16384,32767,32767,0};
    r.push(data, 8);
    r.stop();
    CHECK(!r.active() && !r.frames() && r.lastFile().empty() && r.error().empty());
    CHECK(!fs::exists(dir));
    r.start(dir);
    CHECK(r.active());
    r.push(data, 3);
    r.start(dir);
    r.push(data + 3, 5);
    r.stop();
    r.push(data, 8);
    r.stop();
    CHECK(!r.active() && r.frames() == 8 && r.error().empty());
    const auto first = r.lastFile();
    verify(first, expected);

    // Two live windows share a directory but never a file or a sample ring.
    Recorder sibling;
    r.start(dir);
    sibling.start(dir);
    CHECK(r.active() && sibling.active());
    r.push(data,3);
    sibling.push(data+4,3);
    sibling.stop();
    r.stop();
    CHECK(r.lastFile()!=sibling.lastFile());
    verify(r.lastFile(),{-32768,-32768,-16384});
    verify(sibling.lastFile(),{16384,32767,32767});
    const auto recent=r.lastFile();

    const auto dest = dir / L"副本.WAV";
    CHECK(!Recorder::exportFile(first, first));
    CHECK(!Recorder::exportFile(first, dir / "invalid.txt"));
    CHECK(Recorder::exportFile(first, dest));
    verify(dest, expected);
    r.start(first);
    CHECK(!r.active() && r.error() == "recording_open" && r.lastFile() == recent);
    r.start(dir);
    r.stop();
    CHECK(r.error() == "recording_empty" && r.lastFile() == recent);
    for (const auto& entry : fs::directory_iterator(dir)) CHECK(entry.path().extension() != ".part");

    r.start(dir);
    r.push(data, 3);
    std::vector<float> oversized(100000);
    r.push(oversized.data(), oversized.size());
    CHECK(!r.active() && r.error() == "recording_overflow");
    r.push(data, 8);
    r.stop();
    CHECK(r.frames() == 3 && r.error() == "recording_overflow");
    verify(r.lastFile(), {-32768,-32768,-16384});
    CHECK(!Recorder::exportFile(r.lastFile(), dest));
    verify(dest, expected);

    // Force wraparound without depending on disk write speed.
    r.start(dir);
    std::vector<float> block(51001, .25f);
    r.push(block.data(), block.size());
    for (int i = 0; i < 500 && r.frames() < block.size(); ++i) Sleep(10);
    CHECK(r.frames() == block.size());
    std::fill(block.begin(), block.end(), -.25f);
    r.push(block.data(), block.size());
    r.stop();
    std::vector<std::int16_t> wrapped(block.size(), 8192);
    wrapped.resize(2 * block.size(), -8192);
    CHECK(r.frames() == wrapped.size() && r.error().empty());
    verify(r.lastFile(), wrapped);
    const auto previous = r.lastFile();

    // A new file taking our target name during capture must survive.
    const auto collision = dir / "collision";
    r.start(collision);
    CHECK(r.active());
    const auto partial = fs::directory_iterator(collision)->path();
    CHECK(partial.extension() == ".part");
    auto occupied = partial;
    occupied.replace_extension();
    std::ofstream(occupied) << "keep";
    r.push(data, 8);
    r.stop();
    CHECK(r.error() == "recording_publish" && r.lastFile() == previous);
    CHECK(fs::file_size(occupied) == 4);
    verify(partial, expected);

    // A producer continues through stop/restart. Identical samples within
    // each file and exact lengths check that complete callbacks are drained.
    std::atomic<bool> done{false};
    std::atomic<unsigned> ticks{0};
    std::thread callback([&] {
        std::array<float, 127> samples;
        samples.fill(.5f);
        while (!done.load()) {
            r.push(samples.data(), samples.size());
            ++ticks;
            Sleep(1);
        }
    });
    try {
        for (int i = 0; i < 12; ++i) {
            r.start(dir);
            const auto start = ticks.load();
            for (int n = 0; n < 500 && ticks.load() - start < 3; ++n) Sleep(10);
            CHECK(ticks.load() - start >= 3);
            std::thread other([&] { r.stop(); });
            r.stop();
            other.join();
            CHECK(!r.active() && r.error().empty() && r.frames() && r.frames() % 127 == 0);
            verify(r.lastFile(), std::vector<std::int16_t>(r.frames(), 16384));
        }
    } catch (...) {
        done.store(true);
        callback.join();
        throw;
    }
    done.store(true);
    callback.join();
    verify(first, expected);
    const auto final = dir / "destructor";
    {
        Recorder scoped;
        scoped.start(final);
        scoped.push(data, 8);
    }
    verify(fs::directory_iterator(final)->path(), expected);
}

int main() {
    const auto root = fs::temp_directory_path() /
        ("vc-recorder-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    try {
        CHECK(fs::create_directory(root));
        exercise(root / L"録音");
        fs::remove_all(root);
        std::cout << "Recorder passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
