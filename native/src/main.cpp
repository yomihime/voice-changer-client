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
    if (i.backend=="hybrid") {
        result["modelManagement"]=i.modelManagement;
        result["stageDevices"]=i.stageDevices;
        result["stageMs"]=i.stageMs;
        if (i.catalog) {
            result["importFormats"]=i.catalog->rvcFormats;
            result["occupiedModelSlots"]=i.catalog->occupied;
        }
    }
    if (vc::isBeatriceBackend(i.backend)) result["experimental"]=i.backend=="beatrice-open";
    if (i.catalog) for (const auto& model : i.catalog->models) {
        if (model.slot!=i.slot && model.slot!=created) continue;
        auto& target=model.slot==created ? result["created"] : result;
        const auto& d=model.descriptor;
        if (model.beatrice() || i.backend=="hybrid") target["backends"]=d.backends;
        target.update(Json{{"slot",model.slot},{"family",d.family},{"format",d.format},
            {"version",d.version},{"precision",d.precision}});
        if (model.slot==i.slot && i.tuningAvailable) {
            if (model.supportsParameter("pitch",i.backend)) result["pitch"]=i.tuning.tran;
            if (i.backend=="hybrid") {
                if (model.supportsParameter("index",i.backend)) result["indexRatio"]=i.tuning.indexRatio;
                if (model.supportsParameter("protect",i.backend)) result["protect"]=i.tuning.protect;
                if (model.supportsParameter("rms_mix",i.backend)) result["rmsMixRate"]=i.tuning.rmsMixRate;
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
  vc-native select --slot 23 [--backend ENGINE] --exclusive [--port 18888]
Beatrice V2: beatrice-open (experimental PyTorch CPU). See probe for available engines.
  vc-native tune [--pitch -12] [--speaker 0] [--chunk 75] --exclusive [--port 18888]
Hybrid also accepts [--index-rate 0.4] [--protect 0.25] [--rms-mix 0.5] where available.
Chunk units are 128 frames. Hybrid 45 or 75, Legacy 32..375, beatrice-open 30..375, others 8..375.
Import and static INT8 quantization require a free target slot. Select it separately.
Calibration: 3-30 s PCM16 WAV, mono or stereo, 16-96 kHz, up to 16 MiB.
  vc-native convert --in input.wav --out new.wav --exclusive [--port 18888]
  vc-native devices
  vc-native live --input ID --output ID --exclusive [--monitor ID] [--dry]
                 [--seconds 60] [--port 18888] [--limit-ms 600] [--no-auto]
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
    if (mode == "live") allowed = {"--input","--output","--monitor","--seconds","--dry","--port","--exclusive","--no-auto","--limit-ms"};
    else if (mode == "convert") allowed = {"--in","--out","--exclusive","--port"};
    else if (mode == "probe") allowed = {"--port"};
    else if (mode == "import") allowed = {"--model","--target","--port","--exclusive"};
    else if (mode == "quantize") allowed = {"--source","--target","--calibration","--port","--exclusive"};
    else if (mode == "select") allowed = {"--slot","--backend","--port","--exclusive"};
    else if (mode == "tune") allowed = {"--pitch","--speaker","--chunk","--port","--exclusive",
                                        "--index-rate","--protect","--rms-mix"};
    else if (mode != "devices") throw std::invalid_argument("Unknown mode. See --help");
    if(mode=="live" || mode=="convert") allowed.insert({"--gate","--high-pass","--low-pass","--denoise"});
    std::map<std::string, std::string> args;
    for (int i=2; i<argc; ++i) {
        auto key = arg(i);
        if (!allowed.erase(key)) throw std::invalid_argument("Unexpected or repeated option " + key);
        if (key == "--exclusive" || key == "--dry" || key=="--no-auto" || key=="--denoise") args[key] = "yes";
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
        emit(report);
        return 0;
    }
    if (mode == "devices") {
        for (const auto& device : vc::Devices().list())
            emit({{"id",device.id},{"name",device.name},{"capture",device.capture}});
        return 0;
    }
    if (!args.count("--exclusive"))
        throw std::invalid_argument("Stop any other active client on this Host before passing --exclusive");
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
    if (mode=="import" || mode=="quantize" || mode=="select" || mode=="tune") {
        const auto required=[&](const std::string& key) -> const std::string& {
            if (!args.count(key)) throw std::invalid_argument("Missing option "+key);
            return args.at(key);
        };
        const auto slot=[&](const char* key) {return static_cast<int>(number(required(key),499,true));};
        int target=-1,source=-1,speaker=-1,pitch=0,chunk=0;
        fs::path path;
        if (mode=="select") {
            source=slot("--slot");
            if (args.count("--backend") && !vc::isBeatriceBackend(args.at("--backend")))
                throw std::invalid_argument("Expected beatrice or beatrice-open");
        }
        else if (mode=="tune") {
            if (!args.count("--speaker") && !args.count("--pitch") && !args.count("--chunk")
                && !args.count("--index-rate") && !args.count("--protect") && !args.count("--rms-mix"))
                throw std::invalid_argument("Specify at least one tuning option");
            if (args.count("--speaker")) speaker=int(number(args.at("--speaker"),255,true));
            if (args.count("--chunk")) chunk=int(number(args.at("--chunk"),375));
            if (args.count("--pitch")) {
                auto value=args.at("--pitch");
                const int sign=value.front()=='-'?-1:1;
                if (sign==-1 || value.front()=='+') value.erase(0,1);
                pitch=sign*int(number(value,24,true));
            }
        } else {
            target=slot("--target");
            if (mode=="quantize") source=slot("--source");
            path=fs::u8path(required(mode=="quantize"?"--calibration":"--model"));
        }
        vc::withWriter(o.port,[&] {
            vc::BackendClient api(o.port,stop);
            auto info=api.probe();
            if (mode=="import") info=api.importModel(info,target,path);
            else if (mode=="quantize") info=api.convertModel(info,source,target,"int8",path);
            else if (mode=="select") info=api.selectModel(info,source,args["--backend"]);
            else {
                auto next=info.tuning;
                auto supports=[&](const char* key) {
                    for (const auto& m:info.catalog->models)
                        if (m.slot==info.slot) return m.supportsParameter(key,info.backend);
                    return false;
                };
                auto ratio=[&](const char* arg,const char* parameter,double& value) {
                    if (!args.count(arg)) return;
                    if (info.backend!="hybrid" || !supports(parameter))
                        throw std::invalid_argument(std::string("Unavailable setting ")+arg);
                    const auto& text=args.at(arg);
                    size_t used=0;
                    value=std::stod(text,&used);
                    if (used!=text.size() || text.find_first_not_of("0123456789.")!=std::string::npos)
                        throw std::invalid_argument("Invalid ratio");
                };
                ratio("--index-rate","index",next.indexRatio);
                ratio("--protect","protect",next.protect);
                ratio("--rms-mix","rms_mix",next.rmsMixRate);
                if (speaker>=0) {
                    if (!supports("speaker")) throw std::invalid_argument("Speaker unavailable for this model");
                    next.speaker=speaker;
                }
                if (args.count("--pitch")) next.tran=pitch;
                if (chunk) next.chunk=chunk;
                info=api.applySettings(info,next);
            }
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
            {"inputRms",p.dsp.inputRms},{"gateOpen",p.dsp.gateOpen},{"threshold",p.dsp.threshold},
            {"peak",p.peak},{"lastMs",p.lastMs},{"inputDropped",e.inputDropped},
            {"mainDropped",e.mainDropped},{"monitorDropped",e.monitorDropped},
            {"mainUnderruns",e.mainUnderruns},{"monitorUnderruns",e.monitorUnderruns},
            {"mainPpm",e.mainPpm},{"monitorPpm",e.monitorPpm},
            {"rtf",p.rtf},{"overloaded",p.overloaded},{"limitMs",p.bufferLimitMs},
            {"transport",p.transport.empty() ? Json(nullptr) : Json(p.transport)},
            {"linkRtf",value(p.linkRtf)},{"serverRtf",value(p.server.rtf)},
            {"serverProcessingMs",value(p.server.processing)},{"hostQueueMs",value(p.server.hostQueue)},
            {"workerQueueMs",value(p.server.workerQueue)},
            {"autoResets",p.autoResets},{"resets",p.resets},{"resetDiscarded",p.resetDiscarded},
            {"queuedFrames",{e.inputQueued,e.mainQueued,e.monitorQueued}}});
    };
    if (mode == "convert") {
        if (!args.count("--in") || !args.count("--out")) throw std::invalid_argument("Specify --in and --out");
        o.source = fs::u8path(args["--in"]);
        o.destination = fs::u8path(args["--out"]);
        vc::convertFile(o,stop,notify);
    } else {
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
