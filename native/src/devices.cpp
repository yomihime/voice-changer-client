#include "devices.hpp"
#include "engine.hpp"

#ifndef VC_MOCK_DEVICES
#define MINIAUDIO_IMPLEMENTATION
#endif
#include "ma_config.hpp"

#include <windows.h>
#include <powrprof.h>
#include <powerbase.h>
#include <algorithm>
#include <atomic>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace vc {
#ifdef VC_MOCK_DEVICES
ULONGLONG deviceTick() noexcept;
#else
static ULONGLONG deviceTick() noexcept { return GetTickCount64(); }
#endif

namespace {

void check(ma_result result, const std::string& action) {
    if (result != MA_SUCCESS)
        throw std::runtime_error(action + ": " + ma_result_description(result));
}

std::string endpointId(const ma_device_id& id) {
    char utf8[sizeof(id.wasapi) * 2];
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, id.wasapi, -1,
                                         utf8, sizeof(utf8), nullptr, nullptr);
    if (size <= 1) throw std::runtime_error("Invalid WASAPI endpoint ID");
    return {utf8, static_cast<std::size_t>(size - 1)};
}

struct Entry {
    Endpoint endpoint;
    ma_device_id native;
    bool isDefault;
};

std::vector<Entry> enumerate(ma_context& context) {
    ma_device_info *outputs, *inputs;
    ma_uint32 outputCount, inputCount;
    check(ma_context_get_devices(&context, &outputs, &outputCount, &inputs, &inputCount),
          "Enumerating WASAPI devices");
    std::vector<Entry> entries;
    const auto add = [&](ma_device_info* infos, ma_uint32 count, bool capture) {
        for (ma_uint32 i = 0; i < count; ++i) {
            const auto& info = infos[i];
            entries.push_back({{endpointId(info.id), info.name, capture}, info.id,
                               info.isDefault != 0});
        }
    };
    add(inputs, inputCount, true);
    add(outputs, outputCount, false);
    return entries;
}

template <class Format>
void describeFormat(std::ostream& out, const Format& format, ma_uint32 buffer) {
    out << " " << ma_get_format_name(format.internalFormat)
        << " " << format.internalSampleRate << " Hz " << format.internalChannels << " ch"
        << " period=" << format.internalPeriodSizeInFrames << " frames"
        << " buffer=" << buffer << " frames";
}

} // namespace

struct Devices::State {
    ma_context context{};
    AudioEngine* engine = nullptr;
    enum class Role { input, output, monitor };
    struct Route {
        State& owner;
        Role role;
        const char* label;
        ma_device device{};
        bool open = false;
        std::string requested, resolved;
        std::atomic<ULONGLONG> lastCallback{0};

        const Entry* find(const std::vector<Entry>& entries) const {
            for (const auto& entry : entries) {
                if (entry.endpoint.capture != (role == Role::input)) continue;
                if (requested == "default" ? entry.isDefault : entry.endpoint.id == requested)
                    return &entry;
            }
            return nullptr;
        }
        const Entry& select(const std::vector<Entry>& entries) const {
            if (const auto* entry = find(entries)) return *entry;
            throw std::runtime_error(std::string(label) + " unavailable: " + requested);
        }
        void interrupt() noexcept {
            if (role == Role::monitor) owner.monitorFault.store(true);
            else owner.fault.store(this);
        }
        bool audible() const noexcept {
            return owner.active.load() && !owner.powerChanged.load() && !owner.fault.load() &&
                (role != Role::monitor || (owner.monitorReady.load() && !owner.monitorFault.load()));
        }
    };
    Route routes[3]{{*this, Role::input, "input"}, {*this, Role::output, "output"},
                    {*this, Role::monitor, "monitor"}};
    std::atomic<bool> active{false};
    std::atomic<Route*> fault{nullptr};
    std::atomic<bool> monitorReady{false}, monitorFault{false}, powerChanged{false};
    HPOWERNOTIFY powerRegistration = nullptr;
    ULONGLONG nextScan = 0, retryMonitor = 0;
    std::string description, monitorDescription;
    static constexpr ULONGLONG timeoutMs = 2000;

    static ULONG CALLBACK powerEvent(void* context, ULONG type, void*) noexcept {
        if (type == PBT_APMSUSPEND || type == PBT_APMRESUMEAUTOMATIC ||
            type == PBT_APMRESUMESUSPEND || type == PBT_APMRESUMECRITICAL)
            static_cast<State*>(context)->powerChanged.store(true);
        return ERROR_SUCCESS;
    }
    void checkPower() const {
        if (powerChanged.load())
            throw std::runtime_error("System suspended. Check devices and restart the session.");
    }
    explicit State(bool watchPower) {
        const ma_backend backend = ma_backend_wasapi;
        check(ma_context_init(&backend, 1, nullptr, &context), "WASAPI initialization");
        if (watchPower) {
            DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS subscription{powerEvent, this};
            if (PowerRegisterSuspendResumeNotification(DEVICE_NOTIFY_CALLBACK, &subscription,
                                                       &powerRegistration) != ERROR_SUCCESS) {
                ma_context_uninit(&context);
                throw std::runtime_error("Cannot monitor system power state");
            }
        }
    }
    ~State() {
        if (powerRegistration) PowerUnregisterSuspendResumeNotification(powerRegistration);
        ma_context_uninit(&context);
    }

    // Keep a fault latched even if WASAPI restarts a detached endpoint.
    static void notify(const ma_device_notification* event) noexcept {
        if (event->type == ma_device_notification_type_stopped ||
            event->type == ma_device_notification_type_rerouted ||
            event->type == ma_device_notification_type_interruption_began) {
            auto* route = static_cast<Route*>(event->pDevice->pUserData);
            route->interrupt();
        }
    }

    static void data(ma_device* device, void* output, const void* input, ma_uint32 frames) noexcept {
        auto& route = *static_cast<Route*>(device->pUserData);
        auto& state = route.owner;
        if (route.audible()) {
            const auto now = deviceTick();
            if (now - route.lastCallback.exchange(now) > timeoutMs) {
                route.interrupt();
            } else if (route.role == Role::input) {
                if (input) state.engine->capture(static_cast<const float*>(input), frames);
                return;
            } else {
                state.engine->render(route.role == Role::monitor, static_cast<float*>(output), frames);
                if (route.audible()) return;
            }
        }
        if (output) std::fill_n(static_cast<float*>(output), frames, 0.0f);
    }

    void open(Route& route, const Entry& entry, std::ostream& out) {
        const bool capture = entry.endpoint.capture;
        auto config = ma_device_config_init(capture ? ma_device_type_capture : ma_device_type_playback);
        config.sampleRate = 48000;
        config.noFixedSizedCallback = MA_TRUE;
        config.wasapi.noAutoStreamRouting = MA_TRUE;
        config.wasapi.noAutoConvertSRC = MA_TRUE; // Convert the shared mix rate in miniaudio.
        config.wasapi.noHardwareOffloading = MA_TRUE;
        config.capture.format = config.playback.format = ma_format_f32;
        config.capture.channels = config.playback.channels = 1;
        config.capture.shareMode = config.playback.shareMode = ma_share_mode_shared;
        // Pin even a default selection. Never follow a system reroute.
        if (capture) config.capture.pDeviceID = &entry.native;
        else config.playback.pDeviceID = &entry.native;
        config.pUserData = &route;
        config.dataCallback = data;
        config.notificationCallback = notify;
        auto& device = route.device;
        route.resolved = entry.endpoint.id;
        const std::string label = std::string(route.label) + " " + route.resolved;
        const auto action = "Opening " + label;
        check(ma_device_init(&context, &config, &device), action);
        route.open = true;
        if (endpointId(capture ? device.capture.id : device.playback.id) != route.resolved)
            throw std::runtime_error("Unexpected WASAPI endpoint for " + label);
        out << "\n" << label << " (" << entry.endpoint.name << ")";
        if (route.requested == "default") out << " [default]";
        if (capture)
            describeFormat(out, device.capture, device.wasapi.actualBufferSizeInFramesCapture);
        else
            describeFormat(out, device.playback, device.wasapi.actualBufferSizeInFramesPlayback);
    }

    void detachMonitor() noexcept {
        auto& route = routes[2];
        monitorReady.store(false);
        if (route.open) {
            ma_device_uninit(&route.device);
            route.open = false;
        }
        engine->detachMonitor();
        monitorDescription.clear();
        retryMonitor = deviceTick() + 1000;
    }

    void checkMonitor(const std::vector<Entry>& entries) {
        auto& route = routes[2];
        if (route.requested.empty()) return;
        const auto* entry = route.find(entries);
        // Even "default" is pinned to its original ID for the entire session.
        if (!entry || entry->endpoint.id != route.resolved) {
            if (route.open || !retryMonitor) detachMonitor();
            return;
        }
        if (route.open || deviceTick() < retryMonitor || fault.load() || powerChanged.load()) return;
        try {
            monitorFault.store(false);
            std::ostringstream format;
            open(route, *entry, format);
            check(ma_device_start(&route.device), "Starting monitor");
            if (monitorFault.load() || !ma_device_is_started(&route.device))
                throw std::runtime_error("Monitor interrupted during restart");
            monitorDescription = format.str();
            route.lastCallback.store(deviceTick());
            monitorReady.store(true);
        } catch (const std::runtime_error&) {
            detachMonitor(); // A transient driver failure must not close the main output.
        }
    }
};

Devices::Devices(bool watchPower) : state_(std::make_unique<State>(watchPower)) {}
Devices::~Devices() { stop(); }

std::vector<Endpoint> Devices::list() {
    std::vector<Endpoint> endpoints;
    for (auto& entry : enumerate(state_->context)) endpoints.push_back(std::move(entry.endpoint));
    return endpoints;
}

void Devices::start(AudioEngine& engine, const std::string& input, const std::string& output,
                    const std::string& monitor) {
    auto& s = *state_;
    if (s.engine) throw std::logic_error("Device session already open");
    s.routes[0].requested = input;
    s.routes[1].requested = output;
    s.routes[2].requested = monitor;
    s.engine = &engine;
    try {
        s.checkPower();
        const auto entries = enumerate(s.context);
        const auto& source = s.routes[0].select(entries);
        const auto& target = s.routes[1].select(entries);
        const auto* headphones = monitor.empty() ? nullptr : &s.routes[2].select(entries);
        if (headphones && headphones->endpoint.id == target.endpoint.id)
            throw std::runtime_error("Output and monitor refer to the same endpoint: " + target.endpoint.id);

        std::ostringstream out;
        out << "WASAPI shared";
        s.open(s.routes[0], source, out);
        s.open(s.routes[1], target, out);
        if (headphones) s.routes[2].resolved = headphones->endpoint.id;
        s.retryMonitor = 0;
        s.description = out.str();
        for (auto& route : s.routes) {
            s.checkPower();
            if (route.open) check(ma_device_start(&route.device), std::string("Starting ") + route.label);
        }
        // Attach the optional sink in poll(), after pinning both required
        // endpoints. A failed driver open can be retried independently.
        for (auto& route : s.routes) route.lastCallback.store(deviceTick());
        s.nextScan = 0;
        poll();
        s.active.store(true);
    } catch (...) {
        stop();
        throw;
    }
}

bool Devices::poll() {
    auto& s = *state_;
    if (!s.engine) return false;
    try {
        s.checkPower();
        if (auto* route = s.fault.load())
            throw std::runtime_error(std::string(route->label) + " interrupted: " + route->resolved);
        for (auto& route : s.routes) {
            if (!route.open) continue;
            const auto last = route.lastCallback.load();
            if (!ma_device_is_started(&route.device) || deviceTick() - last > State::timeoutMs ||
                (route.role == State::Role::monitor && s.monitorFault.load())) {
                if (route.role == State::Role::monitor) {
                    s.detachMonitor();
                    continue;
                }
                throw std::runtime_error(std::string(route.label) + " stalled: " + route.resolved);
            }
        }
        if (deviceTick() >= s.nextScan) {
            const auto entries = enumerate(s.context);
            for (const auto& route : s.routes) {
                if (route.role != State::Role::monitor && route.select(entries).endpoint.id != route.resolved)
                    throw std::runtime_error(std::string("Default ") + route.label + " changed");
            }
            s.checkMonitor(entries);
            s.nextScan = deviceTick() + 500;
        }
        s.checkPower();
        return !s.routes[2].requested.empty() && !s.monitorReady.load();
    } catch (...) {
        s.active.store(false);
        throw;
    }
}

std::string Devices::describe() const { return state_->description + state_->monitorDescription; }

void Devices::stop() noexcept {
    auto& s = *state_;
    s.active.store(false);
    for (auto& route : s.routes) {
        if (route.open) ma_device_uninit(&route.device);
        route.open = false;
    }
    s.engine = nullptr;
    s.fault.store(nullptr);
    s.monitorReady.store(false);
    s.monitorFault.store(false);
    s.description.clear();
    s.monitorDescription.clear();
}

} // namespace vc
