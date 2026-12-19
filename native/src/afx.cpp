#include "afx.hpp"
#include "afx_soft.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <stdexcept>

namespace vc {
namespace {
namespace fs = std::filesystem;
using Frame = std::array<float,480>;
fs::path sdkDir() {
    wchar_t path[32768];
    auto n = GetEnvironmentVariableW(L"NVAFX_SDK_DIR",path,32768);
    fs::path root;
    if (n && n<32768) root=path;
    else {
        n=GetEnvironmentVariableW(L"ProgramFiles",path,32768);
        if (!n || n>=32768) return {};
        root=fs::path(path)/L"NVIDIA Corporation"/L"NVIDIA Audio Effects SDK";
    }
    if (!root.is_absolute() || root.root_name().native().size()!=2) return {};
    for (auto dir : {root,root/L"bin",root/L"nv"/L"bin"}) {
        std::error_code ec;
        if (fs::is_regular_file(dir/L"NVAudioEffects.dll",ec)) return dir;
    }
    return {};
}
fs::path model(const AfxSettings& s) {
    return fs::path("models") / ((s.dereverb ? "dereverb_denoiser_" : "denoiser_")
        + std::string(s.rate==16000 ? "16k" : "48k")+".trtpkg");
}
struct Library {
    HMODULE dll{};
    Library()=default;
    Library(const Library&)=delete;
    ~Library(){ if (dll) FreeLibrary(dll); }
    template<class T> T symbol(const char* name) const {
        auto fn=dll ? GetProcAddress(dll,name) : nullptr;
        if (!fn) throw std::runtime_error("AFX library unavailable");
        return reinterpret_cast<T>(fn);
    }
};
struct Search {
    std::vector<DLL_DIRECTORY_COOKIE> paths;
    ~Search(){ for (auto p:paths) RemoveDllDirectory(p); }
    void add(const fs::path& dir) {
        if (auto p=AddDllDirectory(dir.c_str())) paths.push_back(p);
    }
};
void check(int status) {
    if (status) throw std::runtime_error("AFX operation failed ("+std::to_string(status)+")");
}
struct Driver : Library {
    void start() {
        dll=LoadLibraryExW(L"nvcuda.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        check(symbol<int(*)(unsigned)>("cuInit")(0));
    }
};
struct Gpu {
    Driver drv;
    void* ctx{};
    int id=-1;
    using Push=int(*)(void*);
    using Pop=int(*)(void**);
    using Release=int(*)(int);
    Push push{}; Pop pop{}; Release release{};
    void select(int index) {
        if (index<0) return;
        drv.start();
        check(drv.symbol<int(*)(int*,int)>("cuDeviceGet")(&id,index));
        push=drv.symbol<Push>("cuCtxPushCurrent_v2");
        pop=drv.symbol<Pop>("cuCtxPopCurrent_v2");
        release=drv.symbol<Release>("cuDevicePrimaryCtxRelease_v2");
        check(drv.symbol<int(*)(void**,int)>("cuDevicePrimaryCtxRetain")(&ctx,id));
    }
    ~Gpu(){ if (ctx) release(id); }
    struct Scope {
        Gpu& g;
        explicit Scope(Gpu& gpu):g(gpu){ if(g.ctx) check(g.push(g.ctx)); }
        ~Scope(){ void* prev; if(g.ctx) g.pop(&prev); }
    };
};
// Symmetric 61-tap Kaiser (beta 5), cutoff 8 kHz at 48 kHz. Each pass
// contributes 30 samples of group delay. Keep both histories across blocks.
struct Fir {
    std::array<float,61> history{};
    int head=0;
    float put(float sample) {
        static constexpr float w[]={0,-.00050757581f,-.000717161508f,0,.00127583093f,.00163632575f,
            0,-.00255169021f,-.00312116591f,0,.0045264227f,.00538274708f,0,-.00746728859f,
            -.00872911314f,0,.0118076365f,.0136906703f,0,-.0183984884f,-.0213858296f,0,
            .0293410384f,.0348413388f,0,-.0518280919f,-.0662632388f,0,.136552215f,.275147723f,.333535391f};
        history[head]=sample;
        head=(head+1)%61;
        float sum=history[(head+30)%61]*w[30];
        for(int i=1;i<30;++i) sum+=w[i]*(history[(head+i)%61]+history[(head+60-i)%61]);
        return sum;
    }
};
}
void validateAfx(const AfxSettings& s) {
    if ((s.rate!=16000 && s.rate!=48000) || s.strength<1 || s.strength>100 ||
        s.gpu < -1 || s.gpu>63 || int(s.route)<0 || int(s.route)>2 ||
        int(s.mode)<0 || int(s.mode)>2 ||
        (s.mode==AfxSettings::Mode::Soft && s.route!=AfxSettings::Route::Input))
        throw std::invalid_argument("Invalid AFX setting");
}
bool afxInstalled(const AfxSettings& options) {
    auto s=options;
    s.rate=options.inputRate();
    s.dereverb=options.useDereverb();
    const auto dir=sdkDir();
    std::error_code ec;
    return !dir.empty() && (s.route==AfxSettings::Route::Output || fs::is_regular_file(dir/model(s),ec))
        && (s.route==AfxSettings::Route::Input || fs::is_regular_file(dir/"models/denoiser_48k.trtpkg",ec));
}
std::vector<AfxDevice> afxDevices() {
    std::vector<AfxDevice> list;
    try {
        Driver d;
        d.start();
        int count=0;
        check(d.symbol<int(*)(int*)>("cuDeviceGetCount")(&count));
        auto attribute=d.symbol<int(*)(int*,int,int)>("cuDeviceGetAttribute");
        constexpr int capabilityMajor=75, capabilityMinor=76;
        for(int i=0;i<count && i<64;++i) {
            char name[256]{};
            int dev;
            check(d.symbol<int(*)(int*,int)>("cuDeviceGet")(&dev,i));
            check(d.symbol<int(*)(char*,int,int)>("cuDeviceGetName")(name,sizeof name,dev));
            AfxDevice card{name};
            if(attribute(&card.major,capabilityMajor,dev) || attribute(&card.minor,capabilityMinor,dev))
                card.major=card.minor=0;
            list.push_back(card);
        }
    } catch(const std::exception&) { list.clear(); }
    return list;
}

std::wstring afxInstaller(const std::vector<AfxDevice>& devices,int gpu) {
    // x64 redistributables listed on NVIDIA's Broadcast SDK resources page.
    // Do not guess which device the SDK will select on mixed-GPU systems.
    if(gpu == -1 && devices.size()==1) gpu=0;
    if(gpu<0 || size_t(gpu)>=devices.size()) return {};
    const auto& d=devices[gpu];
    if(d.name.find("RTX")==std::string::npos) return {};
    const wchar_t* suffix=nullptr;
    if(d.major==12 && d.minor==0 && d.name.find("GeForce RTX 50")!=std::string::npos)
        suffix=L"Blackwell.exe";
    else if(d.major==8 && d.minor==9) suffix=L"Ada.exe";
    else if(d.major==8 && d.minor==6) suffix=L"Ampere.exe";
    else if(d.major==7 && d.minor==5) suffix=L"Turing.exe";
    else return {};
    return std::wstring(L"https://international.download.nvidia.com/Windows/broadcast/sdk/AFX/"
                        L"2025-01-21_NVIDIA_AFX_SDK_Win_v1.6.1.2-GA_")+suffix;
}
struct AfxProcessor::State {
    Search search;
    Gpu gpu;
    Library lib;
    void* handle{};
    int (*destroy)(void*){};
    int (*run)(void*,const float**,float**,unsigned,unsigned){};
    unsigned length=0, delay=0, pos=0, cursor=0;
    bool buffered=false;
    Fir down,up;
    Frame input{}, output{}, in{}, out{};
    std::array<float,3360> dry{};
    AfxSettings settings;
    std::unique_ptr<SoftVoiceFilter> soft;
    float mix=0;
    ~State() {
        if(handle) {
            const bool pushed=gpu.ctx && !gpu.push(gpu.ctx);
            destroy(handle);
            void* prev;
            if(pushed) gpu.pop(&prev);
        }
    }
    void load(AfxSettings s) {
        validateAfx(s);
        settings=s;
        s.rate=s.inputRate();
        s.dereverb=s.useDereverb();
        if(s.mode==AfxSettings::Mode::Soft) soft=std::make_unique<SoftVoiceFilter>();
        const auto dir=sdkDir();
        if(dir.empty() || !fs::is_regular_file(dir/model(s))) throw std::runtime_error("AFX missing");
        search.add(dir);
        for(auto sub:{"cuda","nvtrt","openssl"}) search.add(dir/"external"/sub/"bin");
        gpu.select(s.gpu);
        Gpu::Scope bind(gpu);
        lib.dll=LoadLibraryExW((dir/"NVAudioEffects.dll").c_str(),nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_USER_DIRS|LOAD_LIBRARY_SEARCH_SYSTEM32);
        destroy=lib.symbol<decltype(destroy)>("NvAFX_DestroyEffect");
        run=lib.symbol<decltype(run)>("NvAFX_Run");
        auto set=lib.symbol<int(*)(void*,const char*,unsigned)>("NvAFX_SetU32");
        auto get=lib.symbol<int(*)(void*,const char*,unsigned*)>("NvAFX_GetU32");
        check(lib.symbol<int(*)(const char*,void**)>("NvAFX_CreateEffect")(
            s.dereverb?"dereverb_denoiser":"denoiser",&handle));
        if(gpu.ctx) check(set(handle,"user_cuda_context",1));
        check(set(handle,"input_sample_rate",s.rate));
        check(lib.symbol<int(*)(void*,const char*,const char*)>("NvAFX_SetString")(
            handle,"model_path",(dir/model(s)).u8string().c_str()));
        check(lib.symbol<int(*)(void*,const char*,float)>("NvAFX_SetFloat")(handle,"intensity_ratio",1.f));
        check(lib.symbol<int(*)(void*)>("NvAFX_Load")(handle));
        length=s.rate/100;
        for(auto k:{"num_input_samples_per_frame","num_output_samples_per_frame","num_input_channels","num_output_channels"}) {
            unsigned n=0;
            check(get(handle,k,&n));
            if(n!=(std::string(k).find("channels")==std::string::npos?length:1u))
                throw std::runtime_error("AFX incompatible frame format");
        }
        delay=length==160?SoftVoiceFilter::delaySamples:3360;
        mix=s.mixPercent(s.strength)*.01f;
    }
    void frame(float target) {
        if(length==160) {
            for(int i=0;i<480;++i) {
                float v=down.put(input[i]);
                if(i%3==0) in[i/3]=v;
            }
        } else in=input;
        const float* src=in.data();
        float* dst=out.data();
        check(run(handle,&src,&dst,length,1));
        for(int i=0;i<480;++i) {
            const float wet=length==160 ? up.put(i%3==0?out[i/3]*3:0) : out[i];
            const float amount=mix+(target-mix)*((i+1)/480.f);
            const float v=dry[cursor]*(1-amount)+wet*amount;
            if(!std::isfinite(v)) throw std::runtime_error("AFX invalid audio");
            output[i]=std::clamp(v,-1.f,1.f);
            dry[cursor]=input[i];
            cursor=(cursor+1)%delay;
        }
        if(soft) soft->process(input,output);
        mix=target;
    }
};
AfxProcessor::AfxProcessor(const AfxSettings& s):state_(std::make_unique<State>()) {
    state_->load(s);
    // First Run can compile kernels for several seconds. Complete that work
    // on silence before session acquisition and before opening capture.
    flush();
}
AfxProcessor::~AfxProcessor()=default;
double AfxProcessor::delayMs() const {return state_->delay/48.0+(state_->buffered?10:0);}
void AfxProcessor::flush() {
    auto& s=*state_;
    Gpu::Scope bind(s.gpu);
    // Drain delayed audio while muted. Repeated SDK Reset calls can leave
    // an extra frame queued on Windows. Never publish these drain frames.
    s.input.fill(0);
    for(int i=0;i<16;++i) s.frame(s.mix);
    s.down={}; s.up={}; s.dry.fill(0); s.output.fill(0);
    s.cursor=s.pos=0;
    if(s.soft) s.soft->reset();
    s.buffered=false;
}
void AfxProcessor::process(float* samples,std::size_t count,int strength) {
    auto& s=*state_;
    Gpu::Scope bind(s.gpu);
    const float target=std::clamp(s.settings.mixPercent(strength),1,100)*.01f;
    // A non-integral 10 ms block needs one staging frame. Never pad between blocks.
    if(count%480) s.buffered=true;
    if(!s.buffered) {
        for(size_t i=0;i<count;i+=480) {
            std::copy_n(samples+i,480,s.input.begin());
            s.frame(target);
            std::copy(s.output.begin(),s.output.end(),samples+i);
        }
    } else {
        for(size_t i=0;i<count;++i) {
            s.input[s.pos]=samples[i];
            samples[i]=s.output[s.pos];
            if(++s.pos==480) { s.frame(target); s.pos=0; }
        }
    }
}
} // namespace vc
