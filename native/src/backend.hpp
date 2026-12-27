#pragma once

#include <cstddef>
#include <array>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vc {

// Device order matches the Worker's policy masks: content, pitch, decoder.
using HybridRoute=std::array<std::string,3>;
inline constexpr std::array<const char*,3> stageNames{"vec","f0","rvc"};
std::optional<HybridRoute> hybridRoute(const std::string& id);
std::string profileId(const HybridRoute& route, char tier=0);
char profileTier(const std::string& id);
int cudaIndex(const std::string& option);
int ovIndex(const std::string& option);
bool validOption(int stage,const std::string& option);
inline bool validRuntime(const std::string& id) {
    return id=="auto" || id=="rtx" || id=="torch" || id=="ort" || id=="ov";
}

inline bool validWeights(const std::string& id) {
    const auto split=id.find('.');
    if (split==std::string::npos || id.size()>11) return false;
    const auto vec=id.substr(0,split), pitch=id.substr(split+1);
    return (vec=="full" || vec=="v384") && (pitch=="full" || pitch=="w256" || pitch=="core32");
}

struct ModelSlot;
struct Inference {
    std::string profile, policy, defaultProfile;
    bool cuda=false;
    std::vector<std::string> profiles, sharedProfiles, warmProfiles, qualityTiers, liveProfiles;
    std::array<std::vector<std::string>,3> stageOptions;
    std::map<int,std::string> cudaDevices;
    std::vector<int> rtxDevices;
    std::map<int,std::string> openvinoDevices;
    bool stageControls=false, beatrice=false;
    bool runtimeControls=false, autoQuality=false;
    bool tensorRtx=false, liveWindow=false, liveWeights=false;
    std::vector<int> liveSlots;
    std::string runtime, runtimePreference;
    std::vector<std::string> contentWeights, pitchWeights;
    std::string weights, defaultWeights, effectiveWeights;
    bool offersWeights(const std::string& pair) const;
    std::vector<std::string> runtimes, sharedRuntimes, cudaRuntimes;
    std::string followProfile() const { return defaultProfile.empty()?profile:defaultProfile; }
    bool sameExecution(const Inference& other) const {
        return profile==other.profile && autoQuality==other.autoQuality &&
            runtime==other.runtime && runtimePreference==other.runtimePreference && weights==other.weights;
    }
    bool acceptsQuality(const Inference& next) const;
    enum class Block { None, Unknown, Policy, Cuda, Missing, Shared, Runtime };
    Block blocked(const std::string& id,bool shared) const;
    Block selection(const std::string& id,bool shared,const std::string& preference,const ModelSlot* model) const;
};
struct ServerLoad {
    double cpu=-1,gpu=-1,memory=-1,vram=-1;
    int active=-1,capacity=-1;
};

inline bool isBeatriceBackend(const std::string& backend) {
    return backend == "beatrice" || backend == "beatrice-open";
}

inline int minimumChunk(const std::string& backend) {
    if (backend == "beatrice-open") return 30;
    return backend == "legacy" ? 32 : 8;
}

inline bool validChunk(const std::string& backend, int chunk, bool wide=false) {
    if (backend == "hybrid") return wide ? chunk>=15 && chunk<=375 && chunk%15==0 : chunk==45 || chunk==75;
    return chunk >= minimumChunk(backend) && chunk <= 375;
}

struct ModelDescriptor {
    std::string family, format, version, precision;
    std::vector<std::string> backends, parameters, convertTo;
    bool playbackOnly = false; // An unversioned entry can only use its already active runtime.
    bool legacyCatalog = false;

    bool operator==(const ModelDescriptor& other) const;
};

struct ModelSlot {
    int slot = -1, samplingRate = 0;
    std::string name, iconFile, modelFile, indexFile;
    bool f0 = false, isONNX = false;
    std::string description, revision;
    bool metadataEditable = true;
    ModelDescriptor descriptor;
    std::vector<std::string> speakers; // Indexed by the Worker's dstId.

    std::string embedder, overrideEmbedder, activeOverride;
    int channels=0, layer=0;
    bool projection=false, canOverride=false;
    std::vector<std::string> embedders;
    bool hybridRvcV2=false, hybridBeatrice=false;
    int beatriceBlockMs=0;
    std::optional<std::vector<std::string>> runtimes;
    bool beatriceChunk(int n) const {
        return (n==30 || n==60 || n==75) && (!beatriceBlockMs || n*128==beatriceBlockMs*48);
    }

    bool beatrice() const { return descriptor.family == "BeatriceV2"; }
    bool supportsBackend(const std::string& backend) const;
    bool supportsParameter(const std::string& key, const std::string& backend) const;
    bool canConvert(const std::string& precision, const std::string& backend) const;
};

struct Gpu {
    int id;
    std::string name;
};

inline constexpr std::array hybridExtraMs{160,240,320,480,640,1000,1500,2000,2740,3000};
inline constexpr std::array hybridWideExtraMs{160,240,320,480,640,800,1000,1200,1500,1800,2000,2500,2740,
    3000,3500,4000,4500,5000,5500,6000,6500,7000,7500,8000,8500,9000,9500,10000};
inline constexpr std::array hybridFadeMs{10,20,30,40,50,60,70,80,85,90,100};
inline bool validHybridContext(int extra, int fade, bool extended, bool wide=false) {
    if ((!wide && fade==80*48) || (!extended && (extra>640*48 || fade>60*48))) return false;
    for (int f : hybridFadeMs) if (f*48==fade) {
        if (wide) {
            for (int e : hybridWideExtraMs) if (e*48==extra) return true;
        } else {
            for (int e : hybridExtraMs) if (e*48==extra) return true;
        }
    }
    return false;
}

struct Tuning {
    int gpu = -1, tran = 0, chunk = 0; // One chunk unit is 128 mono frames.
    double indexRatio = 0, protect = 0.5;
    std::string f0Detector;
    int extraFrames = -1, crossfadeFrames = -1; // 48 kHz input frames, -1 when unsupported.
    double silentThreshold = 0.00001; // Read-only Worker silence threshold.
    int speaker = 0;
    double rmsMixRate = 0;
    double rmvpeThreshold = .03;
    std::string volumeMode = "rms";
    std::string indexScope = "auto";
    static bool validIndexScope(const std::string& scope) {
        return scope=="auto" || scope=="full" || scope=="recent" || scope=="short";
    }
    static bool validVolumeMode(const std::string& mode) {
        return mode=="rms" || mode=="sqrt" || mode=="off";
    }
};

struct Catalog {
    std::vector<ModelSlot> models;
    // Display only. These entries never participate in selection or library writes.
    std::map<int,std::pair<std::string,std::string>> unavailable;
    std::vector<Gpu> gpus;
    std::vector<std::string> detectors;
    std::vector<int> occupied; // Includes unsupported models that cannot be overwritten.
    std::vector<std::string> rvcFormats{"pth"}; // Hosts predating modelFormats only import PTH.
    std::vector<std::string> beatriceFormats;
    bool coverUpload = true;
    bool canImport(const std::string& format) const;
};

struct ServerAudioDevice {
    int id = -1;
    std::string name;
};

struct ServerDeviceInfo {
    bool available = false, enabled = false, requested = false, active = false, ownsAudio = false;
    std::string state, error;
    std::vector<ServerAudioDevice> inputs, outputs;
    int input = -1, output = -1, monitor = -1, rate = 48000, chunk = 0;
    double inputGain = 1, outputGain = 1, monitorGain = 0;
    int inputRate = 0, outputRate = 0; // Actual pipeline rates. Client PCM requires 48 kHz.
    int epoch = -1; // Increments when the Worker activates a new group of streams.
    bool hostBusy = false; // Host telemetry can lag the Worker's /info.
};

struct ServerInfo {
    std::string instance, device, backend;
    int slot = -1;
    bool ready = false, busy = false, passthrough = false;
    std::size_t blockFrames = 0;
    std::string modelName;
    std::shared_ptr<const Catalog> catalog;
    Tuning tuning;
    int generation = 0;
    bool tuningAvailable = false;
    bool hybridContext = false, hybridLongContext = false, hybridWideWindows = false, hybridRvcV2 = false;
    bool hybridWindow = false;
    bool hybridPredict = false;
    bool hybridMultiBlockFade = false;
    std::string modelInstance; // Optional Worker runtime UUID, changes even on a same-slot reload.
    bool modelManagement = false;
    std::string rvcBackend; // Retained when another family is active.
    std::string beatricePreference; // Empty on Workers predating atomic engine selection.
    std::string backendFor(const ModelSlot& model) const;
    ServerDeviceInfo serverDevice;
    bool binaryPcm = false;
    bool shared = false;
    bool sharedSwitch = false;
    std::string sharedReason, switchState;
    std::optional<int> sharedCapacity, sharedActive;
    std::optional<bool> sessionBusy;
    std::string sessionTransport;
    std::map<std::string, double> sessionMetrics;
    std::optional<int> inferenceFailures;
    // VCC and Official have independent host and inference counters. Hybrid uses one epoch.
    std::string inferenceEpoch;
    std::optional<int> hostFailures;
    std::map<std::string, std::string> stageDevices;
    std::map<std::string, double> stageMs; // Last successful Hybrid block, when available.
    Inference inference;
    ServerLoad load;
    std::string serverVersion, engineVersion, engineId, vccProvider;
    bool remoteHost=false;
    bool liveRoute(const std::string& target,int voice=-1) const;
    bool canSwitchProfile(const std::string& target) const;
    bool canSwitchLive(const std::string& target,const std::optional<Tuning>& window,
                       int voice,const std::string& weights) const;
    bool canSwitchWindow(const Tuning& desired) const;
};

// Negative measurements are unavailable. Queue and processing times are ms.
struct PlaybackMetrics {
    float previousRoundtrip = -1, playbackQueue = -1, monitorQueue = -1, inputDropped = -1;
};

struct ServerMetrics {
    float processing = -1, workerQueue = -1, hostQueue = -1, rtf = -1;
};

// Remote credentials live only for the selected connection, never in client.json.
struct LanTarget {
    std::string address, token;
    bool https=true;
    static constexpr std::size_t maxLine=384;
    bool remote() const { return !address.empty(); }
    bool secure() const { return remote() && https; }
    bool pairedLan() const;
    std::wstring authorization() const;
    static LanTarget parse(std::string line, unsigned short& port);
private:
    void validate(bool legacy=false) const;
};

struct Preparation {
    std::string phase, stage;
    int done=0,total=0;
};

// One synchronous connection per worker. Only begin() resets the stream.
class BackendClient {
public:
    explicit BackendClient(unsigned short port, std::function<bool()> stop = {}, const LanTarget& target = {});
    ~BackendClient();
    BackendClient(const BackendClient&) = delete;
    BackendClient& operator=(const BackendClient&) = delete;

    ServerInfo probe();
    Preparation preparation(const std::string& instance,int generation);
    ServerLoad serverLoad(const std::string& instance,int generation);
    bool predict(const ServerInfo&,const std::string& profile,const std::string& runtime,const Tuning&,
                 const std::string& weights={});
    ServerInfo selectProfile(const ServerInfo& expected,const std::string& profile,const std::string& runtime={},
                             const Tuning* window=nullptr,const std::string& weights={});
    // A desktop preview pins the intended catalog entry across leases.
    ServerInfo acquireShared(std::optional<int> slot = {}, const ServerInfo* preview = nullptr,
                             const std::string& profile = {},const std::string& runtime = {},
                             const std::string& weights = {});
    // Only explicit actions change Worker audio ownership. Re-probe on failure.
    ServerInfo startServerDevice(const ServerInfo& expected, const ServerDeviceInfo& desired);
    ServerInfo stopServerDevice(const ServerInfo& expected);
    // Settings are serial, non-transactional writes. Refresh on any error.
    ServerInfo selectModel(const ServerInfo& expected, int slot, const std::string& engine = {},
                           const std::string& runtime = {}, const std::string& profile = {});
    ServerInfo confirmSharedSwitch(const ServerInfo& previous, const ServerInfo& candidate);
    // An independent HTTP channel borrows the live lease. It cannot reset or
    // release the audio stream. Only the audio worker adopts verified results.
    std::future<ServerInfo> switchProfile(const std::string& target, std::function<bool()> stop,
                                          std::function<void(Preparation)> progress,
                                          std::optional<Tuning> window = {}, int voice=-1, std::string weights={});
    ServerInfo confirmProfile(const std::string& target, const ServerInfo* result,
                              const std::optional<Tuning>& window = {}, int voice=-1, const std::string& weights={});
    ServerInfo applySettings(const ServerInfo& expected, const Tuning& desired);
    ServerInfo importModel(const ServerInfo& expected, int slot, const std::filesystem::path& model,
        const std::filesystem::path& index = {}, const std::string& name = {},
        const std::string& description = {}, const std::filesystem::path& icon = {});
    ServerInfo changeEmbedder(const ServerInfo& expected, const std::string& key);
    ServerInfo editModel(const ServerInfo& expected, int slot, const std::string& name,
        const std::string& description, const std::filesystem::path& icon = {}, bool removeIcon = false);
    ServerInfo moveModel(const ServerInfo& expected, int slot, int target);
    ServerInfo convertModel(const ServerInfo& expected, int slot, int target, const std::string& precision,
        const std::filesystem::path& calibration = {});
    ServerInfo deleteModel(const ServerInfo& expected, int slot);
    // Both destinations must be new. Downloads publish only the weights, exports the entire slot.
    void downloadModel(const ServerInfo& expected, int slot, const std::filesystem::path& newFile);
    void exportModel(const ServerInfo& expected, int slot, const std::filesystem::path& newFolder);
    // Between packets only, while device output is muted. Drop the local
    // audio epoch but retain the same writer lease until begin() or teardown.
    // Acquire the writer and check the prior state before an idle switch.
    // A stale preview must never become the rollback target.
    ServerInfo reservePrevious(const ServerInfo& expected);
    void pauseAudio();
    ServerInfo restoreAudio(const ServerInfo& verified, int attemptedSlot=-1, const std::string& attemptedProfile={});
    void begin();
    bool binaryAudio() const;
    std::vector<float> convert(const float* mono, std::size_t frames,
                              PlaybackMetrics playback = {}, ServerMetrics* server = nullptr);

private:
    ServerInfo probeForWrite(bool reserve);
    ServerInfo modelPreflight(const ServerInfo& expected, int slot, bool vacant = false);
    void saveModel(const ServerInfo& expected, int slot, const std::filesystem::path& path, bool full);
    struct Connection;
    std::unique_ptr<Connection> connection_;
};

} // namespace vc
