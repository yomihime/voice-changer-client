#include "backend.hpp"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
namespace fs = std::filesystem;

void expect(bool value, const char* error) {
    if (!value) throw std::runtime_error(error);
}

template<class T>
void rejects(T operation, const std::string& reason) {
    try {
        operation();
    } catch (const std::runtime_error& error) {
        if (std::string(error.what()).find(reason) != std::string::npos) return;
        throw;
    }
    throw std::runtime_error("Expected failure: " + reason);
}

void edit(vc::BackendClient& client, const std::string& scenario, const std::string& reason) {
    const auto info = client.probe();
    expect(info.catalog && info.catalog->models.size() == 2 && info.catalog->gpus.size() == 2
        && info.catalog->gpus[0].id == -1 && info.catalog->gpus[1].name == "GPU"
        && info.catalog->models[0].iconFile == "声.png" && info.catalog->models[1].iconFile.empty()
        && info.catalog->models[0].samplingRate == 40000 && info.catalog->models[1].isONNX,
        "Invalid catalog");
    auto next = info.tuning;
    if (scenario == "edit_short" || scenario == "edit_long") {
        next.chunk=75;
        expect(client.applySettings(info,next).blockFrames==9600,"Repair of external chunk failed");
    } else if (scenario == "edit_reload") {
        expect(!info.ready && client.selectModel(info,info.slot).ready,"Failed to reload current slot");
    } else if (scenario == "edit_all") {
        expect(info.serverVersion=="0.1.0-alpha.1" && info.engineVersion=="1.0.0" &&
               info.engineId=="vcc" && !info.remoteHost, "Host version metadata lost");
        next = {-1, -12, 32, 0.7, 0.25, "dio"};
        const auto out = client.applySettings(info, next);
        expect(out.ready && out.device == "cpu" && out.tuning.tran == -12 && out.blockFrames == 4096
            && out.tuning.indexRatio == 0.7 && out.tuning.protect == 0.25 && out.tuning.f0Detector == "dio",
            "Tuning failed");
    } else if (scenario == "edit_official") {
        next.f0Detector = "pm";
        expect(client.applySettings(info, next).tuning.f0Detector == "pm", "Official PM rejected");
    } else if (scenario == "edit_context" || scenario == "edit_official_context") {
        expect(next.extraFrames == 4096 && next.crossfadeFrames == 4096 && next.silentThreshold == 0.003,
            "Wrong context readback");
        next.extraFrames = 480000;
        next.crossfadeFrames = scenario == "edit_context" ? 48 : 0;
        const auto out = client.applySettings(info, next);
        expect(out.tuning.extraFrames == next.extraFrames && out.tuning.crossfadeFrames == next.crossfadeFrames,
            "Wrong context update");
    } else if (scenario == "edit_select" || scenario == "edit_initial") {
        const auto out = client.selectModel(info, 12);
        expect(out.ready && out.slot == 12 && out.modelName == "B" && out.tuning.tran == -3,
            "Model defaults not loaded");
    } else if (scenario == "edit_replaced" || scenario == "edit_official_onnx" || scenario == "edit_unknown") {
        rejects([&] { client.selectModel(info, scenario == "edit_unknown" ? 4 : 12); }, reason);
    } else if (scenario == "edit_active") {
        client.begin();
        rejects([&] { client.selectModel(info, 12); }, "Stop audio");
        rejects([&] { client.applySettings(info, next); }, "Stop audio");
    } else if (scenario == "edit_noop") {
        expect(client.applySettings(info, next).ready, "No-op failed");
    } else {
        next.tran = 1;
        next.chunk = 100;
        if (scenario == "edit_gpu") next.gpu = 2;
        if (scenario == "edit_pitch") next.tran = 25;
        if (scenario == "edit_protect") next.protect = 0.6;
        if (scenario == "edit_ratio") next.indexRatio = std::numeric_limits<double>::quiet_NaN();
        if (scenario == "edit_detector") next.f0Detector = "dio&val=1";
        if (scenario == "edit_chunk") next.chunk = 31;
        if (scenario == "edit_old_context") next.extraFrames = 480;
        if (scenario == "edit_extra") next.extraFrames = 480001;
        if (scenario == "edit_crossfade") next.crossfadeFrames = 0;
        if (scenario == "edit_crossfade_large") next.crossfadeFrames = 48001;
        if (scenario == "edit_no_index") next.indexRatio = 0.1;
        if (scenario == "edit_official_protect") next.protect = 0.3;
        if (scenario == "edit_fallback") next.gpu = -1;
        rejects([&] { client.applySettings(info, next); }, reason);
    }
}

const vc::ModelSlot& lookup(const vc::ServerInfo& info, int slot) {
    if (info.catalog)
        for (const auto& item : info.catalog->models)
            if (item.slot == slot) return item;
    throw std::runtime_error("Missing model slot");
}

void sameFile(const fs::path& source, const fs::path& result) {
    std::ifstream in(source, std::ios::binary), out(result, std::ios::binary);
    expect(in && out && fs::file_size(source) == fs::file_size(result), "Missing file or wrong size");
    std::array<char, 65536> left{}, right{};
    for (auto size = fs::file_size(source); size > 0;) {
        const auto n = static_cast<std::streamsize>(std::min<std::uintmax_t>(left.size(), size));
        expect(in.read(left.data(), n) && out.read(right.data(), n) &&
            std::equal(left.begin(), left.begin() + n, right.begin()), "Wrong downloaded bytes");
        size -= n;
    }
}

void library(vc::BackendClient& client, const fs::path& model, const fs::path& index,
             const fs::path& cover, const fs::path& output, bool loadModel=false) {
    auto info = client.probe();
    expect(info.modelManagement && info.catalog && info.ready, "Need isolated Host and active model");
    for (int id : info.catalog->occupied) expect(id != 23 && id != 24, "Need two free test slots");
    expect(fs::create_directory(output), "Need a fresh output directory");
    auto settings = info.tuning;
    settings.extraFrames = 7680;
    settings.crossfadeFrames = 2400;
    info = client.applySettings(info, settings);
    expect(info.tuning.extraFrames == 7680 && info.tuning.crossfadeFrames == 2400, "Context update failed");
    info = client.importModel(info, 23, model, index, "音声サンプル", "最初の説明", cover);
    const auto firstIcon = lookup(info, 23).iconFile;
    info = client.editModel(info, 23, "確認用モデル", "更新済み\n二行目", cover);
    expect(lookup(info, 23).iconFile != firstIcon, "Cover was not replaced");
    info = client.moveModel(info, 23, 24);
    if (loadModel) {
        const int active=info.slot;
        info=client.selectModel(info,24);
        expect(info.ready && info.slot==24,"Cannot load imported model");
        info=client.selectModel(info,active);
        expect(info.ready && info.slot==active,"Cannot return to previous model");
        std::cout<<"Imported model loaded and original reselected\n";
    }
    const auto item = lookup(info, 24);
    const auto raw = output / L"raw.pth", folder = output / L"bundle";
    client.downloadModel(info, 24, raw);
    client.exportModel(info, 24, folder);
    sameFile(model, raw);
    sameFile(model, folder / model.filename());
    sameFile(index, folder / index.filename());
    sameFile(cover, folder / fs::u8path(item.iconFile));
    std::ifstream params(folder / L"params.json", std::ios::binary);
    const auto metadata = nlohmann::json::parse(params);
    expect(metadata.at("name") == item.name && metadata.at("description") == item.description
            && metadata.at("iconFile") == item.iconFile && metadata.at("modelFile") == item.modelFile
            && metadata.at("indexFile") == item.indexFile, "Portable metadata mismatch");
    rejects([&] { client.downloadModel(info, 24, raw); }, "new destination");
    rejects([&] { client.exportModel(info, 24, folder); }, "new destination");
    info = client.editModel(info, 24, item.name, item.description, {}, true);
    expect(lookup(info, 24).iconFile.empty(), "Cover removal failed");
    info = client.deleteModel(info, 24);
    expect(info.ready && info.tuning.extraFrames == 7680 && info.tuning.crossfadeFrames == 2400,
        "Active model disturbed");
    std::cout << "Verified context 7680/2400, import 23, metadata and cover, move 24, raw and bundle bytes, "
                 "no overwrite, remove cover, delete 24; active slot " << info.slot << " ready\n";
}

void libraryFailure(vc::BackendClient& client, const std::string& scenario, const std::string& reason) {
    const auto info = client.probe();
    const fs::path output = L"new-folder";
    if (scenario.find("model_readonly_")==0) {
        if (!reason.empty()) {
            expect(!info.ready, "Unverified playback accepted");
            rejects([&] { client.begin(); }, reason);
            return;
        }
        const auto& item=lookup(info,7);
        expect(info.ready && !info.tuningAvailable && !item.metadataEditable && item.descriptor.playbackOnly,
               "Missing read-only fallback");
        rejects([&] { client.editModel(info,7,"changed",""); }, "Invalid model revision");
        rejects([&] { client.applySettings(info,info.tuning); }, "settings unavailable");
        rejects([&] { client.selectModel(info,12); }, info.backend=="official"?"PyTorch":"unsupported_model");
        client.begin();
    } else if (scenario.find("model_nonf0_")==0) {
        auto t=info.tuning;
        t.indexRatio=0.7;
        if (reason.empty()) expect(client.applySettings(info,t).tuning.indexRatio==0.7,"Index unavailable");
        else rejects([&] { client.applySettings(info,t); },reason);
    } else if (scenario.find("model_int8_")==0) {
        const auto input=scenario=="model_int8_missing"?fs::path{}:fs::path(L"speech.wav");
        const auto convert=[&]{return client.convertModel(info,7,23,"int8",input);};
        if (!reason.empty()) rejects(convert,reason);
        else {
            auto now=convert();
            expect(now.slot==7 && lookup(now,23).descriptor.precision=="int8", "Static INT8 unavailable");
            expect(client.selectModel(now,23).ready, "Quantized ONNX unavailable");
        }
    } else if (scenario.find("model_beatrice_")==0) {
        if (scenario=="model_beatrice_dual") {
            expect(vc::minimumChunk("beatrice-open")==30 && vc::minimumChunk("beatrice")==8,
                   "Beatrice engines must keep separate minimum blocks");
            auto now=client.selectModel(info,23,"beatrice-open");
            expect(now.ready && now.backend=="beatrice-open" && now.tuningAvailable && now.tuning.chunk==60,
                   "Cannot activate experimental CPU engine");
            auto next=now.tuning;
            next.speaker=1;
            next.tran=-4;
            next.chunk=30;
            now=client.applySettings(now,next);
            expect(now.tuning.chunk==30 && now.tuning.speaker==1 && now.tuning.tran==-4, "Experimental tuning failed");
            now=client.selectModel(now,23,"beatrice");
            expect(now.ready && now.backend=="beatrice" && now.tuning.speaker==1 && now.tuning.tran==-4,
                   "Lost speaker or pitch on same-slot engine switch");
            now=client.selectModel(now,23,"beatrice-open");
            expect(now.ready && now.backend=="beatrice-open" && now.tuning.chunk==60, "Engine switch failed");
            now=client.selectModel(now,7);
            expect(now.ready && now.backend=="legacy", "Return from experimental engine to RVC failed");
        } else if (scenario=="model_beatrice_only") {
            auto now=client.selectModel(info,23);
            expect(now.backend=="beatrice-open" && now.device=="cpu" && now.ready, "Experimental-only Host failed");
            rejects([&]{client.selectModel(now,23,"beatrice");},"unsupported_model");
        } else if (scenario=="model_beatrice_legacy" || scenario=="model_beatrice_rejected" || scenario=="model_beatrice_wrong") {
            rejects([&]{client.selectModel(info,23,"beatrice-open");},reason);
        } else if (scenario=="model_beatrice_old" || scenario=="model_beatrice_unavailable") {
            rejects([&]{client.importModel(info,23,L"voice.zip");},reason);
        } else if (scenario=="model_beatrice_disabled") {
            expect(lookup(info,23).beatrice() && !lookup(info,23).supportsBackend("beatrice"),
                   "Missing runtime accepted");
            rejects([&]{client.selectModel(info,23);},reason);
        } else {
            auto now=client.importModel(info,23,L"voice.zip");
            const auto& entry=lookup(now,23);
            expect(entry.beatrice() && entry.supportsBackend("beatrice") && !entry.supportsBackend("legacy")
                   && entry.speakers.size()==2 && entry.speakers[1]=="話者 B" && !entry.canConvert("int8","legacy"),
                   "Unexpected Beatrice descriptor");
            now=client.selectModel(now,23);
            expect(now.ready && now.backend=="beatrice" && now.device=="cpu" && now.tuningAvailable
                   && now.tuning.gpu==-1 && now.tuning.speaker==0, "Beatrice settings unavailable");
            auto t=now.tuning;
            t.speaker=2;
            rejects([&]{client.applySettings(now,t);},"Invalid speaker");
            t.speaker=1;
            t.gpu=0;
            rejects([&]{client.applySettings(now,t);},"unsupported_model");
            t.gpu=-1;
            t.tran=4;
            t.chunk=30;
            now=client.applySettings(now,t);
            expect(now.tuning.tran==4 && now.tuning.speaker==1 && now.blockFrames==3840, "Beatrice edit failed");
            client.exportModel(now,23,output);
            sameFile(L"voice.zip",output/L"voice.zip");
            now=client.selectModel(now,7);
            expect(now.ready && now.backend=="legacy" && now.slot==7, "Cannot return to RVC");
        }
    } else if (scenario == "model_onnx_import") {
        auto now = client.importModel(info, 23, L"model.onnx");
        const auto& item = lookup(now, 23);
        expect(item.isONNX && item.descriptor.precision == "fp16" && item.supportsBackend("legacy")
               && !item.supportsBackend("official") && !item.canConvert("fp32","legacy"), "Bad ONNX descriptor");
        expect(client.selectModel(now, 23).ready, "Imported ONNX unavailable");
    } else if (scenario == "model_onnx_old" || scenario == "model_onnx_withdrawn") {
        rejects([&] { client.importModel(info, 23, L"model.onnx"); }, reason);
    } else if (scenario == "model_onnx_params") {
        const auto& item=lookup(info,7);
        expect(!item.supportsParameter("pitch","legacy") && item.supportsParameter("detector","legacy")
               && !item.supportsParameter("protect","legacy"), "Descriptor bypassed");
        auto t=info.tuning;
        t.tran=5;
        rejects([&] { client.applySettings(info,t); }, reason);
    } else if (scenario.find("model_convert_")==0) {
        const int target=scenario=="model_convert_occupied"?4:23;
        const auto convert=[&]{return client.convertModel(info,7,target,"fp16");};
        if (scenario=="model_convert_success") {
            auto now=convert();
            expect(now.slot==7 && lookup(now,23).descriptor.precision=="fp16", "Wrong conversion");
            expect(client.selectModel(now,23).ready, "Converted ONNX unavailable");
        } else rejects(convert,reason);
    } else if (scenario == "model_empty" || scenario == "model_abort") {
        expect(info.modelManagement && !info.ready && info.slot == -1 && info.catalog->models.empty(),
            "Empty Host rejected");
        if (scenario == "model_abort") {
            rejects([&] { client.importModel(info, 23, L"model.pth"); }, reason);
        } else {
            const auto now = client.importModel(info, 23, L"model.pth");
            expect(lookup(now, 23).name == "model" && !now.ready, "Import into empty Host failed");
        }
    } else if (scenario == "model_long") {
        expect(!lookup(info,23).metadataEditable,"Oversized description accepted for editing");
        rejects([&] { client.editModel(info,23,"updated",""); }, reason);
    } else if (scenario == "model_occupied" || scenario == "model_disk") {
        rejects([&] { client.moveModel(info, 23, scenario == "model_disk" ? 16 : 4); }, reason);
    } else if (scenario == "model_active" || scenario == "model_revision" || scenario == "model_missing") {
        rejects([&] { client.deleteModel(info, scenario == "model_active" ? 7 : 23); }, reason);
    } else {
        rejects([&] { client.exportModel(info, 23, output); }, reason);
        expect(!fs::exists(output), "Incomplete export published");
        for (const auto& item : fs::directory_iterator(fs::current_path()))
            expect(item.path().extension() != ".part", "Temporary data remained");
    }
}

void serverDevice(vc::BackendClient& client, const std::string& scenario, const std::string& reason) {
    const auto info = client.probe();
    auto desired = info.serverDevice;
    if (scenario == "device_restarted") {
        rejects([&] { client.stopServerDevice(info); }, reason);
        return;
    }
    if (scenario == "device_unplugged") {
        expect(desired.inputs.empty() && desired.active && desired.requested, "Expected disconnected input");
        expect(!client.stopServerDevice(info).busy, "Unplug prevented explicit stop");
        return;
    }
    desired.input = 3;
    desired.output = 8;
    if (scenario == "device_cycle") {
        expect(desired.available && !desired.enabled && !info.busy && desired.inputs.size() == 1
            && desired.inputs[0].name == "マイク [WASAPI]" && desired.outputs.size() == 2,
            "Invalid Server Device list");
        desired.monitor = 12;
        desired.inputGain = 1.25;
        desired.outputGain = 0.75;
        desired.monitorGain = 0.125;
        desired.rate = 44100;
        desired.chunk = 90;
    }
    if (scenario == "device_default_input") desired.input = -1;
    if (scenario == "device_default_output") desired.output = -1;
    if (scenario == "device_monitor") desired.monitor = 3;
    if (scenario == "device_gain") desired.outputGain = std::numeric_limits<double>::quiet_NaN();
    if (scenario == "device_chunk") desired.chunk = 31;
    if (scenario == "device_rate") desired.rate = 12345;
    if (scenario == "device_official") desired.rate = 192000;
    if (!reason.empty()) {
        rejects([&] { client.startServerDevice(info, desired); }, reason);
        return;
    }
    const auto started = client.startServerDevice(info, desired);
    const auto& d = started.serverDevice;
    expect(started.busy && d.enabled && d.active && d.ownsAudio && d.requested && d.state == "active"
        && d.inputRate == desired.rate && d.outputRate == desired.rate && d.monitor == desired.monitor
        && d.chunk == desired.chunk && d.inputGain == desired.inputGain && d.outputGain == desired.outputGain
        && d.monitorGain == desired.monitorGain, "Server Device did not start with desired settings");
    if (scenario == "device_detach") return; // Releasing the lease must not stop the device.
    const auto stopped = client.stopServerDevice(started);
    const auto& end = stopped.serverDevice;
    expect(!stopped.busy && !end.enabled && !end.requested && !end.active && !end.ownsAudio
        && end.inputRate == 48000 && end.outputRate == 48000 && end.rate == desired.rate,
        "Client audio was not restored");
}

void hybrid(vc::BackendClient& client, const std::string& scenario, const std::string& reason) {
    if (scenario=="hybrid_engine" || scenario=="hybrid_version" || scenario=="hybrid_rate" ||
        scenario=="hybrid_f0" || scenario=="hybrid_block" || scenario=="hybrid_context") {
        rejects([&]{client.begin();},reason);
        return;
    }
    const auto info=client.probe();
    if (scenario=="hybrid_pth_only" || scenario=="hybrid_pth_disabled") {
        expect(info.catalog->canImport("pth") == (scenario=="hybrid_pth_only")
               && !info.catalog->canImport("onnx"),"PTH-only import negotiation");
        return;
    }
    if (scenario=="hybrid_wide") {
        vc::Inference plan;
        plan.contentWeights={"full","v384"};
        plan.pitchWeights={"full","w256"};
        expect(plan.offersWeights("v384.w256") && plan.offersWeights("full.w256") &&
               !plan.offersWeights("v384.core32") && !plan.offersWeights("v384.w256@full.full") &&
               !plan.offersWeights("v384.w256\r\nX-Extra: 1") && !plan.offersWeights("full.../file.pth"),
               "Only the installed, known weight choices can be requested");
        expect(info.hybridWideWindows && info.hybridMultiBlockFade && !vc::validChunk("hybrid",60) &&
               vc::validChunk("hybrid",15,true) && !vc::validChunk("hybrid",16,true),"Window negotiation");
        auto desired=info.tuning;
        desired.extraFrames=480000;
        desired.crossfadeFrames=4080;
        desired.chunk=375;
        const auto now=client.applySettings(info,desired);
        expect(now.ready && now.tuning.extraFrames==480000 && now.tuning.chunk==375,"Wide window readback");
        return;
    }
    if (scenario=="hybrid_long") {
        expect(info.hybridLongContext && !info.hybridMultiBlockFade && info.catalog->canImport("pth"),"Missing Hybrid 1.8 capabilities");
        auto desired=info.tuning;
        desired.extraFrames=144000;
        desired.crossfadeFrames=4080;
        const auto now=client.applySettings(info,desired);
        expect(now.ready && now.tuning.extraFrames==144000 && now.tuning.crossfadeFrames==4080,"Long context readback");
        return;
    }
    if (scenario=="hybrid_library") {
        expect(info.ready && info.modelManagement && info.catalog->canImport("onnx")
            && !info.catalog->canImport("pth") && !info.catalog->canImport("zip")
            && info.catalog->coverUpload && info.catalog->occupied.back()==35
            && info.stageDevices.at("rvc")=="CUDA" && info.stageMs.at("vec")==9.7,
            "Invalid Hybrid library or stage capabilities");
        return;
    }
    expect(info.backend=="hybrid" && info.device=="cuda:0" && info.ready && info.tuningAvailable
        && !info.serverDevice.available && !info.modelManagement && !info.catalog->canImport("onnx"),
        "Unexpected hybrid capabilities");
    const auto& m=info.catalog->models.front();
    expect(m.supportsBackend("hybrid") && !m.supportsBackend("legacy") && !m.supportsBackend("official")
        && !m.supportsParameter("detector","hybrid") && m.supportsParameter("rms_mix","hybrid"),
        "Invalid hybrid descriptor");
    auto next=info.tuning;
    next.tran=1;
    if (scenario=="hybrid_adjust") {
        next.tran=info.tuning.tran;
        next.extraFrames=15360;
        next.crossfadeFrames=1440;
        const auto applied=client.applySettings(info,next);
        expect(applied.hybridContext && applied.tuning.extraFrames==15360 && applied.tuning.crossfadeFrames==1440,
            "Hybrid context readback failed");
        return;
    }
    if (scenario=="hybrid_extra") next.extraFrames=0;
    if (scenario=="hybrid_fade") next.crossfadeFrames=64;
    if (scenario=="hybrid_gpu") next.gpu=0;
    if (scenario=="hybrid_detector") next.f0Detector="dio";
    if (scenario=="hybrid_mix") next.rmsMixRate=1.1;
    if (scenario=="hybrid_speaker") next.speaker=2;
    if (scenario=="hybrid_chunk") next.chunk=60;
    rejects([&]{client.applySettings(info,next);},reason);
}

void run(unsigned short port, const std::string& scenario, const std::string& reason) {
    using namespace std::chrono;
    auto stopAt = steady_clock::time_point::max();
    vc::BackendClient client(port, [&] { return steady_clock::now() >= stopAt; });
    float input[] = {-1.5f, -0.5f, -0.5f / 32768, 0.f, 0.5f, 1.5f};
    const auto convert = [&] { return client.convert(input, 6); };
    rejects(convert, "No active");
    if (scenario.find("hybrid_") == 0) {
        hybrid(client,scenario,reason);
    } else if (scenario.find("device_") == 0) {
        serverDevice(client, scenario, reason);
    } else if (scenario.find("edit_") == 0) {
        edit(client, scenario, reason);
    } else if (scenario.find("model_") == 0) {
        libraryFailure(client, scenario, reason);
    } else if (scenario == "ok") {
        const auto info = client.probe();
        expect(info.instance == "fixture" && info.device == "cuda:0" && info.backend == "legacy"
            && info.modelName == "音声A" && info.slot == 7 && info.blockFrames == 9600 && info.ready && !info.busy && !info.passthrough,
            "Invalid probe");
        client.begin();
        rejects([&] { client.convert(nullptr, 6); }, "Invalid PCM");
        rejects([&] { client.convert(input, 0); }, "Invalid PCM");
        rejects([&] { client.convert(input, 240001); }, "Invalid PCM");
        const float nan = std::numeric_limits<float>::quiet_NaN();
        rejects([&] { client.convert(&nan, 1); }, "Non-finite");
        for (int i = 0; i < 2; ++i) {
            const auto output = convert();
            expect(output == std::vector<float>({1.f, 16384.f / 32767, 0.f, 0.f, -0.5f, -1.f}),
                "Incorrect PCM decoding");
        }
        client.begin();
        std::vector<float> full(240000, 1.f);
        auto maximum = client.convert(full.data(), full.size());
        expect(maximum == std::vector<float>(full.size(), -1.f), "Maximum block failed");
    } else if (scenario == "recovered") {
        client.begin();
        convert();
        client.begin();
    } else if (scenario == "silence") {
        client.begin();
        const std::vector<float> silent(6, 0.f);
        expect(client.convert(silent.data(), silent.size()) == silent, "Silence rejected");
    } else if (scenario == "stop_before") {
        stopAt = steady_clock::now();
        rejects([&] { client.begin(); }, "Cancelled");
    } else if (scenario == "stop_info" || scenario == "stop_audio" || scenario == "stop_wait") {
        if (scenario == "stop_audio") client.begin();
        stopAt = steady_clock::now() + milliseconds(450);
        rejects([&] {
            if (scenario == "stop_audio") convert();
            else client.begin();
        }, "Cancelled");
        expect(steady_clock::now() < stopAt + seconds(1), "Cancellation was not prompt");
    } else if (scenario == "official") {
        client.begin();
        expect(convert().size() == 3, "Official variable output rejected");
    } else if (scenario.find("reply_") == 0) {
        client.begin();
        rejects(convert, reason);
        rejects(convert, "No active");
    } else {
        if (scenario.find("changed_") == 0) expect(client.probe().ready, "Initial probe failed");
        rejects([&] { client.begin(); }, reason);
        rejects(convert, "No active");
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        const std::string token(64,'c');
        unsigned short parsed=0;
        auto remote=vc::LanTarget::parse("  192.168.1.5:18888 "+token+"\r\n",parsed);
        expect(parsed==18888 && remote.address=="192.168.1.5" && remote.token==token && remote.pairedLan(),"LAN pairing");
        const std::string label(63,'a'), domain=label+"."+label+"."+label+"."+label.substr(2);
        for (auto name:std::vector<std::string>{"8.8.8.8","vc.Example.com","10.1.1.1",domain}) {
            const auto url=vc::LanTarget::parse("https://"+name+":65535 "+token,parsed);
            expect(parsed==65535 && url.address==name && url.remote() && url.secure() &&
                   url.pairedLan()==(name=="10.1.1.1") &&
                   url.authorization()==L"Authorization: Bearer "+std::wstring(64,L'c')+L"\r\n","Remote TLS pairing");
        }
        for (std::string name:{"10.1.2.3","172.16.1.1","172.31.255.2","192.168.2.1"}) {
            for (bool tls:{true,false}) {
                const auto url=vc::LanTarget::parse((tls?"https://":"http://")+name+":18888",parsed);
                expect(parsed==18888 && url.remote() && !url.pairedLan() && url.secure()==tls && url.authorization().empty(),
                       "Unauthenticated LAN endpoint");
            }
        }
        remote.https=false;
        bool insecure=false;
        try { remote.authorization(); } catch(const std::exception&) { insecure=true; }
        expect(insecure,"Manually built HTTP target allowed credentials");
        for(const auto& line:std::vector<std::string>{
            "http://10.0.0.1:1234 "+token,"http://example.com:80","http://8.8.8.8:80",
            "https://example.com:443","https://8.8.8.8:443","10.1.1.1:443","example.com:443 "+token,
            "https://localhost:443 "+token,"https://svc.LocalHost:443 "+token,"https://127.0.0.1:443 "+token,
            "https://169.254.1.2:443 "+token,"https://100.64.1.2:443 "+token,"https://225.1.2.3:443 "+token,
            "https://192.0.2.1:443 "+token,"https://0.0.0.0:443 "+token,"http://172.32.0.1:80",
            "https://"+domain+"a:443 "+token,"https://a"+label+".org:443 "+token,
            "https://a.-b.net:443 "+token,"https://a..net:443 "+token,"https://a.12:443 "+token,
            "https://host@a.b:443 "+token,"https://a.b:443/path "+token,"https://a.b:443 "+std::string(64,'F'),
            "https://10.1.2.3:443 "+token+"\r\nX: 1",std::string(384,' ')+"http://10.1.2.3:80",
            "127.0.0.1:18888 "+token,"172.32.0.2:443 "+token,"10.0.0.01:443 "+token,
            "10.0.0.2:0 "+token,"192.168.1.1:65536 "+token,"10.0.0.3:1234 "+token+"\r\nX: 1",
            "10.0.0.3:1234 "+token.substr(1),"", "10.0.0.3 "+token,"10.0.0.3:44x "+token}) {
            bool rejected=false;
            try { vc::LanTarget::parse(line,parsed); } catch(const std::exception&) { rejected=true; }
            expect(rejected && parsed==18888,"invalid pairing accepted");
        }
        // Explicit, opt-in integration mode on an isolated Host. Never select
        // this mode by default or use it against a user's working installation.
        const bool int8=argc==6 && std::wstring(argv[1])==L"--int8-load";
        const bool beatrice=argc==5 && std::wstring(argv[1])==L"--beatrice-load";
        const bool load=int8 || beatrice || (argc>=4 && argc<=6 && std::wstring(argv[1])==L"--onnx-load");
        const bool loadModel=argc==7 && std::wstring(argv[1])==L"--library-load";
        const bool portable = loadModel || (argc == 7 && std::wstring(argv[1]) == L"--library-portable");
        expect(load || portable || argc == 4, "Run via backend_fixture.py");
        const auto port = std::stoi(argv[portable || load ? 2 : 1]);
        expect(port > 0 && port <= 65535, "Invalid fixture port");
        if (load) {
            // PORT TARGET [fp32|fp16 [file.onnx]]: select, convert + select or import + select.
            vc::BackendClient client(static_cast<unsigned short>(port));
            const int target=std::stoi(argv[int8 ? 4 : 3]);
            auto info=client.probe();
            if (int8) {
                info=client.convertModel(info,std::stoi(argv[3]),target,"int8",argv[5]);
            } else if (beatrice) {
                expect(_wcsicmp(fs::path(argv[4]).extension().c_str(),L".zip")==0,"Expected .zip input");
                info=client.importModel(info,target,argv[4]);
                expect(lookup(info,target).beatrice(),"Expected BeatriceV2");
            } else if (argc>=5) {
                const auto precision=fs::path(argv[4]).u8string();
                expect(precision=="fp32" || precision=="fp16", "Expected fp32 or fp16");
                if (argc==6) {
                    expect(fs::path(argv[5]).extension()==L".onnx", "Expected .onnx input");
                    info=client.importModel(info,target,argv[5]);
                } else info=client.convertModel(info,info.slot,target,precision);
                const auto& item=lookup(info,target);
                expect(item.isONNX && item.descriptor.precision==precision, "Unexpected target precision");
            }
            info=client.selectModel(info,target);
            expect(info.ready && info.slot==target, "Requested slot not ready");
            const auto& d=lookup(info,target).descriptor;
            std::cout<<nlohmann::json{{"slot",target},{"format",d.format},{"family",d.family},
                {"precision",d.precision},{"version",d.version},{"backend",info.backend},
                {"device",info.device},{"parameters",d.parameters},{"ready",info.ready},
                {"tuningAvailable",info.tuningAvailable},{"speaker",info.tuning.speaker},
                {"speakers",lookup(info,target).speakers}}.dump()<<"\n";
        } else if (portable) {
            vc::BackendClient client(static_cast<unsigned short>(port));
            library(client, argv[3], argv[4], argv[5], argv[6],loadModel);
        } else {
            run(static_cast<unsigned short>(port), fs::path(argv[2]).u8string(), fs::path(argv[3]).u8string());
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
