#pragma once
#include "backend.hpp"
#include "afx.hpp"
#include "devices.hpp"
#include "engine.hpp"
#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace vc {
struct LiveCommand {
    int slot = -1;
    std::string backend;
    std::optional<Tuning> tuning;
    std::optional<bool> passthrough;
    std::string profile; // Nonempty requests an atomic handover in the existing stream.
    std::string weights;
};

struct Options {
    unsigned short port = 18888;
    LanTarget target;
    std::filesystem::path source, destination;
    std::string input, output, monitor;
    float inGain = 1, outGain = 1, monitorGain = 0.25f;
    bool dry = false;
    bool shared = false; // The Host arbitrates admission.
    std::optional<int> sharedSlot; // Omit to use the Host's current slot.
    std::optional<ServerInfo> sharedPreview;
    std::string profile; // Empty follows the current Worker. Chosen before the first reset.
    std::string runtime;
    std::string weights; // Hybrid RVC only. Never written to the server model or profile.
    int seconds = 0;
    bool autoClear = true;
    int bufferLimitMs = 600;
    // Optional desktop preset or per-file CLI tuning, applied before warm-up.
    std::function<Tuning(const ServerInfo&)> recallWindow;
    std::function<ServerInfo(BackendClient&,const ServerInfo&)> restore;
    Processing processing;
    Effects effects;
    AfxSettings afx;
    std::function<int()> liveAfxStrength;
    // Called on the inference and device-management threads respectively.
    std::function<std::optional<LiveCommand>()> nextCommand;
    std::function<void(float&,float&,float&)> liveGains;
    // Main render thread only, including silence. Must not block or throw.
    std::function<void(const float*,std::size_t)> recordOutput;
};
struct Progress {
    struct Test {
        double median=0, p95=0, maximum=0;
        int late=0;
        bool complete=false;
    } test;
    ServerInfo host;
    std::string phase, devices;
    EngineStats engine{};
    std::uint64_t blocks = 0, inputFrames = 0, outputFrames = 0;
    double lastMs = 0, peak = 0;
    std::uint64_t totalFrames = 0;
    std::uint64_t resets = 0, resetDiscarded = 0;
    bool inFlight = false;
    double rtf = 0; // Round trip divided by captured block duration.
    double linkRtf = -1; // Last completed block, never includes a pending request.
    ServerMetrics server;
    std::string transport;
    std::uint64_t autoResets = 0;
    bool overloaded = false;
    bool monitorOffline = false;
    int bufferLimitMs = 0;
    ProcessingStats dsp;
    double afxDelayMs = 0, afxBlockMs = 0;
    bool passthrough = false; // Local main output only. Host passThrough is always forbidden.
    std::uint64_t commandCount = 0;
    std::string commandError;
    Preparation profileStep;
    std::string profileResult; // ok, failed (previous tier confirmed), or unconfirmed
};
using Notify = std::function<void(const Progress&)>;
using Stop = std::function<bool()>;
// Under the writer lock, verify a switch from an already loaded idle model.
// Returns the restored configuration and commandError on successful recovery.
Progress switchIdle(BackendClient&,const Stop&,const Options&,const ServerInfo& previous,
                    int slot,const std::string& backend);
void convertFile(const Options&, const Stop&, const Notify&);
void benchmark(const Options&, const Stop&, const Notify&);
// Supplying control enables live reset and additional queue snapshots while
// a conversion is in progress. Callbacks are serialized.
void stream(const Options&, const Stop&, const Notify&, StreamControl* control = nullptr);
void withWriter(unsigned short port, const std::function<void()>& fn);
} // namespace vc
