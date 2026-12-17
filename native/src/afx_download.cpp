#include "afx_download.hpp"
#include <windows.h>
#include <winhttp.h>
#include <wintrust.h>
#include <softpub.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <array>
#include <memory>

namespace vc {
namespace {
namespace fs=std::filesystem;
using Stage=AfxStage;
using File=std::unique_ptr<void,decltype(&CloseHandle)>;
using Http=std::unique_ptr<void,decltype(&WinHttpCloseHandle)>;
struct Apartment {
    HRESULT status=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    ~Apartment(){ if(SUCCEEDED(status)) CoUninitialize(); }
};
fs::path downloads() {
    PWSTR raw=nullptr;
    if(FAILED(SHGetKnownFolderPath(FOLDERID_Downloads,KF_FLAG_CREATE,nullptr,&raw)))
        throw Stage::StorageError;
    std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> owner(raw,CoTaskMemFree);
    return fs::path(raw);
}

// Use a fresh folder so that no old installer or sibling DLL can be picked up.
struct Package {
    fs::path dir,partial,exe;
    bool keep=false;
    Package(const fs::path& root,const std::wstring& name) {
        for(int n=0;n<100;++n) {
            auto folder=L"NVIDIA AFX"+(n?L" ("+std::to_wstring(n)+L")":std::wstring{});
            dir=root/folder;
            exe=dir/name;
            partial=exe.wstring()+L".part";
            if(CreateDirectoryW(dir.c_str(),nullptr)) return;
            if(GetLastError()!=ERROR_ALREADY_EXISTS) break;
        }
        throw Stage::StorageError;
    }
    ~Package(){
        if(!keep) {
            DeleteFileW(partial.c_str());
            DeleteFileW(exe.c_str());
            RemoveDirectoryW(dir.c_str());
        }
    }
};

bool trustedPublisher(const fs::path& path,HANDLE file) {
    WINTRUST_FILE_INFO input{};
    input.cbStruct=sizeof input;
    input.pcwszFilePath=path.c_str();
    input.hFile=file;
    WINTRUST_DATA trust{};
    trust.cbStruct=sizeof trust;
    trust.dwUIChoice=WTD_UI_NONE;
    trust.dwUnionChoice=WTD_CHOICE_FILE;
    trust.pFile=&input;
    trust.dwStateAction=WTD_STATEACTION_VERIFY;
    trust.dwProvFlags=WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT;
    GUID policy=WINTRUST_ACTION_GENERIC_VERIFY_V2;
    bool ok=false;
    if(WinVerifyTrust(nullptr,&policy,&trust)==ERROR_SUCCESS) {
        // Inspect the signer of this verified chain, not a certificate merely
        // embedded in the executable or the timestamp authority.
        auto* data=WTHelperProvDataFromStateData(trust.hWVTStateData);
        auto* signer=data?WTHelperGetProvSignerFromChain(data,0,FALSE,0):nullptr;
        auto* leaf=signer?WTHelperGetProvCertFromChain(signer,0):nullptr;
        if(leaf && leaf->pCert) {
            wchar_t org[128]{};
            char oid[]=szOID_ORGANIZATION_NAME;
            const auto count=CertGetNameStringW(leaf->pCert,CERT_NAME_ATTR_TYPE,0,oid,org,128);
            ok=count==std::size(L"NVIDIA Corporation") && _wcsicmp(org,L"NVIDIA Corporation")==0;
        }
    }
    trust.dwStateAction=WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr,&policy,&trust);
    return ok;
}

bool openSetup(const fs::path& path) {
    SHELLEXECUTEINFOW shell{};
    shell.cbSize=sizeof shell;
    shell.fMask=SEE_MASK_NOASYNC;
    shell.lpVerb=L"open";
    shell.lpFile=path.c_str();
    const auto cwd=path.parent_path();
    shell.lpDirectory=cwd.c_str();
    shell.nShow=SW_SHOWNORMAL;
    return ShellExecuteExW(&shell)!=FALSE;
}
}

void AfxDownload::verifyAndOpen(const fs::path& path,Launch launch) {
    // Deny writes and replacement from trust validation through shell handoff.
    HANDLE raw=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(raw==INVALID_HANDLE_VALUE) throw Stage::StorageError;
    File lock(raw,CloseHandle);
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(raw,&info) || (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) ||
       !trustedPublisher(path,raw)) throw Stage::Untrusted;
    Stage expected=Stage::Verifying;
    if(!stage_.compare_exchange_strong(expected,Stage::Opening)) throw Stage::Cancelled;
    stage_=launch(path)?Stage::Opened:Stage::OpenError;
}

void AfxDownload::run(const AfxDevice& device,const fs::path& root,Launch launch,void (*notify)()) {
    const auto url=afxInstaller({device},0);
    constexpr wchar_t host[]=L"international.download.nvidia.com";
    const std::wstring prefix=std::wstring(L"https://")+host;
    if(url.find(prefix+L"/Windows/broadcast/sdk/AFX/")!=0) throw Stage::NetworkError;
    Http session(WinHttpOpen(L"VoiceChangerClient/1",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        nullptr,nullptr,0),WinHttpCloseHandle);
    if(!session || !WinHttpSetTimeouts(session.get(),8000,10000,10000,15000)) throw Stage::NetworkError;
    Http connection(WinHttpConnect(session.get(),host,INTERNET_DEFAULT_HTTPS_PORT,0),WinHttpCloseHandle);
    if(!connection) throw Stage::NetworkError;
    Http request(WinHttpOpenRequest(connection.get(),L"GET",url.c_str()+prefix.size(),
        nullptr,nullptr,nullptr,WINHTTP_FLAG_SECURE),WinHttpCloseHandle);
    DWORD policy=WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if(!request || !WinHttpSetOption(request.get(),WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof policy) ||
       !WinHttpSendRequest(request.get(),nullptr,0,nullptr,0,0,0) ||
       !WinHttpReceiveResponse(request.get(),nullptr)) throw Stage::NetworkError;
    auto header=[&](DWORD id){
        DWORD result=0,size=sizeof result;
        if(!WinHttpQueryHeaders(request.get(),id|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&result,&size,nullptr))
            throw Stage::NetworkError;
        return result;
    };
    if(header(WINHTTP_QUERY_STATUS_CODE)!=200) throw Stage::NetworkError;
    const auto total=header(WINHTTP_QUERY_CONTENT_LENGTH);
    if(!total || total>1024u*1024*1024) throw Stage::NetworkError;
    Package pkg(root,url.substr(url.rfind(L'/')+1));
    HANDLE raw=CreateFileW(pkg.partial.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(raw==INVALID_HANDLE_VALUE) throw Stage::StorageError;
    File file(raw,CloseHandle);
    std::array<char,65536> buffer;
    DWORD received=0;
    for(;;) {
        if(stage_==Stage::Cancelling) throw Stage::Cancelled;
        DWORD n=0,written=0;
        if(!WinHttpReadData(request.get(),buffer.data(),DWORD(buffer.size()),&n) || n>total-received)
            throw Stage::NetworkError;
        if(!n) break;
        if(!WriteFile(raw,buffer.data(),n,&written,nullptr) || n!=written) throw Stage::StorageError;
        received+=n;
        const int pct=int(100ULL*received/total);
        if(percent_.exchange(pct)!=pct) notify();
    }
    if(received!=total) throw Stage::NetworkError;
    file.reset();
    Stage expected=Stage::Downloading;
    if(!stage_.compare_exchange_strong(expected,Stage::Verifying)) throw Stage::Cancelled;
    notify();
    if(!MoveFileW(pkg.partial.c_str(),pkg.exe.c_str())) throw Stage::StorageError;
    Microsoft::WRL::ComPtr<IAttachmentExecute> attachment;
    if(FAILED(CoCreateInstance(CLSID_AttachmentServices,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&attachment))) ||
       FAILED(attachment->SetLocalPath(pkg.exe.c_str())) || FAILED(attachment->SetSource(url.c_str())) ||
       FAILED(attachment->Save())) throw Stage::Untrusted;
    verifyAndOpen(pkg.exe,launch);
    pkg.keep=true;
}

void AfxDownload::start(AfxDevice device,void (*notify)()) {
    auto state=stage();
    if(state==Stage::Downloading || state==Stage::Verifying || state==Stage::Opening || state==Stage::Cancelling) return;
    if(thread_.joinable()) thread_.join();
    percent_=0;
    stage_=Stage::Downloading;
    try {
        thread_=std::thread([this,device,notify]{
            try {
                Apartment com;
                if(FAILED(com.status)) throw Stage::StorageError;
                run(device,downloads(),openSetup,notify);
            } catch(Stage error) {
                stage_=stage()==Stage::Cancelling?Stage::Cancelled:error;
            } catch(...) { stage_=Stage::StorageError; }
            notify();
        });
    } catch(...) { stage_=Stage::StorageError; }
}
void AfxDownload::cancel() {
    auto s=stage();
    while((s==Stage::Downloading || s==Stage::Verifying) &&
          !stage_.compare_exchange_weak(s,Stage::Cancelling)) {}
}
void AfxDownload::shutdown() {
    cancel();
    if(thread_.joinable()) thread_.join();
}
} // namespace vc
