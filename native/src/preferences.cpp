#include "preferences.hpp"
#include "palette.hpp"
#include <windows.h>
#include <chrono>
#include <fstream>
#include <stdexcept>

namespace vc {
nlohmann::json routeProfile(const vc::Options& o) {
    return {{"format","vc-routes-1"},{"input",o.input},{"output",o.output},
            {"monitor",o.monitor},{"dry",o.dry},{"gains",{o.inGain,o.outGain,o.monitorGain}},
            {"autoClear",o.autoClear},{"bufferLimitMs",o.bufferLimitMs},
            {"effects",{{"limiter",o.effects.limiter},{"compressor",o.effects.compressor},
                        {"deEsser",o.effects.deEsser}}},
            {"afx",{{"enabled",o.afx.enabled},{"rate",o.afx.rate},{"strength",o.afx.strength},
                    {"dereverb",o.afx.dereverb},{"gpu",o.afx.gpu},{"mode",int(o.afx.mode)},{"route",int(o.afx.route)}}},
            {"processing",{{"denoise",o.processing.denoise},{"gate",o.processing.gate},
                {"highPassHz",o.processing.highPassHz},{"lowPassHz",o.processing.lowPassHz}}}};
}

vc::Options readRoutes(const nlohmann::json& j,vc::Options next) {
    if (j.at("format")!="vc-routes-1") throw std::runtime_error("无效的设备配置");
    next.input=j.at("input").get<std::string>();
    next.output=j.at("output").get<std::string>();
    next.monitor=j.at("monitor").get<std::string>();
    next.dry=j.at("dry").get<bool>();
    // Preserve the current policy when importing an older device-only profile.
    if (j.contains("autoClear")) next.autoClear=j.at("autoClear").get<bool>();
    if (j.contains("bufferLimitMs")) {
        const auto& limit=j.at("bufferLimitMs");
        if (!limit.is_number_integer() || limit<300 || limit>3000)
            throw std::runtime_error("缓冲上限应为 300 到 3000 ms");
        next.bufferLimitMs=limit.get<int>();
    }
    next.afx = {};
    next.effects = {};
    if (j.contains("effects")) {
        const auto& fx=j.at("effects");
        next.effects={fx.at("limiter").get<bool>(),fx.at("compressor").get<bool>(),fx.at("deEsser").get<bool>()};
    }
    if (j.contains("afx")) {
        const auto& a=j.at("afx");
        for (auto key : {"rate","strength","gpu"})
            if (!a.at(key).is_number_integer() || a.at(key)<-1 || a.at(key)>48000)
                throw std::runtime_error("Invalid AFX setting");
        next.afx={a.at("enabled").get<bool>(),a.at("dereverb").get<bool>(),
                  a.at("rate").get<int>(),a.at("strength").get<int>(),a.at("gpu").get<int>()};
        const auto& route=a.at("route");
        if (!route.is_number_integer() || route<0 || route>2) throw std::runtime_error("Invalid AFX route");
        next.afx.route=static_cast<AfxSettings::Route>(route.get<int>());
        if (a.contains("mode")) {
            const auto& mode=a.at("mode");
            if (!mode.is_number_integer() || mode<0 || mode>2)
                throw std::runtime_error("Invalid AFX mode");
            next.afx.mode=static_cast<AfxSettings::Mode>(mode.get<int>());
        }
        validateAfx(next.afx);
    }
    if (j.contains("processing")) {
        auto& settings=next.processing;
        const auto& dsp=j.at("processing");
        settings.denoise=dsp.at("denoise").get<bool>();
        if (!dsp.at("gate").is_number() || dsp.at("gate")<0 || dsp.at("gate")>0.5)
            throw std::runtime_error("Invalid gate");
        settings.gate=dsp.at("gate").get<float>();
        auto hz=[&](const char* key) {
            const auto& v=dsp.at(key);
            if (!v.is_number_integer() || v<0 || v>20000) throw std::runtime_error("Invalid filter");
            return v.get<int>();
        };
        settings.highPassHz=hz("highPassHz");
        settings.lowPassHz=hz("lowPassHz");
        validateProcessing(settings);
    }
    const auto& gains=j.at("gains");
    if (!gains.is_array() || gains.size()!=3) throw std::runtime_error("无效的音量");
    int i=0;
    for (float* g : {&next.inGain,&next.outGain,&next.monitorGain}) {
        const auto& value=gains.at(i++);
        if (!value.is_number()) throw std::runtime_error("无效的音量");
        const double gain=value.get<double>();
        if (!(gain>=0 && gain<=vc::maxGain)) throw std::runtime_error("无效的音量");
        *g=static_cast<float>(gain);
    }
    return next;
}

namespace {
namespace fs=std::filesystem;
using Json=nlohmann::json;
constexpr const char* names[]={"client.json","audio.json","models.json"};

int integer(const Json& j,int low,int high) {
    if (!j.is_number_integer() || j.get<double>()<low || j.get<double>()>high)
        throw std::runtime_error("Invalid preference");
    return j.get<int>();
}

Json desktop(const DesktopSettings& d) {
    auto b=d.bounds;
    const char* theme=d.theme==ThemeMode::Dark?"dark":d.theme==ThemeMode::Light?"light":"system";
    const char* close=d.closeAction==CloseAction::Tray?"tray":d.closeAction==CloseAction::Exit?"exit":"ask";
    return {{"format","vc-client-1"},{"host","127.0.0.1"},{"port",d.port},{"page",d.page},
            {"language",d.language},{"theme",theme},{"accent",d.accent},{"closeAction",close},{"hybridProfile",d.hybridProfile},{"beatriceProfile",d.beatriceProfile},
            {"hybridRuntime",d.hybridRuntime},{"hybridWeights",d.hybridWeights},{"window",{b.x,b.y,b.width,b.height}}};
}

DesktopSettings readDesktop(const Json& j) {
    if (j.at("format")!="vc-client-1" || j.at("host")!="127.0.0.1")
        throw std::runtime_error("Invalid client profile");
    const auto it=j.find("closeAction");
    auto close=CloseAction::Ask;
    if (it!=j.end() && *it=="tray") close=CloseAction::Tray;
    if (it!=j.end() && *it=="exit") close=CloseAction::Exit;
    auto theme=ThemeMode::System;
    if (const auto value=j.find("theme"); value!=j.end()) {
        if (*value=="dark") theme=ThemeMode::Dark;
        if (*value=="light") theme=ThemeMode::Light;
    }
    std::string profile;
    if (j.contains("hybridProfile")) {
        profile=j.at("hybridProfile").get<std::string>();
        if (!profile.empty() && !hybridRoute(profile)) throw std::runtime_error("Invalid Hybrid profile");
    }
    auto beatrice=j.value("beatriceProfile",std::string{});
    auto runtime=j.value("hybridRuntime",std::string{"auto"});
    auto weights=j.value("hybridWeights",std::string{});
    if (!validWeights(weights)) weights.clear();
    if (!validRuntime(runtime)) throw std::runtime_error("Invalid Hybrid runtime");
    if (!beatrice.empty() && !hybridRoute(beatrice)) beatrice.clear();
    auto& b=j.at("window");
    return {static_cast<unsigned short>(integer(j.at("port"),1,65535)),integer(j.at("page"),0,3),
            {integer(b.at(0),-100000,100000),integer(b.at(1),-100000,100000),
             integer(b.at(2),0,32768),integer(b.at(3),0,32768)},
            j.contains("language")?integer(j.at("language"),0,3):3,close,theme,profile,
            j.contains("accent") && j["accent"].is_number_unsigned() && j["accent"]<accentCount?j["accent"].get<int>():0,beatrice,runtime,weights};
}

const ModelSlot* slot(const ServerInfo& info) {
    if (info.catalog && info.ready && info.tuningAvailable)
        for (auto& m:info.catalog->models) if (m.slot==info.slot) return &m;
    return nullptr;
}

std::string presetKey(unsigned short port,const std::string& engine,const ModelSlot& m) {
    return Json::array({port,engine,m.slot,m.name,m.modelFile,m.indexFile,m.samplingRate,m.f0,m.isONNX}).dump();
}

std::string key(unsigned short port,const ServerInfo& h,const ModelSlot& m) {
    // Speaker IDs and semitones are properties of the same Beatrice ZIP.
    // Keep the existing key when switching engines. Chunk length stays on the Worker.
    return presetKey(port,m.beatrice()?"beatrice":h.backendFor(m),m);
}

void validateModels(const Json& models) {
    if (models.at("format")!="vc-models-1" || !models.at("presets").is_object())
        throw std::runtime_error("Invalid model preferences");
    for (auto& p:models.at("presets")) {
        integer(p.at("tran"),-24,24);
        if (p.contains("speaker")) integer(p.at("speaker"),0,255);
        if (p.contains("volumeMode") && (!p.at("volumeMode").is_string() ||
                !Tuning::validVolumeMode(p.at("volumeMode").get<std::string>())))
            throw std::runtime_error("Invalid volume mode");
        if (p.contains("indexScope") && (!p.at("indexScope").is_string() ||
                !Tuning::validIndexScope(p.at("indexScope").get<std::string>())))
            throw std::runtime_error("Invalid index scope");
        if (p.contains("rmvpeThreshold")) {
            const auto& threshold=p.at("rmvpeThreshold");
            if (!threshold.is_number() || threshold<0 || threshold>1)
                throw std::runtime_error("Invalid RMVPE threshold");
        }
        if (p.contains("rmsMixRate")) {
            const auto& mix=p.at("rmsMixRate");
            if (!mix.is_number() || mix<0 || mix>1) throw std::runtime_error("Invalid RMS mix");
        }
        auto& r=p.at("indexRatio");
        auto& t=p.at("protect");
        if (!r.is_number() || !t.is_number() || r<0 || r>1 || t<0 || t>0.5)
            throw std::runtime_error("Invalid tuning");
    }
}

Json readJson(const fs::path& path) {
    if (fs::file_size(path)>1024*1024) throw std::runtime_error("Large config");
    std::ifstream in(path,std::ios::binary);
    return Json::parse(in);
}

// Keep the last valid generation even if power is lost during a write.
// A recovered section must never rotate its damaged primary over the backup.
void persist(const fs::path& root,int i,const Json& data,bool recovered) {
    const auto dir=root/"config", backup=dir/"backup";
    fs::create_directories(backup);
    auto file=dir/names[i], temp=file;
    temp+=L".tmp."+std::to_wstring(GetCurrentProcessId());
    auto bytes=data.dump(2);
    if (bytes.size()>1024*1024) throw std::runtime_error("Large config");
    std::ofstream out(temp,std::ios::binary|std::ios::trunc);
    out.write(bytes.data(),bytes.size());
    out.close();
    if (!out) throw std::runtime_error("Config write failed");
    if (fs::exists(file) && !recovered) {
        auto prev=backup/names[i];
        auto copy=temp;
        copy+=L".prev";
        fs::copy_file(file,copy,fs::copy_options::overwrite_existing);
        if (!MoveFileExW(copy.c_str(),prev.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Backup failed");
    }
    if (!MoveFileExW(temp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Config replace failed");
}

void logEvent(const fs::path& root,int i,const char* event) noexcept {
    try {
        fs::create_directories(root/"logs");
        const auto path=root/"logs"/"client.log";
        std::ofstream out(path,fs::exists(path)&&fs::file_size(path)>65536?std::ios::trunc:std::ios::app);
        out<<std::chrono::system_clock::to_time_t(std::chrono::system_clock::now())<<" "<<names[i]<<" "<<event<<"\n";
    } catch (...) {}
}
} // namespace

std::filesystem::path appDirectory() {
    wchar_t buffer[32768];
    const auto n=GetModuleFileNameW(nullptr,buffer,32768);
    if (!n || n>=32768) throw std::runtime_error("无法定位应用目录");
    return std::filesystem::path(buffer).parent_path();
}

Preferences::Preferences(fs::path root,std::function<void()> notify)
    :root_(std::move(root)),notify_(std::move(notify)) {}
Preferences::~Preferences() { close(); }

DesktopSettings Preferences::load(Options& options) {
    DesktopSettings d;
    // A second desktop may inspect the settings but cannot replace a newer
    // snapshot with its stale in-memory copy. Windows releases this on crash.
    const auto dir=root_/"config";
    std::error_code ec;
    fs::create_directories(dir,ec);
    if (!ec) {
        auto handle=CreateFileW((dir/L".writer.lock").c_str(),GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,
                                FILE_ATTRIBUTE_HIDDEN|FILE_FLAG_DELETE_ON_CLOSE,nullptr);
        if (handle!=INVALID_HANDLE_VALUE) directoryLock_=handle;
        else anotherWriter_=GetLastError()==ERROR_SHARING_VIOLATION;
    }
    data_={desktop(d),routeProfile(options),Json{{"format","vc-models-1"},{"presets",Json::object()}}};
    for (int i=0;i<3;++i) {
        const auto bit=1u<<i;
        bool broken=false;
        bool loaded=false;
        for (auto& path:{dir/names[i],dir/"backup"/names[i]}) {
            try {
                if (!fs::exists(path)) continue;
                auto value=readJson(path);
                if (i==0) d=readDesktop(value);
                if (i==1) options=readRoutes(value,options);
                if (i==2) validateModels(value);
                data_[i]=std::move(value);
                if (path.parent_path()!=dir) {
                    recovered_|=bit;
                    dirty_|=bit;
                    if (directoryLock_) logEvent(root_,i,"restored from backup");
                }
                broken=false;
                loaded=true;
                break;
            } catch (...) { broken=true; }
        }
        if (broken) {
            invalid_|=bit;
            if (directoryLock_) logEvent(root_,i,"invalid, preserved original");
        } else if (!loaded) dirty_|=bit;
    }
    // Only show the guide for a new, writable profile. A backup, partial
    // profile or an existing writer all indicate an existing installation.
    d.firstRun=directoryLock_ && dirty_==7 && !recovered_ && !invalid_;
    options.port=d.port;
    if (directoryLock_) writer_=std::thread([this]{writeLoop();});
    else if (!anotherWriter_) failures_=7;
    return d;
}

void Preferences::close() {
    if (writer_.joinable()) {
        {
            std::lock_guard lock(mutex_);
            closing_=true;
        }
        wake_.notify_one();
        writer_.join();
    }
    if (directoryLock_) CloseHandle(directoryLock_);
    directoryLock_=nullptr;
}

Preferences::Status Preferences::status() const {
    std::lock_guard lock(mutex_);
    if (anotherWriter_) return Status::ReadOnly;
    if (invalid_) return Status::Invalid;
    if (failures_) return Status::WriteError;
    if (dirty_ || saving_) return Status::Pending;
    return recovered_?Status::Recovered:Status::Saved;
}

void Preferences::changed(unsigned mask) {
    if (!(mask&~invalid_)) return;
    dirty_|=mask&~invalid_;
    ++revision_;
    wake_.notify_one();
}

void Preferences::capture(const DesktopSettings& d,const Options& options) {
    auto prefs=desktop(d), audio=routeProfile(options);
    std::lock_guard lock(mutex_);
    if (prefs!=data_[0]) { data_[0]=std::move(prefs); changed(1); }
    if (audio!=data_[1]) { data_[1]=std::move(audio); changed(2); }
}

void Preferences::remember(unsigned short port,const ServerInfo& info) {
    if (info.shared) return;
    auto m=slot(info);
    if (!m) return;
    auto& t=info.tuning;
    // External slots may have defaults outside the desktop editor's range.
    // Never let an unsupported default poison other saved presets.
    if (t.tran < -24 || t.tran > 24 || !(t.indexRatio>=0 && t.indexRatio<=1) ||
        !(t.protect>=0 && t.protect<=0.5)) return;
    Json saved={{"tran",t.tran},{"indexRatio",t.indexRatio},{"protect",t.protect}};
    if (m->supportsParameter("index_scope",info.backend) && Tuning::validIndexScope(t.indexScope))
        saved["indexScope"]=t.indexScope;
    if (info.inference.beatrice && m->beatriceChunk(t.chunk)) saved["beatriceChunk"]=t.chunk;
    if (info.hybridContext && validHybridContext(t.extraFrames,t.crossfadeFrames,info.hybridLongContext,info.hybridWideWindows)) {
        if (info.hybridWideWindows && validChunk(info.backend,t.chunk,true)) saved["chunk"]=t.chunk;
        saved["extraFrames"]=t.extraFrames;
        saved["crossfadeFrames"]=t.crossfadeFrames;
    }
    if (m->supportsParameter("rms_mix",info.backend) && t.rmsMixRate>=0 && t.rmsMixRate<=1)
        saved["rmsMixRate"]=t.rmsMixRate;
    if (m->supportsParameter("volume_mode",info.backend) && Tuning::validVolumeMode(t.volumeMode))
        saved["volumeMode"]=t.volumeMode;
    if (m->supportsParameter("rmvpe_threshold",info.backend) && t.rmvpeThreshold>=0 && t.rmvpeThreshold<=1)
        saved["rmvpeThreshold"]=t.rmvpeThreshold;
    if (m->supportsParameter("speaker",info.backend) && t.speaker>=0 && t.speaker<int(m->speakers.size()))
        saved["speaker"]=t.speaker;
    std::lock_guard lock(mutex_);
    auto& preset=data_[2]["presets"][key(port,info,*m)];
    if (preset!=saved) { preset=std::move(saved); changed(4); }
}

void Preferences::transferPreset(unsigned short port,const ServerInfo& h,const ModelSlot& old,const ModelSlot* next) {
    if (next && next->modelFile!=old.modelFile) return;
    std::lock_guard lock(mutex_);
    auto& presets=data_[2]["presets"];
    bool modified=false;
    auto transfer=[&](const std::string& engine) {
        const auto from=presetKey(port,engine,old);
        const auto prior=presets.find(from);
        if (prior==presets.end()) return;
        if (next) {
            const auto to=presetKey(port,engine,*next);
            if (from==to) return;
            presets[to]=*prior;
        }
        presets.erase(prior);
        modified=true;
    };
    // The current Worker advertises only its own supported backends. The
    // same model can have independent presets from another RVC Worker.
    if (old.beatrice()) transfer("beatrice");
    else {
        const auto current=h.backendFor(old);
        transfer(current);
        for (auto engine:{"legacy","official","hybrid"})
            if (current!=engine) transfer(engine);
    }
    if (modified) changed(4);
}

Tuning Preferences::recall(unsigned short port,const ServerInfo& info) const {
    auto desired=info.tuning;
    if (info.shared) return desired;
    auto m=slot(info);
    if (!m) return desired;
    std::lock_guard lock(mutex_);
    const auto& presets=data_[2].at("presets");
    auto p=presets.find(key(port,info,*m));
    if (p==presets.end()) return desired;
    if (info.inference.beatrice && p->contains("beatriceChunk") && p->at("beatriceChunk").is_number_integer()
        && m->beatriceChunk(p->at("beatriceChunk").get<int>())) desired.chunk=p->at("beatriceChunk").get<int>();
    if (info.hybridContext && p->contains("extraFrames") && p->contains("crossfadeFrames")
        && p->at("extraFrames").is_number_integer() && p->at("crossfadeFrames").is_number_integer()
        && validHybridContext(p->at("extraFrames").get<int>(),p->at("crossfadeFrames").get<int>(),info.hybridLongContext,info.hybridWideWindows)) {
        if (info.hybridWideWindows && p->contains("chunk") && p->at("chunk").is_number_integer()
            && validChunk(info.backend,p->at("chunk").get<int>(),true))
            desired.chunk=p->at("chunk").get<int>();
        desired.extraFrames=p->at("extraFrames").get<int>();
        desired.crossfadeFrames=p->at("crossfadeFrames").get<int>();
    }
    if (m->supportsParameter("pitch",info.backend)) desired.tran=p->at("tran").get<int>();
    if (m->supportsParameter("rms_mix",info.backend) && p->contains("rmsMixRate"))
        desired.rmsMixRate=p->at("rmsMixRate").get<double>();
    if (m->supportsParameter("volume_mode",info.backend) && p->contains("volumeMode"))
        desired.volumeMode=p->at("volumeMode").get<std::string>();
    if (m->supportsParameter("rmvpe_threshold",info.backend) && p->contains("rmvpeThreshold"))
        desired.rmvpeThreshold=p->at("rmvpeThreshold").get<double>();
    if (m->supportsParameter("speaker",info.backend) && p->contains("speaker")) {
        const auto id=p->at("speaker").get<int>();
        if (id>=0 && id<int(m->speakers.size())) desired.speaker=id;
    }
    if (m->supportsParameter("index",info.backend)) {
        desired.indexRatio=p->at("indexRatio").get<double>();
        if (m->supportsParameter("index_scope",info.backend) && p->contains("indexScope"))
            desired.indexScope=p->at("indexScope").get<std::string>();
        if (m->supportsParameter("protect",info.backend) && desired.indexRatio>0)
            desired.protect=p->at("protect").get<double>();
    }
    return desired;
}

ServerInfo Preferences::restore(unsigned short port,BackendClient& client,const ServerInfo& info) const {
    const auto t=recall(port,info);
    auto& prior=info.tuning;
    if (t.chunk==prior.chunk && t.tran==prior.tran && t.speaker==prior.speaker && t.indexRatio==prior.indexRatio
        && t.protect==prior.protect && t.rmsMixRate==prior.rmsMixRate
        && t.volumeMode==prior.volumeMode && t.rmvpeThreshold==prior.rmvpeThreshold
        && t.indexScope==prior.indexScope
        && t.extraFrames==prior.extraFrames && t.crossfadeFrames==prior.crossfadeFrames) return info;
    return client.applySettings(info,t);
}

void Preferences::writeLoop() {
    using namespace std::chrono_literals;
    std::unique_lock lock(mutex_);
    unsigned repairing=recovered_;
    for (;;) {
        wake_.wait(lock,[&]{return closing_ || dirty_;});
        if (!closing_) {
            const auto version=revision_;
            if (wake_.wait_for(lock,350ms,[&]{return closing_ || revision_!=version;})) continue;
        }
        const unsigned work=dirty_|failures_;
        dirty_=0;
        if (!work && closing_) return;
        saving_=true;
        const auto snapshot=data_;
        lock.unlock();
        unsigned failed=0;
        for (int i=0;i<3;++i) if (work&(1u<<i)) {
            try {
                persist(root_,i,snapshot[i],(repairing&(1u<<i))!=0);
                repairing&=~(1u<<i);
            } catch (...) {
                failed|=1u<<i;
                logEvent(root_,i,"write failed");
            }
        }
        lock.lock();
        failures_=failed;
        saving_=false;
        if (closing_ && !dirty_) return;
        lock.unlock();
        if (notify_) notify_();
        lock.lock();
    }
}
}
