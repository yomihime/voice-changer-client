// Real HTTP + AudioEngine. No physical device backend in this target.
#define MINIAUDIO_IMPLEMENTATION
#include "ma_config.hpp"
#include "session.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <cmath>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using Clock = std::chrono::steady_clock;
std::vector<float> audio;
struct Sink {
    double energy = 0;
    std::uint64_t count = 0;
    double peak = 0;
    double mutedPeak = 0, resumedPeak = 0;
    std::uint64_t mutedFrames = 0;
    std::array<double,9> stages{};
};
Sink mainSink, monitorSink, recording;
vc::StreamControl control;
std::atomic<bool> resumed{false};
std::atomic<unsigned> stage{0};
constexpr std::size_t quantum = 480;
bool traceEnvelopes = false;
std::array<std::vector<std::array<double,2>>,3> envelopes;

struct LiveTest {
    int slot = -1;
    std::string backend, second, profile;
    struct Window {std::string tier; int chunk, extra, fade; int voice=-1; std::string weights;};
    std::vector<Window> windows;
    std::uint64_t completedAt=0;
    std::vector<vc::LiveCommand> script;
    std::mutex mutex;
    std::optional<vc::LiveCommand> pending;
    std::uint64_t issued = 0;
    std::atomic<bool> done{false};
    bool preset = false, interrupt = false;

    void configure(vc::Options& cfg) {
        cfg.nextCommand = [&]{
            std::lock_guard lock(mutex);
            if (pending && pending->profile.empty()) ++stage;
            return std::exchange(pending, std::nullopt);
        };
        cfg.liveGains = [](float& input, float& main, float& monitor) {
            if (stage.load()) input = main = monitor = .5f;
        };
        if (preset) cfg.restore = [](vc::BackendClient& client, const vc::ServerInfo& h) {
            if (!vc::isBeatriceBackend(h.backend)) return h;
            auto t = h.tuning;
            t.tran = 5;
            t.speaker = 1;
            return client.applySettings(h, t);
        };
    }

    void observe(const vc::Progress& p) {
        if (!profile.empty() && p.phase=="running") {
            if (issued != p.commandCount) return;
            if (issued && !completedAt) completedAt=p.blocks;
            if (p.blocks < completedAt+(issued?4:3)) return;
            if (issued>=std::max<std::size_t>(windows.size(),1)) { done=true; return; }
            std::lock_guard lock(mutex);
            auto& cmd=pending.emplace();
            cmd.profile=profile;
            if (!windows.empty()) {
                const auto& next=windows.at(issued);
                cmd.profile=next.tier;
                cmd.slot=next.voice;
                cmd.weights=next.weights;
                auto t=p.host.tuning;
                t.chunk=next.chunk;
                t.extraFrames=next.extra*48;
                t.crossfadeFrames=next.fade*48;
                if (t.chunk!=p.host.tuning.chunk || t.extraFrames!=p.host.tuning.extraFrames ||
                    t.crossfadeFrames!=p.host.tuning.crossfadeFrames) cmd.tuning=t;
            }
            completedAt=0;
            ++issued;
            return;
        }
        if (slot < 0 || p.phase != "running") return;
        if (script.empty()) {
            const auto& h = p.host;
            if (!h.tuningAvailable) throw std::runtime_error("Live fixture needs editable settings");
            auto tune = h.tuning;
            if (!h.shared) tune.chunk = tune.chunk == 75 ? (h.backend == "hybrid" ? 45 : 60) : 75;
            for (const auto& model : h.catalog->models)
                if (model.slot == h.slot && model.supportsParameter("pitch", h.backend))
                    tune.tran += tune.tran < 24 ? 1 : -1;
            script.push_back({-1, {}, tune});
            if (!h.shared)
                for (bool pass : {true, false, true}) script.push_back({-1, {}, {}, pass});
            script.push_back({slot, backend});
            if (!second.empty()) script.push_back({slot, second});
            script.push_back({h.slot, vc::isBeatriceBackend(h.backend) ? h.backend : ""});
            script.push_back({-1, {}, h.tuning});
        }
        const bool midRequest = interrupt && issued == 4 && p.blocks == 14 && p.inFlight;
        if (p.commandCount != issued || (!midRequest && (p.inFlight || p.blocks < 3*(issued+1)))) return;
        if (issued == script.size()) {
            done = true;
            return;
        }
        std::lock_guard lock(mutex);
        pending = script[issued++];
        control.requestReset();
    }
};

void load(const wchar_t* file) {
    auto cfg = ma_decoder_config_init(ma_format_f32, 1, 48000);
    cfg.encodingFormat = ma_encoding_format_wav;
    ma_decoder decoder{};
    if (ma_decoder_init_file_w(file, &cfg, &decoder) != MA_SUCCESS) throw std::runtime_error("Decode failed");
    audio.resize(48000*60);
    ma_uint64 n = 0;
    ma_decoder_read_pcm_frames(&decoder, audio.data(), audio.size(), &n);
    ma_decoder_uninit(&decoder);
    if (!n) throw std::runtime_error("No frames");
    audio.resize(static_cast<std::size_t>(n));
}
}

namespace vc {
struct Devices::State {
    std::atomic<bool> quit{false};
    std::array<std::thread,3> threads;
};
Devices::Devices(bool) : state_(std::make_unique<State>()) {}
Devices::~Devices() {stop();}
void Devices::start(AudioEngine& engine, const std::string&, const std::string&, const std::string&) {
    const auto start = Clock::now();
    for (unsigned i=0; i<3; ++i) {
        state_->threads[i] = std::thread([this,start,i,&engine]{
            std::array<float,quantum> block{};
            const auto period = std::chrono::nanoseconds(10000000+(i==1?2200:i==2?-1600:0));
            auto next=start;
            std::size_t cursor=0;
            while (!state_->quit.load()) {
                if (i==0) {
                    for (auto& sample : block) sample=audio[cursor++%audio.size()];
                    engine.capture(block.data(),block.size());
                } else {
                    const bool postReset = resumed.load();
                    const bool muted = control.pending();
                    const auto index = stage.load();
                    engine.render(i==2,block.data(),block.size());
                    const bool duringReset = muted && control.pending();
                    auto& sink=i==1?mainSink:monitorSink;
                    for (double sample : block) {
                        sink.energy+=sample*sample;
                        sink.peak=std::max(sink.peak,std::abs(sample));
                        sink.stages[index]=std::max(sink.stages[index],std::abs(sample));
                        if (postReset) sink.resumedPeak=std::max(sink.resumedPeak,std::abs(sample));
                        if (duringReset) {
                            ++sink.mutedFrames;
                            sink.mutedPeak=std::max(sink.mutedPeak,std::abs(sample));
                        }
                        ++sink.count;
                    }
                }
                if (traceEnvelopes) {
                    double energy = 0;
                    for (double x : block) energy += x*x;
                    envelopes[i].push_back({std::chrono::duration<double,std::milli>(Clock::now()-start).count(),
                                            std::sqrt(energy/block.size())});
                }
                next+=period;
                std::this_thread::sleep_until(next);
            }
        });
    }
}
bool Devices::poll() {return false;}
std::string Devices::describe() const {return "virtual";}
void Devices::stop() noexcept {
    state_->quit.store(true);
    for (auto& t:state_->threads) if (t.joinable()) t.join();
}
}

int wmain(int argc,wchar_t** argv) try {
    if (argc<5 || (std::wstring(argv[4])!=L"--exclusive" && std::wstring(argv[4])!=L"--shared"))
        throw std::runtime_error("Use realtime_test PORT FILE.wav SECONDS (--exclusive | --shared [--slot N]) [--profile ID] [--live-window PROFILE CHUNK EXTRA_MS FADE_MS] [--reset] [--limit-ms N] [--no-auto] [--live-slot N [--live-backend ID] [--second-backend ID]] on a dedicated test Host");
    vc::Options cfg;
    cfg.shared=std::wstring(argv[4])==L"--shared";
    // All telemetry runs compare the main sink with the recorder, even without a live switch.
    cfg.recordOutput = [](const float* data, std::size_t frames) {
        for (std::size_t i=0; i<frames; ++i) recording.energy += double(data[i])*data[i];
        recording.count += frames;
    };
    LiveTest live;
    bool reset=false,idleSwitch=false;
    for (int i=5;i<argc;++i) {
        const std::wstring arg=argv[i];
        if (arg==L"--reset") reset=true;
        else if (arg==L"--dry") cfg.dry=true;
        else if (arg==L"--envelopes") traceEnvelopes=true;
        else if (arg==L"--live-profile" && i+1<argc) live.profile=std::filesystem::path(argv[++i]).u8string();
        else if (arg==L"--live-window" && i+4<argc) {
            live.profile=std::filesystem::path(argv[i+1]).u8string();
            live.windows.push_back({live.profile,std::stoi(argv[i+2]),std::stoi(argv[i+3]),std::stoi(argv[i+4])});
            i+=4;
        }
        else if (arg==L"--live-voice" && i+1<argc && !live.windows.empty()) {
            live.windows.back().voice=std::stoi(argv[++i]);
            if (live.windows.back().voice<0 || live.windows.back().voice>499)
                throw std::invalid_argument("Invalid live voice");
        }
        else if (arg==L"--live-weights" && i+1<argc && !live.windows.empty()) {
            live.windows.back().weights=std::filesystem::path(argv[++i]).u8string();
            if (!vc::validWeights(live.windows.back().weights)) throw std::invalid_argument("Invalid live weights");
        }
        else if (arg==L"--runtime" && i+1<argc) {
            cfg.runtime=std::filesystem::path(argv[++i]).u8string();
            if (!vc::validRuntime(cfg.runtime)) throw std::invalid_argument("Invalid Hybrid runtime");
        }
        else if (cfg.shared && arg==L"--slot" && i+1<argc) cfg.sharedSlot=std::stoi(argv[++i]);
        else if (arg==L"--profile" && i+1<argc) {
            cfg.profile=std::filesystem::path(argv[++i]).u8string();
            if (!vc::hybridRoute(cfg.profile)) throw std::invalid_argument("Invalid Hybrid profile");
        }
        else if (arg==L"--limit-ms" && i+1<argc) cfg.bufferLimitMs=std::stoi(argv[++i]);
        else if (arg==L"--no-auto") cfg.autoClear=false;
        else if (arg==L"--live-slot" && i+1<argc) {
            live.slot=std::stoi(argv[++i]);
            if (live.slot < 0 || live.slot > 499) throw std::invalid_argument("Invalid live slot");
        } else if ((arg==L"--live-backend" || arg==L"--second-backend") && i+1<argc) {
            const std::wstring name=argv[++i];
            auto& target=arg==L"--live-backend"?live.backend:live.second;
            if (name==L"beatrice") target="beatrice";
            else if (name==L"beatrice-open") target="beatrice-open";
            else throw std::invalid_argument("Invalid live backend");
        } else if (arg==L"--simulate-preset") live.preset=true;
        else if (arg==L"--idle-switch") idleSwitch=true;
        else if (arg==L"--interrupt-switch") live.interrupt=true;
        else throw std::invalid_argument("Unknown option");
    }
    if (cfg.shared && (idleSwitch || live.preset || !live.backend.empty() || !live.second.empty()))
        throw std::invalid_argument("Shared sessions use Hybrid live settings only");
    if (live.slot>=0 || !live.profile.empty()) {
        if (reset) throw std::invalid_argument("Choose one live test");
        live.configure(cfg);
    }
    const int port=std::stoi(argv[1]);
    cfg.seconds=std::stoi(argv[3]);
    if (port<1 || port>65535 || cfg.seconds<3 || cfg.seconds>3600) throw std::invalid_argument("Invalid port or duration");
    cfg.port=static_cast<unsigned short>(port);
    if (idleSwitch) {
        if (live.slot<0) throw std::invalid_argument("Specify idle switch target");
        vc::withWriter(cfg.port,[&]{
            vc::BackendClient api(cfg.port);
            const auto old=api.probe();
            auto p=vc::switchIdle(api,[]{return false;},cfg,old,live.slot,live.backend);
            std::cout << nlohmann::json{{"slot",p.host.slot},{"commandError",p.commandError}} << '\n';
        });
        return 0;
    }
    cfg.input="source"; cfg.output="main"; cfg.monitor="monitor";
    load(argv[2]);
    vc::Progress last;
    bool requested=false, cleared=false, inFlight=false;
    std::uint64_t beforeReset=0;
    Clock::time_point resetStart;
    double resetMs=0;
    const auto testStart = Clock::now();
    vc::stream(cfg,[&]{return live.done.load();},[&](const vc::Progress& p){
        last=p;
        live.observe(p);
        // Prefer interrupting a real request. Very fast servers may finish
        // between observations, in which case clear a buffered reply.
        if (reset && !requested && p.phase=="running" && p.blocks>=2 && (p.inFlight || p.blocks>=4)) {
            requested=true;
            inFlight=p.inFlight;
            resetStart=Clock::now();
            control.requestReset();
        }
        if (p.phase=="resetting") {
            if (resetStart==Clock::time_point{}) resetStart=Clock::now();
            beforeReset=p.blocks;
            cleared=!p.engine.inputQueued && !p.engine.mainQueued && !p.engine.monitorQueued;
        }
        if (p.resets && !resumed.exchange(true) && resetStart!=Clock::time_point{})
            resetMs=std::chrono::duration<double,std::milli>(Clock::now()-resetStart).count();
        std::cout << nlohmann::json{{"phase",p.phase},{"blocks",p.blocks},{"rtt",p.lastMs},
            {"elapsedMs",std::chrono::duration<double,std::milli>(Clock::now()-testStart).count()},
            {"mainUnderruns",p.engine.mainUnderruns},{"monitorUnderruns",p.engine.monitorUnderruns},
            {"inputDropped",p.engine.inputDropped},{"mainDropped",p.engine.mainDropped},
            {"monitorDropped",p.engine.monitorDropped},{"peak",p.peak},
            {"commandCount",p.commandCount},{"commandError",p.commandError},{"passthrough",p.passthrough},
            {"profileResult",p.profileResult},{"profileStage",p.profileStep.phase},
            {"runtime",p.host.inference.runtime},{"tensorRtx",p.host.inference.tensorRtx},
            {"weights",p.host.inference.weights},{"activeWeights",p.host.inference.effectiveWeights},
            {"profileDone",p.profileStep.done},{"profileTotal",p.profileStep.total},
            {"slot",p.host.slot},{"backend",p.host.backend},{"chunk",p.host.tuning.chunk},
            {"extraFrames",p.host.tuning.extraFrames},{"inputFrames",p.inputFrames},{"outputFrames",p.outputFrames},
            {"fadeFrames",p.host.tuning.crossfadeFrames},{"multiBlockFade",p.host.hybridMultiBlockFade},
            {"shared",p.host.shared},{"switchState",p.host.switchState},{"profile",p.host.inference.profile},
            {"pitch",p.host.tuning.tran},{"speaker",p.host.tuning.speaker},
            {"rtf",p.rtf},{"overloaded",p.overloaded},{"limitMs",p.bufferLimitMs},{"autoResets",p.autoResets},
            {"transport",p.transport},{"linkRtf",p.linkRtf},{"serverRtf",p.server.rtf},
            {"serverProcessingMs",p.server.processing},{"hostQueueMs",p.server.hostQueue},
            {"workerQueueMs",p.server.workerQueue},
            {"resets",p.resets},{"inFlight",p.inFlight},
            {"input",p.engine.inputQueued},{"main",p.engine.mainQueued},{"monitor",p.engine.monitorQueued}} << '\n';
    },&control);
    if (traceEnvelopes) std::cout << nlohmann::json{{"envelopes",envelopes}} << '\n';
    const auto& e=last.engine;
    const double mutedPeak=std::max(mainSink.mutedPeak,monitorSink.mutedPeak);
    const auto mutedFrames=std::min(mainSink.mutedFrames,monitorSink.mutedFrames);
    const bool resetOk=requested && cleared && last.resets==1 && last.blocks>beforeReset &&
        (!inFlight || last.resetDiscarded==1) && mutedPeak==0 &&
        mainSink.resumedPeak>0 && monitorSink.resumedPeak>0;
    std::cout << nlohmann::json{{"blocks",last.blocks},{"mainPeak",mainSink.peak},{"monitorPeak",monitorSink.peak},
        {"mainStages",mainSink.stages},{"monitorStages",monitorSink.stages},
        {"recordMatch",recording.count==mainSink.count && std::abs(recording.energy-mainSink.energy)<1e-6},
        {"autoResets",last.autoResets},{"limitMs",last.bufferLimitMs},
        {"resetRequested",requested},{"resetInFlight",inFlight},{"resetCount",last.resets},
        {"resetDiscarded",last.resetDiscarded},{"resetCleared",cleared},{"resetMs",resetMs},
        {"afterResetBlocks",last.resets?last.blocks-beforeReset:0},{"whileMutedPeak",mutedPeak},
        {"whileMutedFrames",mutedFrames},{"afterResetMainPeak",mainSink.resumedPeak},
        {"afterResetMonitorPeak",monitorSink.resumedPeak},{"resetVerified",resetOk},
        {"mainUnderruns",e.mainUnderruns},{"monitorUnderruns",e.monitorUnderruns},
        {"inputDropped",e.inputDropped},{"mainDropped",e.mainDropped},{"monitorDropped",e.monitorDropped},
        {"dropped",e.inputDropped+e.mainDropped+e.monitorDropped},{"frames",mainSink.count}} << '\n';
    return last.blocks>=2 && mainSink.energy>0 && monitorSink.energy>0 &&
           last.phase=="stopped" && (!reset || resetOk) && ((live.slot<0 && live.profile.empty()) || live.done.load()) ? 0 : 1;
} catch (const std::exception& ex) {
    std::cout << nlohmann::json{{"muted",control.pending()},
        {"whileMutedPeak",std::max(mainSink.mutedPeak,monitorSink.mutedPeak)}} << '\n';
    std::cerr << ex.what() << '\n';
    return 2;
}
