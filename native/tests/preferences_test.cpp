#include "preferences.hpp"
#include "desktop.hpp"
#include "product.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <windows.h>

namespace fs=std::filesystem;
using namespace vc;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

void sharedPresets(Preferences& p,bool onnx) {
    const auto other=onnx?"hybrid":"official";
    const auto file=onnx?"shared.onnx":"shared.pth";
    const auto host=[&](std::string engine,int number,std::string name,std::string weights,int pitch=0) {
        ServerInfo h;
        h.backend=engine;
        h.slot=number;
        h.ready=h.tuningAvailable=true;
        h.tuning.tran=pitch;
        h.tuning.rmsMixRate=.37;
        auto catalog=std::make_shared<Catalog>();
        catalog->models={{number,48000,name,"",weights,"",true,onnx}};
        catalog->models.front().descriptor={"RVC",onnx?"onnx":"pth","v2","auto",{engine},{"pitch","rms_mix"}};
        h.catalog=catalog;
        return h;
    };
    constexpr unsigned short port=19490;
    const auto original=host("legacy",22,"voice",file);
    const auto& model=original.catalog->models.front();
    const auto renamed=host(other,22,"renamed",file);
    const auto moved=host("legacy",31,"renamed",file);
    p.remember(port,host("legacy",22,"voice",file,5));
    p.remember(port,host(other,22,"voice",file,-7));
    auto shared=host(other,22,"voice",file,11);
    shared.shared=true;
    CHECK(p.recall(port,shared).tran==11);
    p.remember(port,shared);
    CHECK(p.recall(port,host(other,22,"voice",file)).tran==-7);
    p.remember(port+1,host(other,22,"voice",file,9));
    p.remember(port,host(other,23,"voice",file,10));
    p.remember(port,host(other,22,"voice","different.pth",11));
    p.transferPreset(port,original,model,&renamed.catalog->models.front());
    CHECK(p.recall(port,original).tran==0 && p.recall(port,host(other,22,"voice",file)).tran==0);
    CHECK(p.recall(port,renamed).tran==-7 && p.recall(port,host("legacy",22,"renamed",file)).tran==5);
    p.transferPreset(port,renamed,renamed.catalog->models.front(),&moved.catalog->models.front());
    CHECK(p.recall(port,renamed).tran==0 && p.recall(port,host("legacy",22,"renamed",file)).tran==0);
    CHECK(p.recall(port,moved).tran==5 && p.recall(port,host(other,31,"renamed",file)).tran==-7);
    p.transferPreset(port,moved,moved.catalog->models.front(),nullptr);
    CHECK(p.recall(port,moved).tran==0 && p.recall(port,host(other,31,"renamed",file)).tran==0);
    CHECK(p.recall(port+1,host(other,22,"voice",file)).tran==9);
    CHECK(p.recall(port,host(other,23,"voice",file)).tran==10);
    CHECK(p.recall(port,host(other,22,"voice","different.pth")).tran==11);
    // A Worker with no local preset must still remove the other Worker's entry.
    p.remember(port,host(other,22,"voice",file,-4));
    p.transferPreset(port,original,model,nullptr);
    CHECK(p.recall(port,host(other,22,"voice",file)).tran==0);
}

void diagnosticPrivacy() {
    vc::ServerInfo h;
    h.instance="192.168.1.2 private-code";
    h.remoteHost=true;
    h.modelName="private-model";
    h.backend="private-backend";
    h.device="CUDA device private-name";
    h.serverVersion="1.2.3+private-build";
    h.engineVersion="1.2.3-private-engine";
    h.engineId="private-id";
    h.inference.runtime="C:\\private\\path";
    h.serverDevice.inputs={{1,"private-mic"}};
    h.serverDevice.error="private error";
    const auto text=product::diagnostics("1.0.0-rc.1",h,true,true,false,true);
    CHECK(text=="Voice Changer Client 1.0.0-rc.1\nWindows x64 / WASAPI\nConnection: remote"
                "\nSession: shared\nError: yes\nHost API v1 / Server unknown"
                "\nEngine: unknown unknown\nRuntime: unknown\nCompute: CUDA"
                "\nModel ready: no\nOverload: no\nMonitor offline: yes");
    CHECK(product::engineName("vcc","3.0.0")=="VCC v3");
    CHECK(product::engineName("vcc","1.2.0")=="VCC Legacy");
    vc::ServerInfo vcc;
    vcc.backend="legacy"; vcc.device="cuda:1"; vcc.vccProvider="DirectML";
    CHECK(product::computeLabel(vcc)=="DirectML 1");
    vcc.vccProvider.clear();
    CHECK(product::computeLabel(vcc)=="CUDA 1");
    CHECK(product::publicVersion("1.0.0-beta")=="1.0.0-beta");
    CHECK(product::publicVersion("1.0.0-beta.private")=="unknown");
    CHECK(product::publicVersion("10.0.0.1")=="unknown");
    h.device="cuda:12";
    CHECK(product::diagnostics("",h,false,false,false,false).find("Compute: CUDA\n")!=std::string::npos);
    h.instance.clear();
    const auto offline=product::diagnostics("1.2.3+private",h,false,false,false,false);
    CHECK(offline.find("offline")!=std::string::npos && offline.find("private")==std::string::npos &&
          offline.find("Engine:")==std::string::npos);
}

int main() {
    const auto root=fs::temp_directory_path()/("vc-test-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    try {
        CHECK(fs::create_directory(root));
        diagnosticPrivacy();
        const std::vector<AfxDevice> cards={
            {"NVIDIA GeForce RTX 5090 D v2",12,0},{"NVIDIA GeForce RTX 4060",8,9},
            {"NVIDIA RTX A4000",8,6},{"Quadro RTX 6000",7,5}};
        CHECK(afxInstaller({},-1).empty() && afxInstaller(cards,-1).empty());
        CHECK(afxInstaller(cards,4).empty() && afxInstaller({{"GTX 1660",7,5}},0).empty());
        CHECK(afxInstaller({{"RTX Unknown",13,0}},0).empty());
        CHECK(afxInstaller({cards.front()},-1)==afxInstaller(cards,0));
        int slot=0;
        for(const auto* name:{L"Blackwell",L"Ada",L"Ampere",L"Turing"}) {
            const auto url=afxInstaller(cards,slot++);
            CHECK(url.find(L"https://international.download.nvidia.com/Windows/broadcast/sdk/AFX/")==0);
            CHECK(url.find(std::wstring(name)+L".exe")!=std::wstring::npos);
        }
        const auto dir=root/"config";
        Options o;
        Inference plan;
        plan.policy="111";
        plan.stageControls=true;
        for (auto& choices:plan.stageOptions) choices={"r","n","c","o"};
        CHECK(plan.blocked("mix-r-r-r-qe",false)==Inference::Block::Missing);
        plan.qualityTiers={"a","e","d","f","g"};
        for (char t:std::string("aedfg")) {
            auto id=profileId({"r","o","r"},t);
            CHECK(profileTier(id)==t && hybridRoute(id)->at(1)=="o");
            CHECK(plan.blocked(id,false)==Inference::Block::None);
            CHECK(plan.blocked(id,true)==Inference::Block::Shared);
        }
        CHECK(!hybridRoute("mix-o-o-o-qx") && !hybridRoute("mix-r-r-r-qa-qe"));
        using B=Inference::Block;
        ModelSlot model;
        plan.policy="333";
        plan.cuda=true;
        plan.profile="cuda-all-e";
        plan.sharedProfiles=plan.profiles={"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g","cpu","ort","cpu-compact"};
        auto next=plan;
        next.profile="cuda-all";
        CHECK(!plan.acceptsQuality(next));
        next.autoQuality=true;
        CHECK(!plan.acceptsQuality(next));
        plan.autoQuality=true;
        CHECK(plan.acceptsQuality(next) && next.acceptsQuality(plan));
        for (auto other:{"cuda-all-d","cpu","mix-g1a-g1a-g1a"}) {
            next.profile=other;
            CHECK(!plan.acceptsQuality(next));
        }
        plan.autoQuality=false;
        CHECK(plan.selection("",false,"torch",&model)==B::Unknown);
        plan.runtimeControls=true;
        plan.runtimes={"torch","ort","ov"};
        plan.sharedRuntimes={"ort","ov"};
        plan.cudaRuntimes={"torch","ort"};
        model.runtimes=plan.runtimes;
        for (auto id:{"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g",""}) {
            CHECK(plan.selection(id,false,"torch",&model)==B::None);
            CHECK(plan.selection(id,true,"torch",&model)==B::Runtime);
            CHECK(plan.selection(id,true,"ort",&model)==B::None);
            CHECK(plan.selection(id,false,"ov",&model)==B::Runtime);
        }
        CHECK(plan.selection("cuda-all-e",false,"rtx",&model)==B::Runtime);
        plan.runtimes.push_back("rtx");
        plan.cudaRuntimes.push_back("rtx");
        plan.rtxDevices={0};
        CHECK(plan.selection("cuda-all-e",false,"rtx",&model)==B::Runtime);
        model.runtimes=plan.runtimes;
        for (auto id:{"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g"}) {
            CHECK(plan.selection(id,false,"rtx",&model)==B::None);
            CHECK(plan.selection(id,true,"rtx",&model)==B::Runtime);
        }
        auto standalone=plan;
        standalone.runtimes=standalone.cudaRuntimes=standalone.sharedRuntimes={"rtx"};
        auto voice=model;
        voice.runtimes=standalone.runtimes;
        for (auto id:{"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g"}) {
            CHECK(standalone.selection(id,false,"auto",&voice)==B::None);
            CHECK(standalone.selection(id,true,"rtx",&voice)==B::None);
            CHECK(standalone.selection(id,false,"torch",&voice)==B::Runtime);
        }
        CHECK(standalone.selection("cpu",false,"auto",&voice)==B::Runtime);
        CHECK(plan.selection("cpu",false,"rtx",&model)==B::Runtime);
        CHECK(plan.selection("cpu",false,"ov",&model)==B::None);
        CHECK(plan.selection("cpu",false,"ort",&model)==B::Runtime);
        CHECK(plan.selection("cpu-compact",false,"auto",&model)==B::None);
        CHECK(plan.selection("cpu-compact",false,"ov",&model)==B::Runtime);
        CHECK(plan.selection("ort",false,"ort",&model)==B::None);
        for (auto& choices:plan.stageOptions) choices={"g0a","g1a","c"};
        CHECK(plan.selection("mix-g1a-g1a-g1a",false,"torch",&model)==B::None);
        CHECK(plan.selection("mix-g1a-g0a-g1a",false,"torch",&model)==B::Runtime);
        CHECK(plan.selection("mix-g1a-c-g1a",false,"auto",&model)==B::None);
        plan.cudaRuntimes={"torch"};
        CHECK(plan.selection("",false,"ort",&model)==B::Runtime);
        CHECK(plan.selection("ort",false,"ort",&model)==B::None);
        model.runtimes=plan.sharedRuntimes;
        CHECK(plan.selection("",false,"auto",&model)==B::Runtime);
        for (auto choice:{"torch","ov","ort","auto"}) {
            const auto isolated=root/"runtime";
            Preferences prefs(isolated);
            auto d=prefs.load(o);
            if (std::string(choice)=="torch") CHECK(d.hybridRuntime=="auto");
            d.hybridRuntime=choice;
            d.hybridWeights="v384.core32";
            d.hybridProfile="cuda-all-f";
            d.beatriceProfile="cpu";
            prefs.capture(d,o);
            prefs.close();
            auto saved=Preferences(isolated).load(o);
            CHECK(saved.hybridWeights=="v384.core32");
            CHECK(saved.hybridRuntime==choice && saved.hybridProfile=="cuda-all-f" && saved.beatriceProfile=="cpu");
        }
        for (const char* id:{"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g","mix-g1e-c-g0d","mix-o-g15f-g10d","mix-n-n-n","mix-n-c-c","mix-r-o-r-qe","mix-v15h-v15a-v15h-qd","mix-c-c-c-qa",""}) {
            const auto isolated=root/"tiers";
            {
                Preferences prefs(isolated);
                auto d=prefs.load(o);
                if (std::string(id)=="cuda-all") CHECK(d.hybridProfile.empty());
                d.hybridProfile=id;
                prefs.capture(d,o);
                prefs.close();
            }
            CHECK(Preferences(isolated).load(o).hybridProfile==id);
        }
        o.input="mic";
        o.output="headphone";
        o.monitor="output";
        o.monitorGain=10;
        o.dry=true;
        o.source="not-saved.wav";
        ServerInfo h;
        auto catalog=std::make_shared<Catalog>();
        catalog->models={{10,48000,"sample_voice","","sample_voice.pth","sample_voice.index",true,false},
                         {11,48000,"other","","other.pth","",true,false}};
        for(auto& slot:catalog->models)
            slot.descriptor={"RVC","pth","v2","auto",{"legacy"},{"pitch","index","protect"}};
        h.catalog=catalog;
        h.backend="legacy";
        h.ready=h.tuningAvailable=true;
        h.slot=10;
        h.tuning={0,12,45,0.4,0.2,"rmvpe"};
        {
            Preferences p(root);
            auto d=p.load(o);
            CHECK(d.firstRun);
            CHECK(d.port==18888 && d.closeAction==CloseAction::Ask && d.theme==ThemeMode::System);
            CHECK(d.language==desktop::systemLanguage);
            CHECK(desktop::displayLanguage(d.language,0x0804)==0 && desktop::displayLanguage(3,0x0404)==0);
            CHECK(desktop::displayLanguage(3,0x0409)==2 && desktop::displayLanguage(3,0x0411)==1);
            CHECK(desktop::displayLanguage(3,0x040c)==1 && desktop::displayLanguage(0,0x0409)==0);
            d.theme=ThemeMode::Dark;
            d.accent=4;
            d.hybridProfile="cuda-f0";
            d.beatriceProfile="ort";
            d.closeAction=CloseAction::Tray;
            CHECK(o.autoClear && o.bufferLimitMs==600);
            o.autoClear=false;
            o.bufferLimitMs=1200;
            o.processing={true,.05f,100,10000};
            d.language=2;
            d.port=19489;
            d.bounds={-100,75,900,650};
            d.page=1;
            for(int n=0;n<=100;++n) {
                o.inGain=n*.1f;
                p.capture(d,o);
            }
            p.remember(d.port,h);
            h.tuning.tran=25;
            p.remember(d.port,h);
            h.slot=11;
            h.tuning.tran=4;
            p.remember(d.port,h);
            p.close();
            CHECK(p.status()==Preferences::Status::Saved);
        }
        Options fresh;
        {
            Preferences p(root);
            auto d=p.load(fresh);
            CHECK(!d.firstRun);
            CHECK(d.closeAction==CloseAction::Tray && d.theme==ThemeMode::Dark && d.accent==4);
            CHECK(d.hybridProfile=="cuda-f0" && d.beatriceProfile=="ort");
            CHECK(d.port==19489 && d.bounds.x==-100 && d.page==1 && d.bounds.height==650);
            CHECK(fresh.source.empty() && fresh.input==o.input && fresh.dry && fresh.monitorGain==10 && fresh.inGain==10);
            CHECK(fresh.output==o.output && fresh.monitor==o.monitor);
            CHECK(!fresh.autoClear && fresh.bufferLimitMs==1200);
            CHECK(d.language==2 && fresh.processing.denoise && fresh.processing.gate==.05f &&
                  fresh.processing.highPassHz==100 && fresh.processing.lowPassHz==10000);
            auto legacy=routeProfile(fresh);
            auto speech=fresh;
            speech.effects={true,false,true};
            const auto wet=readRoutes(routeProfile(speech),{}).effects;
            CHECK(wet.limiter && !wet.compressor && wet.deEsser);
            legacy.erase("effects");
            CHECK(!readRoutes(legacy,speech).effects.limiter);
            CHECK(!fresh.afx.enabled && fresh.afx.rate==16000 && fresh.afx.strength==75);
            auto configured=fresh;
            configured.afx={true,true,48000,86,1,AfxSettings::Route::Both};
            const auto fx=readRoutes(routeProfile(configured),{}).afx;
            CHECK(fx.enabled && fx.dereverb && fx.rate==48000 && fx.strength==86 &&
                  fx.gpu==1 && fx.route==AfxSettings::Route::Both);
            using Mode=AfxSettings::Mode;
            CHECK(fresh.afx.mode==Mode::Standard);
            auto priorAfx=routeProfile(configured);
            priorAfx["afx"].erase("mode");
            configured.afx.mode=Mode::Strong;
            CHECK(readRoutes(priorAfx,configured).afx.mode==Mode::Standard);
            CHECK(readRoutes(routeProfile(configured),{}).afx.mixPercent(12)==100);
            configured.afx.mode=Mode::Soft;
            bool incompatible=false;
            try { validateAfx(configured.afx); } catch(const std::invalid_argument&) { incompatible=true; }
            CHECK(incompatible);
            configured.afx.route=AfxSettings::Route::Input;
            auto soft=readRoutes(routeProfile(configured),{}).afx;
            CHECK(soft.mode==Mode::Soft && soft.inputRate()==16000 && !soft.useDereverb());
            soft.mode=Mode::Standard;
            CHECK(soft.inputRate()==48000 && soft.useDereverb() && soft.mixPercent(86)==86);
            legacy.erase("afx");
            CHECK(!readRoutes(legacy,configured).afx.enabled);
            for(auto key:{"rate","strength","gpu","route","mode"}) {
                auto invalid=routeProfile(configured);
                invalid["afx"][key]=999;
                bool rejected=false;
                try { readRoutes(invalid,{}); } catch (const std::exception&) {rejected=true;}
                CHECK(rejected);
            }
            auto invalidFilters=legacy;
            invalidFilters["processing"]["highPassHz"]=1700;
            invalidFilters["processing"]["lowPassHz"]=1200;
            bool refused=false;
            try {readRoutes(invalidFilters,{});} catch(const std::exception&) {refused=true;}
            CHECK(refused);
            legacy.erase("processing");
            CHECK(!readRoutes(legacy,{}).processing.gate && readRoutes(legacy,fresh).processing.gate==.05f);
            legacy.erase("autoClear");
            legacy.erase("bufferLimitMs");
            CHECK(readRoutes(legacy,{}).autoClear && readRoutes(legacy,{}).bufferLimitMs==600);
            CHECK(!readRoutes(legacy,fresh).autoClear && readRoutes(legacy,fresh).bufferLimitMs==1200);
            for (auto invalid : nlohmann::json::array({299,3001,450.1,"600",nullptr})) {
                auto bad=legacy;
                bad["bufferLimitMs"]=invalid;
                try { readRoutes(bad,{}); }
                catch (const std::exception&) {continue;}
                throw std::runtime_error("Bad buffer limit accepted");
            }
            legacy["autoClear"]=1;
            bool rejected=false;
            try { readRoutes(legacy,{}); }
            catch (const std::exception&) {rejected=true;}
            CHECK(rejected);
            h.tuning={-1,0,75,0,0.5,"other"};
            CHECK(p.recall(d.port,h).tran==4 && p.recall(d.port,h).indexRatio==0);
            h.slot=10;
            auto t=p.recall(d.port,h);
            CHECK(t.tran==12 && t.indexRatio==0.4 && t.protect==0.2);
            CHECK(t.gpu==-1 && t.chunk==75 && t.f0Detector=="other");
            CHECK(p.recall(18888,h).tran==0);
            auto prior=catalog->models[0];
            catalog->models[0].descriptor.parameters={"detector"};
            auto restricted=p.recall(d.port,h);
            CHECK(restricted.tran==0 && restricted.indexRatio==0 && restricted.protect==0.5);
            catalog->models[0]=prior;
            catalog->models[0].name="changed";
            p.transferPreset(d.port,h,prior,&catalog->models[0]);
            CHECK(p.recall(d.port,h).tran==12);
            p.transferPreset(d.port,h,catalog->models[0],&prior);
            catalog->models[0]=prior;
            catalog->models[0].modelFile="replaced.pth";
            CHECK(p.recall(d.port,h).tran==0);
            auto beatrice=h;
            auto voices=std::make_shared<Catalog>();
            voices->models={{24,48000,"voice","","voice.zip"}};
            auto& model=voices->models.front();
            model.descriptor={"BeatriceV2","zip","2.0.0-rc.0","fp32",{"beatrice","beatrice-open"},{"pitch","speaker"}};
            model.speakers={"A","B"};
            beatrice.catalog=voices;
            beatrice.slot=24;
            beatrice.backend="beatrice";
            beatrice.tuning.speaker=1;
            p.remember(d.port,beatrice);
            beatrice.tuning.speaker=0;
            CHECK(p.recall(d.port,beatrice).speaker==1);
            beatrice.backend="beatrice-open";
            beatrice.tuning.chunk=60;
            auto experimental=p.recall(d.port,beatrice);
            CHECK(experimental.speaker==1 && experimental.chunk==60);
            auto onnxVoice=beatrice;
            onnxVoice.backend="hybrid";
            auto& plan=onnxVoice.inference;
            plan.beatrice=true;
            plan.policy="333";
            plan.cuda=true;
            plan.profiles={"ort","cuda-all","cuda-all-d","mix-g1a-g1a-g1a"};
            CHECK(plan.blocked("cpu",false)==Inference::Block::Missing);
            plan.profiles.push_back("cpu");
            plan.profiles.push_back("mix-v2a-v2a-v2a");
            plan.profiles.push_back("mix-v2a-v2a-v0a");
            plan.profiles.push_back("mix-v2h-v2h-v2h");
            CHECK(plan.blocked("mix-v2a-v2a-v2a",false)==Inference::Block::Missing);
            plan.openvinoDevices.emplace(2,"UHD");
            CHECK(plan.blocked("mix-v2a-v2a-v2a",false)==Inference::Block::None);
            CHECK(plan.blocked("mix-v2a-v2a-v2a",true)==Inference::Block::Shared);
            CHECK(plan.blocked("mix-v2a-v2a-v0a",false)==Inference::Block::Missing);
            CHECK(plan.blocked("mix-v2h-v2h-v2h",false)==Inference::Block::Missing);
            CHECK(plan.blocked("cpu",false)==Inference::Block::None);
            CHECK(plan.blocked("cpu",true)==Inference::Block::Shared);
            plan.policy="323";
            CHECK(plan.blocked("cpu",false)==Inference::Block::Policy);
            plan.policy="333";
            CHECK(plan.blocked("ort",false)==Inference::Block::None);
            CHECK(plan.blocked("cuda-all",false)==Inference::Block::None);
            CHECK(plan.blocked("mix-g1a-g1a-g1a",false)==Inference::Block::None);
            CHECK(plan.blocked("cuda-all-d",false)!=Inference::Block::None);
            CHECK(plan.blocked("ort",true)==Inference::Block::Shared);
            model.descriptor.backends.push_back("hybrid");
            CHECK(!model.supportsBackend("hybrid"));
            model.hybridBeatrice=true;
            CHECK(model.supportsBackend("hybrid"));
            onnxVoice.tuning.speaker=1;
            onnxVoice.tuning.chunk=30;
            p.remember(d.port,onnxVoice);
            onnxVoice.tuning.chunk=60;
            CHECK(p.recall(d.port,onnxVoice).chunk==30);
            model.beatriceBlockMs=160;
            CHECK(p.recall(d.port,onnxVoice).chunk==60);
            model.beatriceBlockMs=0;
            model.speakers.pop_back();
            CHECK(p.recall(d.port,beatrice).speaker==0);
            auto hybrid=h;
            hybrid.backend="hybrid";
            auto slots=std::make_shared<Catalog>();
            slots->models={{10,48000,"sample_voice","","sample_voice.onnx","sample_voice.index",true,true}};
            auto& onnx=slots->models.front();
            onnx.descriptor={"RVC","onnx","v2.0","fp32",{"hybrid"},{"pitch","speaker","index","index_scope","protect","rms_mix","volume_mode","rmvpe_threshold"}};
            onnx.indexFile="voice.index";
            onnx.speakers={"A","B"};
            hybrid.catalog=slots;
            hybrid.slot=10;
            hybrid.tuning.speaker=1;
            hybrid.tuning.rmsMixRate=0.35;
            hybrid.tuning.volumeMode="sqrt";
            hybrid.tuning.rmvpeThreshold=.15;
            hybrid.tuning.indexScope="recent";
            hybrid.hybridContext=true;
            hybrid.tuning.extraFrames=15360;
            hybrid.tuning.crossfadeFrames=1440;
            p.remember(d.port,hybrid);
            hybrid.tuning.speaker=0;
            hybrid.tuning.rmsMixRate=1;
            hybrid.tuning.volumeMode="rms";
            hybrid.tuning.rmvpeThreshold=.03;
            hybrid.tuning.indexScope="auto";
            hybrid.tuning.extraFrames=7680;
            hybrid.tuning.crossfadeFrames=2400;
            auto recalled=p.recall(d.port,hybrid);
            CHECK(recalled.speaker==1 && recalled.rmsMixRate==0.35);
            CHECK(recalled.volumeMode=="sqrt" && recalled.rmvpeThreshold==.15);
            CHECK(recalled.indexScope=="recent");
            CHECK(recalled.extraFrames==15360 && recalled.crossfadeFrames==1440);
            hybrid.hybridLongContext=true;
            hybrid.hybridWideWindows=true;
            hybrid.tuning.extraFrames=480000;
            hybrid.tuning.crossfadeFrames=4080;
            hybrid.tuning.chunk=375;
            p.remember(d.port,hybrid);
            hybrid.tuning.chunk=75;
            hybrid.tuning.extraFrames=7680;
            recalled=p.recall(d.port,hybrid);
            CHECK(recalled.extraFrames==480000 && recalled.chunk==375);
            hybrid.hybridWideWindows=false;
            CHECK(p.recall(d.port,hybrid).extraFrames==7680 && p.recall(d.port,hybrid).chunk==75);
            hybrid.hybridContext=false;
            CHECK(p.recall(d.port,hybrid).extraFrames==7680);
            onnx.descriptor.parameters={"pitch"};
            recalled=p.recall(d.port,hybrid);
            CHECK(recalled.speaker==0 && recalled.rmsMixRate==1);
            sharedPresets(p,true);
            sharedPresets(p,false);
            fresh.inGain=.5f;
            p.capture(d,fresh);
            for (int i=0;i<100 && p.status()==Preferences::Status::Pending;++i) Sleep(20);
            CHECK(p.status()==Preferences::Status::Saved);
            CHECK(fs::exists(dir/"backup/audio.json"));
            Options second;
            Preferences another(root);
            auto other=another.load(second);
            CHECK(!other.firstRun);
            CHECK(another.status()==Preferences::Status::ReadOnly && second.inGain==.5f);
            second.inGain=8;
            another.capture(other,second);
            another.close();
            CHECK(readRoutes(nlohmann::json::parse(std::ifstream(dir/"audio.json")),{}).inGain==.5f);
        }
        std::ofstream(dir/"audio.json")<<"{bad";
        {
            Preferences p(root);
            p.load(fresh);
            p.close();
            CHECK(p.status()==Preferences::Status::Recovered && fresh.inGain==10);
        }
        CHECK(readRoutes(nlohmann::json::parse(std::ifstream(dir/"audio.json")),{}).inGain==10);
        for(double invalid:{-0.01,10.000001,1000.0}) {
            auto bad=routeProfile(fresh);
            bad["gains"][1]=invalid;
            try { readRoutes(bad,{}); }
            catch (const std::runtime_error&) {continue;}
            throw std::runtime_error("Bad gain accepted");
        }
        std::ofstream(dir/"models.json")<<"bad";
        {
            Preferences p(root);
            p.load(fresh);
            p.close();
            CHECK(p.status()==Preferences::Status::Recovered);
        }
        std::ofstream(dir/"models.json")<<"bad";
        std::ofstream(dir/"backup/models.json")<<"bad backup";
        {
            Preferences p(root);
            p.load(fresh);
            p.close();
            CHECK(p.status()==Preferences::Status::Invalid);
            CHECK(fs::file_size(dir/"models.json")==3);
        }
        {
            Preferences p(dir/"client.json");
            p.load(fresh);
            p.close();
            CHECK(p.status()==Preferences::Status::WriteError || p.status()==Preferences::Status::Invalid);
        }
        // An old or unknown action should ask again, without losing unrelated settings.
        for (auto value:nlohmann::json::array({nullptr,"exit","ask","unknown",1})) {
            const auto path=dir/"client.json";
            auto data=nlohmann::json::parse(std::ifstream(path));
            if(value.is_null()) data.erase("closeAction");
            else data["closeAction"]=value;
            data["port"]=18777;
            std::ofstream(path)<<data;
            Preferences p(root);
            auto d=p.load(fresh);
            CHECK(d.port==18777 && d.closeAction==(value=="exit"?CloseAction::Exit:CloseAction::Ask));
            p.close();
        }
        for (auto value:nlohmann::json::array({nullptr,"light","dark","system","other",42})) {
            const auto path=dir/"client.json";
            auto data=nlohmann::json::parse(std::ifstream(path));
            if(value.is_null()) data.erase("theme");
            else data["theme"]=value;
            std::ofstream(path)<<data;
            Preferences p(root);
            auto d=p.load(fresh);
            CHECK(d.port==18777 && d.theme==(value=="light"?ThemeMode::Light:
                                           value=="dark"?ThemeMode::Dark:ThemeMode::System));
            d.theme=ThemeMode::Light;
            p.capture(d,fresh);
            p.close();
            CHECK(nlohmann::json::parse(std::ifstream(path)).at("theme")=="light");
        }
        CHECK(appDirectory()==fs::canonical(appDirectory()));
        fs::remove_all(root);
        std::cout<<"Portable settings passed\n";
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<"\n";
        return 1;
    }
}
