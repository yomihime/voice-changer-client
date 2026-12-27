#include "session.hpp"
#include <nlohmann/json.hpp>
#include <windows.h>
#include <iostream>
#include <map>
#include <set>

using Json = nlohmann::json;
namespace {
std::atomic<bool> cancelled{false};
BOOL WINAPI interrupt(DWORD signal) {
    if (signal != CTRL_C_EVENT && signal != CTRL_BREAK_EVENT) return FALSE;
    cancelled.store(true);
    return TRUE;
}

Json describe(const vc::ServerInfo& i, int created = -1) {
    Json result={{"instance",i.instance},{"slot",i.slot},{"device",i.device},{"backend",i.backend},
            {"ready",i.ready},{"busy",i.busy},{"passthrough",i.passthrough},{"blockFrames",i.blockFrames},
            {"binaryPcm",i.binaryPcm}};
    if (!i.beatricePreference.empty()) result["beatriceBackend"]=i.beatricePreference;
    if (i.shared) result["mode"]="shared-v1";
    if (i.shared || i.backend=="hybrid") result["modelManagement"]=i.modelManagement;
    if (i.backend=="hybrid") {
        const auto& plan=i.inference;
        if (!plan.profile.empty()) result["profile"]=plan.profile;
        if (!plan.policy.empty()) result["inference"]={{"policy",plan.policy},{"cuda",plan.cuda},
            {"profiles",plan.profiles},{"sharedProfiles",plan.sharedProfiles},{"warmProfiles",plan.warmProfiles},
            {"defaultProfile",plan.defaultProfile}};
        if (plan.runtimeControls) {
            auto& caps=result["inference"];
            caps["runtimes"]=plan.runtimes;
            caps["sharedRuntimes"]=plan.sharedRuntimes;
            caps["cudaRuntimes"]=plan.cudaRuntimes;
            caps["runtime"]=plan.runtime;
            caps["runtimePreference"]=plan.runtimePreference;
            if (!plan.weights.empty()) {
                caps["weightOptions"]={{"vec",plan.contentWeights},{"f0",plan.pitchWeights}};
                caps["defaultWeights"]=plan.defaultWeights;
                caps["weights"]=plan.weights;
                caps["effectiveWeights"]=plan.effectiveWeights;
            }
            caps["autoQuality"]=plan.autoQuality;
        }
        if (plan.stageControls || plan.beatrice) {
            auto& caps=result["inference"];
            caps["version"]=1;
            if (!plan.qualityTiers.empty()) caps["qualityTiers"]=plan.qualityTiers;
            if (plan.beatrice) caps["family"]="BeatriceV2";
            else for (int j=0;j<3;++j) caps["stageOptions"][vc::stageNames[j]]=plan.stageOptions[j];
            caps["cudaDevices"]=Json::array();
            for (const auto& [id,name]:plan.cudaDevices)
                caps["cudaDevices"].push_back({{"id",id},{"name",name}});
            caps["openvinoDevices"]=Json::array();
            for (const auto& [id,name]:plan.openvinoDevices)
                caps["openvinoDevices"].push_back({{"id",id},{"name",name}});
            if (const auto route=vc::hybridRoute(plan.profile); !plan.beatrice && i.ready && route)
                for (int j=0;j<3;++j) result["stageSelection"][vc::stageNames[j]]=(*route)[j];
        }
        if (i.load.cpu>=0) result["load"]["cpu_percent"]=i.load.cpu;
        if (i.load.gpu>=0) result["load"]["gpu_percent"]=i.load.gpu;
        if (i.load.memory>=0) result["load"]["memory_free_mib"]=i.load.memory;
        if (i.load.vram>=0) result["load"]["vram_free_mib"]=i.load.vram;
        result["stageDevices"]=i.stageDevices;
        result["stageMs"]=i.stageMs;
        if (i.catalog) {
            result["importFormats"]=i.catalog->rvcFormats;
            if (!i.catalog->beatriceFormats.empty()) result["beatriceFormats"]=i.catalog->beatriceFormats;
            result["occupiedModelSlots"]=i.catalog->occupied;
        }
    }
    if (vc::isBeatriceBackend(i.backend)) result["experimental"]=i.backend=="beatrice-open";
    if (i.catalog) for (const auto& model : i.catalog->models) {
        if (model.slot!=i.slot && model.slot!=created) continue;
        auto& target=model.slot==created ? result["created"] : result;
        if (model.runtimes) target["runtimes"]=*model.runtimes;
        const auto& d=model.descriptor;
        if (model.beatrice() || i.backend=="hybrid") target["backends"]=d.backends;
        target.update(Json{{"slot",model.slot},{"family",d.family},{"format",d.format},
            {"version",d.version},{"precision",d.precision}});
        if (model.slot==i.slot && i.tuningAvailable) {
            if (model.supportsParameter("pitch",i.backend)) result["pitch"]=i.tuning.tran;
            if (i.shared || i.backend=="hybrid") {
                if (model.supportsParameter("index",i.backend)) result["indexRatio"]=i.tuning.indexRatio;
                if (model.supportsParameter("index_scope",i.backend)) result["indexScope"]=i.tuning.indexScope;
                if (model.supportsParameter("protect",i.backend)) result["protect"]=i.tuning.protect;
                if (model.supportsParameter("rms_mix",i.backend)) result["rmsMixRate"]=i.tuning.rmsMixRate;
                if (model.supportsParameter("volume_mode",i.backend)) result["volumeMode"]=i.tuning.volumeMode;
                if (model.supportsParameter("rmvpe_threshold",i.backend)) result["rmvpeThreshold"]=i.tuning.rmvpeThreshold;
            }
            if (model.supportsParameter("speaker",i.backend)) {
                result["speaker"]=i.tuning.speaker;
                result["speakerCount"]=model.speakers.size();
            }
        }
    }
    return result;
}
void emit(const Json& event) {
    std::cout << event.dump(-1, ' ', true, Json::error_handler_t::replace) << std::endl;
}

unsigned number(const std::string& str, unsigned max, bool allowZero=false) {
    if (str.empty() || str.size() > 5 || str.find_first_not_of("0123456789") != std::string::npos)
        throw std::invalid_argument("Expected decimal integer");
    auto value = std::stoul(str);
    if ((!value && !allowZero) || value > max) throw std::invalid_argument("Number out of range");
    return value;
}

void help() {
    std::cout << R"(VC Native | Windows x64 | 48 kHz mono
  vc-native probe [--port 18888]
  vc-native import --model voice.zip --target 23 --exclusive [--port 18888]
  vc-native quantize --source 7 --target 23 --calibration speech.wav --exclusive [--port 18888]
  vc-native select --slot 23 [--backend ENGINE] [--runtime auto|rtx|torch|ort|ov] [--profile ID] --exclusive [--port 18888]
Beatrice V2: beatrice-open (experimental PyTorch CPU). See probe for available engines.
  vc-native tune [--pitch -12] [--speaker 0] [--chunk 75] [--extra-ms 3000] [--fade-ms 85] --exclusive [--port 18888]
Hybrid also accepts [--index-rate 0.4] [--index-scope auto|full|recent|short] [--protect 0.25] [--volume-mode rms|sqrt|off] [--rms-mix 0.5] [--rmvpe-threshold 0.03] where available.
Chunk units are 128 frames. Hybrid 15..375 (step 15 on 1.9+, 45 or 75 on older servers), Legacy 32..375, beatrice-open 30..375, others 8..375.
Import and static INT8 quantization require a free target slot. Select it separately.
Calibration: 3-30 s PCM16 WAV, mono or stereo, 16-96 kHz, up to 16 MiB.
  vc-native convert --in input.wav --out new.wav --exclusive [--port 18888]
  vc-native benchmark (--exclusive | --shared) [--port 18888]
  vc-native convert --in input.wav --out new.wav --shared [--slot N] [--port 18888]
                    [--pitch -3] [--speaker 0] [--index-rate 0.4] [--protect 0.25] [--volume-mode rms|sqrt|off] [--rms-mix 0.5] [--rmvpe-threshold 0.03]
Local shared conversions: see probe for capacity (1..5). The block size is fixed.
Hybrid CPU or shared_switch: choose a slot (0..499) or use the current slot.
Hybrid streams: current slot only.
Legacy and Official CUDA: current PyTorch slot only, RMVPE, 48 kHz I/O. Official has no --protect.
Tuning applies to this conversion only. Speaker and RMS mix require Hybrid.
  vc-native devices
  vc-native live --input ID --output ID --exclusive [--monitor ID] [--dry]
                 [--afx input|output|both] [--afx-mode standard|soft|strong] [--afx-rate 16000|48000] [--afx-strength 1..100]
                 [--afx-gpu N] [--afx-dereverb] (both strongly discouraged)
                 [--seconds 60] [--port 18888] [--limit-ms 600] [--no-auto]
For live, replace --exclusive with --shared [--slot N] and optional shared tuning.
Hybrid live and convert: [--profile ID] from probe inference.profiles or sharedProfiles.
Hybrid live and convert: [--weights VEC.F0] from inference.weightOptions, e.g. full.full or v384.w256.
Hybrid RVC: [--runtime auto|rtx|torch|ort|ov] if advertised. A manual choice must match the device.
All CUDA (quality to speed): cuda-all, cuda-all-e, cuda-all-d, cuda-all-f, cuda-all-g.
For custom stages use mix-<vec>-<f0>-<rvc> with values from inference.stageOptions.
If inference.qualityTiers is present, append -q<tier> for RVC, e.g. mix-o-o-o-qe.
Example: --profile mix-g1e-c-g0d (CUDA 1, OpenVINO CPU, CUDA 0).
Example: --profile mix-v0h-c-v0h (OpenVINO GPU.0 FP16 with CPU pitch).
Omit --profile to follow the server. Only use profiles advertised for this mode.
Live buffer limit: 300..3000 ms. --no-auto retains only the 3 s capacity guard.
Live and convert: [--gate 0.05] [--high-pass 100] [--low-pass 10000] [--denoise]
"default" pins the current default device for this session. Omit --monitor to disable.
Only live opens audio streams. Ctrl+C stops. Use headphones for monitoring.
--exclusive confirms no other client is converting on this Host.
)" ;
}
} // namespace

int wmain(int argc, wchar_t** argv) try {
    namespace fs = std::filesystem;
    const auto arg = [&](int i){return fs::path(argv[i]).u8string();};
    if (argc < 2 || arg(1) == "--help") { help(); return 0; }
    const auto mode = arg(1);
    vc::Options o;
    std::set<std::string> allowed;
    if (mode == "live") allowed = {"--afx","--afx-mode","--afx-rate","--afx-strength","--afx-gpu","--afx-dereverb","--input","--output","--monitor","--seconds","--dry","--port","--exclusive","--shared","--slot","--no-auto","--limit-ms"};
    else if (mode == "convert") allowed = {"--in","--out","--exclusive","--shared","--slot","--port"};
    else if (mode == "benchmark") allowed = {"--exclusive","--shared","--port"};
    else if (mode == "probe") allowed = {"--port"};
    else if (mode == "import") allowed = {"--model","--target","--port","--exclusive"};
    else if (mode == "quantize") allowed = {"--source","--target","--calibration","--port","--exclusive"};
    else if (mode == "select") allowed = {"--slot","--backend","--runtime","--profile","--port","--exclusive"};
    else if (mode == "tune") allowed = {"--chunk","--extra-ms","--fade-ms","--port","--exclusive"};
    else if (mode != "devices") throw std::invalid_argument("Unknown mode. See --help");
    if (mode=="convert" || mode=="live" || mode=="tune")
        allowed.insert({"--pitch","--speaker","--index-rate","--index-scope","--protect","--rms-mix","--volume-mode","--rmvpe-threshold"});
    if(mode=="live" || mode=="convert") allowed.insert({"--gate","--high-pass","--low-pass","--denoise","--profile","--runtime","--weights"});
    std::map<std::string, std::string> args;
    for (int i=2; i<argc; ++i) {
        auto key = arg(i);
        if (!allowed.erase(key)) throw std::invalid_argument("Unexpected or repeated option " + key);
        if (key=="--afx-dereverb" || key == "--exclusive" || key == "--shared" || key == "--dry" || key=="--no-auto" || key=="--denoise") args[key] = "yes";
        else {
            if (++i == argc || arg(i).empty() || arg(i).rfind("--",0)==0)
                throw std::invalid_argument("Missing value for " + key);
            args[key] = arg(i);
        }
    }
    if (args.count("--port")) o.port = static_cast<unsigned short>(number(args["--port"],65535));
    if (mode == "probe") {
        const auto info = vc::BackendClient(o.port).probe();
        auto report = describe(info);
        report["audio_session"] = {
            {"busy",info.sessionBusy ? Json(*info.sessionBusy) : Json(nullptr)},
            {"transport",info.sessionTransport.empty() ? Json(nullptr) : Json(info.sessionTransport)},
            {"binary_pcm",info.binaryPcm},{"metrics",info.sessionMetrics}};
        if (info.sharedCapacity) report["audio_session"]["shared_capacity"]=*info.sharedCapacity;
        if (info.sharedActive) report["audio_session"]["shared_active"]=*info.sharedActive;
        if (info.sharedCapacity) {
            report["audio_session"]["shared_switch"]=info.sharedSwitch;
            report["audio_session"]["shared_reason"]=info.sharedReason;
        }
        emit(report);
        return 0;
    }
    if (mode == "devices") {
        for (const auto& device : vc::Devices().list())
            emit({{"id",device.id},{"name",device.name},{"capture",device.capture}});
        return 0;
    }
    o.shared=args.count("--shared")!=0;
    if (args.count("--runtime")) {
        o.runtime=args.at("--runtime");
        if (!vc::validRuntime(o.runtime)) throw std::invalid_argument("Invalid Hybrid runtime");
    }
    if (args.count("--weights")) {
        o.weights=args.at("--weights");
        if (!vc::validWeights(o.weights)) throw std::invalid_argument("Invalid Hybrid weights");
    }
    if (args.count("--profile")) {
        o.profile=args.at("--profile");
        if (!vc::hybridRoute(o.profile)) throw std::invalid_argument("Invalid Hybrid profile");
    }
    if (o.shared && args.count("--exclusive"))
        throw std::invalid_argument("Choose either --shared or --exclusive");
    if (!o.shared && !args.count("--exclusive"))
        throw std::invalid_argument("Stop any other active client on this Host before passing --exclusive");
    if ((mode=="convert" || mode=="live") && args.count("--slot")) {
        if (!o.shared) throw std::invalid_argument("Session slot selection requires --shared");
        o.sharedSlot=int(number(args.at("--slot"),499,true));
    }
    if(args.count("--gate")) {
        const auto& text=args.at("--gate");
        size_t used=0;
        o.processing.gate=std::stof(text,&used);
        if(used!=text.size()) throw std::invalid_argument("Invalid gate");
    }
    if(args.count("--high-pass")) o.processing.highPassHz=number(args.at("--high-pass"),2000);
    if(args.count("--low-pass")) o.processing.lowPassHz=number(args.at("--low-pass"),20000);
    o.processing.denoise=args.count("--denoise")!=0;
    vc::validateProcessing(o.processing);
    SetConsoleCtrlHandler(interrupt,TRUE);
    const auto stop = [] {return cancelled.load();};
    const bool tuning=args.count("--speaker") || args.count("--pitch") || args.count("--chunk")
        || args.count("--extra-ms") || args.count("--fade-ms")
        || args.count("--index-rate") || args.count("--index-scope") || args.count("--protect") || args.count("--rms-mix")
        || args.count("--volume-mode") || args.count("--rmvpe-threshold");
    if (mode=="tune" && !tuning)
        throw std::invalid_argument("Specify at least one tuning option");
    if ((mode=="convert" || mode=="live") && !o.shared && tuning)
        throw std::invalid_argument("Session tuning requires --shared");
    // Parse once for both the exclusive tune command and shared settings.
    if (tuning) {
        int speaker=-1,pitch=0,chunk=0;
        if (args.count("--speaker")) speaker=int(number(args.at("--speaker"),255,true));
        if (args.count("--chunk")) chunk=int(number(args.at("--chunk"),375));
        if (args.count("--pitch")) {
            auto value=args.at("--pitch");
            const int sign=value.front()=='-'?-1:1;
            if (sign==-1 || value.front()=='+') value.erase(0,1);
            pitch=sign*int(number(value,24,true));
        }
        o.restore=[&args,speaker,pitch,chunk](vc::BackendClient& api,const vc::ServerInfo& info) {
            auto next=info.tuning;
            auto supports=[&](const char* key) {
                for (const auto& m:info.catalog->models)
                    if (m.slot==info.slot) return m.supportsParameter(key,info.backend);
                return false;
            };
            auto ratio=[&](const char* arg,const char* parameter,double& value) {
                if (!args.count(arg)) return;
                if ((!info.shared && info.backend!="hybrid") || !supports(parameter))
                    throw std::invalid_argument(std::string("Unavailable setting ")+arg);
                const auto& text=args.at(arg);
                size_t used=0;
                value=std::stod(text,&used);
                if (used!=text.size() || text.find_first_not_of("0123456789.")!=std::string::npos)
                    throw std::invalid_argument("Invalid ratio");
            };
            ratio("--index-rate","index",next.indexRatio);
            if (args.count("--index-scope")) {
                if (!supports("index_scope") || !vc::Tuning::validIndexScope(args.at("--index-scope")))
                    throw std::invalid_argument("Invalid or unavailable index scope");
                next.indexScope=args.at("--index-scope");
            }
            ratio("--protect","protect",next.protect);
            ratio("--rms-mix","rms_mix",next.rmsMixRate);
            ratio("--rmvpe-threshold","rmvpe_threshold",next.rmvpeThreshold);
            if (args.count("--volume-mode")) {
                if (!supports("volume_mode")) throw std::invalid_argument("Volume mode unavailable");
                next.volumeMode=args.at("--volume-mode");
            }
            if (speaker>=0) {
                if (!supports("speaker")) throw std::invalid_argument("Speaker unavailable for this model");
                next.speaker=speaker;
            }
            if (args.count("--pitch")) next.tran=pitch;
            if (chunk) next.chunk=chunk;
            if (args.count("--extra-ms")) next.extraFrames=int(number(args.at("--extra-ms"),10000,true))*48;
            if (args.count("--fade-ms")) next.crossfadeFrames=int(number(args.at("--fade-ms"),1000,true))*48;
            return api.applySettings(info,next);
        };
    }
    if (mode=="import" || mode=="quantize" || mode=="select" || mode=="tune") {
        const auto required=[&](const std::string& key) -> const std::string& {
            if (!args.count(key)) throw std::invalid_argument("Missing option "+key);
            return args.at(key);
        };
        const auto slot=[&](const char* key) {return static_cast<int>(number(required(key),499,true));};
        int target=-1,source=-1;
        fs::path path;
        if (mode=="select") {
            source=slot("--slot");
            if (args.count("--backend") && !vc::isBeatriceBackend(args.at("--backend")))
                throw std::invalid_argument("Expected beatrice or beatrice-open");
        }
        else if (mode!="tune") {
            target=slot("--target");
            if (mode=="quantize") source=slot("--source");
            path=fs::u8path(required(mode=="quantize"?"--calibration":"--model"));
        }
        vc::withWriter(o.port,[&] {
            vc::BackendClient api(o.port,stop);
            auto info=api.probe();
            if (mode=="import") info=api.importModel(info,target,path);
            else if (mode=="quantize") info=api.convertModel(info,source,target,"int8",path);
            else if (mode=="select") info=api.selectModel(info,source,args["--backend"],o.runtime,o.profile);
            else info=o.restore(api,info);
            emit(describe(info,target));
        });
        return 0;
    }
    const auto notify = [](const vc::Progress& p) {
        const auto& e = p.engine;
        const auto value=[](double v){return v < 0 ? Json(nullptr) : Json(v);};
        emit({{"phase",p.phase},{"server",describe(p.host)},{"devices",p.devices},
            {"monitorOffline",p.monitorOffline},
            {"blocks",p.blocks},{"inputFrames",p.inputFrames},{"outputFrames",p.outputFrames},
            {"afxDelayMs",p.afxDelayMs},{"afxBlockMs",p.afxBlockMs},{"inputRms",p.dsp.inputRms},{"gateOpen",p.dsp.gateOpen},{"threshold",p.dsp.threshold},
            {"peak",p.peak},{"lastMs",p.lastMs},{"inputDropped",e.inputDropped},
            {"mainDropped",e.mainDropped},{"monitorDropped",e.monitorDropped},
            {"mainUnderruns",e.mainUnderruns},{"monitorUnderruns",e.monitorUnderruns},
            {"mainPpm",e.mainPpm},{"monitorPpm",e.monitorPpm},
            {"playbackReserveFrames",{e.mainMargin,e.monitorMargin}},
            {"silenceTrimmedFrames",{e.mainTrimmed,e.monitorTrimmed}},
            {"rtf",p.rtf},{"overloaded",p.overloaded},{"limitMs",p.bufferLimitMs},
            {"transport",p.transport.empty() ? Json(nullptr) : Json(p.transport)},
            {"linkRtf",value(p.linkRtf)},{"serverRtf",value(p.server.rtf)},
            {"serverProcessingMs",value(p.server.processing)},{"hostQueueMs",value(p.server.hostQueue)},
            {"workerQueueMs",value(p.server.workerQueue)},
            {"autoResets",p.autoResets},{"resets",p.resets},{"resetDiscarded",p.resetDiscarded},
            {"queuedFrames",{e.inputQueued,e.mainQueued,e.monitorQueued}}});
    };
    if (mode == "benchmark") {
        vc::benchmark(o,stop,[](const vc::Progress& p) {
            if(p.test.complete) emit({{"blocks",p.blocks},{"blockMs",p.host.blockFrames/48.},
                {"p50Ms",p.test.median},{"p95Ms",p.test.p95},{"maxMs",p.test.maximum},
                {"late",p.test.late},{"transport",p.transport}});
        });
    } else if (mode == "convert") {
        if (!args.count("--in") || !args.count("--out")) throw std::invalid_argument("Specify --in and --out");
        o.source = fs::u8path(args["--in"]);
        o.destination = fs::u8path(args["--out"]);
        vc::convertFile(o,stop,notify);
    } else {
        if (args.count("--afx")) {
            o.afx.enabled=true;
            using Route=vc::AfxSettings::Route;
            const auto route=args.at("--afx");
            if (route=="output") o.afx.route=Route::Output;
            else if (route=="both") o.afx.route=Route::Both;
            else if (route!="input") throw std::invalid_argument("Invalid AFX route");
            if (args.count("--afx-strength")) o.afx.strength=number(args.at("--afx-strength"),100);
            if (args.count("--afx-gpu")) o.afx.gpu=number(args.at("--afx-gpu"),63,true);
            if (args.count("--afx-rate")) o.afx.rate=number(args.at("--afx-rate"),48000);
            o.afx.dereverb=args.count("--afx-dereverb")!=0;
            if (o.afx.route==Route::Output && (o.afx.dereverb || args.count("--afx-rate")))
                throw std::invalid_argument("AFX output uses full-band denoising only");
            using Mode=vc::AfxSettings::Mode;
            if (args.count("--afx-mode")) {
                const auto& name=args.at("--afx-mode");
                if (name=="soft") o.afx.mode=Mode::Soft;
                else if (name=="strong") o.afx.mode=Mode::Strong;
                else if (name!="standard") throw std::invalid_argument("Unknown AFX mode");
            }
            if (o.afx.mode==Mode::Soft && (o.afx.route!=Route::Input || o.afx.dereverb || o.afx.rate!=16000))
                throw std::invalid_argument("Soft AFX requires input only, 16000 Hz and no dereverb");
            if (o.afx.mode!=Mode::Standard && args.count("--afx-strength"))
                throw std::invalid_argument("--afx-strength requires standard mode");
            vc::validateAfx(o.afx);
        } else if (args.count("--afx-mode") || args.count("--afx-strength") || args.count("--afx-rate") ||
                   args.count("--afx-gpu") || args.count("--afx-dereverb"))
            throw std::invalid_argument("Specify --afx input, output or both");
        o.input = args["--input"];
        o.output = args["--output"];
        o.monitor = args["--monitor"];
        o.dry = args.count("--dry") != 0;
        if (o.input.empty() || o.output.empty() || (o.dry && o.monitor.empty()))
            throw std::invalid_argument("Select input, output and a monitor for --dry");
        if (args.count("--seconds")) o.seconds = number(args["--seconds"],86400);
        if (args.count("--limit-ms")) o.bufferLimitMs=number(args["--limit-ms"],3000);
        o.autoClear=!args.count("--no-auto");
        vc::stream(o,stop,notify);
    }
    return cancelled.load() ? 130 : 0;
} catch (const std::exception& ex) {
    emit({{"error",ex.what()}});
    return cancelled.load() ? 130 : 1;
}
