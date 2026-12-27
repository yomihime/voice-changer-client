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
struct AfxDownloadTest {
    static void simulate(AfxDownload& d, AfxStage stage) {
        d.percent_=62;
        d.stage_=stage;
    }
};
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
void compose(eui::Ui& ui,const eui::Screen& screen) try {
    static unsigned frame=GetEnvironmentVariableW(L"VC_RENDER_SHARED_ONLY",nullptr,0)?382:0;
    if(GetEnvironmentVariableW(L"VC_RENDER_WEIGHTS",nullptr,0)) {
        ++frame;
        auto& h=client.view.connection;
        auto& plan=h.inference;
        if(frame==1) {
            motionEnabled=false;
            h.ready=true;
            h.slot=client.view.selected=1;
            h.backend="hybrid";
            h.device="cuda:0";
            h.modelName="Voice 01";
            h.blockFrames=9600;
            plan.profile=plan.defaultProfile="cuda-all-e";
            plan.cuda=plan.runtimeControls=true;
            plan.policy="333";
            plan.profiles=plan.sharedProfiles={"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g","cpu","ort"};
            plan.runtime="rtx";
            plan.runtimePreference="auto";
            plan.rtxDevices={0};
            plan.runtimes=plan.sharedRuntimes={"torch","rtx","ort","ov"};
            plan.cudaRuntimes={"torch","rtx","ort"};
            plan.contentWeights={"full","v384"};
            plan.pitchWeights={"full","w256","core32"};
            plan.weights=plan.defaultWeights="full.full";
            plan.stageOptions={{{"c","o","g0e"},{"c","o","g0a"},{"c","o","g0a"}}};
            client.options.shared=false;
            client.desktop.hybridWeights.clear();
            setLanguage(client.desktop.language=0);
            client.desktop.theme=vc::ThemeMode::Light;
            overlay.begin(Panel::Inference);
        }
        composeClient(ui,screen);
        auto click=[&](const char* key){
            auto* b=ui.find(key);
            if (!b || !b->onClick) throw std::runtime_error(key);
            b->onClick();
        };
        if(frame==5) {
            snapshot("weights-zh");
            click("weights.vec");
            if (overlay.menu.items.size()!=2) throw std::runtime_error("Content weight choices");
            overlay.choose(1);
        }
        if(frame==8) click("weights.f0");
        if(frame==12) {
            snapshot("weights-menu");
            if (overlay.menu.items.size()!=3) throw std::runtime_error("Pitch weight choices");
            overlay.choose(2);
            click("preset.cuda-all-f");
            setLanguage(client.desktop.language=1);
        }
        if(frame==16) {
            if (overlay.weights!="v384.core32" || !client.desktop.hybridWeights.empty() || plan.weights!="full.full")
                throw std::runtime_error("Tier changed draft or leaked selection");
            snapshot("weights-ja");
            click("inference.advanced");
            setLanguage(client.desktop.language=2);
            client.desktop.theme=vc::ThemeMode::Dark;
        }
        if(frame==21) {
            snapshot("weights-en");
            const auto* b=ui.find("modal.surface");
            if (!b || b->y<0 || b->y+b->height.value>screen.height+.1f) throw std::runtime_error("Weights panel clipped");
            click("inference.save");
            if (client.desktop.hybridWeights!="v384.core32" || plan.weights!="full.full")
                throw std::runtime_error("Bad saved weight preference");
            plan.pitchWeights={"full"};
            overlay.begin(Panel::Inference);
        }
        if(frame==25) {
            if(ui.find("inference.save")->onClick) throw std::runtime_error("Missing weights accepted");
            click("weights.f0");
            overlay.choose(0);
        }
        if(frame==28) {
            click("inference.save");
            if (client.desktop.hybridWeights!="v384.full") throw std::runtime_error("Weights not restored");
            setLanguage(client.desktop.language=0);
            plan.weights="v384.core32";
            plan.effectiveWeights="v384.full";
            plan.pitchWeights={"full","w256","core32"};
            plan.liveProfiles=plan.profiles;
            client.view.running=true;
            overlay.begin(Panel::Inference);
        }
        if(frame==32) {
            if (!overlay.liveProfile || ui.find("weights.f0") || activeWeights(plan).find(tr("完整版"))==std::string::npos)
                throw std::runtime_error("Live tier panel should show resolved weights only");
            snapshot("weights-live");
            glfwSetWindowShouldClose(glfwGetCurrentContext(),1);
        }
        requestUpdate();
        return;
    }
    if(GetEnvironmentVariableW(L"VC_RENDER_LIVE_PROFILE",nullptr,0)) {
        ++frame;
        auto& v=client.view;
        auto& h=v.connection;
        auto& p=h.inference;
        if(frame==1) {
            motionEnabled=false;
            setLanguage(1);
            client.live=v.running=v.streaming=h.ready=true;
            client.control=std::make_unique<vc::StreamControl>();
            client.cancel=false;
            h.instance="fixture";
            h.slot=v.selected=7;
            h.modelName="Voice 07";
            h.backend="hybrid";
            h.device="CUDA";
            h.blockFrames=9600;
            p.profile="cuda-all-e";
            p.cuda=p.runtimeControls=p.tensorRtx=p.liveWindow=true;
            h.tuningAvailable=h.hybridContext=h.hybridLongContext=h.hybridWideWindows=h.hybridMultiBlockFade=true;
            h.tuning.chunk=75;
            h.tuning.extraFrames=144000;
            h.tuning.crossfadeFrames=4080;
            v.draft=h.tuning;
            p.profiles=p.sharedProfiles=p.liveProfiles={"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g"};
            p.runtime="rtx";
            p.runtimePreference="auto";
            p.runtimes=p.sharedRuntimes=p.cudaRuntimes={"rtx"};
            p.rtxDevices={0};
            p.policy="333";
            p.liveWeights=true;
            p.contentWeights={"full","v384"};
            p.pitchWeights={"full","w256","core32"};
            p.weights=p.effectiveWeights=p.defaultWeights="full.full";
            v.progress.phase="running";
            v.progress.host=h;
        }
        composeClient(ui,screen);
        auto press=[&](const char* id){
            auto* item=ui.find(id);
            if (!item || !item->onClick) throw std::runtime_error(id);
            item->onClick();
        };
        if(frame==4) press("inference.open");
        if(frame==8) {
            if (ui.find("runtime.rtx") || ui.find("inference.advanced") || ui.find("inference.save")->onClick)
                throw std::runtime_error("Unsafe live options");
            snapshot("tier-ja");
            if (!ui.find("live.chunk.caption") || !ui.find("live.extra.caption") || !ui.find("live.fade.caption"))
                throw std::runtime_error("Missing window labels");
            press("preset.cuda-all-f");
            press("live.chunk");
            if (overlay.menu.items.size()!=25) throw std::runtime_error("Missing live block sizes");
            overlay.choose(3);
            press("live.extra");
            overlay.choose(int(overlay.menu.items.size())-1);
            press("live.fade");
            overlay.choose(2);
            setLanguage(2);
            client.desktop.theme=vc::ThemeMode::Dark;
        }
        if(frame==12) {
            snapshot("tier-en");
            press("inference.save");
            if (!client.command || client.command->profile!="cuda-all-f" || client.control->pending() ||
                !client.command->tuning || client.command->tuning->chunk!=60 ||
                client.command->tuning->extraFrames!=480000 || client.command->tuning->crossfadeFrames!=1440 ||
                h.tuning.chunk!=75 || v.draft.chunk!=75 ||
                v.commandPending || v.adjustable() || p.profile!="cuda-all-e" || !client.desktop.hybridProfile.empty())
                throw std::runtime_error("Tier submission muted stream or changed active profile");
            v.progress.profileStep={"compile","",1,3};
        }
        if(frame==16) {
            snapshot("tier-progress");
            if (!ui.find("work.done") || !ui.find("work.pulse") || ui.find("inference.open")->onClick || ui.find("flush")->onClick ||
                !ui.find("stop")->onClick) throw std::runtime_error("Incorrect tier progress");
            auto result=v.progress;
            result.profileStep={};
            result.host.inference.profile="cuda-all-f";
            result.host.tuning=*client.command->tuning;
            result.host.blockFrames=7680;
            result.profileResult="ok";
            ++result.commandCount;
            client.acknowledge(v,result,18888);
            v.progress=result;
            client.command.reset();
            client.desktop.theme=vc::ThemeMode::Light;
            setLanguage(0);
        }
        if(frame==20) {
            if (!v.adjustable() || ui.find("work.pulse") || p.profile!="cuda-all-f" ||
                v.draft.chunk!=60 || h.tuning.chunk!=60 || v.draft.crossfadeFrames!=1440 || v.windowPending)
                throw std::runtime_error("Stale tier after switch");
            snapshot("tier-confirmed");
            h.shared=true;
            if (!v.canChangeProfile()) throw std::runtime_error("Shared RTX picker unavailable");
            v.draft.chunk=45;
            client.submit({-1, {}, v.draft});
            if (!client.command || client.command->profile!=p.profile || !v.windowPending ||
                client.control->pending() || v.commandPending) throw std::runtime_error("Direct window reset");
            auto failed=v.progress;
            failed.host=h;
            failed.profileResult="failed";
            ++failed.commandCount;
            client.acknowledge(v,failed,18888);
            v.progress=failed;
            client.command.reset();
            if (!v.adjustable() || v.windowPending || v.draft.chunk!=45 || h.tuning.chunk!=60)
                throw std::runtime_error("Lost live settings on rejection");
            h.remoteHost=true;
            if (v.canChangeProfile()) throw std::runtime_error("Remote tier accepted");
            h.remoteHost=false;
            v.progress.passthrough=true;
            if (v.canChangeProfile()) throw std::runtime_error("Bypass tier accepted");
            v.progress.passthrough=false;
            v.progress.profileResult.clear();
            press("inference.open");
        }
        if(frame==22) press("preset.cuda-all-d");
        if(frame==24) {
            snapshot("live-zh");
            press("live.chunk");
        }
        if(frame==28) {
            snapshot("live-menu");
            overlay.choose(4);
            overlay.dismiss();
            p.liveProfiles.clear();
        }
        if(frame==32) {
            if (ui.find("inference.open")->onClick) throw std::runtime_error("Old server accepted a live preset");
            h.shared=false;
            h.device="CPU";
            v.draft=h.tuning;
            p.tensorRtx=p.cuda=false;
            p.profile="mix-c-c-c-qg";
            p.runtime=p.runtimePreference="ov";
            p.runtimes={"ov"};
            p.defaultProfile="cpu";
            p.liveProfiles={"mix-c-c-c-qa","mix-c-c-c-qe","mix-c-c-c-qd","mix-c-c-c-qf",p.profile,"ort"};
            p.qualityTiers={"a","e","d","f","g"};
            p.profiles={"cpu","ort"};
            p.stageControls=true;
            for(auto& stage:p.stageOptions) stage={"c","o"};
            if (!v.canChangeProfile() || h.canSwitchProfile("ort"))
                throw std::runtime_error("Incorrect OpenVINO tier policy");
        }
        if(frame==34) press("inference.open");
        if(frame==38) {
            snapshot("live-cpu");
            press("weights.vec");
            overlay.choose(1);
            press("weights.f0");
            overlay.choose(1);
            press("preset.cuda-all-f");
        }
        if(frame==40) {
            press("inference.save");
            if (!client.command || client.command->profile!="mix-c-c-c-qf" || client.command->weights!="v384.w256" ||
                client.control->pending() || p.weights!="full.full" || !client.desktop.hybridWeights.empty())
                throw std::runtime_error("Live weights changed the saved profile");
            client.command.reset();
            v.profilePending.clear();
            v.progress.profileResult.clear();
            client.options.shared=false;
            client.studio=true;
            auto catalog=std::make_shared<vc::Catalog>();
            for (int number:{7,12,17}) {
                vc::ModelSlot m;
                m.slot=number;
                m.name="Voice "+std::to_string(number);
                m.f0=true;
                m.samplingRate=48000;
                m.descriptor={"RVC","pth",number==17?"v1":"v2","fp16",{"hybrid"},{"pitch"}};
                catalog->models.push_back(m);
            }
            h.catalog=catalog;
            p.liveSlots={7,12,17};
            v.selected=12;
            if (!h.liveRoute(p.profile,12) || h.liveRoute(p.profile,17) || h.liveRoute(p.profile,-2))
                throw std::runtime_error("Invalid smooth voice admission");
        }
        if (frame==43) {
            snapshot("live-model");
            client.run(Job::Apply);
            if (!client.command || client.command->profile!=p.profile || client.command->slot!=12 ||
                client.control->pending() || v.handoverLabel!="Voice 12" || h.slot!=7)
                throw std::runtime_error("F6 muted a supported voice switch");
            client.command.reset();
            auto rejected=v.progress;
            rejected.host=h;
            rejected.profileResult="failed";
            ++rejected.commandCount;
            client.acknowledge(v,rejected,18888);
            v.progress=rejected;
            if (v.selected!=7 || v.switching() || !v.handoverLabel.empty() || !v.adjustable() ||
                !v.model() || v.model()->name!="Voice 7")
                throw std::runtime_error("Rejected voice kept the wrong cover or blocked playback");
            vc::LiveCommand next;
            next.slot=12;
            client.submit(std::move(next));
            if (!client.command || v.handoverLabel!="Voice 12" || client.control->pending())
                throw std::runtime_error("Incorrect live hotkey target");
            glfwSetWindowShouldClose(glfwGetCurrentContext(),1);
        }
        requestUpdate();
        return;
    }
    if(GetEnvironmentVariableW(L"VC_RENDER_PREPARATION",nullptr,0)) {
        ++frame;
        if(frame==1) {
            setLanguage(0);
            client.live=true;
            client.view.running=true;
            client.view.progress.phase="preparing";
            client.view.preparation={"compile","rvc",2,3};
        }
        composeClient(ui,screen);
        if(frame==6) {
            snapshot("compiling");
            if(!ui.find("work.pulse") || !ui.find("work.done")) throw std::runtime_error("Missing preparation display");
            client.view.preparation={};
            client.view.running=false;
            client.view.progress.phase="probed";
        }
        if(frame==10) {
            if(ui.find("work.pulse")) throw std::runtime_error("Stale preparation display");
            glfwSetWindowShouldClose(glfwGetCurrentContext(),1);
        }
        requestUpdate();
        return;
    }
    if(GetEnvironmentVariableW(L"VC_RENDER_FAMILIES",nullptr,0)) {
        ++frame;
        if(frame==1) {
            setLanguage(0);
            motionEnabled=false;
            client.studio=true;
            auto& h=client.view.connection;
            h.instance="fixture";
            h.ready=true;
            h.backend="hybrid";
            h.slot=client.view.selected=3;
            auto catalog=std::make_shared<vc::Catalog>();
            for (int slot:{3,12,19}) {
                vc::ModelSlot m;
                m.slot=slot;
                m.name="Voice "+std::to_string(slot);
                m.isONNX=slot==12;
                m.f0=true;
                m.samplingRate=48000;
                m.descriptor={"RVC",m.isONNX?"onnx":"pth","v2","fp16",{"hybrid"},{"pitch"}};
                catalog->models.push_back(m);
            }
            catalog->occupied={3,12,19,35};
            catalog->unavailable[35]={"Unavailable","BeatriceV2"};
            h.catalog=catalog;
            overlay.anchor={50,110,430,40};
            selectSetting(0);
        }
        if(frame==5) {
            snapshot("families");
            auto& m=overlay.menu;
            if(m.items.size()!=4 || !m.disabled(3)) throw std::runtime_error("Model availability changed");
            m.filter(1);
            if(m.items.size()!=2 || m.selected!=0) throw std::runtime_error("PTH selection lost");
            m.filter(3);
            overlay.choose(0);
            if(!m.open() || client.view.selected!=3) throw std::runtime_error("Unavailable model chosen");
            m.filter(2);
        }
        if(frame==9) {
            snapshot("onnx");
            overlay.choose(0);
            if(client.view.selected!=12) throw std::runtime_error("Filtered slot mismatch");
            glfwSetWindowShouldClose(glfwGetCurrentContext(),1);
        }
        composeClient(ui,screen);
        requestUpdate();
        return;
    }
    if(GetEnvironmentVariableW(L"VC_RENDER_DIAGNOSTICS",nullptr,0)) {
        ++frame;
        if(frame==1) {
            setLanguage(0);
            motionEnabled=false;
            client.live=true;
            overlay.begin(Panel::Diagnostics);
        }
        if(frame==6) {
            snapshot("latency");
            auto& h=client.view.connection;
            h.ready=h.hybridWideWindows=h.tuningAvailable=true;
            h.modelName="Voice 01";
            h.device="CUDA";
            h.backend="hybrid";
            h.blockFrames=9600;
            auto& p=client.view.progress;
            p.blocks=40;
            p.server={13,.6f,.4f,.07f};
            p.lastMs=15.6;
            p.test={15.,18.,21.,0,true};
            setLanguage(2);
        }
        if(frame==12) {
            snapshot("benchmark");
            setLanguage(1);
            overlay.begin(Panel::Effects);
        }
        if(frame==18) {
            snapshot("effects");
            glfwSetWindowShouldClose(glfwGetCurrentContext(),1);
        }
        composeClient(ui,screen);
        requestUpdate();
        return;
    }
    if(GetEnvironmentVariableW(L"VC_RENDER_AFX_ONLY",nullptr,0)) {
        ++frame;
        if(frame==1) {
            setLanguage(0);
            client.studio=client.processing=true;
            motionEnabled=false;
        }
        if(frame==6) snapshot("afx-entry");
        if(frame==12) snapshot("afx-input");
        if(frame==18) snapshot("afx-both");
        if(frame==24) {
            snapshot("afx-output-ja");
            setLanguage(2);
            vc::AfxDownloadTest::simulate(client.afxDownload,vc::AfxStage::Downloading);
        }
        if(frame==30) snapshot("afx-download-en");
        if(frame==33) {
            if(client.afxDownload.stage()!=vc::AfxStage::Cancelling)
                throw std::runtime_error("AFX download did not cancel");
            vc::AfxDownloadTest::simulate(client.afxDownload,vc::AfxStage::Cancelled);
            glfwSetWindowShouldClose(glfwGetCurrentContext(),1);
        }
        composeClient(ui,screen);
        const auto press=[&](const char* id) {
            auto* node=ui.find(id);
            if(!node || !node->onClick) throw std::runtime_error(id);
            node->onClick();
        };
        if(frame==6) {
            auto* denoise=ui.find("denoise");
            auto* button=ui.find("afx.open");
            for(auto key:{"gate","hpf","lpf"}) {
                auto* row=ui.find(key);
                if(!row || !button || !denoise || std::abs(row->x-denoise->x)>.5f ||
                   std::abs(row->x+row->width.value-button->x-button->width.value)>.5f)
                    throw std::runtime_error("Misaligned AFX controls");
            }
            press("afx.open");
        }
        if(frame==30) press("afx.cancel");
        if(frame==12) press("afx.mode.1");
        if(frame==15) {
            snapshot("afx-soft");
            if(client.options.afx.mode!=vc::AfxSettings::Mode::Soft || ui.find("afx.mix"))
                throw std::runtime_error("AFX soft mode not applied");
            press("afx.mode.2");
        }
        if(frame==17) press("afx.route.2");
        if(frame==18) {
            if(client.options.afx.route!=vc::AfxSettings::Route::Both || client.options.afx.mode!=vc::AfxSettings::Mode::Strong || client.options.afx.strength!=75)
                throw std::runtime_error("AFX route or strength not applied");
            setLanguage(1);
            press("afx.route.1");
        }
        requestUpdate();
        return;
    }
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
        lib->occupied={10};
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
    if(frame==89) {
        snapshot("library-zh");
        setLanguage(client.desktop.language=1);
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
        onKey({K::Right});
        onKey({K::PageDown});
        if(overlay.page!=1) throw std::runtime_error("License page was not changed");
    }
    if(frame==317) {
        snapshot("license-menu");
        onKey({K::Down}); onKey({K::Enter});
        if(overlay.page || overlay.notice!=2) throw std::runtime_error("License selection failed");
        setLanguage(client.desktop.language=2);
    }
    if(frame==320) {
        snapshot("third-party-en");
        onKey({K::Right});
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
        unsigned short port=0;
        client.options.target=vc::LanTarget::parse("http://192.168.1.7:18888",port);
        client.view.connection.remoteHost=true;
        client.view.connection.serverDevice={};
        overlay.begin(Panel::Server);
    }
    if(frame==383) {
        overlay.dismiss();
        client.studio=true;
        client.live=client.processing=client.managing=false;
        client.view={};
        auto& h=client.view.connection;
        h={"shared-fixture","CUDA+CPU","hybrid",7,true,false,false,9600,"A"};
        h.sharedCapacity=5;
        h.sharedActive=2;
        h.sharedSwitch=h.modelManagement=h.tuningAvailable=true;
        h.tuning.chunk=75;
        h.tuning.tran=3;
        auto catalog=std::make_shared<vc::Catalog>();
        for(int slot:{7,12}) {
            vc::ModelSlot m;
            m.slot=slot;
            m.samplingRate=48000;
            m.name=slot==7?"Voice A":"Voice B";
            m.modelFile=m.name+".onnx";
            m.f0=m.isONNX=true;
            m.descriptor={"RVC","onnx","v2","fp16",{"hybrid"},{"pitch","rms_mix"}};
            catalog->models.push_back(m);
        }
        h.catalog=catalog;
        client.view.selected=h.slot;
        client.view.draft=h.tuning;
        client.view.draft.tran=10;
        setLanguage(client.desktop.language=1);
        auto* window=glfwGetCurrentContext();
        int width,height;
        glfwGetWindowSize(window,&width,&height);
        glfwSetWindowSize(window,int(760*width/screen.width),int(600*height/screen.height));
    }
    if (frame==406) {
        auto& v=client.view;
        v.commandPending=v.running=v.streaming=false;
        client.command.reset();
        auto base=v.connection;
        base.shared=false;
        base.generation=3;
        base.modelInstance="global";
        base.device="CPU";
        base.inference.profile="cpu";
        base.stageDevices={{"vec","CPU"},{"f0","CPU"},{"rvc","CPU"}};
        base.serverDevice.available=true;
        base.serverDevice.input=1;
        base.serverDevice.output=2;
        const auto disconnect=[&] {
            v.connection=base;
            v.connection.shared=true;
            v.connection.slot=v.selected=12;
            v.connection.tuning.tran=-5;
            v.connection.modelInstance="private";
            v.connection.device="CUDA+CPU";
            v.connection.inference.profile="cuda-vec";
            v.connection.stageDevices={{"vec","CUDA"},{"f0","CPU"},{"rvc","CUDA"}};
            client.missedArt="failed";
            for (int attempt=0;attempt<2;++attempt) {
                client.completed=Controller::Probe{client.options.port};
                client.completed->error="WinHTTP error 12002";
                client.publishProbe();
                if (v.connection.ready) throw std::runtime_error("Disconnected selection still usable");
            }
        };
        auto reconnect=[&](const vc::ServerInfo& info,bool restore){
            const auto* art=Controller::retained(client.disconnectedSelection,info);
            if (restore!=bool(art) || (art && art->slot!=12)) throw std::runtime_error("Wrong artwork source");
            client.completed=Controller::Probe{client.options.port};
            client.completed->info=info;

            client.publishProbe();
            if (v.connection.shared!=restore || v.connection.slot!=(restore?12:7) ||
                v.draft.tran!=(restore?-5:3)) throw std::runtime_error("Stale or lost private settings");
            if (v.connection.inference.profile!=(restore?"cuda-vec":"cpu") ||
                v.connection.device!=(restore?"CUDA+CPU":"CPU") ||
                v.connection.stageDevices.at("vec")!=(restore?"CUDA":"CPU") ||
                !client.missedArt.empty() || (restore && v.selected!=12)) throw std::runtime_error("Mixed private and public state");
        };
        disconnect();
        reconnect(base,true);
        auto changed=base;
        ++changed.generation;
        disconnect();
        reconnect(changed,false);
        changed=base;
        changed.instance="other";
        disconnect();
        reconnect(changed,false);
        auto catalog=std::make_shared<vc::Catalog>(*base.catalog);
        catalog->models.back().revision="changed";
        changed=base;
        changed.catalog=catalog;
        disconnect();
        reconnect(changed,false);
        client.reader=std::thread([]{});
        disconnect();
        client.connectTo({},19876);
        client.invalidateProbe();
        reconnect(base,false);
        disconnect();
        client.setShared(false);
        client.invalidateProbe();
        reconnect(base,false);
        client.reader.join();
        client.setShared(true);
        overlay.begin(Panel::Server);
    }
    if (frame==411) {
        overlay.dismiss();
        client.live=true;
        client.studio=false;
        auto& v=client.view;
        auto& h=v.connection;
        h.modelName="Voice A";
        h.serverDevice={};
        h.inference.profile="cuda-vec";
        h.device="CUDA+CPU";
        h.inference.defaultProfile="cpu";
        h.inference.policy="313";
        h.inference.cuda=true;
        h.inference.profiles={"cpu","cuda-vec","cuda","cuda-vec-only","ort"};
        h.inference.sharedProfiles={"cpu","cuda-vec","cuda","cuda-vec-only"};
        h.inference.warmProfiles={"cpu","cuda-vec"};
        h.load={12,37,27136,7550,2,5};
        v.endpoints={{"mock-in","USB Mic",true},{"mock-out","USB Audio",false},{"mock-monitor","Headphones",false}};
        client.options.input=v.endpoints[0].id;
        client.options.output=v.endpoints[1].id;
        client.options.monitor=v.endpoints[2].id;
        client.options.inGain=client.options.outGain=1.f;
        client.options.monitorGain=.25f;
        auto models=std::make_shared<vc::Catalog>(*h.catalog);
        for (auto& m:models->models) m.iconFile="image.png";
        h.catalog=models;
        const auto key=v.artKey(h.slot);
        const auto pixels=vc::brandArtwork();
        if(!v.rememberArt(h.slot,key,pixels)) throw std::runtime_error("Missing model artwork");
        CoverControl control;
        auto first=control.bind(v.artwork(h.slot));
        if (!first || !first->consumeLatest()) throw std::runtime_error("Empty first binding");
        control.endFrame();
        if (first!=control.bind(v.artwork(h.slot))) throw std::runtime_error("Re-decoded during redraw");
        control.endFrame();
        control.endFrame();
        auto second=control.bind(v.artwork(h.slot));
        if (!second || first==second || !second->consumeLatest()) throw std::runtime_error("Lost cover on return");
        for(auto& m:models->models) m.iconFile="new.png";
        if (v.artwork(h.slot) || v.rememberArt(h.slot,key,pixels)) throw std::runtime_error("Stale cover after edit");
        for(auto& m:models->models) m.iconFile="image.png";
        client.desktop.hybridProfile="cpu";
        client.desktop.theme=vc::ThemeMode::Light;
        client.control.reset();
        v.error.clear();
    }
    if (frame==564) {
        overlay.dismiss();
        auto& h=client.view.connection;
        h.engineId="rvc-hybrid";
        h.engineVersion="1.15.0";
        client.live=true;
        client.studio=client.processing=client.managing=false;
        client.desktop.accent=0;
        h.device="cuda:0";
        h.modelName="Voice A";
        client.desktop.theme=vc::ThemeMode::Light;
        client.view.error.clear();
        overlay.begin(Panel::About);
    }
    if (frame>=564 && frame<576) {
        int lang=(frame-564)/4;
        setLanguage(client.desktop.language=lang);
        if(frame%4==3) snapshot("product-"+std::to_string(lang));
    }
    if (frame==576) {
        auto& plan=client.view.connection.inference;
        plan={};
        plan.profile="cuda-all-e";
        plan.defaultProfile=plan.profile;
        plan.policy="333";
        plan.cuda=plan.runtimeControls=true;
        plan.sharedProfiles=plan.profiles={"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g","cpu","ort"};
        plan.runtime="ort";
        plan.runtimePreference="auto";
        plan.runtimes={"torch","rtx","ort","ov"};
        plan.rtxDevices={0};
        plan.sharedRuntimes={"ort","ov"};
        plan.cudaRuntimes={"torch","rtx","ort"};
        plan.stageOptions={{{"c","o","g0e"},{"c","o","g0a"},{"c","o","g0a"}}};
        client.desktop.hybridProfile.clear();
        client.desktop.hybridRuntime="auto";
        client.options.shared=false;
        setLanguage(client.desktop.language=0);
        overlay.begin(Panel::Inference);
    }
    if (frame==592) {
        client.view={};
        client.options.shared=false;
        client.live=client.studio=client.processing=false;
        overlay.begin(Panel::About);
        onKey({K::Left});
        if (!overlay.guiding()) throw std::runtime_error("Missing quick start");
    }
    if (frame>=592 && frame<604) {
        const int lang=(frame-592)/4;
        setLanguage(client.desktop.language=lang);
        if (frame%4==3) snapshot("guide-"+std::to_string(lang));
    }
    if (frame==596) {
        client.desktop.theme=vc::ThemeMode::Light;
        client.probing=true;
        auto& result=client.completed.emplace();
        result.port=client.options.port;
        result.info.instance="fixture";
    }
    if (frame==600) client.view.connection.ready=true;
    // Existing reference screenshots need settled controls at deterministic frame numbers.
    motionEnabled=frame>=611 && frame<643;
    if(frame==611) {
        overlay.dismiss();
        client.live=true;
        client.studio=client.processing=false;
    }
    if(frame==620) client.live=false;
    if(frame==623) snapshot("motion-file");
    if(frame==637) snapshot("settled-file");
    if(frame==643) client.live=true;
    // Return to each surface after its EUI image instance has been removed.
    if(frame==645) {
        auto& v=client.view;
        v.connection.instance="art-test";
        v.connection.backend="hybrid";
        v.connection.slot=v.selected=0;
        auto models=std::make_shared<vc::Catalog>();
        vc::ModelSlot m{};
        m.slot=0; m.iconFile="test.png"; m.modelFile="test.pth"; m.name="Test";
        models->models.push_back(m);
        v.connection.catalog=models;
        v.rememberArt(0,v.artKey(0),vc::brandArtwork());
    }
    if(frame>=645 && frame<681) {
        client.live=true;
        client.studio=((frame-645)/3)%3!=0;
        client.managing=((frame-645)/3)%3==2;
    }
    // Stop a simulated live session on each settings page. Check the actual
    // panels and row positions, independent of the footer's fixed position.
    if(frame>=681) {
        // snapshot() reads the previous frame's front buffer.
        if(frame>=682 && frame<=685)
            snapshot(std::array{"models-live","models-stopped","audio-live","audio-stopped"}[frame-682]);
        client.view.running=client.view.streaming=frame%2!=0;
        client.view.progress.phase=client.view.streaming?"running":"stopped";
        if(frame==681 || frame==683) client.settings(frame==683);
        if(frame==685) client.setMode(true);
    }
    composeClient(ui,screen);
    if(frame>=681 && frame<=684) {
        static std::vector<float> beforeStop;
        std::vector<float> bounds;
        const auto ids=frame<=682?std::array{"library","settings","library.rule"}:
                                  std::array{"input.fx","context","input.rule"};
        for (auto id:ids) {
            auto* el=ui.find(id);
            if(!el) throw std::runtime_error(std::string("Missing settings control ")+id);
            bounds.insert(bounds.end(),{el->x,el->y,el->width.value,el->height.value});
        }
        if(client.view.streaming) beforeStop=bounds;
        else if(beforeStop!=bounds) throw std::runtime_error("Settings layout moved on stop");
    }
    if(frame==686) glfwSetWindowShouldClose(glfwGetCurrentContext(),1);
    if(frame>=645 && frame<681) {
        const char* id=client.managing?"thumbnail":client.studio?"art":"voice.cover";
        auto* image=ui.find(id);
        if(!image || !image->imageStream) throw std::runtime_error("No visible cover");
        const auto tick=(frame-645)%3;
        if(tick==0 && !image->imageStream->hasPendingFrame())
            throw std::runtime_error("Reused drained cover on remount");
        if(tick==2 && image->imageStream->hasPendingFrame())
            throw std::runtime_error("Renderer missed cover");
        if(frame>=672 && tick==2) snapshot(std::string("remounted-")+id);
    }
    if(frame==620 || frame==621) {
        auto* source=ui.find("source");
        if(!source || (frame==620 && (source->transform.translate.y<=0 || source->opacity>=1)) ||
            (frame==621 && (!source->transition.enabled || source->transform.translate.y!=0)) ||
            !ui.find("tab.marker")->explicitFrameAnimation)
            throw std::runtime_error("Page motion did not enter and settle");
    }
    if(frame==643 && (ui.find("routes")->transform.translate.y!=0 || ui.find("tab.marker")->transition.enabled))
        throw std::runtime_error("Reduced motion ignored");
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
    for(auto id:{"pass","record","export.wav","recordings","keys","rec.info"})
        if(bool(ui.find(id))!=bool(ui.find("routes")))
            throw std::runtime_error(std::string("Live toolbar on wrong page: ")+id);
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
    if (frame==597 && (client.probing || client.view.connection.instance!="fixture"))
        throw std::runtime_error("Guide blocked connection results");
    if (frame==603) {
        click("guide.1");
        if (overlay.panel!=Panel::Server) throw std::runtime_error("Connection shortcut failed");
    }
    if (frame==604) {
        overlay.begin(Panel::About);
        onKey({K::Left});
    }
    if (frame==605) {
        click("guide.3");
        if (overlay.active() || !client.live || client.view.running)
            throw std::runtime_error("Live shortcut started a session or failed");
    }
    if (frame==606) click("about");
    if (frame==607) {
        click("info.tab.3");
        onKey({K::Right});
        if (overlay.infoTab!=0) throw std::runtime_error("Tab wrap failed");
        onKey({K::Left});
    }
    if (frame==608) {
        client.reader=std::thread([]{}); // Hold requests in memory, never contact a server.
        onKey({K::F5});
        if (!client.requested) throw std::runtime_error("Guide did not request a refresh");
        client.invalidateProbe();
        click("guide.2");
        if (overlay.active() || !client.studio || !client.requested || client.view.running)
            throw std::runtime_error("Guide did not navigate safely to Models");
        client.invalidateProbe();
        client.reader.join();
    }
    if (frame==386) click("session.mode");
    if (frame==388) click("option.1");
    if (frame==391) {
        if (!client.options.shared || client.view.draft.tran!=3)
            throw std::runtime_error("Shared mode inherited an exclusive draft");
        for (auto id:{"manage","pick3","preset0"}) if (!ui.find(id) || ui.find(id)->onClick)
            throw std::runtime_error(std::string("Invalid shared control ")+id);
        if (!ui.find("pick0")->onClick) throw std::runtime_error("Locked shared picker");
        snapshot("shared-ja");
        client.view.connection.sharedSwitch=false;
        setLanguage(client.desktop.language=2);
        client.desktop.theme=vc::ThemeMode::Dark;
        client.view.error="shared_overload";
    }
    if (frame==395) {
        if (ui.find("pick0")->onClick) throw std::runtime_error("Unlocked streams slot");
        snapshot("shared-overload-en");
        client.view.connection.sharedSwitch=true;
        client.view.connection.shared=client.view.streaming=client.view.running=client.live=true;
        client.control=std::make_unique<vc::StreamControl>();
        client.cancel.store(false);
        client.view.progress.phase="running";
        client.view.error.clear();
        setLanguage(client.desktop.language=0);
    }
    if (frame==398) click("pick0");
    if (frame==400) click("option.1");
    if (frame==403) {
        if (ui.find("session.mode") || !client.view.switching()) throw std::runtime_error("Live mode changed");
        snapshot("shared-switch-zh");
        click("apply");
        if (!client.command || client.command->slot!=12 || !client.control->pending())
            throw std::runtime_error("Shared switch not muted");
    }
    if (frame==405) snapshot("shared-muted-zh");
    if (frame==413) click("inference.open");
    if (frame==416) {
        snapshot("inference-zh");
        for (auto id:{"inference.cuda","preset.cpu-compact","preset.ort","inference.npu"})
            if (!ui.find(id) || ui.find(id)->onClick) throw std::runtime_error("Forbidden preset was enabled");
        if (ui.find("stage.0.device")) throw std::runtime_error("Advanced not collapsed");
        click("inference.advanced");
        setLanguage(client.desktop.language=2);
        client.desktop.theme=vc::ThemeMode::Dark;
    }
    if (frame==417) click("stage.2.device");
    if (frame==418) click("option.1");
    if (frame==419) {
        snapshot("inference-en");
        click("stage.0.device");
        setLanguage(client.desktop.language=1);
    }
    if (frame==420) click("option.1");
    if (frame==422) {
        snapshot("inference-ja");
        if (overlay.profile!="cuda-vec" || client.desktop.hybridProfile!="cpu")
            throw std::runtime_error("Unexpected custom profile");
        click("inference.save");
        if (client.desktop.hybridProfile!="cuda-vec") throw std::runtime_error("Profile not saved");
        auto& v=client.view;
        v.running=v.streaming=true;
        v.progress.phase="running";
        v.progress.server={42,3,1,.21f};
        v.progress.linkRtf=.25;
        v.progress.dsp.inputRms=.08f;
        v.progress.peak=.55;
        v.progress.inputFrames=v.progress.outputFrames=48000*18;
        v.progress.blocks=90;
        v.progress.lastMs=50;
        for (int i=0;i<50;++i) {
            auto& e=v.progress.engine;
            e.inputQueued=48*(20+i%5*19);
            e.mainQueued=48*(100+i%8*10);
            e.monitorQueued=48*(108+i%7*13);
            e.mainMargin=1440; e.monitorMargin=1920;
            v.history.sample(e,i);
        }
    }
    if(frame==423) client.desktop.theme=vc::ThemeMode::Light;
    if (frame==425 || frame==428 || frame==431) {
        if (ui.find("inference.open")->onClick || !ui.find("voice.cover"))
            throw std::runtime_error("Live reconfiguration or missing cover");
        snapshot(frame==425?"inference-live-ja":frame==428?"inference-live-en":"inference-live-zh");
        setLanguage(client.desktop.language=frame==425?2:0);
        client.desktop.theme=vc::ThemeMode::Light;
    }
    if (frame==431) ++client.view.connection.generation;
    if (frame==432) {
        if (ui.find("voice.cover")) throw std::runtime_error("Stale cover");
        client.live=client.view.running=client.view.streaming=false;
        client.view.progress={};
        client.view.progress.phase="probed";
    }
    if (frame==435) {
        snapshot("inference-file");
        click("inference.open");
    }
    if (frame==438) {
        auto& plan=client.view.connection.inference;
        plan.policy="333";
        plan.profiles.push_back("cuda-all");
        plan.sharedProfiles.push_back("cuda-all");
        plan.warmProfiles.push_back("cuda-all");
        client.desktop.hybridProfile=overlay.profile="cuda-all-d";
        overlay.stages=*vc::hybridRoute(overlay.profile);
    }
    if (frame==441) {
        snapshot("tiers-old-zh");
        for (auto id:{"preset.cuda-all-e","preset.cuda-all-d","preset.cuda-all-f","preset.cuda-all-g","inference.save"})
            if (!ui.find(id) || ui.find(id)->onClick) throw std::runtime_error("Unavailable tier enabled");
        click("preset.cuda-all");
        auto& plan=client.view.connection.inference;
        for (auto id:{"cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g"}) {
            plan.profiles.push_back(id);
            if (std::string(id)!="cuda-all-g") plan.sharedProfiles.push_back(id);
        }
        plan.profile="cuda-all-e";
        setLanguage(client.desktop.language=2);
        client.desktop.theme=vc::ThemeMode::Dark;
    }
    if (frame==444) {
        snapshot("tiers-partial-en");
        if (!ui.find("preset.cuda-all-e.status") || ui.find("preset.cuda-all-d.status"))
            throw std::runtime_error("Quality should be the recommended CUDA tier");
        if (ui.find("preset.cuda-all-g")->onClick || !ui.find("preset.cuda-all-d")->onClick)
            throw std::runtime_error("Shared tier availability mismatch");
        client.view.connection.inference.sharedProfiles.push_back("cuda-all-g");
        setLanguage(client.desktop.language=1);
        client.desktop.theme=vc::ThemeMode::Light;
        click("preset.cuda-all-d");
    }
    if (frame==447) {
        snapshot("tiers-ja");
        if (!ui.find("preset.cuda-all-d.selected") || ui.find("preset.cuda-all-e.selected"))
            throw std::runtime_error("Selected and confirmed tiers were confused");
        for (auto id:{"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g"}) {
            click(std::string("preset.")+id);
            if (overlay.profile!=id) throw std::runtime_error("Wrong all CUDA tier");
        }
        click("preset.cuda-all-f");
        setLanguage(client.desktop.language=0);
    }
    if (frame==450) {
        snapshot("tiers-zh");
        click("inference.save");
        if (client.desktop.hybridProfile!="cuda-all-f" || client.view.connection.inference.profile!="cuda-all-e")
            throw std::runtime_error("Tier save changed current profile");
    }
    if (frame==451) click("inference.open");
    if (frame==453) {
        if (overlay.profile!="cuda-all-f") throw std::runtime_error("Lost saved tier");
        click("inference.follow");
        click("inference.save");
        if (!client.desktop.hybridProfile.empty()) throw std::runtime_error("Failed to restore server default");
    }
    if (frame==454) {
        auto& v=client.view;
        v.connection.device="CUDA";
        v.connection.inference.profile="cuda-all-g";
        v.connection.inference.defaultProfile="cuda-all-f";
        v.progress.phase="running";
        v.running=v.streaming=client.live=true;
        setLanguage(client.desktop.language=2);
    }
    if (frame==457) {
        snapshot("tiers-live-en");
        client.view.running=client.view.streaming=false;
        client.view.progress.phase="probed";
    }
    if (frame==460) {
        snapshot("tiers-follow-en");
        auto& plan=client.view.connection.inference;
        plan.stageControls=true;
        plan.cudaDevices={{0,"NVIDIA GeForce RTX 4060 Ti"},{1,"NVIDIA GeForce RTX 5090 D v2"}};
        plan.stageOptions[0]={"c","o","g0a","g0e","g1a","g1e"};
        plan.stageOptions[1]={"c","o","g0a","g0f","g0g","g1a","g1f","g1g"};
        plan.stageOptions[2]={"c","o","g0a","g0d","g1a","g1d"};
        plan.profiles.push_back("cpu-compact");
        plan.sharedProfiles=plan.profiles;
        plan.defaultProfile="cuda-all-d";
        plan.profile="cuda-all-e";
        setLanguage(client.desktop.language=0);
        click("inference.open");
    }
    if (frame==463) {
        snapshot("auto-zh");
        click("inference.cuda");
    }
    if (frame==464) click("inference.gpu");
    if (frame==467) {
        snapshot("gpu-menu-zh");
        click("option.1");
    }
    if (frame==470) {
        if (overlay.profile!="mix-g1e-g1a-g1d") throw std::runtime_error("GPU 1 did not keep balanced tier");
        snapshot("gpu-zh");
        click("preset.cuda-all-g");
        click("inference.advanced");
    }
    if (frame==473) {
        if (overlay.profile!="mix-g1e-g1g-g1d") throw std::runtime_error("Tier lost card");
        snapshot("advanced-zh");
        click("stage.1.precision");
    }
    if (frame==476) {
        snapshot("precision-zh");
        click("option.1");
    }
    if (frame==477) {
        if (overlay.profile!="mix-g1e-g1f-g1d") throw std::runtime_error("Precision not applied");
        click("stage.1.device");
    }
    if (frame==478) click("option.0");
    if (frame==479) click("stage.2.device");
    if (frame==480) {
        click("option.2");
        setLanguage(client.desktop.language=2);
        client.desktop.theme=vc::ThemeMode::Dark;
    }
    if (frame==483) {
        snapshot("mixed-en");
        if (overlay.profile!="mix-g1e-c-g0d" || ui.find("stage.1.precision")->onClick)
            throw std::runtime_error("Invalid CPU or multi-GPU selection");
        click("inference.save");
        if (client.desktop.hybridProfile!="mix-g1e-c-g0d") throw std::runtime_error("Lost mixed profile");
    }
    if (frame==484) click("inference.open");
    if (frame==485) {
        if (overlay.profile!="mix-g1e-c-g0d" || ui.find("stage.1.precision"))
            throw std::runtime_error("Mixed settings not restored");
        click("inference.cpu");
        setLanguage(client.desktop.language=1);
    }
    if (frame==486) click("preset.cpu-compact");
    if (frame==489) {
        snapshot("cpu-ja");
        click("inference.advanced");
    }
    if (frame==492) {
        snapshot("cpu-advanced-ja");
        click("preset.ort");
        if (overlay.stages!=Route{"o","o","o"}) throw std::runtime_error("Invalid ORT preset");
        click("inference.cuda");
        if (overlay.profile!="mix-g1e-g1a-g1a") throw std::runtime_error("Expected Quality on GPU 1 after CPU switch");
        click("inference.follow");
        click("inference.save");
    }
    if (frame==493) {
        auto& plan=client.view.connection.inference;
        plan.openvinoDevices={{0,"Intel(R) UHD Graphics 770"},{1,"NVIDIA GeForce RTX 5090 D v2"}};
        for (auto& options:plan.stageOptions) options.insert(options.end(),{"v0a","v0h","v1a"});
        setLanguage(client.desktop.language=0);
        click("inference.open");
    }
    if (frame==496) click("inference.ov");
    if (frame==499) {
        if (overlay.profile!="mix-v0h-c-v0h") throw std::runtime_error("OpenVINO balanced");
        snapshot("openvino-zh");
        click("inference.gpu");
    }
    if (frame==502) click("option.1");
    if (frame==505) {
        if (overlay.profile!="mix-v1a-c-v1a" || ui.find("preset.ov-f16")->onClick)
            throw std::runtime_error("OpenVINO card precision");
        click("inference.advanced");
    }
    if (frame==508) {
        snapshot("openvino-advanced-zh");
        click("inference.follow");
        click("inference.save");
    }
    if (frame==511) {
        client.live=false;
        client.studio=true;
        auto& h=client.view.connection;
        h.backend=h.rvcBackend="official";
        h.device="cuda:0";
        h.sharedSwitch=false;
        h.tuning.f0Detector="rmvpe";
        h.tuning.gpu=0;
        auto catalog=std::make_shared<vc::Catalog>(*h.catalog);
        catalog->gpus={{0,"GPU"}};
        catalog->detectors={"rmvpe","pm"};
        auto& model=catalog->models.front();
        model.modelFile="voice.pth";
        model.indexFile="index.bin";
        model.isONNX=false;
        model.descriptor={"RVC","pth","v2","fp32",{"official"},{"pitch","detector","index","protect"}};
        h.catalog=catalog;
        client.view.selected=h.slot;
        client.view.draft=h.tuning;
        setLanguage(client.desktop.language=0);
    }
    if (frame==514) {
        snapshot("official-shared-zh");
        for (auto id:{"pick0","pick1","pick2","pick3","adjust2+"})
            if (!ui.find(id) || ui.find(id)->onClick) throw std::runtime_error("Shared Official setting enabled");
        for (auto id:{"session.mode","adjust0+","adjust1+"})
            if (!ui.find(id) || !ui.find(id)->onClick) throw std::runtime_error("Shared Official setting missing");
        click("session.mode");
    }
    if (frame==516) {
        overlay.dismiss();
        auto& h=client.view.connection;
        auto catalog=std::make_shared<vc::Catalog>(*h.catalog);
        catalog->occupied.push_back(99);
        catalog->unavailable[99]={"Studio Voice","BeatriceV2"};
        h.catalog=catalog;
        client.options.shared=h.shared=false;
        selectSetting(0);
    }
    if (frame==519) {
        snapshot("compatibility");
        auto& list=overlay.menu;
        int last=int(list.items.size())-1;
        if (!list.disabled(last) || ui.find("option."+std::to_string(last))->onClick)
            throw std::runtime_error("Unsupported slot enabled");
        list.move(last);
        onKey({K::Enter});
        if (!list.open() || client.view.selected==99) throw std::runtime_error("Unsupported slot selected");
        overlay.dismiss();
        auto& h=client.view.connection;
        h.backend="hybrid";
        h.inference.policy="111";
        h.inference.stageControls=true;
        h.inference.profiles={"cpu"};
        for (auto& options:h.inference.stageOptions) options={"c","n"};
        overlay.begin(Panel::Inference);
    }
    if (frame==522) click("inference.npu");
    if (frame==525) {
        click("preset.mix-n-n-n");
        click("inference.advanced");
    }
    if (frame==528) {
        snapshot("experimental-npu");
        if (overlay.profile!="mix-n-n-n") throw std::runtime_error("NPU preset unavailable");
        overlay.dismiss();
        overlay.begin(Panel::Preferences);
    }
    if (frame==531) click("accent.1");
    if (frame==534) {
        snapshot("accent-grape");
        if (vc::accentIndex!=1) throw std::runtime_error("Accent switch failed");
        click("accent.2");
        client.desktop.theme=vc::ThemeMode::Dark;
    }
    if (frame==538) {
        snapshot("accent-mint-dark");
        click("accent.4");
    }
    if (frame==541) {
        if (vc::accentIndex!=4) throw std::runtime_error("Honey accent missing");
        snapshot("honey-dark");
        setLanguage(client.desktop.language=1);
        client.desktop.theme=vc::ThemeMode::Light;
    }
    if (frame==544) {
        snapshot("honey-ja");
        setLanguage(client.desktop.language=2);
    }
    if (frame==547) snapshot("honey-en");
    if (frame==550) {
        overlay.dismiss();
        auto& plan=client.view.connection.inference;
        if (plan.blocked("mix-r-r-r",false)==vc::Inference::Block::None) throw std::runtime_error("Unadvertised ROCm");
        for (auto& options:plan.stageOptions) options={"o","r","n","c"};
        plan.qualityTiers={"a","e","d","f","g"};
        if (plan.blocked("mix-r-r-r",true)!=vc::Inference::Block::Shared) throw std::runtime_error("Shared ROCm");
        overlay.begin(Panel::Inference);
    }
    if (frame==553) {
        click("inference.cpu");
        if (overlay.profile!="mix-c-c-c-qg") throw std::runtime_error("Missing CPU default");
        chooseRoute(overlay.stages,'d');
        chooseRoute(Route{"o","o","o"});
        if (overlay.profile!="mix-o-o-o-qd") throw std::runtime_error("Lost manual CPU tier");
        click("inference.rocm");
    }
    if (frame==556) {
        click("preset.mix-r-r-r");
        if (!overlay.advanced) click("inference.advanced");
    }
    if (frame==559) {
        if (overlay.profile!="mix-r-r-r-qe" || !ui.find("inference.quality")->onClick)
            throw std::runtime_error("ROCm quality preset unavailable");
        snapshot("experimental-rocm");
        setLanguage(client.desktop.language=0);
    }
    if (frame==562) snapshot("experimental-rocm-zh");
    if (frame==579) {
        snapshot("runtime-zh");
        if (ui.find("runtime.ov") || overlay.stages[0]!="g0e" || !ui.find("runtime.rtx")
                || !ui.find("runtime.rtx")->onClick || ui.find("runtime.rtx")->y>=ui.find("preset.cuda-all-e")->y)
            throw std::runtime_error("Incorrect GPU runtime controls");
        click("runtime.rtx");
        if (overlay.runtime!="rtx" || client.desktop.hybridRuntime!="auto")
            throw std::runtime_error("TensorRT draft leaked");
        click("runtime.torch");
        click("preset.cuda-all-f");
        click("inference.advanced");
        setLanguage(client.desktop.language=2);
        client.desktop.theme=vc::ThemeMode::Dark;
    }
    if (frame==582) {
        snapshot("runtime-en");
        auto* surface=ui.find("modal.surface");
        if (!surface || surface->y<0 || surface->y+surface->height.value>screen.height+.1f)
            throw std::runtime_error("Runtime panel clipped");
        click("inference.save");
        if (client.desktop.hybridRuntime!="torch" || client.desktop.hybridProfile!="cuda-all-f" ||
            client.view.connection.inference.runtime!="ort") throw std::runtime_error("Runtime draft leaked");
        client.options.shared=true;
        setLanguage(client.desktop.language=1);
        overlay.begin(Panel::Inference);
    }
    if (frame==585) {
        snapshot("runtime-blocked-ja");
        if (ui.find("runtime.torch")->onClick || ui.find("inference.save")->onClick)
            throw std::runtime_error("Unavailable shared runtime");
        click("runtime.ort");
    }
    if (frame==588) {
        click("inference.save");
        if (client.desktop.hybridRuntime!="ort") throw std::runtime_error("Shared runtime selection");
        client.view.running=client.view.streaming=true;
        client.view.progress.phase="running";
    }
    if (frame==591) snapshot("runtime-live-ja");

    if (frame==408 || frame==410) {
        for (auto id:{"server.start","server.stop","server.device.0","server.chunk"})
            if (!ui.find(id) || ui.find(id)->onClick) throw std::runtime_error("Shared server device control");
        if (frame==408) {
            snapshot("shared-server-zh");
            client.view.connection.serverDevice.active=true;
        }
    }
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
        auto* start=ui.find("server.start");
        if(ui.find("server.desktop") || !ui.find("server.lan") || !start || start->onClick ||
           !client.options.target.remote() || client.options.target.secure())
            throw std::runtime_error("Invalid tokenless LAN view");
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
    if(frame==313 && (!ui.find("info.copy") || !ui.find("info.link.4")))
        throw std::runtime_error("Product info missing");
    if(frame==314) click("info.tab.2");
    if(frame==315) click("info.choose");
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
} catch(const std::exception& error) {
    std::ofstream("render-error.txt") << error.what();
    throw;
}
}
