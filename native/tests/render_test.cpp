// Separate executable, never linked to VoiceChangerNative. Only snapshots this
// window's OpenGL framebuffer. No hardware sessions are started by this test.
#include "eui_neo.h"
#define compose composeClient
#include "../src/gui.cpp"
#undef compose
#include <GL/gl.h>
#include <fstream>
#include <map>

namespace vc {
struct HotkeysTest {
    static BOOL WINAPI add(HWND,int,UINT,UINT) {return TRUE;}
    static BOOL WINAPI remove(HWND,int) {return TRUE;}
    static std::unique_ptr<Hotkeys> fixture() {
        return std::unique_ptr<Hotkeys>(new Hotkeys(std::filesystem::current_path()/"synthetic",add,remove));
    }
};
}
namespace app {
namespace {
void checkVolumes() {
    vc::Options o;
    o=readRoutes(nlohmann::json::parse(routeProfile(o).dump()),o);
    if (o.inGain!=1 || o.outGain!=1 || o.monitorGain!=.25f)
        throw std::runtime_error("Default gains changed");
    for (int p=100;p<=1000;p+=5) {
        if (gainPercent(o.inGain)!=p) throw std::runtime_error("Gain step failed");
        setPercent(o.inGain,gainPercent(o.inGain)+5);
    }
    setPercent(o.outGain,125);
    setPercent(o.monitorGain,-5);
    const auto saved=nlohmann::json::parse(routeProfile(o).dump());
    const auto loaded=readRoutes(saved,{});
    if (loaded.inGain!=10 || loaded.outGain!=1.25f || loaded.monitorGain!=0)
        throw std::runtime_error("Boosted gain profile mismatch");
    for (double invalid:{-0.01,10.0000001,1000.0}) {
        auto bad=saved;
        bad["gains"][2]=invalid;
        try { readRoutes(bad,{}); }
        catch (const std::runtime_error&) { continue; }
        throw std::runtime_error("Invalid gain accepted");
    }
}

void snapshot(const std::string& name) {
    if (glfwGetWindowAttrib(glfwGetCurrentContext(),GLFW_VISIBLE))
        throw std::runtime_error("Expected hidden test surface");
    GLint viewport[4]{};
    glGetIntegerv(GL_VIEWPORT,viewport);
    int w=viewport[2],h=viewport[3];
    if (w<=0 || h<=0) throw std::runtime_error("Missing EUI framebuffer");
    std::vector<unsigned char> data(w*h*4);
    GLint saved;
    glGetIntegerv(GL_READ_BUFFER,&saved);
    glReadBuffer(GL_FRONT);
    glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,data.data());
    glReadBuffer(saved);
    std::ofstream out(name+".ppm",std::ios::binary);
    out << "P6\n" << w << " " << h << "\n255\n";
    for (int y=h-1;y>=0;--y)
        for (int x=0;x<w;++x) out.write(reinterpret_cast<const char*>(data.data()+4*(w*y+x)),3);
    if (!out) throw std::runtime_error("Cannot write test snapshot");
}
}
void compose(eui::Ui& ui,const eui::Screen& screen) {
    static unsigned frame=0;
    if (++frame==5) {
        if(!logo || !GetClassLongPtrW(glfwGetWin32Window(glfwGetCurrentContext()),GCLP_HICON))
            throw std::runtime_error("Missing embedded application branding");
        snapshot("home");
        const HWND hwnd=glfwGetWin32Window(glfwGetCurrentContext());
        const auto hit=[hwnd](LONG x,LONG y) {
            POINT pt{x,y};
            ClientToScreen(hwnd,&pt);
            return SendMessageW(hwnd,WM_NCHITTEST,0,MAKELPARAM(pt.x,pt.y));
        };
        RECT box{},area{};
        GetWindowRect(hwnd,&box);
        GetClientRect(hwnd,&area);
        if(glfwGetWindowAttrib(glfwGetCurrentContext(),GLFW_DECORATED) ||
           area.right!=box.right-box.left || area.bottom!=box.bottom-box.top ||
           hit(1,1)!=HTTOPLEFT || hit(area.right-1,area.bottom-1)!=HTBOTTOMRIGHT ||
           hit(30,app::frame.height/2)!=HTCAPTION ||
           hit(app::frame.tools.left+15,app::frame.tools.top+15)!=HTCLIENT ||
           hit(app::frame.buttons.left+14,app::frame.buttons.top+12)!=HTCLIENT)
            throw std::runtime_error("Invalid window frame hit regions");
        checkVolumes();
        client.setMode(true);
        client.options.inGain=1.25f;
        client.options.outGain=10.f;
        client.view.connection={"fixture","cuda:0","legacy",10,true,false,false,9600,"sample_voice"};
        client.view.endpoints={{"mock-input","USB Mic",true},{"mock-1-a0b1c2d3","USB Audio",false},
                               {"mock-2-a0b1c2d3","USB Audio",false}};
        client.options.input=client.view.endpoints[0].id;
        client.options.output=client.view.endpoints[1].id;
        client.options.monitor=client.view.endpoints[2].id;
        if (routeLabel(client.view,client.view.endpoints[1])==routeLabel(client.view,client.view.endpoints[2]))
            throw std::runtime_error("Ambiguous device names");
    }
    if (frame==10) {
        snapshot("routes");
        const char* bad[]={"sample.mp3"};
        dropFile(nullptr,1,bad);
        if(client.read().error.empty()) throw std::runtime_error("Accepted invalid drop");
        const char* files[]={"C:/Audio/音声サンプル.wav"};
        dropFile(nullptr,1,files);
        if (client.live || client.view.running || !client.view.error.empty() ||
            client.options.destination.filename()!=L"音声サンプル.converted.wav")
            throw std::runtime_error("Incorrect drop state");
        client.view.progress.host=client.view.connection;
        client.view.progress.phase="probed";
    }
    if (frame==15) {
        snapshot("file");
        auto& p=client.view.progress;
        client.view.running=true;
        p.phase="running";
        p.inputFrames=p.outputFrames=48000*86;
        p.totalFrames=48000*132;
        p.blocks=430;
        p.lastMs=72.1;
    }
    if (frame==20) {
        snapshot("processing");
        client.live=client.view.streaming=true;
        client.view.progress.peak=.62;
        auto& v=client.view;
        v.progress.rtf=.36;
        v.progress.dsp.inputRms=.078f;
        v.progress.dsp.threshold=.05f;
        v.progress.resets=2;
        v.progress.autoResets=1;
        v.progress.bufferLimitMs=600;
        for (int i=0;i<50;++i) {
            auto& e=v.progress.engine;
            e.inputQueued=48*(80+i%8*6);
            e.mainQueued=48*(125+i%5*12+(i>32?(i-32)*9:0));
            e.monitorQueued=48*(129+i%5*12);
            v.history.sample(e,i);
        }
        v.history.sample(v.progress.engine,49);
        if(v.history.bars[0][0]!=80 || v.history.bars.back()[1]!=326)
            throw std::runtime_error("Queue history lost a peak");
        client.control=std::make_unique<vc::StreamControl>();
    }
    if (frame==25) {
        snapshot("stream");
        eui::KeyEvent reset;
        reset.key=eui::InputKey::F7;
        onKey(reset);
        if (!client.control->pending()) throw std::runtime_error("F7 did not request a reset");
        client.control.reset();
        client.view.streaming=client.view.running=false;
        client.live=false;
        client.view.progress.phase="complete";
        client.view.progress.inputFrames=client.view.progress.totalFrames;
    }
    if (frame==30) {
        snapshot("done");
        client.resetTask();
        client.view.connection={};
        client.view.error="WinHTTP error 12029";
        client.options.source=L"非常长的音频文件名_ドキュメント_録音データ_日本語と中文混排_20261212_テスト_2026.wav";
        client.options.destination=L"C:/Audio/音声サンプル.converted.wav";
        auto window=glfwGetCurrentContext();
        if (glfwSetDropCallback(window,dropFile)!=dropFile)
            throw std::runtime_error("Drop callback missing");
        int width,height;
        glfwGetWindowSize(window,&width,&height);
        glfwSetWindowSize(window,int(760*width/screen.width),int(600*height/screen.height));
    }
    if (frame==40) {
        snapshot("error");
        client.setMode(true);
        client.options.inGain=client.options.outGain=client.options.monitorGain=10.f;
    }
    if (frame==45) {
        snapshot("narrow");
        client.studio=true;
        auto& v=client.view;
        auto lib=std::make_shared<vc::Catalog>();
        lib->gpus={{-1,"CPU"},{0,"NVIDIA GeForce RTX"}};
        lib->models={{10,48000,"sample_voice","","sample_voice.pth","sample_voice.index",true,false}};
        lib->models[0].canOverride=true;
        lib->models[0].channels=768;
        lib->models[0].layer=12;
        lib->models[0].embedder="hubert_base";
        lib->models[0].embedders={"hubert_base_l12","contentvec","whisper"};
        lib->rvcFormats={"pth","onnx"};
        lib->models[0].descriptor={"RVC","pth","v2.1","auto",{"legacy","official"},
            {"pitch","index","protect","detector"},{"fp32","fp16","int8"}};
        v.connection={"fixture","cuda:0","legacy",10,true,false,false,9600,"sample_voice"};
        v.connection.catalog=lib;
        lib->detectors={"rmvpe_onnx"};
        v.connection.tuningAvailable=true;
        v.connection.modelManagement=true;
        lib->models[0].description="Test Voice";
        v.connection.tuning={0,0,75,0.,.5,"rmvpe_onnx"};
        v.selected=10;
        v.draft={0,4,45,.3,.4,"rmvpe_onnx"};
        if (!v.canApply()) throw std::runtime_error("Model edits unavailable");
        int width,height;
        auto window=glfwGetCurrentContext();
        glfwGetWindowSize(window,&width,&height);
        glfwSetWindowSize(window,int(940*width/screen.width),int(640*height/screen.height));
    }
    if(frame==57) {
        snapshot("settings");
        // A joinable stand-in holds the request pending without contacting any user Host.
        client.reader=std::thread([]{});
        onKey({eui::InputKey::F5});
        if(!client.probing || !client.requested || client.view.running || !client.view.model() ||
           client.view.draft.tran!=4 || !client.view.canApply())
            throw std::runtime_error("F5 disrupted the displayed model or its controls");
    }
    if(frame==60) {
        snapshot("checking");
        client.completed=std::move(client.requested);
        client.requested.reset();
        client.completed->info=client.view.connection;
        client.reader.join();
    }
    if(frame==63) {
        snapshot("refreshed");
        if(client.probing || client.view.running || client.view.draft.tran!=4 || !client.view.canApply())
            throw std::runtime_error("Refresh discarded the draft");
        client.settings(true);
        if(!client.processing || client.read().draft.tran!=4 || !client.read().canApply())
            throw std::runtime_error("Switching to Audio lost the draft");
        client.settings(false);
        if(client.processing || client.read().draft.tran!=4)
            throw std::runtime_error("Switching to Models lost the draft");
        auto window=glfwGetCurrentContext();
        int width,height;
        glfwGetWindowSize(window,&width,&height);
        glfwSetWindowSize(window,int(760*width/screen.width),int(600*height/screen.height));
    }
    if(frame==67) {
        snapshot("settings-small");
        client.studio=false;
        client.live=true;
        auto& v=client.view;
        v.running=true;
        v.progress.phase="running";
        v.progress.rtf=1.41;
        v.progress.overloaded=true;
        v.progress.lastMs=282;
        v.progress.blocks=160;
        v.progress.inputFrames=v.progress.outputFrames=160*9600;
        v.progress.resets=v.progress.autoResets=3;
        v.progress.engine.mainUnderruns=1;
        v.progress.engine.monitorUnderruns=1;
        v.progress.engine.mainDropped=v.progress.engine.monitorDropped=19200;
        v.progress.bufferLimitMs=600;
        v.progress.peak=.62;
        for(int i=0;i<50;++i) {
            if (i==30) continue;
            auto& e=v.progress.engine;
            e.inputQueued=48*(45+i%15*38);
            e.mainQueued=e.monitorQueued=48*(210-i%9*22);
            v.history.sample(e,i);
        }
        if(v.history.observed[30] || !v.history.observed[31] ||
           rtfText(v.progress.rtf)!="1.41" || rtfText(.1)!="0.10")
            throw std::runtime_error("Invalid queue timeline or RTF");
    }
    if(frame==70) {
        snapshot("stream-narrow");
        client.view.running=false;
        client.resetTask();
        client.options.bufferLimitMs=300;
        client.view.connection.blockFrames=48000;
    }
    if(frame==76) {
        snapshot("threshold-narrow");
        client.options.autoClear=false;
        client.options.monitor.clear();
    }
    if(frame==82) {
        snapshot("auto-off");
        client.live=false;
        client.studio=client.processing=true;
        auto& v=client.view;
        v.connection.blockFrames=9600;
        v.draft.chunk=75;
        v.draft.extraFrames=192000;
        v.draft.crossfadeFrames=2400;
        client.options.processing.gate=.05f;
        client.options.processing.highPassHz=100;
        client.options.processing.denoise=true;
        resetForm(v);
        if(vacant(v).size()!=499 || v.form.name!="sample_voice") throw std::runtime_error("Bad model selection");
    }
    if(frame==87) {
        snapshot("audio");
        client.processing=false;
        client.managing=true;
    }
    if(frame==92) {
        snapshot("library");
        client.view.form.action=LibraryAction::Import;
        client.view.form.target=23;
        client.view.form.weights=L"voice.onnx";
        client.view.form.index=L"voice.index";
        client.view.form.icon=L"cover.png";
        setLanguage(client.desktop.language=2);
    }
    if(frame==97) {
        snapshot("import-en");
        cancelForm();
        client.view.connection.slot=12;
        client.view.form.action=LibraryAction::Delete;
        setLanguage(client.desktop.language=1);
    }
    if(frame==102) {
        snapshot("delete-ja");
        cancelForm();
        client.managing=false;
        client.processing=true;
        client.view.connection.slot=10;
    }
    if(frame==107) {
        snapshot("audio-ja");
        setLanguage(client.desktop.language=2);
    }
    if(frame==112) {
        snapshot("audio-en");
        client.processing=false;
    }
    if(frame==117) {
        snapshot("studio-en");
        client.setMode(true);
        client.view.running=true;
        client.view.progress.phase="running";
        client.view.progress.dsp.inputRms=.12f;
        client.view.progress.dsp.threshold=.05f;
    }
    if(frame==122) {
        snapshot("live-en");
        setLanguage(client.desktop.language=1);
    }
    if(frame==127) {
        snapshot("live-ja");
        client.view.running=client.view.streaming=false;
        client.setMode(false);
        client.options.source.clear();
        client.options.destination.clear();
    }
    if(frame==132) {
        snapshot("file-ja");
        client.studio=client.managing=true;
        client.view.form.action=LibraryAction::Convert;
        client.view.form.precision="fp16";
        client.view.form.target=23;
    }
    if(frame==137) {
        snapshot("convert-ja");
        setLanguage(client.desktop.language=2);
    }
    if(frame==142) {
        snapshot("convert-en");
        setLanguage(client.desktop.language=0);
    }
    if(frame==147) {
        snapshot("convert");
        client.view.error="VCC HTTP 400 conversion_failed";
    }
    if(frame==152) {
        snapshot("convert-error");
        auto& v=client.view;
        auto lib=std::make_shared<vc::Catalog>(*v.connection.catalog);
        lib->models.push_back({23,48000,"sample_voice (ONNX FP16)","","sample_voice.onnx","sample_voice.index",true,true});
        lib->models.back().descriptor={"RVC","onnx","v2.1","fp16",{"legacy"},{"pitch","index","protect","detector"}};
        v.connection.catalog=lib;
        v.selected=v.connection.slot=23;
        v.connection.modelName=lib->models.back().name;
        cancelForm();
        client.managing=false;
        setLanguage(client.desktop.language=0);
    }
    if(frame==157) {
        snapshot("onnx");
        auto& v=client.view;
        v.connection.backend="official";
        v.connection.slot=10;
        v.connection.modelName="sample_voice";
        if(v.canApply()) throw std::runtime_error("Official ONNX selection allowed");
        setLanguage(client.desktop.language=2);
    }
    if(frame==162) {
        snapshot("onnx-official");
        auto& v=client.view;
        v.connection.backend="legacy";
        v.selected=10;
        cancelForm();
        client.managing=true;
        v.form.action=LibraryAction::Convert;
        v.form.precision="int8";
        v.form.target=24;
    }
    if(frame==167) {
        snapshot("int8-en");
        client.view.form.calibration=L"speech.wav";
        setLanguage(client.desktop.language=1);
    }
    if(frame==172) {
        snapshot("int8-ja");
        setLanguage(client.desktop.language=0);
    }
    if(frame==177) {
        snapshot("int8");
        auto& v=client.view;
        auto lib=std::make_shared<vc::Catalog>(*v.connection.catalog);
        lib->beatriceFormats={"zip"};
        lib->models.push_back({24,48000,"Voice","","voice.zip"});
        auto& model=lib->models.back();
        model.descriptor={"BeatriceV2","zip","2.0.0-rc.0","fp32",{"beatrice"},{"pitch","speaker"}};
        model.speakers={"Voice A","Voice B"};
        v.connection.catalog=lib;
        cancelForm();
        v.form.action=LibraryAction::Import;
        v.form.weights=L"voice.zip";
        v.form.name="Voice";
        v.form.target=25;
    }
    if(frame==182) {
        snapshot("beatrice-import");
        auto& v=client.view;
        v.selected=24;
        cancelForm();
        client.managing=false;
        if(!v.canApply()) throw std::runtime_error("Cross-family selection denied");
        v.connection.backend="beatrice";
        v.connection.device="cpu";
        v.connection.blockFrames=3840;
        v.connection.slot=24;
        v.connection.modelName="Voice";
        v.connection.tuning={-1,2,30};
        v.draft=v.connection.tuning;
        v.preset=v.draft;
        v.draft.speaker=1;
        if(!v.canApply()) throw std::runtime_error("Speaker edit denied");
    }
    if(frame==187) {
        snapshot("beatrice");
        setLanguage(client.desktop.language=1);
    }
    if(frame==192) {
        snapshot("beatrice-ja");
        setLanguage(client.desktop.language=2);
    }
    if(frame==197) {
        snapshot("beatrice-en");
        client.processing=true;
    }
    if(frame==202) {
        snapshot("beatrice-audio");
        client.processing=false;
        auto& v=client.view;
        auto lib=std::make_shared<vc::Catalog>(*v.connection.catalog);
        lib->models.back().descriptor.backends={"beatrice","beatrice-open"};
        v.connection.catalog=lib;
        v.connection.beatricePreference="beatrice";
        v.draft=v.connection.tuning;
    }
    if(frame==205) {
        snapshot("beatrice-dll");
        auto& v=client.view;
        v.requestedEngine="beatrice-open";
        if(!v.switching()||!v.canApply()) throw std::runtime_error("Same-slot engine switch disabled");
    }
    if(frame==207) {
        snapshot("beatrice-open-pending");
        auto& v=client.view;
        v.connection.backend=v.connection.beatricePreference=v.requestedEngine;
        v.requestedEngine.clear();
        v.connection.blockFrames=7680;
        v.connection.tuning.chunk=60;
        v.draft=v.connection.tuning;
        v.preset=v.draft;
        v.draft.chunk=15;
        if(v.canApply()) throw std::runtime_error("Experimental GUI accepted a short block");
        v.draft.chunk=30;
        if(!v.canApply()) throw std::runtime_error("Experimental GUI rejected 80 ms");
        v.draft.chunk=60;
    }
    if(frame==212) {
        snapshot("beatrice-open-en");
        setLanguage(client.desktop.language=1);
    }
    if(frame==217) {
        snapshot("beatrice-open-ja");
        setLanguage(client.desktop.language=0);
        auto& v=client.view;
        auto lib=std::make_shared<vc::Catalog>(*v.connection.catalog);
        lib->models.back().descriptor.backends={"beatrice-open"};
        v.connection.catalog=lib;
    }
    if(frame==222) {
        snapshot("beatrice-open-only");
        client.setMode(true);
        client.options.autoClear=true;
        client.options.bufferLimitMs=600;
        client.options.inGain=client.options.outGain=1.f;
    }
    if(frame==227) {
        snapshot("beatrice-open-live");
        auto& v=client.view;
        v.running=v.streaming=true;
        v.progress.phase="running";
        v.progress.rtf=.6;
        v.progress.lastMs=96;
        v.progress.blocks=25;
        v.progress.peak=.34;
        v.progress.inputFrames=v.progress.outputFrames=25*7680;
        v.progress.bufferLimitMs=600;
        setLanguage(client.desktop.language=2);
    }
    if(frame==232) {
        snapshot("beatrice-open-live-en");
        setLanguage(client.desktop.language=1);
    }
    if(frame==237) {
        snapshot("beatrice-open-live-ja");
        client.view.running=client.view.streaming=false;
        client.setMode(false);
    }
    if(frame==242) {
        snapshot("beatrice-open-file-ja");
        setLanguage(client.desktop.language=2);
    }
    if(frame==247) {
        snapshot("beatrice-open-file-en");
        client.setMode(true);
        auto& v=client.view;
        v.running=v.streaming=true;
        v.progress.phase="warming";
        auto p=v.progress;
        p.host=v.connection;
        p.phase="running";
        client.acknowledge(v,p,18888);
        v.progress=p;
        client.control=std::make_unique<vc::StreamControl>();
        client.configureLive();
        setLanguage(client.desktop.language=0);
        client.settings();
        edit([](auto& t){++t.tran;});
        if (!v.canApply() || !client.studio) throw std::runtime_error("Live tuning unavailable");
        client.run(Job::Apply);
        auto cmd=client.options.nextCommand();
        if (!v.commandPending || !cmd || !cmd->tuning || cmd->tuning->tran!=p.host.tuning.tran+1 || v.canApply())
            throw std::runtime_error("Invalid tuning handoff");
        p.commandCount++;
        p.host.tuning=*cmd->tuning;
        client.acknowledge(v,p,18888);
        v.progress=p;
        if(v.canApply() || v.commandPending) throw std::runtime_error("Live tuning not acknowledged");
        client.control=std::make_unique<vc::StreamControl>();
        client.preview(10);
        if(!v.canApply() || !v.switching()) throw std::runtime_error("Model preview unavailable");
        client.recorder.start(fs::current_path()/"synthetic");
        std::vector<float> samples(48000,.125f);
        client.options.recordOutput(samples.data(),samples.size());
    }
    if(frame==252) {
        snapshot("live-model");
        auto& v=client.view;
        client.run(Job::Apply);
        auto cmd=client.options.nextCommand();
        if(!cmd || cmd->slot!=10 || cmd->tuning || cmd->passthrough)
            throw std::runtime_error("Live selection unavailable");
        auto p=v.progress;
        ++p.commandCount;
        p.commandError="unsupported_model";
        client.acknowledge(v,p,18888);
        v.progress=p;
        if (v.selected!=24 || v.commandPending || v.draft.tran!=p.host.tuning.tran || v.progress.passthrough)
            throw std::runtime_error("Failed to restore previous view");
    }
    if(frame==257) {
        snapshot("live-recovery");
        client.setMode(true);
        client.control=std::make_unique<vc::StreamControl>();
        dispatch(vc::HotAction::Bypass);
        dispatch(vc::HotAction::Next);
        auto cmd=client.options.nextCommand();
        if (!cmd || !cmd->passthrough.value_or(false) || client.options.nextCommand())
            throw std::runtime_error("Bypass command lost");
        auto& v=client.view;
        auto p=v.progress;
        p.commandError.clear();
        ++p.commandCount;
        p.passthrough=true;
        client.acknowledge(v,p,18888);
        v.progress=p;
        client.control=std::make_unique<vc::StreamControl>();
    }
    if(frame==262) {
        snapshot("live-bypass");
        if(!client.recorder.active()) throw std::runtime_error("Synthetic recording failed");
        dispatch(vc::HotAction::Record);
        const auto file=client.recorder.lastFile();
        if (client.recorder.active() || client.recorder.frames()!=48000 || file.empty() ||
            !vc::Recorder::exportFile(file,file.parent_path()/("copy-"+file.filename().string())))
            throw std::runtime_error("Main output recording failed");
        client.control=std::make_unique<vc::StreamControl>();
        dispatch(vc::HotAction::PitchUp);
        auto cmd=client.options.nextCommand();
        if (!cmd || !cmd->tuning || cmd->tuning->tran!=client.view.connection.tuning.tran+1)
            throw std::runtime_error("Pitch hotkey failed");
        client.view.commandPending=false;
        client.control=std::make_unique<vc::StreamControl>();
        dispatch(vc::HotAction::Next);
        cmd=client.options.nextCommand();
        if (!cmd || cmd->slot!=10) throw std::runtime_error("Next model hotkey failed");
        auto& v=client.view;
        v.running=v.streaming=v.commandPending=false;
        v.progress={};
        client.cancel=false;
        client.control.reset();
        client.studio=true;
        client.processing=client.managing=client.live=false;
        setLanguage(client.desktop.language=0);
    }
    using K=eui::InputKey;
    if(frame==267) {
        if(!overlay.menu.open() || !overlay.menu.models) throw std::runtime_error("Missing model list");
        snapshot("new-model");
        client.view.running=client.view.streaming=true;
        onKey({K::Escape});
        if(client.cancel || overlay.active()) throw std::runtime_error("Esc leaked into live session");
        client.view.running=client.view.streaming=false;
        overlay.begin(Panel::Close);
    }
    if(frame==272) {
        snapshot("new-close");
        if(!overlay.remember || overlay.close!=vc::CloseAction::Exit) throw std::runtime_error("Close controls failed");
        setLanguage(client.desktop.language=2);
    }
    if(frame==277) {
        snapshot("new-exit");
        onKey({K::Escape});
        overlay.begin(Panel::Close);
        if(overlay.remember || overlay.close!=vc::CloseAction::Tray) throw std::runtime_error("Stale close preference");
        overlay.dismiss();
        client.hotkeys=vc::HotkeysTest::fixture();
        overlay.begin(Panel::Keys);
        overlay.keys[0]=MAKELONG(MOD_CONTROL|MOD_SHIFT,'A');
    }
    if(frame==282) {
        snapshot("new-keys");
        setLanguage(client.desktop.language=0);
        overlay.anchor={screen.width-260,136,115,36};
        static int selected=-1;
        std::vector<std::string> choices;
        for(int i=1;i<=500;++i) choices.push_back("#"+std::to_string(i));
        menuChoice(choices,495,[](int i){selected=i;});
        onKey({K::Home}); onKey({K::PageDown}); onKey({K::End}); onKey({K::Up}); onKey({K::Enter});
        if(selected!=498 || overlay.menu.open() || overlay.panel!=Panel::Keys)
            throw std::runtime_error("Keyboard navigation failed");
        if(!client.hotkeys->writable()) throw std::runtime_error("Test shortcuts not writable");
    }
    if(frame==287) {
        if(overlay.menu.first<=0 || overlay.menu.selected!=1) throw std::runtime_error("List scroll failed");
        snapshot("new-options");
        onKey({K::Escape});
        if(overlay.panel!=Panel::Keys || overlay.menu.open()) throw std::runtime_error("Wrong dismissal order");
        onKey({K::Escape});
        if(overlay.active() || client.hotkeys->bindings()[0]) throw std::runtime_error("Shortcut cancel failed");
        client.hotkeys.reset();
        client.managing=true;
        editDetails();
        overlay.name=" ";
        commitDetails();
        if(overlay.error.empty()) throw std::runtime_error("Empty name accepted");
        overlay.name=std::string(129,'x');
        commitDetails();
        if(overlay.error.empty()) throw std::runtime_error("Long name accepted");
        overlay.error.clear();
        overlay.name="sample_voice";
        overlay.description="日常使用 · RVC";
    }
    if(frame==292) {
        snapshot("new-details");
        commitDetails();
        if(overlay.active() || client.view.form.name!="sample_voice") throw std::runtime_error("Details not updated");
        auto* window=glfwGetCurrentContext();
        int width=0,height=0;
        glfwGetWindowSize(window,&width,&height);
        glfwSetWindowSize(window,int(1100*width/screen.width),int(730*height/screen.height));
        client.managing=false;
        setLanguage(client.desktop.language=1);
        overlay.begin(Panel::Close);
    }
    if(frame==298) {
        snapshot("new-close-ja");
        overlay.dismiss();
        client.live=true;
        client.studio=false;
        setLanguage(client.desktop.language=0);
        client.view.endpoints={{"mock-one","USB Audio",false},{"mock-two","USB Audio",false}};
        client.options.output="mock-two";
    }
    if(frame==303) snapshot("new-devices");
    if(frame==306) {
        if(overlay.active() || client.options.output!="mock-one") throw std::runtime_error("Device selection failed");
        chooseSlot();
        onKey({K::End});
        onKey({K::Enter});
        if(!overlay.menu.open()) throw std::runtime_error("Slot range missing");
        onKey({K::End});
        onKey({K::Enter});
        if(overlay.active() || client.view.form.target!=vacant(client.view).back())
            throw std::runtime_error("Slot menu failed");
        client.studio=true;
        client.processing=false;
    }
    if(frame==310) snapshot("unified-settings");
    if(frame==314) {
        if(overlay.panel!=Panel::About) throw std::runtime_error("Missing about panel");
        snapshot("about");
        onKey({K::PageDown});
        if(overlay.page!=1) throw std::runtime_error("License page was not changed");
    }
    if(frame==316) {
        snapshot("license-menu");
        onKey({K::Down}); onKey({K::Enter});
        if(overlay.page || overlay.notice!=1) throw std::runtime_error("License selection failed");
        setLanguage(client.desktop.language=2);
    }
    if(frame==320) {
        snapshot("about-en");
        onKey({K::Escape});
        if(overlay.active()) throw std::runtime_error("About did not close");
        setLanguage(client.desktop.language=1);
    }
    if(frame==324) snapshot("about-ja");
    if(frame==325) {
        client.probing=true;
        auto old=client.view;
        client.completed=Controller::Probe{client.options.port};
        client.completed->info=old.connection;
        client.completed->info.slot=855;
        client.invalidateProbe();
        client.publishProbe();
        if(client.view.running || client.view.connection.slot!=old.connection.slot ||
           client.view.draft.tran!=old.draft.tran || client.probing)
            throw std::runtime_error("A connection refresh disturbed the visible model");
    }
    if(frame==326) {
        if(overlay.active()) throw std::runtime_error("About confirmation failed");
        setLanguage(client.desktop.language=0);
        client.studio=client.live=false;
        client.options.source.clear();
        client.view={};
        client.desktop.theme=vc::ThemeMode::System;
        // Exercise system notifications without changing Windows personalization.
        app::frame.themeChanged=[] {systemDark=!systemDark; requestUpdate();};
        systemDark=false;
    }
    if(frame==363) {
        overlay.dismiss();
        auto& h=client.view.connection;
        h.ready=true;
        h.instance="device-fixture";
        auto& d=h.serverDevice;
        d.available=true; d.chunk=75;
        d.inputs={{2,"Studio USB input"}};
        d.outputs={{4,"Virtual cable"},{8,"Studio Monitor"}};
        d.input=2; d.output=4; d.monitor=-1;
        client.view.error.clear();
        client.view.running=false;
        client.probing=false;
    }
    if(frame==380) {
        client.options.target.address="192.0.2.1";
        overlay.begin(Panel::Server);
    }
    if(frame==383) glfwSetWindowShouldClose(glfwGetCurrentContext(),1);
    composeClient(ui,screen);
    // Switching modes or starting a stream must not move window controls,
    // change the navigation scale, or push the footer below the client area.
    static std::map<std::pair<float,float>,std::vector<float>> chrome;
    std::vector<float> geometry;
    for(auto id:{"navigation","file","live","studio","audio","preferences","probe","port",
                 "window.0","window.1","window.2","footer.rule","action.hint"}) {
        auto* el=ui.find(id);
        if(!el || el->y+el->height.value>screen.height+.1f)
            throw std::runtime_error(std::string("Missing or cropped ")+id);
        geometry.insert(geometry.end(),{el->x,el->y,el->height.value});
    }
    if(chrome.emplace(std::make_pair(screen.width,screen.height),geometry).first->second!=geometry)
        throw std::runtime_error("Window geometry changed between tabs");
    if(auto* bar=ui.find("pass")) {
        auto* folder=ui.find("recordings");
        auto* panel=ui.find("routes");
        auto* hint=ui.find("rec.info");
        if((panel && panel->y+panel->height.value>bar->y) ||
           folder->x+folder->width.value>ui.find("keys")->x ||
           hint->y+hint->height.value>ui.find("footer.rule")->y)
            throw std::runtime_error("Live controls overlap");
    }
    // Exercise the rendered controls directly, without sending OS input to the desktop.
    auto click=[&](const std::string& id) {
        auto* button=ui.find(id);
        if(!button || !button->interactive || button->disabled || !button->onClick)
            throw std::runtime_error("Inactive control "+id);
        button->onClick();
    };
    if(frame==6) {
        // Inspect posted commands without displaying or changing the hidden window.
        auto hwnd=glfwGetWin32Window(glfwGetCurrentContext());
        const WPARAM commands[]={SC_MINIMIZE,SC_MAXIMIZE,0};
        for(int i=0;i<3;++i) {
            click("window."+std::to_string(i));
            MSG msg{};
            const UINT kind=i==2?WM_CLOSE:WM_SYSCOMMAND;
            if(!PeekMessageW(&msg,hwnd,kind,kind,PM_REMOVE) || msg.wParam!=commands[i])
                throw std::runtime_error("Window command not routed");
        }
    }
    if(frame==326) click("preferences");
    if(frame==329) {
        snapshot("theme-system");
        click("theme.2");
    }
    if(frame==332) {
        if(!palette.dark || client.desktop.theme!=vc::ThemeMode::Dark) throw std::runtime_error("Dark selection failed");
        snapshot("theme-dark");
        click("pref.lang");
    }
    if(frame==335) {
        snapshot("theme-menu");
        click("option.1");
    }
    if(frame==338) {
        snapshot("theme-ja");
        click("pref.done");
    }
    if(frame==341) {
        snapshot("dark-file");
        setLanguage(client.desktop.language=0);
        client.live=true;
        client.view.running=client.view.streaming=true;
    }
    if(frame==344) {
        snapshot("dark-live");
        click("preferences");
    }
    if(frame==346) click("theme.1");
    if(frame==348) {
        if(palette.dark || !client.view.streaming) throw std::runtime_error("Live theme switch failed");
        SendMessageW(glfwGetWin32Window(glfwGetCurrentContext()),WM_SETTINGCHANGE,0,0);
    }
    if(frame==350) {
        if(palette.dark || !systemDark) throw std::runtime_error("System change overrode manual preference");
        click("theme.0");
    }
    if(frame==352) {
        if(!palette.dark) throw std::runtime_error("System dark mode missing");
        SendMessageW(glfwGetWin32Window(glfwGetCurrentContext()),WM_THEMECHANGED,0,0);
    }
    if(frame==354) {
        if(palette.dark || client.desktop.theme!=vc::ThemeMode::System)
            throw std::runtime_error("System light mode missing");
        click("theme.2");
        onKey({K::Escape});
        client.view.running=client.view.streaming=false;
        overlay.begin(Panel::Close);
    }
    if(frame==358) {
        snapshot("dark-close");
        onKey({K::Escape});
    }
    if(frame==359) click("about");
    if(frame==362) {
        if(!ui.find("info.check") || !ui.find("info.manage")) throw std::runtime_error("Missing app management");
        snapshot("dark-about");
    }
    if(frame==364) click("port");
    if(frame==367) {
        if(!ui.find("server.desktop")) throw std::runtime_error("Missing local server shortcut");
        snapshot("server-device");
        click("server.device.2");
        overlay.server=desktop::Peer::Ready;
    }
    if(frame==369) click("option.2");
    if(frame==371) {
        if(overlay.devices.monitor!=8) throw std::runtime_error("monitor not selected");
        click("server.start");
        if(!overlay.confirmStart || client.view.running) throw std::runtime_error("missing mic confirmation");
        setLanguage(client.desktop.language=2);
    }
    if(frame==373) {snapshot("server-confirm-en"); click("server.device.0.less");}
    if(frame==375) {
        overlay.server=desktop::Peer::Incomplete;
        if(overlay.confirmStart || overlay.devices.inputGain!=.95) throw std::runtime_error("unsafe confirmation");
        setLanguage(client.desktop.language=1);
        client.desktop.theme=vc::ThemeMode::Light;
    }
    if(frame==379) {snapshot("server-device-ja");click("server.done");}
    if(frame==382) {
        if(ui.find("server.desktop") || !ui.find("server.lan")) throw std::runtime_error("Local server offered on LAN");
        snapshot("server-lan");
        // Keep all network probes pending in memory. Validate the same target
        // and port transitions as clipboard pairing, without using the clipboard.
        client.reader=std::thread([]{});
        unsigned short port=0;
        auto target=vc::LanTarget::parse("192.168.1.7:20443 "+std::string(64,'b'),port);
        client.connectTo(std::move(target),port);
        if(!client.requested || !client.requested->target.remote() || client.requested->port!=20443)
            throw std::runtime_error("Pairing lost LAN port");
        overlay.localPort="65536";
        click("server.local");
        if(overlay.error.empty() || !client.options.target.remote())
            throw std::runtime_error("Invalid local port changed connection");
        overlay.localPort="19876";
        click("server.local");
        if(!client.requested || client.requested->target.remote() || !client.requested->target.token.empty()
            || client.requested->port!=19876 || client.port!="19876")
            throw std::runtime_error("Switching to local retained LAN credentials or wrong port");
        client.invalidateProbe();
        client.reader.join();
    }
    if(frame==310 || frame==321) click("about");
    if(frame==314) click("info.choose");
    if(frame==324) click("info.ok");
    if(frame==47) click("embedder");
    if(frame==50) {
        if(overlay.panel!=Panel::Embedder) throw std::runtime_error("No embedder panel");
        snapshot("embedder");
        click("emb.choose");
    }
    if(frame==53) {
        snapshot("embedder-choices");
        onKey({K::Down});onKey({K::Down});onKey({K::Enter});
        if(overlay.embedder!="contentvec") throw std::runtime_error("Embedder selection failed");
        onKey({K::Escape});
        if(overlay.active() || client.view.model()->overrideEmbedder!="")
            throw std::runtime_error("Embedder cancel wrote state");
    }
    if(frame==263) click("pick0");
    if(frame==271) {click("close.exit"); click("remember");}
    if(frame==283) click("binding.0.main");
    if(frame==284) {
        auto* list=ui.find("dropdown.list");
        if(!list || !list->onScroll) throw std::runtime_error("List cannot scroll");
        core::ScrollEvent scroll;
        scroll.y=-1;
        list->onScroll(scroll);
        if(overlay.menu.first!=1) throw std::runtime_error("Wheel unavailable");
        click("next.page");
        if(overlay.menu.first<=1) throw std::runtime_error("Page navigation failed");
    }
    if(frame==299) click("route.1.select");
    if(frame==304) click("option.1");
    requestUpdate();
}
}
