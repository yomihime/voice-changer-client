#pragma once
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace vc {
struct AfxSettings {
    bool enabled = false, dereverb = false;
    enum class Route { Input, Output, Both };
    int rate = 16000, strength = 75, gpu = -1;
    Route route = Route::Input;
    enum class Mode { Standard, Soft, Strong };
    Mode mode = Mode::Standard;
    int inputRate() const { return mode==Mode::Soft ? 16000 : rate; }
    bool useDereverb() const { return mode!=Mode::Soft && dereverb; }
    int mixPercent(int live) const { return mode==Mode::Standard ? live : 100; }
};
void validateAfx(const AfxSettings&);
bool afxInstalled(const AfxSettings&);
struct AfxDevice {
    std::string name;
    int major=0, minor=0;
};
std::vector<AfxDevice> afxDevices();
// Empty for an unknown or ambiguous device. The UI always offers manual selection.
std::wstring afxInstaller(const std::vector<AfxDevice>& devices, int gpu);

// Streaming mono 48 kHz. Never called from the WASAPI callback.
class AfxProcessor {
    struct State;
    std::unique_ptr<State> state_;
public:
    explicit AfxProcessor(const AfxSettings&);
    ~AfxProcessor();
    void flush();
    void process(float*, std::size_t, int strength);
    double delayMs() const;
};
}
