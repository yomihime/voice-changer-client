// Link against devices.cpp alone. No real miniaudio implementation or audio hardware.
#ifndef VC_MOCK_DEVICES
#error Build this test with VC_MOCK_DEVICES
#endif
#include "devices.hpp"
#include "engine.hpp"
#include "ma_config.hpp"

#include <windows.h>
#include <powrprof.h>
#include <powerbase.h>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
[[noreturn]] void fail(const char* test, int line) {
    std::cerr << "devices_test.cpp line " << line << ": " << test << '\n';
    std::exit(1);
}
#define CHECK(test) do { if (!(test)) fail(#test, __LINE__); } while (false)

template<class F>
void rejects(F operation, const std::string& reason) {
    try {
        operation();
    } catch (const std::runtime_error& error) {
        if (std::string(error.what()).find(reason) != std::string::npos) return;
        throw;
    }
    throw std::runtime_error("Expected failure: " + reason);
}

ma_device_info info(const wchar_t* id, const char* name, bool isDefault) {
    ma_device_info result{};
    wcscpy_s(result.id.wasapi, id);
    strcpy_s(result.name, name);
    result.isDefault = isDefault;
    return result;
}

ma_device_info inputs[]{info(L"mic", "マイク", true)};
ma_device_info outputs[]{info(L"speaker", "USB", false), info(L"仮想", "USB", true)};
ma_uint32 outputCount = 2;
std::vector<ma_device*> live;
ULONGLONG tick = 1000;
int contexts = 0, captured = 0;
int detached = 0;
DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS power{};
bool wrongId = false, failStart = false, failOpen = false, badMonitor = false;

void event(ma_device* device, ma_device_notification_type type) {
    ma_device_notification notification{};
    notification.pDevice = device;
    notification.type = type;
    device->onNotification(&notification);
}

void checkOutput(ma_device* device, float expected) {
    float samples[3] = {-1.f, -1.f, -1.f};
    device->onData(device, samples, nullptr, 3);
    for (auto value : samples) CHECK(value == expected);
}

void sendInput() {
    const float samples[2] = {0.25f, 0.75f};
    live.at(0)->onData(live.at(0), nullptr, samples, 2);
}
} // namespace

namespace vc {
ULONGLONG deviceTick() noexcept { return tick; }
struct AudioEngine::State {};
AudioEngine::AudioEngine(std::size_t, bool, bool) {}
AudioEngine::~AudioEngine() = default;
void AudioEngine::capture(const float* samples, std::size_t frames) noexcept {
    if (frames == 2 && samples[1] == 0.75f) ++captured;
}
void AudioEngine::render(bool monitor, float* samples, std::size_t frames) noexcept {
    std::fill_n(samples, frames, monitor ? 0.25f : 0.5f);
}
void AudioEngine::detachMonitor() noexcept { ++detached; }
} // namespace vc

DWORD WINAPI PowerRegisterSuspendResumeNotification(DWORD flags, HANDLE recipient, PHPOWERNOTIFY handle) {
    CHECK(flags == DEVICE_NOTIFY_CALLBACK && !power.Callback);
    power = *static_cast<DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS*>(recipient);
    *handle = &power;
    return ERROR_SUCCESS;
}
DWORD WINAPI PowerUnregisterSuspendResumeNotification(HPOWERNOTIFY handle) {
    CHECK(handle == &power && power.Callback);
    power = {};
    return ERROR_SUCCESS;
}

ma_result ma_context_init(const ma_backend* backends, ma_uint32 count, const ma_context_config*, ma_context*) {
    CHECK(count == 1 && backends[0] == ma_backend_wasapi);
    ++contexts;
    return MA_SUCCESS;
}
ma_result ma_context_uninit(ma_context*) {
    CHECK(live.empty());
    --contexts;
    return MA_SUCCESS;
}
ma_result ma_context_get_devices(ma_context*, ma_device_info** output, ma_uint32* nOutput,
                                 ma_device_info** input, ma_uint32* nInput) {
    *output = outputs;
    *nOutput = outputCount;
    *input = inputs;
    *nInput = 1;
    return MA_SUCCESS;
}
ma_device_config ma_device_config_init(ma_device_type type) {
    ma_device_config config{};
    config.deviceType = type;
    return config;
}
ma_result ma_device_init(ma_context*, const ma_device_config* config, ma_device* device) {
    CHECK(config->sampleRate == 48000 && config->wasapi.noAutoStreamRouting);
    CHECK(config->wasapi.noAutoConvertSRC && config->noFixedSizedCallback);
    const auto bind = [&](const auto& requested, auto& stream, ma_uint32 rate) {
        CHECK(requested.pDeviceID && requested.shareMode == ma_share_mode_shared);
        CHECK(requested.channels == 1 && requested.format == ma_format_f32);
        stream.id = *requested.pDeviceID;
        stream.internalSampleRate = rate;
        stream.internalChannels = 2;
        stream.internalFormat = ma_format_f32;
        stream.internalPeriodSizeInFrames = rate / 100;
    };
    device->type = config->deviceType;
    if (config->deviceType == ma_device_type_capture) {
        bind(config->capture, device->capture, 44100);
        device->wasapi.actualBufferSizeInFramesCapture = 882;
    } else {
        CHECK(config->deviceType == ma_device_type_playback);
        if (failOpen) return MA_ERROR;
        bind(config->playback, device->playback, 48000);
        if (badMonitor && live.size() == 2) device->playback.id = outputs[1].id;
        device->wasapi.actualBufferSizeInFramesPlayback = 960;
        if (wrongId) device->playback.id = outputs[0].id;
    }
    device->pUserData = config->pUserData;
    device->onData = config->dataCallback;
    device->onNotification = config->notificationCallback;
    live.push_back(device);
    return MA_SUCCESS;
}
ma_result ma_device_start(ma_device* device) {
    if (device->type == ma_device_type_playback) {
        checkOutput(device, 0.f); // Even during a partial startup.
        if (failStart) return MA_ERROR;
    }
    event(device, ma_device_notification_type_started);
    return MA_SUCCESS;
}
ma_bool32 ma_device_is_started(const ma_device*) { return MA_TRUE; }
void ma_device_uninit(ma_device* device) {
    auto it = std::find(live.begin(), live.end(), device);
    CHECK(it != live.end());
    if (device->type == ma_device_type_playback) checkOutput(device, 0.f);
    event(device, ma_device_notification_type_stopped);
    live.erase(it);
}
const char* ma_result_description(ma_result) { return "mock failure"; }
const char* ma_get_format_name(ma_format) { return "f32"; }

static void run() {
    vc::AudioEngine engine(480, true);
    vc::Devices devices;
    auto endpoints = devices.list();
    CHECK(endpoints.size() == 3 && endpoints[0].capture && endpoints[0].name == "マイク");
    CHECK(!endpoints[2].capture && endpoints[2].id == "仮想");
    auto start = [&] { devices.start(engine, "mic", "仮想", "speaker"); };
    auto poll = [&] { devices.poll(); };

    rejects([&] { devices.start(engine, "mic", "mic", ""); }, "output unavailable");
    rejects([&] { devices.start(engine, "mic", "仮想", "仮想"); }, "same endpoint");
    rejects([&] { devices.start(engine, "mic", "default", "仮想"); }, "same endpoint");
    rejects([&] { devices.start(engine, "mic", "仮想", "default"); }, "same endpoint");
    CHECK(live.empty());
    failOpen = true;
    rejects(start, "Opening output");
    failOpen = false;
    CHECK(live.empty());
    wrongId = true;
    rejects(start, "Unexpected WASAPI");
    wrongId = false;
    CHECK(live.empty());
    failStart = true;
    rejects(start, "Starting output");
    failStart = false;
    CHECK(live.empty());

    start();
    CHECK(live.size() == 3);
    CHECK(devices.describe().find("44100 Hz 2 ch period=441 frames buffer=882") != std::string::npos);
    CHECK(devices.describe().find("48000 Hz 2 ch period=480 frames buffer=960") != std::string::npos);
    sendInput();
    CHECK(captured == 1);
    checkOutput(live[1], 0.5f);
    checkOutput(live[2], 0.25f);
    outputs[0].isDefault = true;
    outputs[1].isDefault = false;
    tick += 501;
    poll(); // Fixed selection is unaffected.
    CHECK(std::wstring(live[1]->playback.id.wasapi) == L"仮想");
    outputCount = 1;
    tick += 501;
    rejects(poll, "output unavailable");
    checkOutput(live[2], 0.f);
    devices.stop();
    devices.stop();
    CHECK(live.empty() && devices.describe().empty());
    rejects(start, "output unavailable");
    CHECK(live.empty());

    outputCount = 2;
    devices.start(engine, "default", "default", "");
    CHECK(live.size() == 2 && std::wstring(live[1]->playback.id.wasapi) == L"speaker");
    outputs[0].isDefault = false;
    outputs[1].isDefault = true;
    tick += 501;
    rejects(poll, "Default output changed");
    checkOutput(live[1], 0.f);
    devices.stop();

    for (auto type : {ma_device_notification_type_stopped, ma_device_notification_type_rerouted,
                      ma_device_notification_type_interruption_began}) {
        start();
        event(live[1], type);
        event(live[1], ma_device_notification_type_started);
        sendInput();
        CHECK(captured == 1);
        checkOutput(live[1], 0.f);
        checkOutput(live[2], 0.f);
        rejects(poll, "output interrupted");
        devices.stop();
    }
    start();
    tick += 2001;
    checkOutput(live[1], 0.f); // A resumed callback precedes the next management poll.
    rejects(poll, "interrupted");
    devices.stop();
    start();
    tick += 2001;
    rejects(poll, "stalled");
    checkOutput(live[1], 0.f);
    devices.stop();

    // The optional monitor may fail, restart prematurely or disappear.
    // Keep the same main handles through delayed retries and failed opens.
    start();
    auto* mic = live[0];
    auto* main = live[1];
    auto advanceMain = [&](unsigned ms) {
        tick += ms;
        auto before = captured;
        sendInput();
        CHECK(captured == before + 1);
        CHECK(live[0] == mic && live[1] == main);
        checkOutput(main, 0.5f);
    };
    event(live[2], ma_device_notification_type_stopped);
    event(live[2], ma_device_notification_type_started);
    checkOutput(live[2], 0.f);
    checkOutput(main, 0.5f);
    CHECK(devices.poll() && live.size() == 2 && detached == 1);
    // A replacement with the same friendly name is never a fallback.
    outputs[0] = info(L"other", "USB", false);
    advanceMain(1001);
    CHECK(devices.poll() && live.size() == 2);
    outputs[0] = info(L"speaker", "USB", false);
    failOpen = true;
    advanceMain(501);
    CHECK(devices.poll() && live.size() == 2);
    failOpen = false;
    failStart = true;
    advanceMain(1001);
    CHECK(devices.poll() && live.size() == 2);
    failStart = false;
    advanceMain(1001);
    CHECK(!devices.poll() && live.size() == 3);
    CHECK(std::wstring(live[2]->playback.id.wasapi) == L"speaker");
    checkOutput(live[2], 0.25f);
    advanceMain(1001);
    CHECK(!devices.poll());
    advanceMain(1001);
    CHECK(devices.poll() && live.size() == 2); // monitor-only stall
    advanceMain(1001);
    CHECK(!devices.poll() && live.size() == 3);
    event(live[0], ma_device_notification_type_interruption_began);
    event(live[2], ma_device_notification_type_rerouted);
    checkOutput(main, 0.f);
    checkOutput(live[2], 0.f);
    rejects(poll, "input interrupted");
    devices.stop();

    badMonitor = true;
    start();
    CHECK(devices.poll() && live.size() == 2);
    CHECK(devices.describe().find("monitor speaker") == std::string::npos);
    badMonitor = false;
    advanceMain(1001);
    CHECK(!devices.poll() && live.size() == 3);
    CHECK(devices.describe().find("monitor speaker") != std::string::npos);
    devices.stop();

    outputs[0].isDefault = true;
    outputs[1].isDefault = false;
    devices.start(engine, "mic", "仮想", "default");
    outputs[0].isDefault = false;
    outputs[1].isDefault = true;
    advanceMain(501);
    CHECK(devices.poll() && live.size() == 2);
    advanceMain(1001);
    CHECK(devices.poll() && live.size() == 2);
    outputs[0].isDefault = true;
    outputs[1].isDefault = false;
    advanceMain(501);
    CHECK(!devices.poll() && live.size() == 3);
    devices.stop();

    // Even a short suspend/resume (well below the callback watchdog)
    // stops both outputs and capture before the next management poll.
    for (ULONG reason : {PBT_APMSUSPEND, PBT_APMRESUMEAUTOMATIC, PBT_APMRESUMESUSPEND}) {
        vc::Devices watching(true);
        watching.start(engine, "mic", "仮想", "speaker");
        power.Callback(power.Context, reason, nullptr);
        const auto before = captured;
        sendInput();
        CHECK(before == captured);
        checkOutput(live[1], 0.f);
        checkOutput(live[2], 0.f);
        rejects([&]{watching.poll();}, "System suspended");
    }
    CHECK(!power.Callback && live.empty());
    vc::Devices warming(true);
    power.Callback(power.Context, PBT_APMSUSPEND, nullptr);
    rejects([&]{warming.start(engine, "mic", "仮想", "speaker");}, "System suspended");
    CHECK(live.empty());
}

int main() {
    try {
        run();
        CHECK(contexts == 0 && live.empty());
        std::cout << "Mock WASAPI lifecycle passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
