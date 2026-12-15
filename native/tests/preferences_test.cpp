#include "preferences.hpp"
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

int main() {
    const auto root=fs::temp_directory_path()/("vc-test-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    try {
        CHECK(fs::create_directory(root));
        const auto dir=root/"config";
        Options o;
        for (const char* id:{"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g","mix-g1e-c-g0d","mix-o-g15f-g10d",""}) {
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
            CHECK(d.port==18888 && d.closeAction==CloseAction::Ask && d.theme==ThemeMode::System);
            d.theme=ThemeMode::Dark;
            d.hybridProfile="cuda-f0";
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
            CHECK(d.closeAction==CloseAction::Tray && d.theme==ThemeMode::Dark);
            CHECK(d.hybridProfile=="cuda-f0");
            CHECK(d.port==19489 && d.bounds.x==-100 && d.page==1 && d.bounds.height==650);
            CHECK(fresh.source.empty() && fresh.input==o.input && fresh.dry && fresh.monitorGain==10 && fresh.inGain==10);
            CHECK(fresh.output==o.output && fresh.monitor==o.monitor);
            CHECK(!fresh.autoClear && fresh.bufferLimitMs==1200);
            CHECK(d.language==2 && fresh.processing.denoise && fresh.processing.gate==.05f &&
                  fresh.processing.highPassHz==100 && fresh.processing.lowPassHz==10000);
            auto legacy=routeProfile(fresh);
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
            model.speakers.pop_back();
            CHECK(p.recall(d.port,beatrice).speaker==0);
            auto hybrid=h;
            hybrid.backend="hybrid";
            auto slots=std::make_shared<Catalog>();
            slots->models={{10,48000,"sample_voice","","sample_voice.onnx","sample_voice.index",true,true}};
            auto& onnx=slots->models.front();
            onnx.descriptor={"RVC","onnx","v2.0","fp32",{"hybrid"},{"pitch","speaker","index","protect","rms_mix"}};
            onnx.speakers={"A","B"};
            hybrid.catalog=slots;
            hybrid.slot=10;
            hybrid.tuning.speaker=1;
            hybrid.tuning.rmsMixRate=0.35;
            p.remember(d.port,hybrid);
            hybrid.tuning.speaker=0;
            hybrid.tuning.rmsMixRate=1;
            auto recalled=p.recall(d.port,hybrid);
            CHECK(recalled.speaker==1 && recalled.rmsMixRate==0.35);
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
