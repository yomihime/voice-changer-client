#include "eui_neo.h"
#include "components/input.h"
#include "components/slider.h"
#include <future>
#include "session.hpp"
#include "afx_download.hpp"
#include "preferences.hpp"
#include "cover.hpp"
#include "hotkeys.hpp"
#include "tray.hpp"
#include "palette.hpp"
#include "desktop.hpp"
#include "product.hpp"
#include "window_frame.hpp"
#include "recorder.hpp"
#include "locale.hpp"
#include "notices.hpp"
#include <sstream>
#include <cstring>
#include <chrono>
#include <cstdio>
#include <array>
#include <windows.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <optional>
#include <cmath>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#ifndef VC_RENDER_FIXTURE
int eui_app_run();
static desktop::Instance instance;
int main(int argc,char** argv) {
    // The updater must be able to validate a staged image while another version
    // is running. Exit before GLFW, WASAPI, preferences or the server probe.
    if(argc==2 && std::strcmp(argv[1],"--self-test")==0) {
        auto module=GetModuleHandleW(nullptr);
        auto logo=FindResourceW(module,MAKEINTRESOURCEW(101),RT_RCDATA);
        return logo && SizeofResource(module,logo)>0 && LoadResource(module,logo) &&
               FindResourceW(module,L"GLFW_ICON",RT_GROUP_ICON) &&
               app::messages().count("检查更新与选择通道") && app::messages().count("快速入门") &&
               std::strlen(notices::project)>0 ? 0 : 1;
    }
    desktop::App app(true);
    bool sharedWindow=false;
    for(int i=1;i<argc;++i) if(std::strcmp(argv[i],"--shared")==0) sharedWindow=true;
    const auto result=instance.enter(app,sharedWindow);
    if(result!=desktop::Start::Run) return desktop::redirect(app,result,vc::startupWarning);
    return eui_app_run();
}
#endif

namespace app {
namespace {
using Color = eui::Color;
namespace fs = std::filesystem;
enum class Job { Scan, Benchmark, File, Live, Apply, Library, Embedder, ServerStart, ServerStop };
enum class LibraryAction { Import, Edit, Move, Delete, Download, Export, Convert };
struct LibraryForm {
    LibraryAction action=LibraryAction::Edit;
    int target=-1;
    std::string name, description, precision;
    fs::path weights, index, icon, destination, calibration;
    bool removeIcon=false;
};

struct QueueHistory {
    // Fifty 200 ms peak buckets. Keep old peaks visible even when a queue
    // empties between UI frames. The current depths come from EngineStats.
    using Bucket=std::array<unsigned,3>;
    std::array<Bucket,50> bars{};
    std::array<bool,50> observed{};
    long long tick=-1;
    void sample(const vc::EngineStats& e,long long now) {
        if (tick>=0 && now>tick) {
            const auto count=std::min<long long>(50,now-tick);
            std::move(bars.begin()+count,bars.end(),bars.begin());
            std::fill(bars.end()-count,bars.end(),Bucket{});
            std::move(observed.begin()+count,observed.end(),observed.begin());
            std::fill(observed.end()-count,observed.end(),false);
        }
        tick=now;
        observed.back()=true;
        auto& peak=bars.back();
        const std::size_t frames[]={e.inputQueued,e.mainQueued,e.monitorQueued};
        for(int i=0;i<3;++i) peak[i]=std::max(peak[i],unsigned((frames[i]+47)/48));
    }
};
struct View {
    vc::Progress progress;
    vc::Preparation preparation;
    vc::ServerInfo connection;
    std::vector<vc::Endpoint> endpoints;
    std::string error;
    LibraryForm form;
    std::string result;
    bool running=false, streaming=false, testing=false, commandPending=false;
    std::string profilePending, handoverLabel;
    std::optional<vc::Tuning> windowPending;
    bool canChangeWindow() const {
        const auto& p=connection.inference;
        return adjustable() && !switching() && !progress.passthrough && connection.tuningAvailable &&
            !connection.remoteHost && connection.ready && !connection.busy && !connection.passthrough &&
            p.liveWindow && connection.liveRoute(p.profile);
    }
    bool adjustable() const {
        return streaming && !commandPending && profilePending.empty() &&
            progress.phase=="running" && progress.profileResult!="unconfirmed";
    }
    bool canChangeProfile() const {
        if (!adjustable() || progress.passthrough || switching()) return false;
        const auto& choices=connection.inference.liveProfiles;
        return canChangeWindow() || std::any_of(choices.begin(),choices.end(),[&](const auto& id){return connection.canSwitchProfile(id);});
    }
    QueueHistory history;
    vc::Tuning draft;
    std::optional<vc::Tuning> preset;
    int selected=-1;
    std::string requestedEngine; // Applied with the selected Beatrice slot, never on preview.
    // Immutable decoded artwork survives a page disappearing from EUI's tree.
    // The live voice and the editor may point at different slots.
    struct Picture { std::string key; vc::Artwork pixels; };
    std::vector<Picture> pictures;
    std::string artKey(int slot) const {
        const auto& h=connection;
        if (h.catalog) for (const auto& m:h.catalog->models) if (m.slot==slot && !m.iconFile.empty())
            return h.instance+"/"+std::to_string(h.generation)+"/"+std::to_string(slot)+"/"+
                m.revision+"/"+m.modelFile+"/"+m.iconFile;
        return {};
    }
    vc::Artwork artwork(int slot) const {
        const auto key=artKey(slot);
        for (const auto& item:pictures) if (item.key==key) return item.pixels;
        return {};
    }
    bool rememberArt(int slot,const std::string& key,vc::Artwork pixels) {
        if (!pixels || key.empty() || key!=artKey(slot)) return false;
        for(auto& item:pictures) if(item.key==key) { item.pixels=std::move(pixels); return true; }
        if (pictures.size()>=6) pictures.erase(pictures.begin());
        pictures.push_back({key,std::move(pixels)});
        return true;
    }
    const vc::ModelSlot* modelAt(int slot) const {
        if (connection.catalog) for(const auto& entry:connection.catalog->models)
            if (entry.slot==slot) return &entry;
        return nullptr;
    }
    const vc::ModelSlot* model() const {return modelAt(selected);}
    std::string targetBackend() const {
        if(!model()) return {};
        if(model()->beatrice()&&!requestedEngine.empty()) return requestedEngine;
        return connection.backendFor(*model());
    }
    void selectFirstCompatible() {
        if (model() || !connection.catalog) return;
        for (const auto& candidate:connection.catalog->models) {
            if (!candidate.descriptor.playbackOnly && candidate.supportsBackend(connection.backendFor(candidate))) {
                selected=candidate.slot;
                break;
            }
        }
    }
    bool switching() const {
        return selected!=connection.slot || (!requestedEngine.empty() && requestedEngine!=connection.backend);
    }
    bool validChunk() const {
        if (connection.inference.beatrice && model()) return model()->beatriceChunk(draft.chunk);
        return vc::validChunk(connection.backend,draft.chunk,connection.hybridWideWindows);
    }
    bool reload() const {return !switching() && model() && !connection.ready;}
    bool differs(const vc::Tuning& t) const {
        return draft.extraFrames!=t.extraFrames || draft.crossfadeFrames!=t.crossfadeFrames ||
            draft.tran!=t.tran || draft.speaker!=t.speaker || draft.chunk!=t.chunk || draft.gpu!=t.gpu ||
            draft.f0Detector!=t.f0Detector || std::abs(draft.indexRatio-t.indexRatio)>1e-6 ||
            draft.indexScope!=t.indexScope ||
            draft.volumeMode!=t.volumeMode || std::abs(draft.rmvpeThreshold-t.rmvpeThreshold)>1e-6 ||
            std::abs(draft.protect-t.protect)>1e-6 || std::abs(draft.rmsMixRate-t.rmsMixRate)>1e-6;
    }
    bool changed() const { return differs(connection.tuning) || (preset && differs(*preset)); }
    bool canApply() const {
        return (!running || adjustable()) && model() && model()->supportsBackend(targetBackend()) &&
            !connection.busy && !connection.passthrough &&
            (switching() || reload() || (connection.ready && connection.tuningAvailable && validChunk() && changed()));
    }
};
void resetForm(View& v) {
    v.form={};
    if (auto m=v.model()) {
        v.form.name=m->name;
        v.form.description=m->description;
    }
}

// One immutable request per explicit click. Never repeat a mutation after
// a transport failure, even when the read-only connection probe can retry.
vc::ServerInfo executeLibrary(vc::BackendClient& api,const View& v,int& selected) {
    const auto& f=v.form;
    const auto& h=v.connection;
    selected=v.selected;
    if (f.action==LibraryAction::Import) {
        selected=f.target;
        return api.importModel(h,f.target,f.weights,f.index,f.name,f.description,f.icon);
    }
    if (!v.model()) throw std::runtime_error("slot_changed");
    switch(f.action) {
    case LibraryAction::Edit:
        return api.editModel(h,v.selected,f.name,f.description,f.icon,f.removeIcon);
    case LibraryAction::Move:
        selected=f.target;
        return api.moveModel(h,v.selected,f.target);
    case LibraryAction::Convert:
        selected=f.target;
        return api.convertModel(h,v.selected,f.target,f.precision,f.calibration);
    case LibraryAction::Delete:
        selected=h.slot;
        return api.deleteModel(h,v.selected);
    case LibraryAction::Download:
        api.downloadModel(h,v.selected,f.destination);
        break;
    case LibraryAction::Export:
        api.exportModel(h,v.selected,f.destination);
        break;
    default: throw std::logic_error("invalid_request");
    }
    return h;
}
std::string routeReason(vc::Inference::Block);
struct Controller {
    vc::Options options;
    std::string port = "18888";
    bool afxPanel=false;
    vc::AfxDownload afxDownload;
    std::atomic<int> afxStrength{75};
    bool live=false, studio=false, processing=false, managing=false;
    std::unique_ptr<vc::Preferences> prefs;
    vc::DesktopSettings desktop;
    std::unique_ptr<vc::Hotkeys> hotkeys;
    std::unique_ptr<vc::Tray> tray;
    vc::Recorder recorder;
    std::thread exportThread;
    std::atomic<int> exportStatus{0}; // 0 idle, 1 copying, 2 saved, -1 failed
    std::optional<vc::LiveCommand> command;
    bool changingModelOrTuning=false;
    std::atomic<float> inputGain{1}, outputGain{1}, monitorGain{.25f};
    void captureGains() {
        afxStrength=options.afx.strength;
        inputGain=options.inGain;
        outputGain=options.outGain;
        monitorGain=options.monitorGain;
    }
    // Keep callbacks out of the mutable UI settings. Audio threads only read
    // atomic gain values and push into the recorder's bounded ring.
    void configureLive() {
        captureGains();
        options.liveAfxStrength=[this]{return afxStrength.load();};
        options.liveGains=[this](float& input,float& output,float& monitor){
            input=inputGain.load(); output=outputGain.load(); monitor=monitorGain.load();
        };
        options.recordOutput=[this](const float* frames,std::size_t count){recorder.push(frames,count);};
        options.nextCommand=[this]{
            std::lock_guard lock(mutex);
            return std::exchange(command,std::nullopt);
        };
    }
    void submit(vc::LiveCommand next) {
        update([&](View& v){
            if (!control || !v.adjustable() || cancel.load() || control->pending()) return;
            if (next.tuning && next.slot<0 && !next.passthrough && next.profile.empty() &&
                v.canChangeWindow() && v.connection.canSwitchWindow(*next.tuning))
                next.profile=v.connection.inference.profile;
            const auto& plan=v.connection.inference;
            if (next.slot>=0 && !next.passthrough && !v.progress.passthrough && next.profile.empty() &&
                (next.backend.empty() || next.backend=="hybrid") && v.connection.liveRoute(plan.profile,next.slot))
                next.profile=plan.profile;
            if (!next.profile.empty()) {
                if (v.progress.passthrough || next.passthrough ||
                    !v.connection.canSwitchLive(next.profile,next.tuning,next.slot,next.weights)) return;
                v.profilePending=next.profile;
                const auto* voice=next.slot>=0?v.modelAt(next.slot):nullptr;
                v.handoverLabel=voice?voice->name:
                    !next.weights.empty()?"ContentVec / RMVPE":"";
                v.windowPending=next.tuning;
                command=std::move(next);
                return;
            }
            changingModelOrTuning=next.slot>=0 || next.tuning.has_value();
            command=std::move(next);
            v.commandPending=true;
            ++watchId;
            observe.notify_one();
            control->requestReset();
        });
    }
    void acknowledge(View& v,const vc::Progress& p,unsigned short sessionPort) {
        const bool first=v.progress.phase=="warming" && p.phase=="running";
        if (!first && v.progress.commandCount==p.commandCount) return;
        if (!v.profilePending.empty()) {
            v.profilePending.clear();
            const bool model=v.connection.slot!=p.host.slot;
            v.connection=p.host;
            if (model && p.profileResult=="ok") {
                v.selected=p.host.slot;
                v.requestedEngine.clear();
                v.draft=p.host.tuning;
                v.preset=v.draft;
                resetForm(v);
                if (prefs && !p.host.shared && !options.target.remote()) prefs->remember(sessionPort,p.host);
            } else if (p.profileResult=="failed" && v.switching()) {
                // A rejected preview must not leave its cover and name on the
                // studio page while the confirmed voice keeps playing.
                v.selected=p.host.slot;
                v.requestedEngine.clear();
                resetForm(v);
            } else if (v.windowPending && p.profileResult=="ok") {
                // Preserve unrelated draft edits and the saved startup tier.
                v.draft.chunk=p.host.tuning.chunk;
                v.draft.extraFrames=p.host.tuning.extraFrames;
                v.draft.crossfadeFrames=p.host.tuning.crossfadeFrames;
                v.preset=p.host.tuning;
                if (prefs && !p.host.shared && !options.target.remote()) prefs->remember(sessionPort,p.host);
            }
            v.windowPending.reset();
            v.handoverLabel.clear();
            return;
        }
        v.commandPending=false;
        if (!first && !changingModelOrTuning && p.commandError.empty()) return;
        const auto& h=p.host;
        v.connection=h;
        v.selected=h.slot;
        v.requestedEngine.clear();
        v.draft=h.tuning;
        v.preset=v.draft;
        resetForm(v);
        if (!first && prefs && !h.shared && !options.target.remote() && p.commandError.empty()) prefs->remember(sessionPort,h);
    }
    bool settingsUnavailable=false;
    // Read-only probes never enter the file/audio operation state machine.
    struct Probe {
        unsigned short port=0;
        bool scan=false, monitor=false;
        int artSlot=-1;
        std::string artKey;
        vc::ServerInfo info;
        std::vector<vc::Endpoint> devices;
        std::string error;
        vc::LanTarget target;
    };
    std::thread reader;
    std::thread observer;
    std::condition_variable observe;
    std::atomic<unsigned> watchId{0};
    unsigned short watchPort=0;
    vc::LanTarget watchTarget;
    // Never queue behind a synchronous warmup, model switch or /info request.
    void observeWorker() {
        std::unique_lock lock(mutex);
        while (!shutdown) {
            const auto id=watchId.load();
            const bool preparing=view.commandPending || (view.running && view.progress.phase!="running");
            const bool poll=watchPort && (probing || preparing ||
                (!view.running && view.connection.backend=="hybrid" && !view.connection.instance.empty()));
            const auto number=watchPort;
            const auto target=watchTarget;
            const auto instance=probing?std::string{}:view.connection.instance;
            const int generation=view.connection.generation;
            vc::Preparation step;
            lock.unlock();
            if (poll) try {
                vc::BackendClient api(number,[&]{return watchId.load()!=id;},target);
                step=api.preparation(instance,generation);
            } catch(const std::exception&) {} // Best effort. The session reports connection errors.
            lock.lock();
            if (shutdown) break;
            if (watchId.load()!=id) continue;
            const auto& old=view.preparation;
            if (old.phase!=step.phase || old.stage!=step.stage || old.done!=step.done || old.total!=step.total) {
                view.preparation=std::move(step);
                lock.unlock(); requestUpdate(); lock.lock();
            }
            const int delay=probing || preparing || !view.preparation.phase.empty()?300:1200;
            observe.wait_for(lock,std::chrono::milliseconds(delay),[&]{return shutdown || watchId.load()!=id;});
        }
    }
    std::condition_variable wake;
    std::atomic<unsigned> epoch{0};
    std::optional<Probe> requested, completed;
    struct Prediction {
        unsigned short port;
        vc::ServerInfo info;
        vc::Tuning window;
        std::string profile, runtime, weights;
    };
    std::optional<Prediction> pendingPrediction;
    // Called under mutex. A start or a different connection invalidates queued work.
    void queuePrediction() {
        pendingPrediction.reset();
        if (!reader.joinable() || options.shared || options.target.remote() || !view.connection.hybridPredict ||
            view.running || view.switching() || managing || probing) return;
        pendingPrediction=Prediction{options.port,view.connection,view.preset.value_or(view.connection.tuning),
                                     desktop.hybridProfile,desktop.hybridRuntime,desktop.hybridWeights};
        ++watchId;
        observe.notify_one();
        wake.notify_one();
    }
    vc::ServerInfo disconnectedSelection; // Never used for starting or writing.
    bool shutdown=false, probing=false;
    bool sampling=false;
    std::chrono::steady_clock::time_point nextLoad{};
    // F5 can see the server's default model while this window has a different
    // verified shared selection. Use the same identity checks for art and data.
    static const vc::ModelSlot* retained(const vc::ServerInfo& prior,const vc::ServerInfo& info) {
        if (!prior.shared || !prior.catalog || info.backend!=prior.backend ||
            (info.backend!="hybrid" && (prior.device!=info.device || prior.tuning.f0Detector!=info.tuning.f0Detector)) ||
            prior.instance!=info.instance || prior.generation!=info.generation ||
            prior.blockFrames!=info.blockFrames || !info.catalog || !info.ready ||
            (!info.sharedSwitch && info.slot!=prior.slot)) return nullptr;
        for (const auto& old:prior.catalog->models) if (old.slot==prior.slot)
            for (const auto& m:info.catalog->models) if (m.slot==old.slot && m.revision==old.revision &&
                m.modelFile==old.modelFile && m.descriptor==old.descriptor) return &m;
        return nullptr;
    }

    std::string missedArt, pendingArt;
    std::chrono::steady_clock::time_point retryArt{};
    void sampleDisplay() {
#ifndef VC_RENDER_FIXTURE
        std::lock_guard lock(mutex);
        if (shutdown || probing || view.connection.instance.empty()) return;
        const bool monitor=live && !studio;
        if (!monitor && (!studio || processing)) return;
        const int slot=monitor?view.connection.slot:view.selected;
        const auto key=view.artKey(slot);
        const bool load=!key.empty() && !view.artwork(slot) &&
            (missedArt!=key || std::chrono::steady_clock::now()>=retryArt);
        if (!monitor && !load) return;
        if (sampling) {
            if (!load || pendingArt==key) return;
            ++epoch; // Interrupt the 1.5 s telemetry wait on a new selection.
        }
        pendingArt=load?key:std::string{};
        if (!reader.joinable()) reader=std::thread([this]{readProbes();});
        requested=Probe{options.port};
        requested->target=options.target;
        requested->monitor=monitor;
        requested->info=view.connection;
        if (load) {
            requested->artSlot=slot;
            requested->artKey=key;
        }
        sampling=true;
        wake.notify_one();
#endif
    }
    void readProbes() {
        std::unique_lock lock(mutex);
        while(!shutdown) {
            const auto ready=[&]{return shutdown || requested || pendingPrediction;};
            if (retryArt!=std::chrono::steady_clock::time_point{} && !wake.wait_until(lock,retryArt,ready)) {
                retryArt={};
                lock.unlock();
                requestUpdate(); // Studio may be idle with no live meter ticking.
                lock.lock();
                continue;
            }
            wake.wait(lock,ready);
            if(shutdown) break;
            const auto id=epoch.load();
            if (pendingPrediction && (!requested || requested->monitor)) {
                auto p=std::move(*pendingPrediction);
                pendingPrediction.reset();
                lock.unlock();
                try {
                    vc::BackendClient(p.port,[&]{return epoch.load()!=id;}).predict(p.info,p.profile,p.runtime,p.window,p.weights);
                } catch (const std::exception&) {
                    // Advisory only. Start always validates the actual model and parameters.
                }
                lock.lock();
                continue;
            }
            auto job=std::move(*requested);
            requested.reset();
            if (job.monitor || job.artSlot>=0) {
                const auto stale=[&]{return epoch.load()!=id;};
                if (job.artSlot<0 && wake.wait_until(lock,nextLoad,stale)) continue;
                // Publish artwork before scheduling telemetry. A slow status
                // request must not hold up a decoded thumbnail for seconds.
                const bool poll=job.artSlot<0;
                lock.unlock();
                vc::Artwork image;
                vc::ServerLoad load;
                if (job.artSlot>=0 && job.info.catalog) try {
                    for (const auto& m:job.info.catalog->models) if (m.slot==job.artSlot) {
                        image=vc::cover(job.port,m,job.target,!job.info.inference.policy.empty());
                        break;
                    }
                } catch (...) {}
                if (poll && !stale()) try {
                    load=vc::BackendClient(job.port,stale,job.target).serverLoad(job.info.instance,job.info.generation);
                } catch (...) {}
                lock.lock();
                if (!stale()) {
                    sampling=false;
                    if (poll) {
                        nextLoad=std::chrono::steady_clock::now()+std::chrono::milliseconds(1500);
                        if (view.connection.instance==job.info.instance && view.connection.generation==job.info.generation)
                            view.connection.load=load;
                    }
                    if (job.artSlot>=0 && !view.rememberArt(job.artSlot,job.artKey,std::move(image))) {
                        missedArt=job.artKey;
                        retryArt=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                    }
                    lock.unlock();
                    requestUpdate();
                    lock.lock();
                }
                continue;
            }
            const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(120);
            do {
                lock.unlock();
                const auto stale=[&]{return epoch.load()!=id;};
                Probe result;
                result.port=job.port;
                bool retry=false;
                try {
                    if(job.scan) {
                        result.devices=vc::Devices().list();
                        job.scan=false;
                    }
                    result.info=vc::BackendClient(job.port,stale,job.target).probe();
                } catch(const std::exception& e) {
                    result.error=e.what();
                    retry=result.error.find("WinHTTP")!=std::string::npos ||
                          result.error=="VCC Worker not ready" || result.error=="Stale VCC telemetry";
                }
                lock.lock();
                if(stale()) break;
                completed=std::move(result);
                lock.unlock();
                requestUpdate();
                lock.lock();
                if(!retry || std::chrono::steady_clock::now()>=until ||
                   wake.wait_for(lock,std::chrono::seconds(3),stale)) break;
            } while(!shutdown);
        }
    }
    void invalidateProbe() {
        std::lock_guard lock(mutex);
        ++epoch;
        requested.reset();
        pendingPrediction.reset();
        completed.reset();
        sampling=false;
        probing=false;
        wake.notify_one();
    }
    void closeReader() {
        invalidateProbe();
        { std::lock_guard lock(mutex); shutdown=true; ++watchId; }
        observe.notify_one();
        if(observer.joinable()) observer.join();
        wake.notify_one();
        if(reader.joinable()) reader.join();
    }
    void probe() {
        if(read().running) return;
        const int number=port.empty()?0:std::stoi(port);
        if(number<1 || number>65535) {
            update([](View& v){v.error=tr("请输入 1 到 65535 之间的端口");});
            return;
        }
        options.port=static_cast<unsigned short>(number);
        {
            std::lock_guard lock(mutex);
            if(!reader.joinable()) reader=std::thread([this]{readProbes();});
#ifndef VC_RENDER_FIXTURE
            watchPort=options.port;
            watchTarget=options.target;
            view.preparation={};
            ++watchId;
            if(!observer.joinable()) observer=std::thread([this]{observeWorker();});
            observe.notify_one();
#endif
            ++epoch;
            completed.reset();
            pendingPrediction.reset();
            sampling=false;
            requested=Probe{options.port,live&&!studio&&view.endpoints.empty()};
            requested->target=options.target;
            probing=true;
        }
        wake.notify_one();
        requestUpdate();
    }
    void connectTo(vc::LanTarget target,unsigned short nextPort) {
        if(read().running) return;
        invalidateProbe();
        resetTask();
        managing=false;
        options.target=std::move(target);
        update([](View& v){v.pictures.clear();});
        disconnectedSelection={};
        options.sharedPreview.reset();
        options.sharedSlot.reset();
        options.restore={};
        options.recallWindow={};
        port=std::to_string(nextPort);
        update([](View& v){
            v.connection={}; v.preset.reset(); v.draft={};
            v.selected=-1; v.requestedEngine.clear();
        });
        probe();
    }
    bool supportsShared(const vc::ServerInfo& h) const {
        return h.backend=="hybrid" || (!options.target.remote() && (h.backend=="legacy" || h.backend=="official")
            && h.sharedCapacity.value_or(0)>0);
    }
    void setShared(bool enabled) {
        const auto state=read();
        if (state.running || managing || options.shared==enabled) return;
        if (enabled && !supportsShared(state.connection)) return;
        invalidateProbe();
        options.shared=enabled;
        disconnectedSelection={};
        options.sharedSlot.reset();
        options.sharedPreview.reset();
        options.restore={};
        options.recallWindow={};
        resetTask();
        update([&](View& v){
            if (!enabled) v.connection={};
            v.selected=v.connection.slot;
            v.requestedEngine.clear();
            v.draft=v.connection.tuning;
            v.preset=v.draft;
            resetForm(v);
        });
        if (!enabled) probe(); // Drop private state before exposing global controls.
    }
    void publishProbe() {
        std::lock_guard lock(mutex);
        if(!completed) return;
        auto result=std::move(*completed);
        completed.reset();
        probing=false;
        if(view.running || result.port!=options.port) return;
        auto& v=view;
        if(!result.devices.empty()) v.endpoints=std::move(result.devices);
        if(!result.error.empty()) {
            if (options.shared && v.connection.shared)
                disconnectedSelection=std::move(v.connection);
            v.connection={};
            v.error=result.error;
            return;
        }
        auto& info=result.info;
        missedArt.clear(); // An explicit refresh retries failed artwork immediately.
        retryArt={};
        // F5 reports the global slot. Retain this window's verified selection
        // only while the same Worker and catalog entry are still available.
        const auto& prior=disconnectedSelection.shared?disconnectedSelection:v.connection;
        if (const auto* model=options.shared?retained(prior,info):nullptr) {
            info.slot=model->slot;
            info.modelName=model->name;
            info.tuning=prior.tuning;
            info.shared=true;
            info.modelInstance=prior.modelInstance;
            if (info.backend=="hybrid") {
                info.device=prior.device;
                info.stageDevices=prior.stageDevices;
                info.inference.profile=prior.inference.profile;
                info.inference.runtime=prior.inference.runtime;
                info.inference.runtimePreference=prior.inference.runtimePreference;
                if (info.inference.offersWeights(prior.inference.weights)) {
                    info.inference.weights=prior.inference.weights;
                    info.inference.effectiveWeights=prior.inference.effectiveWeights;
                }
            }
            info.inferenceFailures.reset();
            info.stageMs.clear();
        }
        disconnectedSelection={};
        const bool same=v.connection.instance==info.instance && v.connection.generation==info.generation &&
                        v.connection.modelInstance==info.modelInstance &&
                        v.connection.slot==info.slot && v.connection.backend==info.backend;
        const bool keep=same && (managing || v.switching() || v.changed());
        v.connection=info;
        v.error.clear();
        if(v.progress.phase!="complete") {
            v.progress={};
            v.progress.host=info;
            v.progress.phase="probed";
        }
        if(!keep) {
            v.selected=info.slot;
            v.requestedEngine.clear();
            v.draft=prefs&&!options.shared&&!options.target.remote()?prefs->recall(result.port,info):info.tuning;
            v.preset=v.draft;
            if (studio) v.selectFirstCompatible();
            resetForm(v);
            queuePrediction();
        }
    }
    void captureSettings() {
        if (!prefs) return;
        desktop.page=studio?(processing?3:2):int(live);
        if (!port.empty()) {
            const int number=std::stoi(port);
            if (number>=1 && number<=65535) options.port=static_cast<unsigned short>(number);
        }
        if(!options.target.remote()) desktop.port=options.port;
        prefs->capture(desktop,options);
    }
    std::atomic<bool> cancel{false};
    std::unique_ptr<vc::StreamControl> control;
    std::thread thread;
    std::mutex mutex;
    View view;

    View read() {
        std::lock_guard<std::mutex> guard(mutex);
        return view;
    }
    template<typename F> void update(F fn) {
        { std::lock_guard<std::mutex> guard(mutex); fn(view); }
        requestUpdate();
    }
    void stop() {
        { std::lock_guard lock(mutex); cancel.store(true); }
        invalidateProbe();
        if (thread.joinable()) thread.join();
    }
    ~Controller() { closeReader(); stop(); if(exportThread.joinable()) exportThread.join(); }

    void resetTask() {
        update([](View& v){v.progress={};v.error.clear();v.result.clear();v.history={};v.form={};});
    }
    void setMode(bool realtime) {
        if (!studio && live==realtime) return;
        const auto state=read();
        if (state.running) {
            if (state.streaming && realtime) studio=managing=processing=false;
            return;
        }
        studio=managing=processing=false;
        live=realtime;
        resetTask();
        if (live && prefs && read().endpoints.empty()) {
            if (read().connection.instance.empty()) probe();
            else run(Job::Scan);
        }
    }
    void settings(bool audio=false) {
        if (studio && processing==audio && !managing) return;
        const auto state=read();
        if (state.running) {
            if (state.streaming) { studio=true; processing=audio; managing=false; }
            return;
        }
        const bool preserve=studio && !read().connection.instance.empty();
        managing=false;
        processing=audio;
        studio=true;
        if (preserve) {
            update([](View& v){resetForm(v);v.result.clear();});
            return;
        }
        resetTask();
        probe();
    }
    void resetBuffer() {
        const auto v=read();
        if (control && v.adjustable() && !control->pending())
            control->requestReset();
    }
    void run(Job mode, std::string embedder={}, vc::ServerDeviceInfo desired={}) {
        const auto initial=read();
        if (!initial.running && (mode==Job::Live || mode==Job::File) &&
            (initial.connection.instance.empty() || !initial.connection.ready)) {
            update([&](View& v){
                if(!v.connection.instance.empty()) v.error="VCC model not ready";
                else if(v.error.empty()) v.error=probing?tr("正在连接"):tr("按 F5 核对当前设置和模型");
            });
            return;
        }
        if (options.shared && mode!=Job::Scan) {
            if (mode!=Job::Apply && mode!=Job::Live && mode!=Job::File && mode!=Job::Benchmark) return;
            const auto& h=initial.connection;
            if (!supportsShared(h) || !h.ready || !h.sharedCapacity || !*h.sharedCapacity) {
                update([](View& v){v.error="shared_unavailable";});
                return;
            }
            if (mode==Job::Apply && initial.switching() && !h.sharedSwitch) return;
        }
        if (initial.running) {
            if (mode==Job::Apply && studio && !managing && initial.canApply()) {
                vc::LiveCommand cmd;
                if (initial.switching() || initial.reload()) {
                    cmd.slot=initial.selected;
                    cmd.backend=initial.requestedEngine;
                } else cmd.tuning=initial.draft;
                submit(std::move(cmd));
            }
            return;
        }
        const int number=port.empty()?0:std::stoi(port);
        if (mode!=Job::Scan && (number<1 || number>65535)) {
            update([](View& v){v.error=tr("请输入 1 到 65535 之间的端口");});
            return;
        }
        if (mode==Job::Apply && (!studio || managing || !initial.canApply())) return;
        if (mode==Job::Embedder && (!studio || managing || initial.switching() || !initial.model() ||
            !initial.model()->canOverride || !initial.connection.modelManagement || !initial.connection.ready ||
            (initial.connection.backend!="legacy" && initial.connection.backend!="hybrid") || initial.connection.busy || initial.connection.passthrough)) return;
        if (mode==Job::Library && (!managing || !initial.connection.modelManagement)) return;
        if (mode!=Job::Scan) options.port=static_cast<unsigned short>(number);
        if (mode==Job::Benchmark && (!initial.connection.ready || initial.connection.passthrough)) return;
        if ((mode==Job::File || mode==Job::Live || mode==Job::Benchmark) && initial.connection.busy) {
            update([](View& v){v.error=tr("请先停止服务端音频并关闭直通模式");});
            return;
        }
        options.restore={};
        options.recallWindow={};
        if (options.shared) {
            options.sharedSlot=initial.connection.slot;
            options.sharedPreview=initial.connection;
            options.restore=[saved=initial.connection.tuning](vc::BackendClient& backend,const vc::ServerInfo& info) {
                return backend.applySettings(info,saved);
            };
        } else if (prefs && !options.target.remote()) {
            options.recallWindow=[this,number](const vc::ServerInfo& info) {
                return prefs->recall(static_cast<unsigned short>(number),info);
            };
            options.restore=[this,number](vc::BackendClient& backend,const vc::ServerInfo& info) {
                return prefs->restore(static_cast<unsigned short>(number),backend,info);
            };
        }
        const auto& inference=initial.connection.inference;
        options.profile=inference.beatrice?(desktop.beatriceProfile.empty()?inference.defaultProfile:desktop.beatriceProfile):
            initial.connection.backend=="hybrid" ? desktop.hybridProfile : "";
        options.runtime=inference.runtimeControls && !inference.beatrice?desktop.hybridRuntime:"";
        options.weights=inference.defaultWeights.empty() || inference.beatrice?"":
            desktop.hybridWeights.empty()?inference.defaultWeights:desktop.hybridWeights;
        if ((mode==Job::Live || mode==Job::File || mode==Job::Benchmark || (mode==Job::Apply && options.shared))
                && !options.weights.empty() && !inference.offersWeights(options.weights)) {
            update([&](View& v){v.error=tr("所选权重不可用，请在推理设置中重新选择");});
            return;
        }
        if (mode==Job::Apply && initial.model() && initial.model()->beatrice()) options.runtime.clear();
        if (mode==Job::Live || mode==Job::File || ((mode==Job::Apply || mode==Job::Benchmark) && options.shared)) {
            const auto reason=inference.selection(options.profile,options.shared,options.runtime,initial.model());
            if (reason!=vc::Inference::Block::None) {
                update([&](View& v){v.error=routeReason(reason)+" · "+tr("请按 F5 刷新并重新选择推理方案");});
                return;
            }
        }
        stop();
        cancel.store(false);
        if (mode==Job::Live) configureLive();
        control=mode==Job::Live?std::make_unique<vc::StreamControl>():nullptr;
        update([&](View& v){
            v.running=true;
            v.streaming=mode==Job::Live;
            v.testing=mode==Job::Benchmark;
            v.commandPending=false;
            v.profilePending.clear();
            v.windowPending.reset();
            command.reset();
            v.result.clear();
            v.error.clear();
            v.history={};
            v.progress={};
            v.progress.phase=mode==Job::Library?"library":mode==Job::Scan?"scanning":(mode==Job::Apply || mode==Job::Embedder)?"applying":
                             "connecting";
        });
        ++watchId;
        observe.notify_one();
        thread=std::thread([this,mode,config=options,inStudio=studio,embedder=std::move(embedder),desired=std::move(desired)] {
            auto report=[this,mode,sessionPort=config.port](const vc::Progress& p){
                using namespace std::chrono;
                const auto tick=duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count()/200;
                // Sample queue peaks at full cadence, coalesce visual updates
                // between inference completions to avoid continuous repaint.
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    auto& v=view;
                    if (mode==Job::Live) acknowledge(v,p,sessionPort);
                    const bool redraw=mode!=Job::Live || v.progress.commandCount!=p.commandCount || v.progress.phase!=p.phase ||
                        p.blocks!=v.progress.blocks || p.resets!=v.progress.resets ||
                        p.profileStep.phase!=v.progress.profileStep.phase || p.profileStep.done!=v.progress.profileStep.done ||
                        p.profileStep.total!=v.progress.profileStep.total ||
                        p.overloaded!=v.progress.overloaded || p.monitorOffline!=v.progress.monitorOffline ||
                        tick!=v.history.tick;
                    // Keep the pre-reset peaks so users can see when the queue drained.
                    if (mode==Job::Live && (p.phase=="running" || p.phase=="resetting"))
                        v.history.sample(p.engine,tick);
                    v.progress=p;
                    if (mode!=Job::Benchmark && !p.host.instance.empty() && v.connection.catalog!=p.host.catalog) v.connection=p.host;
                    if (!redraw) return;
                }
                requestUpdate();
            };
            auto stopped=[this]{return cancel.load();};
            try {
                if (mode==Job::Scan) {
                    auto devices=vc::Devices().list();
                    update([&](View& v){v.endpoints=std::move(devices);v.progress.phase="scanned";});
                } else if (mode==Job::Benchmark) vc::benchmark(config,stopped,report);
                else if (mode==Job::File) vc::convertFile(config,stopped,report);
                else if (mode==Job::Live) vc::stream(config,stopped,report,control.get());
                else {
                    vc::BackendClient backend(config.port,stopped,config.target);
                    vc::ServerInfo info;
                    int selected=-1;
                    std::string result,recovered;
                    if (mode==Job::ServerStart || mode==Job::ServerStop) {
                        const auto before=read().connection;
                        vc::withWriter(config.port,[&]{
                            info=mode==Job::ServerStart?backend.startServerDevice(before,desired)
                                                     :backend.stopServerDevice(before);
                        });
                    } else if (mode==Job::Library) {
                        auto before=read();
                        const auto op=before.form.action;
                        vc::withWriter(config.port,[&]{
                            info=executeLibrary(backend,before,selected);
                        });
                        if (prefs && before.model() && (op==LibraryAction::Edit ||
                            op==LibraryAction::Move || op==LibraryAction::Delete)) {
                            const vc::ModelSlot* next=nullptr;
                            if (op!=LibraryAction::Delete && info.catalog)
                                for (const auto& m:info.catalog->models) if (m.slot==selected) next=&m;
                            if (next || op==LibraryAction::Delete)
                                prefs->transferPreset(config.port,before.connection,*before.model(),next);
                        }
                        result=op==LibraryAction::Convert?"converted":op==LibraryAction::Delete?"removed":op==LibraryAction::Import?"imported":
                            op==LibraryAction::Move?"moved":op==LibraryAction::Edit?"edited":"downloaded";
                    } else if (mode==Job::Apply && config.shared) {
                        // Verify in a short-lived lease. Starting conversion
                        // reacquires this slot and applies this private draft.
                        auto before=read();
                        info=backend.acquireShared(before.selected,&before.connection,config.profile,config.runtime,config.weights);
                        if (!before.switching()) info=backend.applySettings(info,before.draft);
                    } else if (mode==Job::Apply) {
                        auto before=read();
                        vc::withWriter(config.port,[&]{
                            if (before.switching() && before.connection.ready && before.connection.slot>=0) {
                                auto switched=vc::switchIdle(backend,stopped,config,before.connection,
                                                             before.selected,before.requestedEngine);
                                info=std::move(switched.host);
                                recovered=std::move(switched.commandError);
                            } else if (before.switching() || before.reload()) {
                                info=backend.selectModel(before.connection,before.selected,before.requestedEngine,
                                    config.runtime,config.runtime.empty()?std::string{}:config.profile);
                                if (prefs && !config.target.remote()) info=prefs->restore(config.port,backend,info);
                            } else info=backend.applySettings(before.connection,before.draft);
                            if (prefs && !config.target.remote() && recovered.empty()) prefs->remember(config.port,info);
                        });
                    } else if (mode==Job::Embedder) {
                        auto before=read();
                        vc::withWriter(config.port,[&]{info=backend.changeEmbedder(before.connection,embedder);});
                    }
                    update([&](View& v){
                        v.connection=v.progress.host=info;
                        if(mode==Job::Embedder) return;
                        v.draft=prefs && !config.shared && !config.target.remote() && recovered.empty()?prefs->recall(config.port,info):info.tuning;
                        v.progress.commandError=recovered;
                        v.preset=v.draft;
                        v.result=result;
                        v.selected=selected<0?info.slot:selected;
                        v.requestedEngine.clear();
                        if (inStudio) v.selectFirstCompatible();
                        resetForm(v);
                    });
                    update([&](View& v){v.progress.phase=(mode==Job::Apply || mode==Job::Embedder)?"applied":"probed";});
                }
            } catch (const std::exception& ex) {
                const std::string message=ex.what();
                update([&](View& v){
                    const bool refusedProfile=(!config.profile.empty() || !config.runtime.empty()) &&
                        (v.progress.phase=="connecting" || v.progress.phase=="preparing") &&
                        (message.find("shared_profile")!=std::string::npos ||
                         message.find("shared_runtime")!=std::string::npos ||
                         message.find("model_update_failed")!=std::string::npos ||
                         message.find("shared_memory")!=std::string::npos ||
                         message.find("shared_vram")!=std::string::npos);
                    v.progress.phase="stopped";
                    if (mode==Job::Benchmark) {
                        if (!cancel.load()) v.error=message;
                    } else if (mode==Job::Library) {
                        const bool uncertain=message.find("WinHTTP")!=std::string::npos ||
                            message.find("timed out")!=std::string::npos || message.find("HTTP 504")!=std::string::npos;
                        v.error=cancel.load()?"operation_cancelled":uncertain?"transfer_interrupted":message;
                        if (v.form.action==LibraryAction::Download || v.form.action==LibraryAction::Export)
                            v.form.action=LibraryAction::Edit;
                    } else if (mode==Job::ServerStart || mode==Job::ServerStop) {
                        v.connection={};
                        v.error=tr("设备状态未确认，请刷新后检查是否需要停止。");
                    } else if (mode==Job::Embedder && message.find("embedder_")!=std::string::npos) {
                        v.error=message;
                    } else if (config.shared || refusedProfile) {
                        if (!cancel.load()) v.error=message;
                    } else if (mode==Job::Apply || mode==Job::Embedder) {
                        v.connection={};
                        v.error=std::string(tr("设置可能部分生效，请按 F5 重新读取。"))+ex.what();
                    } else if (!cancel.load()) {
                        v.error=ex.what();
                        if (mode!=Job::Scan) v.connection={};
                    }
                });
            }
            update([&](View& v){
                v.running=v.streaming=v.testing=false;
                if(v.commandPending || !v.profilePending.empty() || v.progress.profileResult=="unconfirmed") v.connection={};
                v.commandPending=false;
                v.profilePending.clear();
                v.windowPending.reset();
                v.progress.passthrough=false;
                command.reset();
            });
            if (mode==Job::Live) { recorder.stop(); requestUpdate(); }
        });
    }
    void preview(int slot) {
        const auto state=read();
        if (state.running && !state.adjustable()) return;
        if (options.shared && !state.connection.sharedSwitch && slot!=state.connection.slot) return;
        update([&](View& v){v.selected=slot;v.requestedEngine.clear();v.draft=v.preset.value_or(v.connection.tuning);resetForm(v);});
    }
};
Controller client;

enum class Panel { None, Server, Preferences, Close, Details, Keys, About, Embedder, Inference, Diagnostics, Effects };
struct Anchor { float x=0,y=0,w=0,h=0; };
struct ChoiceList {
    std::vector<std::string> items;
    int selected=-1, current=0, first=0, visible=7;
    Anchor anchor;
    std::shared_ptr<const vc::Catalog> models;
    struct Voice { int slot; std::string name, format; bool enabled; int family=0; };
    std::vector<Voice> voices;
    std::vector<Voice> library;
    std::vector<std::string> labels;
    std::vector<int> indices;
    int original=-1, family=0;
    bool hasFamily(int n) const {
        return !n || std::any_of(library.begin(),library.end(),[n](const Voice& v){return v.family==n;});
    }
    void filter(int n) {
        if (library.empty() || !hasFamily(n)) return;
        family=n;
        voices.clear(); items.clear(); indices.clear(); selected=-1;
        for (int i=0;i<int(library.size());++i) if (!n || library[i].family==n) {
            if (i==original) selected=int(items.size());
            voices.push_back(library[i]); items.push_back(labels[i]); indices.push_back(i);
        }
        current=std::max(selected,0);
        first=std::max(current-3,0);
        visible=std::min(6,int(items.size()));
    }
    bool disabled(int i) const {return !voices.empty() && !voices.at(i).enabled;}
    std::function<void(int)> select;
    void move(int target) {
        current=std::clamp(target,0,int(items.size())-1);
        first=std::clamp(first,current-visible+1,current);
    }
    bool open() const { return !items.empty(); }
};
struct Overlay {
    static constexpr int guideTab=3, tabCount=4;
    int notice=0, page=0, infoTab=0;
    bool guiding() const { return panel==Panel::About && infoTab==guideTab; }
    void selectTab(int tab) {
        infoTab=tab;
        notice=tab==2?1:0;
        page=0;
        infoFeedback.clear();
        error.clear();
    }
    std::string infoFeedback;
    std::shared_ptr<core::render::ImageStream> aboutLogo;
    std::string embedder;
    std::string profile;
    std::string runtime;
    std::string weights;
    vc::HybridRoute stages;
    int preferredCard=-1;
    bool advanced=false;
    bool liveProfile=false;
    std::optional<vc::Tuning> liveWindow;
    Panel panel=Panel::None;
    Anchor anchor;
    ChoiceList menu;
    bool remember=false;
    vc::CloseAction close=vc::CloseAction::Tray;
    vc::Hotkeys::Bindings keys{};
    std::string name,description,error;
    std::string localPort;
    vc::ServerDeviceInfo devices;
    desktop::Peer server=desktop::Peer::Missing;
    ULONGLONG nextProbe=0;
    bool confirmStart=false;
    bool active() const {return menu.open() || panel!=Panel::None;}
    void dismiss() {
        if(menu.open()) menu={};
        else {
            if(panel==Panel::Keys && client.hotkeys) client.hotkeys->editing(false);
            panel=Panel::None;
            aboutLogo.reset();
            error.clear();
        }
        requestUpdate();
    }
    void begin(Panel next) {
        menu={};
        if(panel!=Panel::None) dismiss();
        panel=next;
        if(next==Panel::Inference) {
            const auto v=client.read();
            const auto& plan=v.connection.inference;
            liveProfile=v.running;
            liveWindow.reset();
            if (liveProfile && v.canChangeWindow())
                liveWindow=v.connection.canSwitchWindow(v.draft)?v.draft:v.connection.tuning;
            profile=liveProfile?plan.profile:plan.beatrice?client.desktop.beatriceProfile:client.desktop.hybridProfile;
            runtime=plan.runtimeControls && !plan.beatrice?client.desktop.hybridRuntime:"";
            weights=plan.defaultWeights.empty() || plan.beatrice || (liveProfile && !plan.liveWeights)?"":
                liveProfile?plan.weights:client.desktop.hybridWeights.empty()?plan.defaultWeights:client.desktop.hybridWeights;
            advanced=false;
            const auto base=plan.followProfile();
            stages=vc::hybridRoute(profile.empty()?base:profile).value_or(vc::HybridRoute{"c","c","c"});
            preferredCard=-1;
            for (const auto& t:stages) if (vc::cudaIndex(t)>=0) {preferredCard=vc::cudaIndex(t); break;}
        }
        if(next==Panel::Server) {
            nextProbe=0;
            localPort=client.options.target.remote()?std::to_string(client.desktop.port):client.port;
            devices=client.read().connection.serverDevice;
            confirmStart=false;
        }
        if(next==Panel::About) aboutLogo=vc::brand();
        selectTab(0);
        remember=false;
        close=vc::CloseAction::Tray;
        if(next==Panel::Keys && client.hotkeys) {
            keys=client.hotkeys->bindings();
            client.hotkeys->editing(true);
            error=client.hotkeys->error(language.load());
        }
        requestUpdate();
    }
    void choose(int i) {
        if(i<0 || i>=int(menu.items.size()) || menu.disabled(i)) return;
        auto fn=std::move(menu.select);
        if (!menu.indices.empty()) i=menu.indices.at(i);
        menu={};
        fn(i);
        requestUpdate();
    }
    bool key(const eui::KeyEvent& key) {
        using K=eui::InputKey;
        if(!active()) return false;
        if(key.key==K::Escape && key.action==eui::KeyAction::Press) dismiss();
        else if(panel==Panel::About && !menu.open()) {
            if(key.key==K::Right || key.key==K::Left)
                selectTab((infoTab+(key.key==K::Right?1:tabCount-1))%tabCount);
            if(guiding() && key.key==K::F5 && key.action==eui::KeyAction::Press && !client.probing)
                client.probe();
            if((infoTab==1 || infoTab==2) && key.key==K::PageDown) ++page;
            if(key.key==K::PageUp) page=std::max(0,page-1);
        }
        else if(menu.open()) {
            switch(key.key) {
            case K::Up: menu.move(menu.current-1); break;
            case K::Down: menu.move(menu.current+1); break;
            case K::Home: menu.move(0); break;
            case K::End: menu.move(int(menu.items.size())-1); break;
            case K::PageUp: menu.move(menu.current-menu.visible); break;
            case K::PageDown: menu.move(menu.current+menu.visible); break;
            case K::Enter: case K::NumpadEnter: case K::Space:
                if(key.action==eui::KeyAction::Press) choose(menu.current);
                break;
            default: break;
            }
        }
        requestUpdate();
        return true;
    }
};
Overlay overlay;

void menuChoice(std::vector<std::string> items,int index,std::function<void(int)> apply,std::shared_ptr<const vc::Catalog> models={}) {
    if(items.empty()) return;
    auto& m=overlay.menu;
    m={};
    m.items=std::move(items);
    m.anchor=overlay.anchor;
    m.selected=index>=0 && index<int(m.items.size())?index:-1;
    m.current=std::max(0,m.selected);
    m.first=std::max(0,m.current-3);
    m.select=std::move(apply);
    m.models=models;
    requestUpdate();
}

std::vector<std::string> languageChoices() {
    return {"简体中文","日本語","English",tr("跟随系统")};
}

void chooseLanguage() {
    menuChoice(languageChoices(),client.desktop.language,[](int choice){
        client.desktop.language=choice;
        setLanguage(desktop::displayLanguage(choice));
        client.captureSettings();
    });
}

void chooseFile(bool save);
void dispatch(vc::HotAction action);
void onKey(const eui::KeyEvent& key) {
    using K = eui::InputKey;
    if (!key.isDown() || overlay.key(key)) return;
    auto& c = client;
    if (key.modifiers.shift || key.modifiers.alt || key.modifiers.super) return;
    if (key.modifiers.control) {
        if (key.action!=eui::KeyAction::Press) return;
        if (key.key == K::Digit1) c.setMode(false);
        if (key.key == K::Digit2) c.setMode(true);
        if (key.key == K::Digit3) c.settings();
        if (key.key == K::Digit4) c.settings(true);
        if (key.key == K::O && !c.read().running && !c.live && !c.studio) chooseFile(false);
    } else if (key.key == K::Escape && key.action==eui::KeyAction::Press) {
        if (c.read().running) c.cancel.store(true);
    } else if (key.action==eui::KeyAction::Press && !c.read().running && key.key==K::F5) {
        c.probe();
    } else if (key.action==eui::KeyAction::Press && key.key==K::F7) {
        c.resetBuffer();
    } else if (key.action==eui::KeyAction::Press && c.studio && key.key==K::F6) {
        c.run(Job::Apply);
    } else if (key.action==eui::KeyAction::Press && !c.read().running && key.key==K::F9 &&
               !c.live && !c.studio && c.read().progress.phase!="complete" && !c.options.source.empty() && !c.options.destination.empty()) {
        c.run(Job::File);
    }
    requestUpdate();
}

void setSource(const fs::path& path) {
    auto& o = client.options;
    client.resetTask();
    o.source = fs::absolute(path);
    o.destination = o.source;
    o.destination.replace_extension(L"converted.wav");
}

// File association/drag-and-drop onto the EXE only preselects the WAV.
// Never infer consent to start recording or to reset the Host's stream.
void dropFile(GLFWwindow*, int count, const char** files) {
    if(overlay.active()) return;
    if (client.read().running) return;
    client.setMode(false);
    try {
        if (count != 1 || _wcsicmp(fs::u8path(files[0]).extension().c_str(),L".wav") != 0)
            throw std::invalid_argument(tr("请一次拖入一个 WAV 文件"));
        setSource(fs::u8path(files[0]));
    } catch (const std::exception& e) {
        client.resetTask();
        client.update([&](View& v){v.error=e.what();});
    }
}

void captureWindow(GLFWwindow* window) {
    if (!window || !client.prefs || glfwGetWindowAttrib(window,GLFW_ICONIFIED) ||
        glfwGetWindowAttrib(window,GLFW_MAXIMIZED)) return;
    auto& b=client.desktop.bounds;
    glfwGetWindowPos(window,&b.x,&b.y);
    glfwGetWindowSize(window,&b.width,&b.height);
}

vc::WindowFrame frame;
bool systemDark=false, motionEnabled=false;
void refreshSystemTheme() {
    BOOL animations=FALSE;
    HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW)};
    const bool enabled=SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&animations,0) && animations &&
        !(SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0) && (contrast.dwFlags&HCF_HIGHCONTRASTON));
    if (motionEnabled!=enabled) {
        motionEnabled=enabled;
        requestUpdate();
    }
    const bool dark=vc::systemUsesDarkTheme();
    if(systemDark!=dark) {
        systemDark=dark;
        if(client.desktop.theme==vc::ThemeMode::System) requestUpdate();
    }
}
std::shared_ptr<core::render::ImageStream> logo;
void startWindow() {
    auto* window=glfwGetCurrentContext();
    if (window) {
        logo=vc::brand();
        frame.themeChanged=refreshSystemTheme;
        refreshSystemTheme();
        glfwSetDropCallback(window,dropFile);
        if(!frame.attach(glfwGetWin32Window(window)))
            glfwSetWindowAttrib(window,GLFW_DECORATED,GLFW_TRUE);
    }
#ifdef VC_RENDER_FIXTURE
    return; // No settings, device queries or network I/O in the framebuffer test.
#endif
    try {
        auto prefs=std::make_unique<vc::Preferences>(vc::appDirectory(),[]{requestUpdate();});
        client.desktop=prefs->load(client.options);
        client.prefs=std::move(prefs);
        client.port=std::to_string(client.desktop.port);
        client.live=client.desktop.page==1;
        client.studio=client.desktop.page>=2;
        client.processing=client.desktop.page==3;
        setLanguage(desktop::displayLanguage(client.desktop.language));
    } catch (...) {
        client.settingsUnavailable=true;
        setLanguage(desktop::displayLanguage(desktop::systemLanguage));
    }
    try {
        client.hotkeys=std::make_unique<vc::Hotkeys>(vc::appDirectory()/"config");
        client.hotkeys->onReady([]{
            while(auto action=client.hotkeys->poll()) {
                // Keep live stop, buffer reset and recording controls available over menus.
                if(!overlay.active() || (client.read().streaming &&
                    (*action==vc::HotAction::ToggleLive || *action==vc::HotAction::Reset ||
                     (*action==vc::HotAction::Record && client.recorder.active())))) dispatch(*action);
            }
            requestUpdate();
        });
    } catch (...) { client.settingsUnavailable=true; }
    if (window) try {
        client.tray=std::make_unique<vc::Tray>(glfwGetWin32Window(window),client.desktop.closeAction,
            []{client.captureSettings(); requestUpdate();},
            [window]{glfwSetWindowShouldClose(window,GLFW_TRUE); glfwPostEmptyEvent();},
            []{
                std::lock_guard lock(client.mutex);
                const auto& v=client.view;
                std::string state;
                if(v.streaming) state=tr(v.progress.passthrough?"直通已开启":"实时变声");
                else if(v.running && v.progress.phase=="running") state=tr("正在转换");
                if(client.recorder.active()) state+="  ·  "+tr("正在录制主输出");
                return state;
            },[]{
                if(overlay.panel==Panel::None) overlay.begin(Panel::Close);
                else if(overlay.panel!=Panel::Close) overlay.dismiss();
            },[]{
                auto mode=client.desktop.theme;
                return mode==vc::ThemeMode::Dark || (mode==vc::ThemeMode::System && vc::systemUsesDarkTheme());
            });
    } catch (...) { client.update([](View& v){v.error=tr("系统托盘不可用");}); }
#ifndef VC_RENDER_FIXTURE
    if(window) instance.attach(glfwGetWin32Window(window));
#endif
    if (window && client.prefs) {
        auto b=client.desktop.bounds;
        int count=0;
        auto monitors=glfwGetMonitors(&count);
        for (int i=0;i<count && b.width>=200 && b.height>=200;++i) {
            int x,y,w,h;
            glfwGetMonitorWorkarea(monitors[i],&x,&y,&w,&h);
            if (b.x+100<=x || b.x>=x+w-100 || b.y<y || b.y>=y+h-60) continue;
            b.width=std::min(w,b.width);
            b.height=std::min(std::max(1,h),b.height);
            glfwSetWindowPos(window,std::clamp(b.x,x,x+w-b.width),
                             std::clamp(b.y,y,std::max(y,y+h-b.height)));
            glfwSetWindowSize(window,b.width,b.height);
            break;
        }
        glfwSetWindowPosCallback(window,[](GLFWwindow* win,int,int){
            captureWindow(win);
            client.captureSettings();
        });
    }
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return;
    try {
        for (int i=1; i<argc; ++i) {
            const std::wstring arg=argv[i];
            if (arg==L"--shared") {
                client.options.shared=true;
            } else if (arg==L"--local-server") {
                // Only a joint launch follows the local Server. Standalone launches keep Client preferences.
                const desktop::App app(true);
                const auto base=app.source.empty()?app.root.parent_path()/L"Server":app.source;
                const auto data=app.source.empty()?base:base/L".runtime/offline";
                for(const auto& path:{data/L"state/listener.json",base/L".runtime/server-gui/settings.json"}) {
                    std::error_code ec;
                    if(!desktop::localPath(path) || !desktop::file(path) || fs::file_size(path,ec)>65536 || ec) continue;
                    std::ifstream in(path,std::ios::binary);
                    const auto settings=nlohmann::json::parse(in,nullptr,false);
                    if(!settings.contains("port") || !settings.at("port").is_number_unsigned()) continue;
                    const auto port=settings.at("port").get<unsigned long long>();
                    if(port>0 && port<=65535) { client.port=std::to_string(port); break; }
                }
            } else if (arg==L"--port" && i+1<argc) {
                std::wstring number=argv[++i];
                if (number.empty() || number.size()>5 || number.find_first_not_of(L"0123456789")!=std::wstring::npos)
                    throw std::invalid_argument("Invalid port");
                client.port=fs::path(number).u8string();
            } else if (_wcsicmp(fs::path(arg).extension().c_str(),L".wav")==0) {
                client.live=client.studio=client.processing=false;
                setSource(arg);
            } else throw std::invalid_argument("Usage: VoiceChangerNative.exe [--shared] [--port N] [input.wav]");
        }
    } catch (const std::exception& e) { client.view.error=e.what(); }
    LocalFree(argv);
    if (client.view.error.empty()) {
        client.probe();
        if (client.desktop.firstRun && !client.options.shared && client.options.source.empty()) {
            overlay.begin(Panel::About);
            overlay.selectTab(Overlay::guideTab);
        }
    }
}

void chooseFile(bool save) {
    wchar_t path[32768]{};
    OPENFILENAMEW d{};
    d.lStructSize = sizeof d;
    d.hwndOwner = GetActiveWindow();
    d.lpstrFilter = L"WAV (*.wav)\0*.wav\0\0";
    d.lpstrFile = path;
    d.nMaxFile = 32768;
    d.lpstrDefExt = L"wav";
    const auto title=fs::u8path(save?tr("选择新文件名（保留现有文件）"):tr("选择输入 WAV")).wstring();
    d.lpstrTitle=title.c_str();
    d.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | (save ? 0 : OFN_FILEMUSTEXIST);
    if (save ? GetSaveFileNameW(&d) : GetOpenFileNameW(&d)) {
        if (save) client.options.destination = path;
        else setSource(path);
        client.resetTask();
    }
    requestUpdate();
}

// Optional migration and backup of legacy device profiles.
using vc::routeProfile;
using vc::readRoutes;
void profile(bool save) {
    wchar_t path[32768]{};
    OPENFILENAMEW d{};
    d.lStructSize=sizeof d;
    d.hwndOwner=GetActiveWindow();
    d.lpstrFilter=L"Voice Changer devices (*.json)\0*.json\0\0";
    d.lpstrFile=path;
    d.nMaxFile=32768;
    d.lpstrDefExt=L"json";
    d.Flags=OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | (save?OFN_OVERWRITEPROMPT:OFN_FILEMUSTEXIST);
    if (!(save?GetSaveFileNameW(&d):GetOpenFileNameW(&d))) return;
    auto& o=client.options;
    try {
        if (_wcsicmp(fs::path(path).extension().c_str(),L".json")!=0)
            throw std::runtime_error(tr("请选择 JSON 文件"));
        if (save) {
            const auto j=routeProfile(o);
            std::ofstream out(fs::path(path),std::ios::binary);
            out << j.dump(2);
            out.close();
            if (!out) throw std::runtime_error(tr("设备配置保存失败"));
            client.update([](View& v){v.progress.phase="saved";v.error.clear();});
        } else {
            if (fs::file_size(path)>8192) throw std::runtime_error(tr("无效的设备配置"));
            std::ifstream in(fs::path(path),std::ios::binary);
            o=readRoutes(nlohmann::json::parse(in),o);
            client.run(Job::Scan);
        }
    } catch (const std::exception& error) {
        client.update([&](View& v){v.error=error.what();});
    }
}

std::string routeLabel(const View& v,const vc::Endpoint& item) {
    // Windows permits duplicate friendly names. Use enough of the stable
    // WASAPI identifier to distinguish them even when the list is reordered.
    size_t suffix = 0;
    for (const auto& other : v.endpoints) {
        if (item.capture!=other.capture || item.id==other.id || item.name!=other.name) continue;
        size_t same=0;
        while (same<std::min(item.id.size(),other.id.size()) &&
               item.id[item.id.size()-1-same]==other.id[other.id.size()-1-same]) ++same;
        suffix=std::max(suffix,same+1);
    }
    if (!suffix) return item.name;
    size_t start=item.id.size()-std::min(item.id.size(),std::max<size_t>(9,suffix));
    while (start>0 && (item.id[start]&0xc0)==0x80) --start;
    return "["+item.id.substr(start)+"]  "+item.name;
}
std::string endpointName(const View& v,const std::string& id,bool capture, bool optional) {
    if (id.empty()) return optional ? tr("关闭") : tr("选择设备");
    if (id == "default") return tr("跟随系统默认");
    for (auto& item : v.endpoints) if (capture == item.capture && item.id == id) return routeLabel(v,item);
    return tr("设备不可用，请刷新");
}
void selectEndpoint(std::string& id, bool capture, bool optional) {
    int selected=-1;
    std::vector<std::string> ids,names;
    auto add=[&](const std::string& key,const std::string& name){
        if(key==id) selected=int(ids.size());
        ids.push_back(key);
        names.push_back(name);
    };
    if (optional) add("", tr("关闭监听"));
    add("default", tr("跟随系统默认"));
    const auto view = client.read();
    for (const auto& item : view.endpoints)
        if (capture == item.capture) add(item.id, routeLabel(view,item));
    menuChoice(std::move(names),selected,[&id,ids=std::move(ids)](int i){
        if(!client.read().running) { id=ids.at(i); client.resetTask(); }
    });
}

// UI-only helpers. Audio callbacks never reference a widget or a window.
constexpr Color rgb(unsigned n) {
    return {((n>>16)&255)/255.f, ((n>>8)&255)/255.f, (n&255)/255.f, 1};
}
// The palette is only used on the UI thread. Keep the brand bar dark in both modes.
using Palette=vc::Palette<Color,rgb>;
Palette lightPalette{false}, darkPalette{true};
Palette palette=lightPalette;
constexpr auto white=rgb(0xffffff);

std::string userError(const std::string& error) {
    auto has=[&](const char* term){return error.find(term)!=std::string::npos;};
    if (has("AFX missing")) return tr("请安装匹配显卡的 NVIDIA Audio Effects SDK，重启客户端后再开启。");
    if (has("AFX")) return tr("AFX 不可用，请检查驱动和运行包，或关闭降噪。");
    if (has("Previous model could not be restored")) return tr("回退失败，已停止输出。按 F5 重新检查模型");
    if (has("shared_capacity")) return tr("共享通道已满，请稍后重试");
    if (has("shared_overload")) return tr("服务端负载过高，请稍后重试");
    if (has("shared_memory")) return tr("服务端内存不足，请稍后重试");
    if (has("shared_vram")) return tr("服务端显存不足，请稍后重试");
    if (has("Hybrid weight")) return tr("所选权重不可用，请在推理设置中重新选择");
    if (has("shared_cold")) return tr("请在服务端空闲时预热该模型");
    if (has("Hybrid inference failed") || has("inference_failed")) return tr("服务端推理失败，请检查模型和推理设备");
    if (has("shared_profile") || has("Hybrid profile") || has("shared_runtime") || has("Hybrid runtime"))
        return tr("请按 F5 刷新并重新选择推理方案");
    if (has("shared_switch_unconfirmed")) return tr("无法确认切换结果，已停止输出");
    if (has("shared_switch_failed")) return tr("首次推理失败");
    if (has("shared_slot_unavailable") || has("shared_model_unavailable")) return tr("共享模型不可用，请按 F5 刷新");
    if (has("shared_unavailable") || has("Shared mode unavailable")) return tr("共享不可用，请检查服务端授权");
    if (has("WinHTTP error 12175") || has("WinHTTP error 12045")) return tr("无法验证服务器证书，请核对地址和证书");
    if (has("HTTP 401")) return tr("连接码已失效，请从服务器重新复制");
    if (has("HTTP 403")) return tr("服务器未授权此操作");
    if (has("embedder_failed")) return tr("嵌入器验证失败，已保留原设置");
    if (has("embedder_incompatible")) return tr("嵌入器维度不兼容或缺少权重");
    if (has("embedder_inactive")) return tr("请先停止服务端音频并关闭直通模式");
    if (has("VCC rejected setting") || has("VCC backend error") || has("model_update_failed"))
        return tr("服务端未能加载模型或参数");
    if (has("new destination")) return tr("请指定尚不存在的新文件或文件夹");
    if (has("Invalid model name") || has("invalid_metadata")) return tr("名称最多 128 字，描述最多 2048 字");
    if (has("Unsupported existing metadata")) return tr("旧模型资料超出编辑范围，已保留原文");
    if (has("session_expired") || has("Host or Worker changed") || has("Host, Worker or model configuration changed"))
        return tr("服务会话已失效，请重新连接");
    if (has("readback failed") || has("configuration changed")) return tr("请按 F5 核对当前设置和模型");
    if (has("occupied") || has("changed model slot")) return tr("槽位已变化，请按 F5 刷新");
    if (has("Invalid index file")) return tr("索引格式或维度与模型不匹配");
    if (has("Invalid model cover")) return tr("封面无效，请检查图片格式和尺寸");
    if (has("Invalid model file") || has("model file extension")) return tr("请检查文件格式、大小和文件名");
    if (has("invalid_model")) return tr("请选择有效的 RVC 模型或 Beatrice V2 ZIP");
    if (has("invalid_calibration")) return tr("请检查校准 WAV 格式和时长");
    if (has("beatrice_unavailable")) return tr("请检查服务端的 Beatrice 推理引擎");
    if (has("pth_export_failed")) return tr("PTH 转换失败，请检查模型和 VCC 环境");
    if (has("pth_export_unavailable")) return tr("导入 PTH 需要本地 RVC 转换环境");
    if (has("hybrid_incompatible")) return tr("请检查 RVC v2 模型与当前 Hybrid 版本是否兼容");
    if (has("invalid_onnx")) return tr("请选择兼容的 RVC ONNX 模型");
    if (has("unsupported_model")) return tr("模型或精度不受支持，请检查服务端版本");
    if (has("conversion_failed")) return tr("转换失败，请检查模型和精度后重试");
    if (has("transfer_interrupted")) return tr("传输中断，请按 F5 核对模型后再试");
    if (has("invalid_index")) return tr("索引格式或维度与模型不匹配");
    if (has("invalid_icon")) return tr("封面无效，请检查图片格式和尺寸");
    if (has("slot_changed") || has("slot_occupied") || has("Slot changed")) return tr("槽位已变化，请按 F5 刷新");
    if (has("active_model")) return tr("请先切换到其他模型");
    if (has("invalid_file")) return tr("请检查文件格式、大小和文件名");
    if (has("operation_cancelled")) return tr("操作已取消，按 F5 核对模型状态");
    if (has("storage_error")) return tr("保存失败，请检查服务端磁盘和权限");
    if (has("upload_expired") || has("incomplete_upload")) return tr("上传中断，请重新导入");
    if (has("Host session support required")) return tr("请用 StartServer.bat 重启新版服务，启用通道保护");
    if (has("session_busy")) return tr("通道占用中，请停止其他转换，稍后重试");
    if (has("VCC audio channel") || has("VCC audio upgrade") || has("Stale VCC audio"))
        return tr("服务会话已失效，请重新连接");
    if (has("Invalid PCM stream") || has("Invalid VCC metric") || has("PCM response") || has("PCM frame"))
        return tr("数据格式异常，请检查配置或服务版本");
    if (has("block size") || has("4096")) return tr("请在模型设置中选择受支持的音频分块");
    if (has("VCC Worker failed")) return tr("引擎启动失败，请查看服务端日志");
    if (has("VCC model not ready") || has("Model settings unavailable"))
        return tr("请在模型设置中选择可用模型并按 F6 应用");
    if (has("VCC Worker stopped")) return tr("引擎已停止，请在服务端启动服务");
    if (has("VCC Worker not ready")) return tr("引擎尚未就绪，准备完成后请重试");
    if (has("Stale VCC telemetry")) return tr("引擎暂未响应，请稍后重试");
    if (has("WinHTTP") || has("timed out") || has("telemetry") || has("Worker"))
        return tr("请核对服务器地址和端口后重试");
    if (has("output file") || has("overwriting") || has(".part") || has("Output must"))
        return tr("无法新建输出文件，请换一个文件名或保存位置");
    if (has("write WAV") || has("seek WAV") || has("flush WAV")) return tr("无法写入文件，请检查剩余空间和目录权限");
    if (has("WAV") || has("Non-finite input")) return tr("请检查文件是否完整，并选择有效的 PCM WAV");
    if (has("same endpoint")) return tr("主输出和耳机监听需要使用不同的播放设备");
    if (has("passThrough")) return tr("请在服务端关闭直通模式后重试");
    if (has("recordIO")) return tr("请在服务端停止录音后重试");
    if (has("busy") || has("already running")) return tr("音频通道被占用，请先停止其他转换");
    if (has("not ready")) return tr("请在服务端加载可用模型");
    if (has("System suspended") || has("Clock discontinuity"))
        return tr("音频已停止，请确认设备后重新开始");
    if (has("Default input changed") || has("Default output changed") ||
        has("interrupted") || has("stalled") || has("unavailable") || has("WASAPI"))
        return tr("请刷新设备列表并重新选择设备");
    if (has("overflow") || has("Late audio")) return tr("声音处理跟不上输入，请检查推理速度后重试");
    if (has("[json.")) return tr("数据格式异常，请检查配置或服务版本");
    return error;
}

std::string timeText(std::uint64_t frames) {
    auto seconds=frames/48000;
    return std::to_string(seconds/60)+(seconds%60<10?":0":":")+std::to_string(seconds%60);
}

bool available(const View& v, const std::string& id, bool input) {
    return id=="default" || std::any_of(v.endpoints.begin(),v.endpoints.end(),
        [&](const auto& e){ return e.capture==input && e.id==id; });
}

std::string routeHint(const View& v,const vc::Options& o) {
    if (!available(v,o.input,true)) return tr("请刷新设备并选择麦克风");
    if (!available(v,o.output,false)) return tr("请选择接收变声的主输出设备");
    if (!o.monitor.empty() && !available(v,o.monitor,false)) return tr("请重新选择耳机或关闭监听");
    if (o.monitor==o.output) return tr("请为耳机监听选择与主输出不同的设备");
    return {};
}

std::string stateText(const View& v) {
    const auto& phase=v.progress.phase;
    if (!v.error.empty()) {
        if (v.error=="VCC Worker not ready") return tr("正在准备引擎");
        if (v.error.find("WinHTTP")!=std::string::npos) return tr("连接失败");
        return tr("需要处理");
    }
    if (v.commandPending) return tr("正在应用设置");
    if (phase=="resetting") return tr("正在清理缓冲");
    if (phase=="applying") return tr("正在应用设置");
    if (phase=="library") return tr("正在处理模型");
    if (phase=="connecting") return tr("正在连接");
    if (phase=="preparing") return tr("正在准备推理档位，首次编译可能需要几十秒");
    if (phase=="scanning") return tr("正在查找设备");
    if (phase=="afx") return tr("正在加载 NVIDIA 降噪，首次可能需要数十秒");
    if (phase=="warming") return tr("正在预热模型");
    if (phase=="running") return client.live?tr("麦克风已开启"):tr("正在转换");
    if (phase=="complete") return tr("已保存");
    if (phase=="stopped") return tr("已停止");
    if (phase=="saved") return tr("配置已保存");
    if (phase=="scanned") return tr("设备已刷新");
    if (v.connection.instance.empty()) return tr("等待连接");
    if (v.connection.serverDevice.active) return tr("服务器音频运行中");
    if (v.connection.busy) return tr("通道占用中");
    if (v.connection.passthrough) return tr("直通已开启");
    return v.connection.ready?tr("模型已就绪"):tr("等待加载模型");
}

using Action=std::function<void()>;
auto navy=rgb(palette.tone.nav), mint=rgb(palette.tone.light), navActive=rgb(palette.tone.active);
enum class Style { Plain, Outline, Primary, Soft, Danger, Selected, Nav, Current };
// Each control consumes its own one-shot stream. Rebind on remount, even
// when the decoded frame is still in the cache and the model has not changed.
struct CoverControl {
    vc::Artwork pixels;
    std::shared_ptr<core::render::ImageStream> stream;
    bool visible=false;
    auto bind(const vc::Artwork& image) {
        visible=true;
        if (pixels!=image || !stream) {
            pixels=image;
            stream=image?vc::stream(image):nullptr;
        }
        return stream;
    }
    void endFrame() {
        if (!visible) {pixels.reset();stream.reset();}
        visible=false;
    }
};
CoverControl studioArt,libraryArt,liveArt;

// Stage only the newly visible controls. EUI interpolates on the render clock
// without recomposing on every tick or keeping a second set of clickable controls.
struct PageMotion {
    int page=-1, dialog=0;
    bool menu=false;
    bool bodyPending=false, dialogPending=false, menuPending=false;

    void enter(eui::Ui& ui,std::size_t first,bool changed,bool& pending,float y,float duration) {
        if (!motionEnabled) {pending=false;return;}
        if (!changed && !pending) return;
        pending=changed;
        const auto& roots=ui.roots();
        for (auto i=first;i<roots.size();++i) {
            auto& item=*roots[i];
            if (changed) {
                item.transform.translate.y+=y;
                item.opacity*=.62f;
            } else {
                auto& t=item.transition;
                const auto props=t.enabled?t.properties:eui::AnimProperty::None;
                t=eui::Transition::make(duration,eui::Ease::OutCubic);
                t.animate(props | eui::AnimProperty::Transform | eui::AnimProperty::Opacity);
            }
        }
        if (changed) requestUpdate();
    }
};
PageMotion motion;

struct Layout {
    eui::Ui& ui;
    float s, left, top;
    // Space rows out when the live toolbar is absent. Keep controls, artwork
    // and type at the same scale on every tab, including during live editing.
    float rows=1;
    float row(float y,float h) const { return top+((y+h/2)*rows-h/2)*s; }
    void box(const std::string& id,float x,float y,float w,float h,Color fill,float r=0,bool stroke=false) {
        auto b=ui.rect(id);
        b.position(left+x*s,top+y*s*rows).size(w*s,h*s*rows).color(fill).radius(r*s);
        if(stroke) b.border(s,palette.line);
        b.build();
    }
    // A moving segment communicates an unknown duration without inventing a percentage.
    void waiting(const std::string& id,float x,float y,float w,Color tint) {
        float t=motionEnabled?.5f-.5f*float(std::cos(double(GetTickCount64()%1400)*(6.283185307/1400.))):.5f;
        box(id,x+.72f*w*t,y,w*.28f,3,tint,1.5f);
        if(motionEnabled)requestUpdate();
    }
    void tile(const std::string& id,float x,float y,float size,Color fill,float r) {
        ui.rect(id).position(left+x*s,row(y,size)).size(size*s,size*s).color(fill).radius(r*s).build();
    }
    void text(const std::string& id,float x,float y,float w,float h,const std::string& value,
              float size=15,Color color=palette.ink,int weight=400,int align=0) {
        ui.text(id).position(left+x*s,row(y,h)).size(w*s,h*s).text(value)
          .horizontalAlign(align==1?eui::HorizontalAlign::Center:align==2?eui::HorizontalAlign::Right:eui::HorizontalAlign::Left)
          .verticalAlign(eui::VerticalAlign::Center).fontSize(size*s*1.13f).fontWeight(weight).color(color)
          .maxLines(1).overflow(eui::overflow::Ellipsis).build();
    }
    void icon(const std::string& id,float x,float y,float size,const std::string& path,Color color) {
        const std::string svg=R"(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24"><path fill="none" stroke="white" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" d=")"
            +path+R"("/></svg>)";
        ui.svg(id).source(svg).position(left+x*s,row(y,size)).size(size*s,size*s).tint(color).build();
    }
    void button(const std::string& id,float x,float y,float w,float h,const std::string& title,Action fn,
                bool enabled=true,Style style=Style::Outline,const std::string& name={},bool marked=false) {
        const bool solid=style==Style::Primary || style==Style::Danger;
        const bool selected=style==Style::Selected || style==Style::Current;
        const bool nav=style==Style::Nav || style==Style::Current;
        Color bg=style==Style::Danger?palette.red:solid?palette.accent:style==Style::Soft?palette.tint:style==Style::Plain?palette.canvas:palette.paper;
        Color fg=solid?palette.onSolid:selected || style==Style::Soft?palette.accent:style==Style::Plain?palette.muted:palette.ink;
        if (!enabled && !selected && style!=Style::Soft) {bg=palette.disabled;fg=palette.muted;}
        if(nav) {
            bg=selected?navActive:navy;
            fg=selected?mint:enabled?rgb(0xdcebf2):rgb(0x88a0b2);
        }
        auto b=ui.rect(id);
        b.position(left+x*s,row(y,h)).size(w*s,h*s).radius(9*s)
         .states(bg,!enabled?bg:nav?navActive:style==Style::Danger?palette.dangerHover:solid?palette.primaryHover:palette.hover,
                    !enabled?bg:nav?navActive:style==Style::Danger?palette.dangerPressed:solid?palette.primaryPressed:palette.pressed)
         .accessible(eui::AccessibleRole::Button,name.empty()?title:name).accessibleSelected(selected || marked);
        if (motionEnabled) b.transition(.085f,eui::Ease::OutCubic).animate(eui::AnimProperty::Color);
        if (style==Style::Outline || (selected && !nav)) b.border(s,palette.line);
        const Anchor anchor{left+x*s,row(y,h),w*s,h*s};
        if(enabled) b.cursor(eui::CursorShape::Hand).onClick([fn,anchor]{
            overlay.anchor=anchor;
            fn();
            requestUpdate();
        });
        b.build();
        if(style==Style::Current) {
            auto marker=ui.rect("tab.marker");
            marker.position(left+(x+w/2-10)*s,top+(y+h-3)*s).size(20*s,3*s).color(mint).radius(1.5f*s);
            if(motionEnabled) marker.transition(.23f,eui::Ease::OutCubic).animate(eui::AnimProperty::Frame);
            marker.build();
        }
        text(id+".label",x+4,y,w-8,h,title,nav?14:solid?18:16,fg,solid||selected?650:500,1);
    }
};

constexpr auto micPath="M9 5a3 3 0 0 1 6 0v7a3 3 0 0 1-6 0z M5 11v1a7 7 0 0 0 14 0v-1 M12 19v3 M9 22h6";
constexpr auto speakerPath="M3 9h4l5-4v14l-5-4H3z M16 8q4 4 0 8 M19 5q7 7 0 14";
constexpr auto headsetPath="M3 16v-4a9 9 0 0 1 18 0v4 M3 13h4v8H5a2 2 0 0 1-2-2z M21 13h-4v8h2a2 2 0 0 0 2-2z";
constexpr auto filePath="M5 3h9l5 5v13H5z M14 3v5h5 M9 13v3 M12 11v7 M15 13v3";
constexpr auto folderPath="M2 7V5h8l2 2h10v13H2z M2 10h20";

// Decorative waveform only. Signal measurements use a separate labelled meter.
void waveform(Layout& l,float x,float y,float w,bool compact) {
    const int count=int(w/6);
    for(int i=0;i<count;++i) {
        const float t=(i+.5f)/count;
        const float edge=std::min(t,1-t);
        if (edge>.35f) continue;
        const float a=std::exp(-std::pow((edge-.13f)/.094f,2.f));
        const float b=std::exp(-std::pow((edge-.26f)/.043f,2.f));
        const float h=3+(compact?.58f:1.f)*(106*a+35*b)*(.61f+.29f*std::sin(i*1.71f)+.1f*std::cos(i*.63f));
        const float m=.88f*a+.3f*b;
        const Color wave=palette.dark
            ? (t<.5f?Color{.39f+.68f*m,.23f+.21f*m,.36f+.24f*m,1}
                    :Color{.08f+.19f*m,.31f+.61f*m,.41f+.62f*m,1})
            : (t<.5f?Color{1.f,.84f-.50f*m,.87f-.37f*m,1}
                    :Color{.67f-.72f*m,.92f-.21f*m,.96f-.18f*m,1});
        l.box("wave."+std::to_string(i),x+t*w-1.6f,y-h/2,3.2f,h,wave,1.6f);
    }
}

void revealOutput() {
    const auto& file=client.options.destination;
    // Select the saved item in Explorer. Never open or play the WAV.
    const auto init=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    auto* path=ILCreateFromPathW(file.c_str());
    const auto hr=path?SHOpenFolderAndSelectItems(path,0,nullptr,0):E_FAIL;
    if (path) ILFree(path);
    if (SUCCEEDED(init)) CoUninitialize();
    if (FAILED(hr)) client.update([](View& v){v.error=tr("无法打开文件夹，请检查保存位置");});
}

void files(Layout& l,float w,const View& v) {
    const bool idle=!v.running;
    auto& o=client.options;
    const bool empty=o.source.empty();
    l.box("source",0,0,w,256,palette.paper,17,true);
    l.text("source.title",22,12,132,38,tr("输入音频"),20,palette.ink,650);
    l.text("privacy",158,12,w-180,38,tr("不使用麦克风和扬声器"),14,palette.muted,400,2);
    auto zone=l.ui.rect("drop");
    zone.position(l.left+18*l.s,l.top+60*l.s*l.rows).size((w-36)*l.s,178*l.s*l.rows).radius(12*l.s)
        .states(palette.drop,idle?palette.hover:palette.tint,palette.tint);
    if (idle) zone.cursor(eui::CursorShape::Hand).onClick([]{chooseFile(false);})
                  .focusable(false).accessibleHidden();
    zone.build();
    const bool compact=!empty || w<500;
    waveform(l,34,compact?102:125,w-68,compact);
    l.icon("audio.file",w/2-20,80,40,filePath,palette.accent);
    l.text("drop.hint",28,131,w-56,34,empty?tr("拖入 WAV 音频"):o.source.filename().u8string(),19,palette.ink,650,1);
    l.button("choose",w/2-70,175,140,40,empty?tr("选择文件"):tr("更换文件"),[]{chooseFile(false);},idle,
             empty?Style::Primary:Style::Outline);
    l.box("output",0,272,w,148,palette.paper,17,true);
    l.text("output.title",22,281,114,38,tr("保存位置"),18,palette.ink,650);
    l.text("format",142,281,w-164,38,tr("WAV   /   48 kHz   /   单声道"),14,palette.muted,400,2);
    l.tile("folder",22,332,40,palette.subtle,10);
    l.icon("folder.icon",31,341,22,folderPath,palette.muted);
    l.text("destination",74,325,w-202,26,empty?tr("默认保存到原文件夹"):o.destination.filename().u8string(),16,palette.ink,550);
    l.text("location",74,351,w-202,24,empty?tr("选择音频后可更改路径"):o.destination.parent_path().u8string(),14,palette.muted);
    if (v.progress.phase=="complete")
        l.button("reveal",w-112,331,90,38,tr("定位文件"),revealOutput,idle,Style::Soft);
    else l.button("save.as",w-112,331,90,38,tr("另存为"),[]{chooseFile(true);},idle&&!empty);
    l.text("file.safe",22,384,w-44,24,tr("自动保留尾音，已有文件不会被覆盖"),14,palette.muted);
}



int gainPercent(float gain) { return int(std::round(gain*100)); }

void setPercent(float& gain,int percent) {
    gain=std::clamp(percent,0,vc::maxGainPercent)/100.f;
}

void chooseGain(float& gain) {
    static constexpr int presets[]={0,25,50,75,100,125,150,175,200,300,400,500,600,700,800,900,vc::maxGainPercent};
    std::vector<std::string> choices;
    int selected=-1;
    for (int p:presets) {
        if (p==gainPercent(gain)) selected=int(choices.size());
        choices.push_back(std::to_string(p)+(p==0?tr("%   静音"):p==100?tr("%   原始音量"):"%"));
    }
    menuChoice(std::move(choices),selected,[&gain](int i){setPercent(gain,presets[i]);});
}

std::vector<std::string> closeChoices() {
    return {tr("每次询问"),tr("最小化到系统托盘"),tr("退出客户端")};
}

void chooseCloseAction() {
    if (!client.tray) return;
    menuChoice(closeChoices(),static_cast<int>(client.desktop.closeAction),[](int choice) {
        client.tray->setAction(static_cast<vc::CloseAction>(choice));
    });
}

void routes(Layout& l,float w,const View& v) {
    auto& o=client.options;
    const bool idle=!v.running;
    l.box("routes",0,0,w,420,palette.paper,17,true);
    l.text("routes.title",22,12,119,40,tr("音频设备"),20,palette.ink,650);
    l.button("config.menu",w-217,14,98,36,tr("配置管理"),[]{
        menuChoice({tr("导入旧设备配置…"),tr("导出设备副本…"),tr("打开配置目录"),tr("关闭窗口时"),tr("客户端设置")},-1,[](int item){
            if (item==3) chooseCloseAction();
            if (item==4) overlay.begin(Panel::Preferences);
            if (item==0 || item==1) profile(item==1);
            if (item==2) {
                try {
                    auto path=vc::appDirectory()/"config";
                    fs::create_directories(path);
                    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",path.c_str(),nullptr,nullptr,SW_SHOWNORMAL))>32) return;
                } catch (...) {}
                client.update([](View& view){view.error=tr("无法打开配置目录，请检查目录权限");});
            }
        });
    },idle,Style::Outline);
    l.button("scan",w-111,14,92,36,tr("刷新设备"),[]{client.run(Job::Scan);},idle,Style::Soft);
    for (int i=0;i<3;++i) {
        const auto key="route."+std::to_string(i);
        const float y=66.f+111*i;
        auto& id=i==0?o.input:i==1?o.output:o.monitor;
        auto& gain=i==0?o.inGain:i==1?o.outGain:o.monitorGain;
        const std::string title=i==0?tr("麦克风"):i==1?tr("主输出"):tr("耳机监听");
        const bool on=i!=2 || !id.empty();
        l.icon(key+".icon",22,y+5,20,i==0?micPath:i==1?speakerPath:headsetPath,palette.accent);
        l.text(key+".title",50,y,103,30,title,17,palette.ink,600);
        if(i==2) {
            l.button("dry",w-193,y-2,82,32,tr("原声"),[]{client.options.dry=true;},idle&&on,
                     o.dry&&on?Style::Soft:Style::Outline,tr("监听原声"));
            l.button("wet",w-103,y-2,82,32,tr("变声"),[]{client.options.dry=false;},idle&&on,
                     !o.dry&&on?Style::Soft:Style::Outline,tr("监听变声"));
        } else if(i==0 && v.running && v.progress.phase=="running") {
            const auto& meter=v.progress.dsp;
            const auto db=[](float rms){return int(std::clamp(20.f*std::log10(std::max(.0001f,rms)),-80.f,0.f));};
            const float left=136, width=w-left-117;
            l.text("in.level",left,y-4,width,22,std::to_string(db(meter.inputRms))+" dB"+
                  (meter.threshold>0?(meter.gateOpen?tr("  通"):tr("  静音")):""),13,palette.muted);
            l.box("in.track",left,y+21,width,5,palette.line,2);
            l.box("in.value",left,y+21,std::max(1.f,width*(80+db(meter.inputRms))/80),5,meter.gateOpen?palette.green:palette.muted,2);
            if(meter.threshold>0) l.box("in.threshold",left+width*(80+db(meter.threshold))/80,y+18,2,11,palette.red);
            l.button("calibrate",w-107,y-3,86,33,meter.calibrating?tr("请安静"):tr("校准"),[]{
                if(client.control) client.control->requestCalibration();
            },!meter.calibrating,Style::Soft,tr("安静一秒，按底噪校准噪声门"));
        } else {
            l.text(key+".hint",153,y,w-175,30,i?(v.progress.passthrough?tr("直通已开启"):tr("将变声发送至此设备")):tr("选择声音来源"),14,palette.muted,400,2);
        }
        const auto name=endpointName(v,id,i==0,i==2);
        l.button(key+".select",22,y+38,w-220,43,"",[&id,i]{selectEndpoint(id,i==0,i==2);},idle,
                 Style::Outline,title+" "+name);
        l.text(key+".value",35,y+38,w-268,43,name,15,on&&!id.empty()?palette.ink:palette.muted);
        l.icon(key+".arrow",w-228,y+51,17,"M6 9l6 6 6-6",palette.muted);
        const int percent=gainPercent(gain);
        const auto label=on?std::to_string(percent)+"%":"—";
        l.button(key+".minus",w-182,y+39,39,41,"−",[&gain]{setPercent(gain,gainPercent(gain)-5);},
                 (idle||v.streaming)&&on&&gain>0.f,Style::Outline,tr("降低")+title+tr("音量"));
        l.button(key+".gain",w-139,y+39,74,41,label,[&gain]{chooseGain(gain);},
                 (idle||v.streaming)&&on,Style::Soft,title+tr("音量 ")+label+tr("，选择预设"));
        l.button(key+".plus",w-61,y+39,39,41,"+",[&gain]{setPercent(gain,gainPercent(gain)+5);},
                 (idle||v.streaming)&&on&&gain<vc::maxGain,Style::Outline,tr("提高")+title+tr("音量"));
        if(i<2) l.box(key+".line",22,y+96,w-44,1,palette.line);
    }
    const bool boosted=o.inGain>1 || o.outGain>1 || (!o.monitor.empty() && o.monitorGain>1);
    l.text("safety",22,382,w-44,26,boosted?tr("超过 100% 可能削波失真，请先调低设备音量"):
           idle||v.streaming?tr("点百分比选预设，建议从低音量开始监听"):tr("停止变声后可调整音量"),14,boosted?palette.red:palette.muted);
}

void edit(const std::function<void(vc::Tuning&)>& fn) {
    client.update([&](View& v){
        if(!v.running || v.adjustable()) {
            fn(v.draft);
            if(!v.running) v.progress.phase="probed";
        }
    });
}
std::string blockLabel(int chunk) {
    return chunk?std::to_string(int(std::round(chunk*128./48)))+" ms":"—";
}

std::string precisionLabel(const std::string& value) {
    if(value=="fp32") return "FP32";
    if(value=="fp16") return "FP16";
    if(value=="int8") return "INT8";
    if(value=="auto") return tr("自动");
    return {};
}
std::string modelFormat(const vc::ModelSlot& m) {
    const auto precision=precisionLabel(m.descriptor.precision);
    return std::string(m.beatrice()?"Beatrice V2":m.isONNX?"ONNX":"PyTorch")+(precision.empty()?"":" · "+precision);
}
std::string backendLabel(const vc::ModelSlot& m) {
    if(m.descriptor.playbackOnly) return tr("只读");
    if(m.supportsBackend("hybrid")) return "Hybrid";
    if(m.beatrice()&&(m.supportsBackend("beatrice")||m.supportsBackend("beatrice-open"))) return "Beatrice · CPU";
    if(m.supportsBackend("legacy")) return m.supportsBackend("official")?"VCC / Official":"VCC";
    return m.supportsBackend("official")?"Official":tr("不支持此模型");
}

std::string beatriceLabel(const std::string& backend) {
    if(backend=="beatrice-open") return tr("PyTorch · 实验性");
    return "Beatrice DLL";
}

std::vector<int> blockChoices(const View& v) {
    std::vector<int> sizes={32,39,45,48,54,60,66,75,90,120,150,188,225,300,375};
    if(v.connection.backend=="hybrid") {
        sizes.clear();
        for(int n=15;n<=375;n+=15)
            if(vc::validChunk("hybrid",n,v.connection.hybridWideWindows)
                && (!v.connection.inference.beatrice || (v.model()&&v.model()->beatriceChunk(n)))) sizes.push_back(n);
    }
    if(v.connection.backend=="beatrice") sizes.insert(sizes.begin(),{8,12,15,24,30});
    if(v.connection.backend=="beatrice-open") sizes.insert(sizes.begin(),30);
    return sizes;
}

void selectSetting(int row) {
    const auto v=client.read();
    auto library=v.connection.catalog;
    if (!library || (v.running && !v.adjustable())) return;
    std::vector<std::string> choices,engines;
    auto add=[&](std::string name,bool active,int& selected) {
        if (active) selected=int(choices.size());
        choices.push_back(std::move(name));
    };
    int selected=-1;
    const auto sizes=blockChoices(v);
    std::vector<ChoiceList::Voice> voices;
    if (row==0) {
        std::map<int,ChoiceList::Voice> entries;
        for (int slot:library->occupied) {
            const auto it=library->unavailable.find(slot);
            auto label=it==library->unavailable.end()?std::pair<std::string,std::string>{}:it->second;
            const auto& fmt=label.second;
            const int family=fmt.find("Beatrice")!=std::string::npos?3:
                fmt.find("ONNX")!=std::string::npos?2:fmt.find("PTH")!=std::string::npos || fmt.find("PyTorch")!=std::string::npos?1:0;
            entries[slot]={slot,label.first,fmt,false,family};
        }
        for (const auto& m:library->models) {
            const auto& h=v.connection;
            const bool enabled=!m.descriptor.playbackOnly && m.supportsBackend(h.backendFor(m));
            entries[m.slot]={m.slot,m.name.empty()?m.modelFile:m.name,modelFormat(m),enabled,m.beatrice()?3:m.isONNX?2:1};
        }
        for (auto& [number,entry]:entries) {
            if (entry.name.empty()) entry.name=entry.format.empty()?tr("模型"):entry.format;
            if (!entry.enabled) entry.format=tr("不支持")+(entry.format.empty()?"":"   ·   "+entry.format);
            add("#"+std::to_string(number)+"   "+entry.name+"   ·   "+entry.format,number==v.selected,selected);
            voices.push_back(entry);
        }
        if (voices.empty()) return;
    }
    if (row==1) for(auto& gpu:library->gpus)
        add(gpu.id<0?"CPU":"GPU "+std::to_string(gpu.id)+"   "+gpu.name,gpu.id==v.draft.gpu,selected);
    if (row==2) for(auto& detector:library->detectors)
        add(detector,detector==v.draft.f0Detector,selected);
    if (row==3) for(int n:sizes)
        add(blockLabel(n)+"    ·    "+std::to_string(n*128)+tr(" 帧"),n==v.draft.chunk,selected);
    if (row==4 && v.model()) for(const auto& speaker:v.model()->speakers)
        add(speaker,int(choices.size())==v.draft.speaker,selected);
    if (row==5 && v.model() && v.model()->beatrice()) {
        for(const auto& engine:v.model()->descriptor.backends) if(vc::isBeatriceBackend(engine)) {
            engines.push_back(engine);
            add(beatriceLabel(engine),engine==v.targetBackend(),selected);
        }
    }
    menuChoice(std::move(choices),selected,[v,selected,row,library,engines,sizes,voices](int i){
        auto latest=client.read();
        if(latest.connection.catalog!=library || latest.selected!=v.selected ||
           latest.streaming!=v.streaming || (latest.running && !latest.adjustable())) return;
        if (i<0 || i==selected) return;
        if (row==0) { if (voices.at(i).enabled) client.preview(voices.at(i).slot); }
        else if(row==5) client.update([&](View& next) {
            if((next.running && !next.adjustable()) || next.selected!=v.selected || next.connection.catalog!=library) return;
            next.requestedEngine=engines.at(i);
            if(!next.running) next.progress.phase="probed";
            next.error.clear();
        });
        else edit([&](auto& t){
            if (row==1) t.gpu=library->gpus.at(i).id;
            if (row==2) t.f0Detector=library->detectors.at(i);
            if (row==3) t.chunk=sizes[i];
            if (row==4) t.speaker=i;
        });
    },row==0?library:nullptr);
    if (row==0) {
        auto& menu=overlay.menu;
        menu.library=std::move(voices);
        menu.labels=menu.items;
        menu.original=menu.selected;
        menu.filter(0);
    }
}

#include "library_ui.inc"
std::string beatriceDevice(const vc::Inference& plan,const std::string& id) {
    if (id=="ort") return "ONNX CPU";
    if (id=="cpu") return "OpenVINO CPU";
    const auto route=vc::hybridRoute(id);
    if (!route) return "—";
    const int ov=vc::ovIndex(route->front());
    if (ov>=0) return "OpenVINO GPU."+std::to_string(ov);
    const int cuda=vc::cudaIndex(route->front());
    return cuda>=0?"CUDA "+std::to_string(cuda):"—";
}

void indexScopeRow(Layout& l,float x,float y,float width,const vc::Tuning& tuning,bool enabled) {
    const std::vector<std::string> labels={tr("跟随档位"),tr("完整检索"),tr("近期 · 42 帧"),tr("短窗 · 16 帧")};
    const int index=tuning.indexScope=="full"?1:tuning.indexScope=="recent"?2:tuning.indexScope=="short"?3:0;
    const auto title=tr("索引范围");
    l.text("scope.title",x,y,113,40,title,16,palette.ink,500);
    l.button("scope",x+113,y,width-113,40,labels[index],[labels,index]{
        menuChoice(labels,index,[](int i){
            static constexpr const char* values[]={"auto","full","recent","short"};
            edit([i](auto& d){d.indexScope=values[i];});
        });
    },enabled,Style::Outline,title+" "+labels[index]);
}

#include "audio_ui.inc"
#include "live_ui.inc"
#include "server_ui.inc"
#include "inference_ui.inc"
#include "overlay_ui.inc"

void studio(Layout& l,float w,const View& v) {
    const auto& h=v.connection;
    const auto& d=v.draft;
    const auto* m=v.model();
    const bool idle=!v.running || v.adjustable(), pending=v.switching();
    const bool hybrid=h.backend=="hybrid";
    const bool canEdit=idle && m && !pending && h.ready && h.tuningAvailable && !h.busy && !h.passthrough;
    const float side=std::clamp(w*.395f,302.f,380.f), x=side+18, rw=w-x;
    l.box("library",0,0,side,420,palette.paper,17,true);
    l.text("library.title",20,13,158,38,tr("我的模型"),20,palette.ink,650);
    auto count=h.catalog?std::max(h.catalog->models.size(),h.catalog->occupied.size()):0;
    l.button("manage",side-134,14,114,36,tr("模型管理"),[]{
        client.managing=true;
        cancelForm();
    },!client.options.shared&&!v.running&&(!hybrid||h.modelManagement),
      client.options.shared||v.running||!h.modelManagement?Style::Outline:Style::Soft);
    auto pick=[&](int i,float left,float y,float width,const std::string& name,bool enabled) {
        auto key="pick"+std::to_string(i);
        l.button(key,left,y,width,40,"",[i]{selectSetting(i);},enabled,Style::Outline,name);
        l.text(key+".name",left+12,y,width-44,40,name,16,enabled?palette.ink:palette.muted,500);
        l.icon(key+".arrow",left+width-30,y+11,18,"M6 9l6 6 6-6",palette.muted);
    };
    std::string name=m?"#"+std::to_string(m->slot)+"   "+(m->name.empty()?m->modelFile:m->name):tr("暂无可选模型");
    pick(0,20,60,side-40,name,idle&&count>0&&(!client.options.shared||h.sharedSwitch));
    l.tile("cover",20,124,88,palette.tint,14);
    if (auto art=studioArt.bind(v.artwork(v.selected))) l.ui.image("art").stream(art).position(l.left+20*l.s,l.row(124,88))
         .size(88*l.s,88*l.s).cover().radius(14*l.s).build();
    else l.icon("model.wave",39,143,50,"M3 10v4 M7.5 6v12 M12 3v18 M16.5 8v8 M21 10v4",palette.accent);
    const bool beatrice=m&&m->beatrice();
    const auto target=v.targetBackend();
    const bool compatible=m&&(m->supportsBackend(target)||(m->descriptor.playbackOnly&&!pending&&h.ready));
    l.text("format",122,122,side-142,30,m?modelFormat(*m):"—",17,palette.ink,600);
    const auto version=m&&!m->descriptor.version.empty()?" · "+m->descriptor.version:"";
    l.text("sample",122,153,side-142,27,m&&m->samplingRate?std::to_string(m->samplingRate)+" Hz"+version:"—",15,palette.muted);
    l.text("backends",122,182,side-142,27,m?backendLabel(*m):"—",15,m&&!compatible?palette.red:palette.muted);
    l.text("weights",20,219,side-40,28,beatrice?m->modelFile:m?(m->indexFile.empty()?tr("无索引"):tr("已配索引"))+" · "+m->modelFile:"",14,palette.muted);
    l.box("library.rule",20,258,side-40,1,palette.line);
    if(hybrid) inferenceButton(l,20,265,side-40,v);
    else l.text("gpu.title",20,268,side-40,33,beatrice?tr("推理引擎"):tr("推理设备"),16,palette.ink,600);
    std::string device=d.gpu<0?"CPU":"GPU "+std::to_string(d.gpu);
    if(h.catalog) for(auto& gpu:h.catalog->gpus) if(gpu.id==d.gpu && gpu.id>=0) device+="   "+gpu.name;
    if(beatrice) {
        const bool dual=vc::isBeatriceBackend(h.beatricePreference)&&m->supportsBackend("beatrice")&&m->supportsBackend("beatrice-open");
        if(dual) pick(5,20,305,side-40,beatriceLabel(target),idle&&!h.busy&&!h.passthrough);
        else l.text("cpu",20,305,side-40,40,compatible?(hybrid?"Beatrice V2   /   FP32":beatriceLabel(target)):"—",17,palette.ink,550);
    }
    else if(hybrid && !pending && h.stageDevices.size()==3) {
        std::string devices,timings;
        for(auto key:{"vec","f0","rvc"}) {
            if(!devices.empty()) devices+="   ";
            devices+=std::string(key)+" "+h.stageDevices.at(key);
            if(h.stageMs.size()==3) {
                if(!timings.empty()) timings+="  /  ";
                timings+=std::to_string(int(std::round(h.stageMs.at(key))));
            }
        }
        if (auto route=vc::hybridRoute(h.inference.profile)) devices=routeSummary(*route);
        l.text("hybrid.devices",20,303,side-40,25,devices,14,palette.ink,550);
        l.text("hybrid.times",20,329,side-40,25,timings.empty()?"—":tr("上次推理 ")+timings+" ms",14,palette.muted);
    }
    else if(hybrid) l.text("hybrid.device",20,305,side-40,40,pending?"—":h.device,17,palette.ink,550);
    else pick(1,20,305,side-40,h.tuningAvailable&&!pending?device:"—",canEdit&&!client.options.shared&&h.catalog&&!h.catalog->gpus.empty());
    l.text("state",20,362,side-40,35,v.running||!v.error.empty()?stateText(v):
           m&&!compatible?tr("当前后端不支持此模型"):m&&pending?tr("待切换，参数将重新读取"):v.progress.phase=="applied"?(v.progress.commandError.empty()?tr("已应用并核对设置"):tr("已恢复原设置")):stateText(v),
           15,!v.error.empty()||(m&&!compatible)?palette.red:h.ready&&!pending?palette.green:palette.muted,550);
    l.box("settings",x,0,rw,420,palette.paper,17,true);
    l.text("tuning",x+20,13,165,38,tr("变声参数"),20,palette.ink,650);
    l.button("undo",w-129,14,109,35,tr("撤销修改"),[]{
        auto current=client.read();
        if(current.switching()) client.preview(current.connection.slot);
        else edit([&](auto& t){t=current.preset.value_or(current.connection.tuning);});
    },idle&&h.slot>=0&&(pending||v.differs(v.preset.value_or(h.tuning))),Style::Soft);
    const auto parameter=[&](const char* name){return m&&!pending&&h.tuningAvailable&&m->supportsParameter(name,h.backend);};
    for(int i=0;i<(beatrice?1:3);++i) {
        const float y=63+i*54.f;
        const int n=i==0?d.tran:int(std::round(100*(i==1?d.indexRatio:d.protect)));
        const int lo=i?0:-24, hi=i==0?24:i==1?100:50;
        const bool supported=i==0?parameter("pitch"):i==1?parameter("index"):parameter("protect")&&d.indexRatio>0;
        const std::string title=i==0?tr("音调 · 半音"):i==1?tr("索引混合"):tr("辅音保护");
        const std::string key="adjust"+std::to_string(i);
        l.text(key+".name",x+20,y,rw-194,38,title,16,supported?palette.ink:palette.muted);
        for(int delta:{-1,1}) {
            l.button(key+(delta<0?"-":"+"),w-(delta<0?176:60),y,40,38,delta<0?"−":"+",
                [i,n,delta]{edit([=](auto& t){
                    if (i==0) t.tran=n+delta;
                    if (i==1) {
                        t.indexRatio=std::clamp(n+5*delta,0,100)/100.;
                        if (!t.indexRatio) t.protect=client.view.connection.tuning.protect;
                    }
                    if (i==2) t.protect=std::clamp(n+5*delta,0,50)/100.;
                });},canEdit&&supported&&(delta<0?n>lo:n<hi),Style::Outline,(delta<0?tr("降低"):tr("提高"))+title);
        }
        l.text(key+".value",w-136,y,76,38,supported?(i==0&&n>0?"+":"")+std::to_string(n)+(i?"%":""):"—",17,palette.ink,550,1);
    }
    if(beatrice) {
        const bool valid=parameter("speaker")&&d.speaker>=0&&d.speaker<int(m->speakers.size());
        l.text("speaker",x+20,122,113,40,tr("说话人"),16);
        pick(4,x+133,122,rw-153,valid?m->speakers[d.speaker]:"—",valid&&canEdit&&m->speakers.size()>1);
        l.text("speaker.hint",x+20,169,rw-40,32,tr("说话人列表由模型提供。"),14,palette.muted);
        l.box("speaker.rule",x+20,231,rw-40,1,palette.line);
    } else if(hybrid && parameter("index_scope") && !parameter("speaker")) {
        indexScopeRow(l,x+20,222,rw-40,d,canEdit);
    } else if(hybrid && parameter("speaker")) {
        const bool valid=d.speaker>=0&&d.speaker<int(m->speakers.size());
        l.text("speaker",x+20,222,113,40,tr("说话人"),16);
        pick(4,x+133,222,rw-153,valid?m->speakers[d.speaker]:"—",valid&&canEdit&&m->speakers.size()>1);
    } else {
        l.text("pitch",x+20,222,113,40,tr("音高提取"),16);
        pick(2,x+133,222,rw-153,((hybrid&&!pending)||parameter("detector"))&&!d.f0Detector.empty()?d.f0Detector:"—",
             canEdit&&!client.options.shared&&parameter("detector")&&!h.catalog->detectors.empty());
    }
    l.text("block",x+20,276,113,40,tr("音频分块"),16);
    pick(3,x+133,276,rw-153,pending?"—":blockLabel(d.chunk),canEdit&&(!client.options.shared||v.canChangeWindow())&&!(beatrice&&m->isONNX));
    const float width=hybrid&&!h.hybridWideWindows?(rw-48)/2:(rw-56)/3;
    int i=0;
    const auto presets=hybrid&&beatrice?std::array{30,60,75}:target=="beatrice-open"?std::array{30,60,120}:beatrice?std::array{15,30,75}:std::array{45,75,120};
    for (int chunk:presets) {
        if(!vc::validChunk(target,chunk,h.hybridWideWindows)) continue;
        const bool selected=d.chunk==chunk&&!pending;
        l.button("preset"+std::to_string(i),x+20+i*(width+8),331,width,36,
                 i==0?tr("低延迟"):i==1?tr("均衡"):tr("稳定"),
                 [chunk]{edit([chunk](auto& t){t.chunk=chunk;});},
                 canEdit&&(!client.options.shared||v.canChangeWindow())&&!selected&&!(beatrice&&m->isONNX),selected?Style::Soft:Style::Outline,blockLabel(chunk));
        ++i;
    }
    const auto advice=m&&!compatible?tr("请选择兼容的模型"):
        pending&&v.selected==h.slot?tr("切换引擎后可调整参数"):
        pending&&v.adjustable()&&!v.progress.passthrough&&h.liveRoute(h.inference.profile,v.selected)?tr("可平滑切换，按 F6 应用"):
        pending?tr("切换后再调整新模型参数"):
        client.options.shared&&v.canChangeWindow()?tr("当前设置仅在本窗口生效"):
        client.options.shared?(h.sharedSwitch?tr("共享时分块固定，参数仅在本窗口生效"):tr("当前共享模式固定模型和分块")):
        d.indexRatio==0&&parameter("protect")?tr("启用索引混合后可调辅音保护"):tr("声音断续时，请尝试更长的分块");
    if(!client.options.shared && m && !beatrice && m->canOverride && !pending && (h.backend=="legacy" || h.backend=="hybrid")) {
        const auto title=tr("嵌入器覆盖");
        const bool fallback=m->overrideEmbedder!=m->activeOverride;
        const auto& chosen=v.running || client.desktop.hybridWeights.empty()?
            h.inference.effectiveWeights:client.desktop.hybridWeights;
        const bool compact=hybrid && h.inference.offersWeights(chosen) && chosen.rfind("v384.",0)==0;
        const auto value=fallback?tr("覆盖不可用，使用默认"):m->activeOverride.empty()?
            tr("默认")+" · "+(compact?"ContentVec 384":m->embedder):embedderName(m->activeOverride);
        l.button("embedder",x+20,375,rw-40,36,"",[key=m->overrideEmbedder]{
            overlay.begin(Panel::Embedder);
            overlay.embedder=key;
        },!v.running && canEdit && h.modelManagement,Style::Soft,title+" "+value);
        l.text("embedder.caption",x+30,375,122,36,title,14,!v.running?palette.accent:palette.muted,600);
        l.text("embedder.value",x+154,375,rw-204,36,value,14,fallback?palette.red:palette.ink,500,2);
        l.icon("embedder.arrow",w-46,385,16,"M9 5l7 7-7 7",palette.accent);
    } else l.text("advice",x+20,374,rw-40,36,advice,14,palette.muted);
}

void selectBufferLimit() {
    std::vector<std::string> choices;
    int selected=-1;
    for (int ms=300;ms<=3000;ms+=100) {
        if (ms==client.options.bufferLimitMs) selected=int(choices.size());
        choices.push_back(std::to_string(ms)+" ms");
    }
    menuChoice(std::move(choices),selected,[](int i){client.options.bufferLimitMs=300+i*100;});
}

std::string rtfText(double ratio) {
    if (!(ratio>=0)) return "—";
    if (ratio>99.99) return ">99.99";
    const auto n=int(std::round(ratio*100));
    return std::to_string(n/100)+"."+(n%100<10?"0":"")+std::to_string(n%100);
}

std::string rtfSummary(const vc::Progress& p) {
    return "RTF   "+tr("链路")+" "+rtfText(p.linkRtf)+"   "+tr("服务端")+" "+rtfText(p.server.rtf);
}

void queuePlot(Layout& l,float w,const View& v,unsigned chunk) {
    const auto& e=v.progress.engine;
    const auto& bars=v.history.bars;
    const auto& observed=v.history.observed;
    const bool monitor=!client.options.monitor.empty();
    const Color colors[]={vc::accentIndex==3?rgb(palette.dark?0xffa6ca:0xbf326b):rgb(palette.dark?0x8cb2ff:0x4480dc),palette.accent,vc::accentIndex==4?rgb(palette.dark?0xff9cce:0xbf326b):rgb(palette.dark?0xffbd79:0xc16a18)};
    const std::size_t values[]={e.inputQueued,e.mainQueued,e.monitorQueued};
    unsigned ceiling=chunk+100;
    for(const auto& bar:bars) for(auto ms:bar) ceiling=std::max(ceiling,ms);
    ceiling=((ceiling+49)/50)*50;
    l.text("queues",18,86,w-126,26,tr("排队峰值 · 10 秒"),14,palette.ink,600);
    l.text("scale",w-108,86,90,26,"0–"+std::to_string(ceiling)+" ms",13,palette.muted,400,2);
    l.box("plot",18,116,w-36,80,palette.subtle,5);
    const float step=(w-44)/float(bars.size()-1);
    const auto y=[ceiling](unsigned ms){return 192.f-72.f*ms/ceiling;};
    for (int n=1;n<5;++n)
        l.box("grid."+std::to_string(n),22+(w-44)*n/5,120,1,72,palette.line);
    if (chunk) for (int n=0;n<20;++n)
        l.box("chunk."+std::to_string(n),22+(w-44)*n/20,y(chunk)-.75f,(w-44)/32,1.5f,palette.muted);
    // Use straight segments rather than splines: no artificial peaks.
    // The wider monitor line remains visible under coincident output samples.
    for (int row=2;row>=0;--row) {
        const std::string key="queue."+std::to_string(row);
        const bool off=row==2&&!monitor;
        const float col=(w-36)/3;
        const float x=18+row*col;
        const auto color=off?palette.muted:colors[row];
        l.text(key+".title",x,198,col,21,row==0?tr("输入"):row==1?tr("主输出"):tr("监听"),13,color,500,1);
        l.text(key+".now",x,219,col,24,off?tr("关闭"):v.history.tick<0?"—":
               std::to_string((values[row]+24)/48)+" ms",15,color,600,1);
        if (off) continue;
        const float stroke=row==2?3.8f:2.f;
        for (std::size_t i=0;i<bars.size();++i) {
            if (!observed[i]) continue;
            const auto id=key+"."+std::to_string(i);
            const float right=22+i*step;
            const float to=y(bars[i][row]);
            if (!i || !observed[i-1]) {
                l.box(id,right-2,to-2,4,4,color,2);
                continue;
            }
            const float from=y(bars[i-1][row]);
            const float dy=to-from;
            const float width=std::sqrt(step*step+dy*dy)+stroke;
            l.ui.rect(id).position(l.left+(right-(step+width)/2)*l.s,l.top+(from+to-stroke)*.5f*l.s)
                .size(width*l.s,stroke*l.s).color(color).radius(stroke*.5f*l.s)
                .rotate(std::atan2(dy,step)).transformOrigin(.5f,.5f).build();
        }
    }
}

void bufferPanel(Layout& l,float w,const View& v) {
    const auto& p=v.progress;
    const auto& e=p.engine;
    const bool active=v.streaming && p.phase=="running";
    const bool clearing=v.running && (p.phase=="resetting" || (client.control && client.control->pending()));
    const auto& h=v.connection;
    const auto chunk=unsigned((h.blockFrames+47)/48);
    l.box("live.status",0,0,w,420,palette.paper,17,true);
    l.text("live.state",18,6,w-104,32,v.commandPending?tr("正在应用设置"):clearing?tr("正在清理缓冲"):stateText(v),18,
           !v.error.empty()?palette.red:active?palette.green:palette.ink,600);
    l.text("clock",w-94,6,76,32,timeText(p.outputFrames),16,palette.muted,500,2);
    const bool beatrice=vc::isBeatriceBackend(h.backend);
    l.text("live.model",18,36,w-(chunk?(beatrice?122:154):36),24,h.slot<0?tr("连接后显示当前模型"):
        beatrice?beatriceLabel(h.backend):h.device,beatrice?13:14,palette.muted);
    if (chunk) {
        if(!beatrice) for(int i=0;i<3;++i) l.box("dash."+std::to_string(i),w-113+i*7,47,4,1.5f,palette.muted);
        l.text("chunk",w-109,36,91,24,tr("分块 ")+std::to_string(chunk)+" ms",13,palette.muted,400,2);
    }
    const int db=p.peak>0?std::max(-60,int(std::round(20*std::log10(p.peak)))):-60;
    l.text("level.db",18,60,107,24,active&&p.peak>0?tr("电平 ")+std::to_string(db)+" dBFS":tr("变声电平"),13,palette.muted);
    for(int i=0;i<25;++i) {
        float d=(w-142)/25;
        l.box("level"+std::to_string(i),126+i*d,68,d-1.5f,8,
              active&&!clearing&&(db+60)*25>60*i?(i>22?palette.red:i>18?rgb(0xe69c29):palette.green):palette.line,2);
    }
    queuePlot(l,w,v,chunk);
    const auto drops=e.inputDropped+e.mainDropped+e.monitorDropped;
    const auto under=e.mainUnderruns+e.monitorUnderruns;
    const bool slow=p.rtf>1.;
    l.text("rtf",18,247,w-36,26,rtfSummary(p),14,slow||p.overloaded?palette.red:palette.ink,600);
    const auto count=[](std::uint64_t n) {
        if (n>=1000000) return std::to_string(n/1000000)+"M";
        if (n>=10000) return std::to_string(n/1000)+"k";
        return std::to_string(n);
    };
    const auto loss=drops ? tr("输入丢帧 ")+count(e.inputDropped)+tr("  输出丢帧 ")+count(e.mainDropped+e.monitorDropped)
                          : tr("丢帧 0   ·   清理 ")+count(p.resets);
    l.text("loss",18,273,w-36,24,tr("欠载 ")+count(under)+"   ·   "+loss,13,under||drops?palette.red:palette.muted);
    const auto& o=client.options;
    const int limit=v.running&&p.bufferLimitMs>0?p.bufferLimitMs:std::max(o.bufferLimitMs,int(chunk)+100);
    const float half=(w-44)/2;
    l.button("auto.clear",18,304,half,36,o.autoClear?tr("自动清理 开"):tr("自动清理 关"),
             []{client.options.autoClear=!client.options.autoClear;},!v.running,
             !v.running&&o.autoClear?Style::Selected:Style::Outline);
    const auto threshold=std::to_string(o.bufferLimitMs)+" ms";
    l.button("auto.limit",26+half,304,half,36,threshold,selectBufferLimit,
             !v.running&&o.autoClear,Style::Outline,tr("自动清理阈值 ")+threshold);
    if (!v.running&&o.autoClear) l.icon("auto.arrow",w-39,315,14,"M6 9l6 6 6-6",palette.muted);
    const bool canClear=v.adjustable()&&!clearing&&!client.cancel.load();
    l.button("diagnose",18,348,half,36,tr("延迟分析"),[]{overlay.begin(Panel::Diagnostics);},true,Style::Soft);
    l.button("flush",26+half,348,half,36,clearing?tr("正在清理…"):tr("清理缓冲    F7"),[]{client.resetBuffer();},
             canClear,canClear?Style::Soft:Style::Outline);
    const bool showReserve=active && !clearing && o.autoClear && e.mainMargin && limit<=o.bufferLimitMs;
    const std::string note=showReserve?
        tr("预缓冲 · 主输出 ")+std::to_string(e.mainMargin/48)+" ms"+
            (o.monitor.empty() || p.monitorOffline?"":tr(" · 监听 ")+std::to_string(e.monitorMargin/48)+" ms"):
        o.autoClear&&limit>o.bufferLimitMs?tr("受分块限制，实际阈值 ")+std::to_string(limit)+" ms":
        o.autoClear?tr("超限后等停说 300 ms 且输出静音再清理"):tr("关闭后仍保留 3 秒保护上限");
    l.text("flush.note",12,386,w-24,27,note,13,palette.muted,400,1);
}

void status(Layout& l,float w,const View& v) {
    const auto& h=v.connection;
    const auto& p=v.progress;
    const bool done=p.phase=="complete", active=p.phase=="running";
    const auto color=!v.error.empty()?palette.red:done||active?palette.green:palette.ink;
    l.box("status",0,0,w,420,palette.paper,17,true);
    if(h.backend=="hybrid") inferenceButton(l,20,13,w-40,v);
    else l.text("status.title",22,12,w-44,38,tr("转换状态"),20,palette.ink,650);
    l.box("status.tile",20,60,w-40,88,!v.error.empty()?palette.dangerTile:done?palette.successTile:palette.subtle,12);
    l.text("status.phase",36,68,w-72,36,stateText(v),20,color,650);
    const auto model=h.modelName.empty()?tr("模型 ")+std::to_string(h.slot):h.modelName;
    l.text("model",36,103,w-72,32,!v.error.empty()?userError(v.error):h.slot<0?tr("连接后显示当前模型"):model+"   /   "+h.device+"   /   #"+std::to_string(h.slot),14,palette.muted);
    const auto percent=done?100:p.totalFrames?int(std::min<std::uint64_t>(99,100*p.inputFrames/p.totalFrames)):0;
    l.text("progress.title",22,163,96,30,tr("转换进度"),15,palette.ink,550);
    l.text("progress.value",115,163,w-137,30,done||p.totalFrames?std::to_string(percent)+"%":"—",16,done?palette.green:palette.accent,600,2);
    l.box("track",22,203,w-44,8,palette.line,4);
    if(percent) l.box("progress",22,203,(w-44)*percent/100,8,done?palette.green:palette.accent,4);
    else if(v.running && !p.totalFrames && v.error.empty()) l.waiting("progress.wait",22,205,w-44,palette.accent);
    auto pair=[&](int i,const std::string& title,const std::string& value) {
        auto key="metric."+std::to_string(i);
        l.text(key,22,228+i*35,108,32,title,15,palette.muted);
        l.text(key+".value",122,228+i*35,w-144,32,value,15,palette.ink,550,2);
    };
    pair(0,tr("输出时长"),timeText(p.outputFrames));
    pair(1,tr("最近往返"),p.blocks?std::to_string(int(std::round(p.lastMs)))+" ms":"—");
    pair(2,tr("已处理"),p.blocks?std::to_string(p.blocks)+tr(" 块"):"—");
    pair(3,tr("处理分块"),h.blockFrames?std::to_string(h.blockFrames/48)+" ms":"—");
    l.box("rule",22,374,w-44,1,palette.line);
    l.text("backend",22,379,w-44,36,p.linkRtf>=0?rtfSummary(p):h.backend.empty()?tr("本机处理  ·  48 kHz"):
           h.inference.beatrice?"Beatrice / "+beatriceDevice(h.inference,h.inference.profile)+" / 48 kHz":vc::isBeatriceBackend(h.backend)?beatriceLabel(h.backend)+" / CPU / 48 kHz":"RVC   /   "+h.backend+"   /   48 kHz",14,palette.muted);
}

void openSharedWindow() {
    if (client.options.target.remote() || client.read().running) return;
    // Only duplicate the local port. Never pass credentials, file names or
    // device identifiers on the command line, and never start capture.
    wchar_t path[32768];
    const auto size=GetModuleFileNameW(nullptr,path,32768);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (size && size<32768) {
        auto line=L"\""+std::wstring(path)+L"\" --shared --port "+std::to_wstring(client.options.port);
        if (CreateProcessW(path,line.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
                           nullptr,nullptr,&startup,&process)) {
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return;
        }
    }
    client.update([](View& v){v.error=tr("无法打开新的共享窗口");});
}

std::string taskLabel(const vc::Preparation& p,bool compact=false) {
    std::string label=p.phase=="compile"?tr("正在编译计算图"):
        p.phase=="transfer"?tr("正在将权重载入设备"):
        p.phase=="cache"?tr("正在读取编译缓存"):
        p.phase=="convert"?tr("正在转换模型"):
        p.phase=="warm" || p.phase=="predict"?tr("正在预热模型"):
        p.phase=="runtime"?tr("正在准备引擎"):tr("正在加载模型");
    if (!p.stage.empty()) label+="  ·  "+std::string(p.stage=="vec"?"HuBERT":p.stage=="f0"?"RMVPE":"RVC");
    if (p.total>0) label+="   "+std::to_string(p.done)+"/"+std::to_string(p.total);
    if (compact) return label;
    if (p.phase=="compile") label+="  ·  ~10–30 s";
    return tr("服务端")+"  ·  "+label;
}

void footer(Layout& l,float w,const View& v) {
    auto& c=client;
    const bool shared=c.options.shared;
    const bool showMode=!v.running && !c.managing && (shared || c.supportsShared(v.connection));
    const float textWidth=w-(showMode?363:v.streaming && c.studio?315:247);
    const bool idle=!v.running, complete=v.progress.phase=="complete";
    const bool empty=!c.live&&c.options.source.empty();
    const auto missing=c.live?routeHint(v,c.options):std::string{};
    const auto& h=v.connection;
    const bool ready=!h.instance.empty() && h.ready && !h.busy && !h.passthrough &&
                     (c.live?missing.empty():!empty&&!c.options.destination.empty());
    if (showMode) {
        const auto name=shared?tr("共享"):tr("独占");
        l.button("session.mode",w-330,6,118,52,"",[]{
            std::vector<std::string> choices{tr("独占"),tr("共享")};
            if (!client.options.target.remote() && client.supportsShared(client.read().connection))
                choices.push_back(tr("新建共享窗口"));
            menuChoice(std::move(choices),client.options.shared?1:0,[](int selected){
                if (selected==2) openSharedWindow();
                else client.setShared(selected==1);
            });
        },true,shared?Style::Soft:Style::Outline,tr("会话模式")+" · "+name);
        l.text("session.mode.name",w-326,6,88,52,name,16,shared?palette.accent:palette.ink,600,1);
        l.icon("session.mode.arrow",w-239,23,18,"M6 9l6 6 6-6",palette.muted);
    }
    const bool usable=h.ready && !h.busy && !h.passthrough;
    const bool streaming=v.running && v.progress.phase=="running";
    std::string status=complete?tr("转换完成，文件已保存"):stateText(v);
    if (streaming && !v.commandPending) {
        status=(c.live?tr("变声中    "):tr("正在转换    "))+timeText(v.progress.inputFrames);
        if (v.streaming && v.progress.passthrough) status=tr("直通已开启")+"   ·   "+timeText(v.progress.inputFrames);
        else if(c.live) status+="   ·   "+h.modelName;
    }
    else if (idle && !complete && v.error.empty() && usable)
        status=tr("已就绪    ")+h.modelName+"   ·   "+h.device+"   ·   "+std::to_string(h.blockFrames/48)+" ms";
    if (shared && !idle) status=tr("共享")+"   ·   "+status;
    const bool pending=v.error=="VCC Worker not ready" || v.error=="Stale VCC telemetry";
    const bool localWait=v.commandPending || (v.running && (v.progress.phase=="preparing" ||
        v.progress.phase=="warming" || v.progress.phase=="applying" || v.progress.phase=="connecting"));
    const bool serverTask=!v.preparation.phase.empty() && (v.error.empty() || pending) &&
                          (localWait || idle || client.probing);
    const bool switchingProfile=streaming && !v.profilePending.empty();
    const bool activity=serverTask || localWait || pending || switchingProfile;
    if (switchingProfile) {
        const auto& step=v.progress.profileStep;
        const auto label=v.windowPending && v.windowPending->chunk!=h.tuning.chunk?
            blockLabel(h.tuning.chunk)+"  →  "+blockLabel(v.windowPending->chunk):
            !v.handoverLabel.empty()?v.handoverLabel:
            h.inference.profile==v.profilePending?tr("推理与衔接"):
            tierLabel(liveTierId(h.inference.profile))+"  →  "+tierLabel(liveTierId(v.profilePending));
        status=label+"   ·   "+(step.phase=="resize"?tr("正在衔接音频"):
            step.phase=="switch"?tr("等待切换"):taskLabel(step,true));
    } else if (serverTask) status=taskLabel(v.preparation);
    else if (pending) status=tr("正在准备引擎");
    if (activity) {
        // Completed model stages and the moving, un-timed part of the current step.
        const float bar=w-2;
        const auto& p=switchingProfile?v.progress.profileStep:v.preparation;
        const float done=(serverTask || switchingProfile) && p.total?bar*0.9f*p.done/p.total:0.f;
        l.box("work.track",1,-16,bar,4,palette.line,2);
        if (done>0) l.box("work.done",1,-16,done,4,palette.accent,2);
        l.waiting("work.pulse",1+done,-16,bar-done,palette.accent);
    }
    const bool ok=complete || streaming || (idle && usable && v.error.empty());
    l.box("action.light",1,12,10,10,activity?palette.accent:!v.error.empty()||v.progress.passthrough?palette.red:ok?palette.green:palette.muted,5);
    l.text("action.status",21,0,textWidth,34,status,activity?15:17,activity?palette.accent:v.progress.passthrough?palette.red:ok?palette.green:palette.ink,600);
    using S=vc::Preferences::Status;
    const auto saved=c.settingsUnavailable?S::WriteError:c.prefs?c.prefs->status():S::Saved;
    const bool issue=saved==S::WriteError || saved==S::Invalid || saved==S::ReadOnly;
    std::string next;
    if(!v.error.empty()) next=userError(v.error);
    else if(v.commandPending) next=tr("切换期间静音，验证成功后恢复输出");
    else if(streaming && v.progress.monitorOffline) next=tr("监听已静音，正在等待原设备。主输出仍在运行");
    else if((v.streaming || v.progress.phase=="applied") && !v.progress.commandError.empty() && !v.canApply())
        next=tr("已恢复原模型和参数 · ")+userError(v.progress.commandError);
    else if (shared && idle && !h.shared && !h.sharedReason.empty()) next=userError(h.sharedReason);
    else if (shared && idle && (!h.sharedCapacity || !*h.sharedCapacity)) next=userError("shared_unavailable");
    else if (shared && c.studio && idle && h.ready)
        next=v.canApply()?tr("按 F6 核对并应用到本窗口"):tr("共享时分块固定，参数仅在本窗口生效");
    else if(saved==S::ReadOnly) next=tr("另一个窗口正在管理配置，此窗口的修改仅本次有效");
    else if(issue) next=saved==S::Invalid?tr("配置异常，已保留原文件，请检查 config 目录"):tr("无法保存配置，请检查程序目录的写入权限");
    else if(idle && v.connection.serverDevice.active) next=tr("在服务器与音频设备中停止服务端音频");
    else if(c.managing) {
        if(c.options.target.remote()) next=tr("请在服务器本机管理模型");
        else if(h.backend=="hybrid"&&!h.modelManagement) next=tr("只读");
        else if(!h.modelManagement) next=tr("请用新版 StartServer.bat 重启服务");
        else if(v.form.action==LibraryAction::Convert) next=idle?tr("确认后将创建新的 ONNX 模型"):tr("正在转换，请等待服务端完成");
        else if(!idle) next=tr("传输中，请等待操作完成");
        else if(v.result=="removed") next=tr("模型已移入服务端回收目录");
        else if(v.result=="downloaded") next=tr("文件已保存");
        else if(v.result=="imported") next=tr("已导入，返回设置即可切换模型");
        else if(v.result=="converted") next=tr("已创建 ONNX 模型，返回设置即可切换");
        else if(v.result=="edited") next=tr("模型资料已更新");
        else if(v.result=="moved") next=tr("已移动到新槽位");
        else if(v.form.action==LibraryAction::Import && h.backend=="hybrid" &&
                (v.form.weights.extension()==L".pth" || v.form.weights.extension()==L".PTH"))
            next=h.inference.runtimeControls?tr("请只导入可信来源的模型和索引"):h.catalog&&!h.catalog->canImport("onnx")?
                tr("仅导入可信的 RVC v2 PTH，直接使用原文件"):tr("请仅导入可信 PTH，将自动转为 ONNX 并保留原件");
        else if(v.form.action==LibraryAction::Import) next=tr("请只导入可信来源的模型和索引");
        else if(h.backend=="hybrid"&&h.catalog&&!h.catalog->canImport("onnx")&&h.catalog->canImport("pth"))
            next=tr("仅导入可信的 RVC v2 PTH，直接使用原文件");
        else if(h.backend=="hybrid"&&h.catalog&&!h.catalog->canImport("onnx"))
            next=tr("请更新 Hybrid 环境以启用 ONNX 导入");
        else if(h.backend=="hybrid"&&h.catalog&&h.catalog->canImport("zip"))
            next=tr("Beatrice 推荐导入原始 ZIP，保留说话人和分块选择。");
        else if(h.backend=="hybrid"&&h.catalog&&h.catalog->canImport("pth"))
            next=tr("可导入 PTH 或 ONNX，已有槽位将保留");
        else if(h.backend=="hybrid"&&h.hybridLongContext) next=tr("导入 PTH 需要本地 RVC 转换环境");
        else if(h.backend=="hybrid"&&h.catalog&&h.catalog->occupied.size()>h.catalog->models.size())
            next=tr("不兼容或不完整的槽位已保留。Hybrid 仅支持带 F0 的 48 kHz RVC v2 ONNX 模型");
        else if(v.model()&&v.model()->descriptor.playbackOnly) next=tr("只读");
        else if(v.model()&&!v.model()->metadataEditable) next=tr("旧模型资料超出编辑范围，已保留原文");
        else if(v.selected==h.slot && v.model()) next=tr("使用中的模型需先切换才能移动或删除");
        else next=tr("从空槽导入，或选择模型修改资料");
    }
    else if(c.studio) {
        if(!idle && !v.streaming) next=tr("正在读取服务端状态，请稍候");
        else if(v.connection.busy || v.connection.passthrough) next=tr("请先停止服务端音频并关闭直通模式");
        else if(h.backend=="hybrid"&&h.catalog&&h.catalog->canImport("zip")&&!v.model()) next=tr("请导入 RVC v2 或 Beatrice rc.0 模型");
        else if(h.hybridRvcV2&&!v.model()) next=tr("请在模型管理中导入 RVC v2 模型");
        else if(h.backend=="hybrid"&&!v.model()) next=h.catalog&&h.catalog->canImport("pth")?
            tr("Hybrid 需要带 F0 的 48 kHz RVC v2 模型"):tr("Hybrid 仅支持带 F0 的 48 kHz RVC v2 ONNX 模型");
        else if(v.model()&&v.model()->descriptor.playbackOnly&&!v.switching()&&h.ready)
            next=tr("当前模型仅可使用，无法修改设置或资料");
        else if(v.model()&&v.model()->beatrice()&&!v.model()->supportsBackend(v.targetBackend()))
            next=tr("请检查服务端的 Beatrice 推理引擎");
        else if(v.model()&&!v.model()->supportsBackend(v.targetBackend()))
            next=v.model()->isONNX&&v.model()->supportsBackend("legacy")?tr("ONNX 需要 Legacy 后端，请检查服务端设置"):tr("当前后端不支持此模型");
        else if(v.reload()) next=tr("模型未就绪，重新加载后将恢复已保存的参数");
        else if(v.model()&&!v.switching()&&!v.validChunk()) next=tr("当前分块不适用，请先选择低延迟、均衡或稳定档");
        else if(v.switching()&&v.selected==h.slot) next=tr("按 F6 切换引擎，未应用的参数将丢失");
        else if(c.processing && c.afxPanel) next=tr("仅实时变声生效。原声直通和原声监听不经过 AFX。");
        else if(c.processing && v.switching()) next=tr("切换后再调整新模型参数");
        else if(v.streaming) next=tr("按 F6 应用修改，Esc 停止变声");
        else if(c.processing && h.tuningAvailable) next=tr("左侧自动保存，右侧更改需点击应用设置");
        else if(v.canApply()) next=tr("应用后会核对服务端设置并记住该模型的参数");
        else if(!v.model()) next=tr("按 F5 读取服务器上的模型");
        else if(!v.connection.tuningAvailable) next=tr("服务端未提供可用参数，请检查模型和设备");
        else next=tr("修改后点击应用设置，未应用的修改不会保存");
    }
    else if(streaming && c.live) {
        const auto& p=v.progress;
        next=tr("往返 ")+(p.blocks?std::to_string(int(std::round(p.lastMs)))+" ms":std::string("—"))+
             tr("   ·   已处理 ")+std::to_string(p.blocks)+tr(" 块   ·   自动清理 ")+std::to_string(p.autoResets)+tr(" 次")+
             (p.overloaded?"   ·   "+tr("持续过载")+(shared?"":tr("   ·   建议增大分块")):"");
    }
    else if(!idle) next=c.live?tr("按 Esc 停止并释放音频设备"):tr("按 Esc 取消，未完成的文件不会保留");
    else if(complete) next=c.options.destination.u8string();
    else if(empty) next=tr("选择 WAV 文件，或将文件拖入窗口");
    else if(!missing.empty()) next=missing;
    else if(v.connection.busy) next=tr("在服务器与音频设备中停止服务端音频");
    else if(v.connection.passthrough) next=tr("请在服务端关闭直通模式");
    else if(v.connection.instance.empty()) next=tr("按 F5 核对当前设置和模型");
    else if(!v.connection.ready) next=tr("请在模型设置中选择可用模型并按 F6 应用");
    else if(shared) next=tr("在模型设置中选择本窗口的音色");
    else if(saved==S::Recovered) next=tr("已从备份恢复配置");
    else if(saved==S::Pending) next=tr("正在自动保存设置…");
    else next=c.live?tr("设置已自动保存，开始后将开启麦克风"):tr("按 F5 核对当前设置和模型");
    const bool profileError=streaming && !switchingProfile && !v.commandPending &&
        (v.progress.profileResult=="failed" || v.progress.profileResult=="unconfirmed");
    if (switchingProfile) next=tr("准备期间继续变声，请保持连接");
    else if (profileError) next=v.progress.profileResult=="failed"?tr("切换失败，已保留原设置"):
        tr("设置未确认，请停止变声后刷新");
    else if (activity && !issue && v.progress.commandError.empty()) {
        if (v.commandPending) next=tr("切换期间静音，验证成功后恢复输出");
        else if (idle && usable && !pending && !client.probing) next=tr("后台准备中，可以继续操作");
        else next=tr("请保持连接，首次准备可能需要几十秒");
    }
    l.text("action.hint",21,34,textWidth,30,next,15,(v.error.empty()||pending)&&!profileError&&!issue&&v.progress.commandError.empty()?palette.muted:palette.red);
    const bool liveEdit=v.streaming && c.studio;
    if(liveEdit) l.button("stop.live",w-119,6,119,52,tr("停止    Esc"),[]{client.cancel.store(true);},!c.cancel.load(),Style::Danger);
    if (!idle && !liveEdit) l.button("stop",w-201,6,201,52,c.cancel.load()?tr("正在停止"):tr("停止    Esc"),
                         []{client.cancel.store(true);},!c.cancel.load(),Style::Danger);
    else if(c.managing) l.button("library.done",w-201,6,201,52,tr("返回模型设置"),[]{client.managing=false;cancelForm();},true,Style::Outline);
    else if(c.studio && c.processing && c.afxPanel)
        l.button("afx.done",w-(liveEdit?284:201),6,liveEdit?155:201,52,tr("返回音频处理"),
            []{client.afxPanel=false;},true,Style::Soft);
    else if(c.studio) l.button("apply",w-(liveEdit?284:201),6,liveEdit?155:201,52,v.reload()?tr("重新加载模型  F6"):
                               v.switching()&&v.model()?(v.selected==h.slot?tr("切换引擎    F6"):tr("切换模型    F6")):tr("应用设置    F6"),
                               []{client.run(Job::Apply);},v.canApply(),Style::Primary);
    else if(complete) l.button("again",w-201,6,201,52,tr("转换另一个文件"),[]{chooseFile(false);},true,Style::Primary);
    else l.button("start",w-201,6,201,52,c.live?tr("开始变声"):tr("转换并保存    F9"),
                  []{client.run(client.live?Job::Live:Job::File);},ready,Style::Primary);
}
} // namespace

const DslAppConfig& dslAppConfig() {
    static const auto config = DslAppConfig{}.title("Voice Changer   /   Native")
        .pageId("vc.native").decorated(false).clearColor(lightPalette.canvas).logicalWindowSize(940,640)
        .minWindowSize(740,590).fps(120.0).onKeyEvent(onKey).onStart(startWindow).onShutdown([]{
            client.afxDownload.shutdown();
            client.tray.reset();
            client.hotkeys.reset();
            client.closeReader();
            client.stop();
            if(client.exportThread.joinable()) client.exportThread.join();
            client.captureSettings();
            if (client.prefs) client.prefs->close();
        });
    return config;
}

void compose(eui::Ui& ui,const eui::Screen& screen) {
    if(auto ok=centerLaunch.poll()) {
        opening.clear();
        if(!*ok && (overlay.panel==Panel::About || overlay.panel==Panel::Server))
            overlay.error=tr("无法打开 update.exe，请重新解压完整的客户端包。");
    }
    if(centerLaunch.active())requestUpdate();
    const auto mode=client.desktop.theme;
    const bool dark=mode==vc::ThemeMode::Dark || (mode==vc::ThemeMode::System && systemDark);
    if (vc::accentIndex!=client.desktop.accent) {
        vc::accentIndex=std::clamp(client.desktop.accent,0,vc::accentCount-1);
        lightPalette=Palette{false};
        darkPalette=Palette{true};
    }
    palette=dark?darkPalette:lightPalette;
    navy=rgb(palette.tone.nav);
    mint=rgb(palette.tone.light);
    navActive=rgb(palette.tone.active);
    // EUI captures the clear color once at startup. Repaint the entire client area on a theme change.
    ui.rect("window.background").size(screen.width,screen.height).color(palette.canvas).build();
    if (!overlay.active() || overlay.panel==Panel::Server || overlay.panel==Panel::About ||
        overlay.panel==Panel::Diagnostics) {
        const bool refreshing=client.probing;
        client.publishProbe();
        if(refreshing && !client.probing && overlay.panel==Panel::Server) {
            overlay.devices=client.read().connection.serverDevice;
            overlay.confirmStart=false;
            overlay.menu={};
        }
    }
    const auto v=client.read();
    if (client.live&&!client.studio&&v.progress.dsp.calibrated)
        client.options.processing.gate=v.progress.dsp.threshold;
    client.captureGains();
    if (client.prefs) {
        captureWindow(glfwGetCurrentContext());
        client.captureSettings();
    }
    const bool showBar=client.live && !client.studio && !client.managing;
    constexpr float toolbarHeight=68, bodyHeight=420, pageHeight=602+toolbarHeight;
    const float s=std::min({1.f,screen.width/772.f,screen.height/(pageHeight+4)});
    const float w=std::min(1100.f,screen.width/s-48);
    const float top=(screen.height-pageHeight*s)/2;
    Layout l{ui,s,(screen.width-w*s)/2,top};
    const bool idle=!v.running;
    const float inset=std::clamp(top/s,9.f,24.f);
    l.top=inset*s;
    l.box("navigation",-l.left/s,-inset,screen.width/s,inset+58,navy);
    if(logo) ui.image("logo").stream(logo).position(l.left-2*s,l.top-s).size(50*s,50*s).contain().build();
    // Reserve the right end of the existing navigation row for the window controls.
    const float buttons=w-108+(l.left/s-24), tools=w-376;
    const bool showName=w>=876;
    if(showName) {
        l.text("brand",55,0,122,26,"Voice Changer",17,white,700);
        l.text("product",55,26,122,18,"C L I E N T",12,mint,650);
    }
    const float tabX=showName?178.f:55.f;
    // Keep language selection in Settings when a separate shortcut would compress the tabs.
    const bool quickLanguage=tools-tabX>=330;
    const float gear=tools-(quickLanguage?38.f:0.f);
    const float tabWidth=std::min(116.f,(gear-tabX-6)/4);
    for (int position=0;position<4;++position) {
        constexpr int order[]{1,2,3,0};
        const int i=order[position];
        bool selected=client.studio?(client.processing?i==3:i==2):int(client.live)==i;
        l.button(i==3?"audio":i==2?"studio":i?"live":"file",tabX+4+position*tabWidth,5,tabWidth-2,38,
                 i==3?tr("音频处理"):i==2?tr("模型设置"):i?tr("实时变声"):tr("文件变声"),
                 [i]{if(i>=2) client.settings(i==3);else client.setMode(i!=0);},
                 (idle || (v.streaming && i!=0))&&!selected,selected?Style::Current:Style::Nav);
    }
    const bool linked=!v.connection.instance.empty();
    l.button("preferences",gear,5,38,38,"",[]{overlay.begin(Panel::Preferences);},true,Style::Nav,tr("客户端设置"));
    l.icon("preferences.glyph",gear+8,13,22,
           "M10 1.5h4l.5 2.4 1.5.6 2-1.3 2.8 2.8-1.3 2 .6 1.5 2.4.5v4l-2.4.5-.6 1.5 1.3 2-2.8 2.8-2-1.3-1.5.6-.5 2.4h-4l-.5-2.4-1.5-.6-2 1.3-2.8-2.8 1.3-2-.6-1.5-2.4-.5v-4l2.4-.5.6-1.5-1.3-2 2.8-2.8 2 1.3 1.5-.6z M15.5 12a3.5 3.5 0 1 1-7 0 3.5 3.5 0 1 1 7 0",mint);
    l.button("about",gear+38,5,38,38,"",[]{overlay.begin(Panel::About);},true,Style::Nav,tr("关于与许可证"));
    l.icon("about.glyph",gear+46,13,22,"M12 2a10 10 0 1 1 0 20a10 10 0 1 1 0-20 M12 11v6 M12 7v.4",mint);
    if(quickLanguage) l.button("lang",tools+39,5,36,38,language.load()==0?"中":language.load()==1?"JA":"EN",chooseLanguage,idle,Style::Nav,"Language");
    l.box("signal",tools+80,20,9,9,linked?mint:rgb(0x93afbf),5);
    l.button("port",tools+91,5,61,38,client.options.target.remote()?(client.options.target.secure()?"TLS":"HTTP"):client.port,
             []{overlay.begin(Panel::Server);},idle,Style::Nav,tr("服务器与音频设备"));
    l.button("probe",tools+152,5,108,38,client.probing?tr("正在连接"):linked?tr("已连接  F5"):tr("检查连接  F5"),
             []{client.probe();},idle && !client.probing,Style::Nav,tr("服务器与音频设备"));
    if(client.probing)l.waiting("probe.wait",tools+158,44,96,mint);
    const HWND hwnd=glfwGetWin32Window(glfwGetCurrentContext());
    const bool zoomed=IsZoomed(hwnd);
    frame.layout(hwnd,screen.width,l.top+58*s,l.left+tabX*s,l.top+5*s,l.left+(tools+260)*s,
                 l.top+43*s,l.left+buttons*s);
    l.box("window.line",buttons-3,14,1,20,rgb(0x38505f));
    auto caption=[&](int i,const char* title,const char* path,UINT action) {
        const float x=buttons+2+i*37;
        const auto id="window."+std::to_string(i);
        ui.rect(id).position(l.left+x*s,l.top+5*s).size(36*s,38*s).radius(8*s)
            .states(navy,i==2?rgb(0xc53a52):navActive,i==2?rgb(0x99203c):navActive)
            .accessible(eui::AccessibleRole::Button,tr(title)).cursor(eui::CursorShape::Hand)
            .onClick([hwnd,action]{
                if(action==SC_CLOSE) PostMessageW(hwnd,WM_CLOSE,0,0);
                else PostMessageW(hwnd,WM_SYSCOMMAND,action,0);
            }).build();
        l.icon(id+".icon",x+9,15,18,path,rgb(0xdcebf2));
    };
    caption(0,"最小化窗口","M5 12h14",SC_MINIMIZE);
    caption(1,zoomed?"还原窗口":"最大化窗口",zoomed?"M8 8V4H20V16H16 M4 8H16V20H4Z":"M5 5H19V19H5Z",
            zoomed?SC_RESTORE:SC_MAXIMIZE);
    caption(2,"关闭窗口","M5 5L19 19 M19 5L5 19",SC_CLOSE);
    const float right=std::clamp(.34f*w,260.f,345.f);
    const float gap=18;
    l.top=top+74*s;
    if(!showBar) l.rows=(bodyHeight+toolbarHeight)/bodyHeight;
    const int page=client.managing?2:client.studio?(client.processing?3:1):client.live?0:4;
    const auto first=ui.roots().size();
    client.sampleDisplay();
    if(client.managing) manageModels(l,w,v);
    else if(client.studio && client.processing && client.afxPanel) drawAfx(l,w,v);
    else if(client.studio && client.processing) processingPanel(l,w,v);
    else if(client.studio) studio(l,w,v);
    else {
        auto panel=l;
        panel.left+=(w-right)*s;
        if(client.live) {
            auto inputs=l;
            if (!v.connection.backend.empty()) {
                inferenceStrip(l,w,v);
                constexpr float density=.81f;
                inputs.top=panel.top=l.top+80*s;
                inputs.s=panel.s=s*density;
            }
            routes(inputs,(w-gap-right)*s/inputs.s,v);
            bufferPanel(panel,right*s/panel.s,v);
        } else {
            files(l,w-gap-right,v);
            status(panel,right,v);
        }
    }
    l.rows=1;
    if (showBar) {
        l.top=top+508*s;
        liveBar(l,w,v);
    }
    motion.enter(ui,first,motion.page!=page,motion.bodyPending,(motion.page<0?4.f:8.f)*s,.23f);
    motion.page=page;
    l.top=top+(518+toolbarHeight)*s;
    l.box("footer.rule",0,0,w,1,palette.line);
    l.top=top+(534+toolbarHeight)*s;
    footer(l,w,v);
    drawOverlays(ui,screen,s);
    studioArt.endFrame(); libraryArt.endFrame(); liveArt.endFrame();
}
} // namespace app
