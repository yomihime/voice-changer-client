#include "cover.hpp"
#include <windows.h>
#include <winhttp.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <memory>
#include <vector>

namespace vc {
namespace {
using Microsoft::WRL::ComPtr;
using Internet = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
using Pixels = std::vector<std::uint8_t>;

std::wstring resource(const ModelSlot& model) {
    const auto& name=model.iconFile;
    if (model.slot<0 || model.slot>=500 || name.empty() || name.size()>255 ||
        name.find_first_of("/\\:")!=std::string::npos || name.front()=='.') return {};
    std::wstring path=L"/model_dir/"+std::to_wstring(model.slot)+L"/";
    constexpr auto hex=L"0123456789ABCDEF";
    for (unsigned char c : name) {
        if (c<32 || c==127) return {};
        if ((c>='a'&&c<='z') || (c>='A'&&c<='Z') || (c>='0'&&c<='9') ||
            c=='-' || c=='_' || c=='.') path+=c;
        else { path+=L'%'; path+=hex[c>>4]; path+=hex[c&15]; }
    }
    return path;
}

// Only allow a bounded GET on the selected Host. Never follow a path or
// external image URL supplied by a model. Cover failure is non-fatal.
Pixels fetch(unsigned short port,const std::wstring& path,const LanTarget& target) {
    std::wstring address=L"127.0.0.1",header;
    if (target.remote()) {
        LanTarget::parse(target.address+":"+std::to_string(port)+" "+target.token,port);
        address.assign(target.address.begin(),target.address.end());
        header=L"Authorization: Bearer "+std::wstring(target.token.begin(),target.token.end())+L"\r\n";
    }
    Internet session(WinHttpOpen(L"VCNative/1",WINHTTP_ACCESS_TYPE_NO_PROXY,nullptr,nullptr,0),WinHttpCloseHandle);
    if (!session || !WinHttpSetTimeouts(session.get(),500,500,800,1000)) return {};
    Internet server(WinHttpConnect(session.get(),address.c_str(),port,0),WinHttpCloseHandle);
    if (!server) return {};
    Internet get(WinHttpOpenRequest(server.get(),L"GET",path.c_str(),nullptr,nullptr,nullptr,
                                    WINHTTP_FLAG_ESCAPE_DISABLE|(target.remote()?WINHTTP_FLAG_SECURE:0)),WinHttpCloseHandle);
    DWORD flags=WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_AUTHENTICATION|WINHTTP_DISABLE_COOKIES;
    DWORD status=0,size=sizeof status;
    if (!get || !WinHttpSetOption(get.get(),WINHTTP_OPTION_DISABLE_FEATURE,&flags,sizeof flags)
        || !WinHttpSendRequest(get.get(),header.c_str(),static_cast<DWORD>(header.size()),nullptr,0,0,0)
        || !WinHttpReceiveResponse(get.get(),nullptr)
        || !WinHttpQueryHeaders(get.get(),WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
                               nullptr,&status,&size,nullptr) || status!=200) return {};
    Pixels data;
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while (std::chrono::steady_clock::now()<deadline) {
        std::uint8_t bytes[16384];
        DWORD n=0;
        if (!WinHttpReadData(get.get(),bytes,sizeof bytes,&n) || data.size()+n>4*1024*1024) break;
        if (!n) return data;
        data.insert(data.end(),bytes,bytes+n);
    }
    return {};
}

Artwork decode(BYTE* bytes,DWORD length,UINT limit) {
    if (!bytes || !length) return {};
    const auto init=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    if (FAILED(init) && init!=RPC_E_CHANGED_MODE) return {};
    struct Cleanup { bool owns; ~Cleanup(){if(owns) CoUninitialize();} } cleanup{SUCCEEDED(init)};
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> data;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> rgba;
    UINT w=0,h=0;
    GUID type{};
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)))
        || FAILED(factory->CreateStream(&data))
        || FAILED(data->InitializeFromMemory(bytes,length))
        || FAILED(factory->CreateDecoderFromStream(data.Get(),nullptr,WICDecodeMetadataCacheOnDemand,&decoder))
        || FAILED(decoder->GetContainerFormat(&type))
        || (type!=GUID_ContainerFormatPng && type!=GUID_ContainerFormatJpeg && type!=GUID_ContainerFormatBmp)
        || FAILED(decoder->GetFrame(0,&frame)) || FAILED(frame->GetSize(&w,&h))
        || !w || !h || w>4096 || h>4096 || w*h>8388608) return {};
    const auto longest=std::max(w,h);
    w=std::max(1u,w*limit/longest);
    h=std::max(1u,h*limit/longest);
    auto pixels=std::make_shared<Pixels>(4*w*h);
    if (FAILED(factory->CreateBitmapScaler(&scaler))
        || FAILED(scaler->Initialize(frame.Get(),w,h,WICBitmapInterpolationModeLinear))
        || FAILED(factory->CreateFormatConverter(&rgba))
        || FAILED(rgba->Initialize(scaler.Get(),GUID_WICPixelFormat32bppRGBA,WICBitmapDitherTypeNone,
                                   nullptr,0,WICBitmapPaletteTypeCustom))
        || FAILED(rgba->CopyPixels(nullptr,4*w,4*w*h,pixels->data()))) return {};
    core::render::ImageFrame result{pixels,w,h,4*w};
    result.sequence=1;
    return std::make_shared<const core::render::ImageFrame>(std::move(result));
}
}

std::shared_ptr<core::render::ImageStream> stream(const Artwork& image) {
    if (!image) return {};
    auto binding=std::make_shared<core::render::ImageStream>(1);
    return binding->submit(*image)?binding:nullptr;
}

Artwork cover(unsigned short port,const ModelSlot& model,const LanTarget& target,bool hybrid) {
    if (model.slot<0 || model.slot>=500 || (target.remote() && !hybrid)) return {};
    auto path=hybrid?L"/api/v1/cover/"+std::to_wstring(model.slot):resource(model);
    if (path.empty()) return {};
    auto bytes=fetch(port,path,target);
    return decode(bytes.data(),static_cast<DWORD>(bytes.size()),192);
}

Artwork brandArtwork() {
    const auto exe=GetModuleHandleW(nullptr);
    const auto resource=FindResourceW(exe,MAKEINTRESOURCEW(101),RT_RCDATA);
    if (!resource) return {};
    const auto raw=LoadResource(exe,resource);
    if (!raw) return {};
    // WIC reads the embedded PNG synchronously.
    return decode(static_cast<BYTE*>(LockResource(raw)),SizeofResource(exe,resource),128);
}

std::shared_ptr<core::render::ImageStream> brand() {
    return stream(brandArtwork());
}
}
