// No shell launch, including in the explicit online integration test.
#include "afx_download.hpp"
#include <windows.h>
#include <objbase.h>
#include <iostream>
#include <stdexcept>

namespace vc {
struct AfxDownloadTest {
    static inline int opened=0;
    static bool mock(const std::filesystem::path& file) {
        if(file.extension()!=L".exe") throw std::runtime_error("unexpected extension");
        ++opened;
        return true;
    }
    static void check(bool v) {
        if(!v) throw std::runtime_error("AFX download invariant failed");
    }
    static void run(int argc,wchar_t** argv) {
        AfxDownload test;
        test.stage_=AfxStage::Verifying;
        try { test.verifyAndOpen(argv[0],mock); check(false); }
        catch(AfxStage s) { check(s==AfxStage::Untrusted && !opened); }
        test.cancel();
        check(test.stage()==AfxStage::Cancelling);
        try { test.run({"Unknown",0,0},{},mock,[]{}); check(false); }
        catch(AfxStage s) { check(s==AfxStage::NetworkError && !opened); }
        if(argc>=2) {
            try { test.verifyAndOpen(argv[1],mock); check(false); }
            catch(AfxStage s) { check(s==AfxStage::Cancelled && !opened); }
            test.stage_=AfxStage::Verifying;
            test.verifyAndOpen(argv[1],mock);
            check(opened==1 && test.stage()==AfxStage::Opened);
            std::cout<<"Signature and cancellation OK"<<std::endl;
        }
        if(argc>=3) {
            test.stage_=AfxStage::Downloading;
            test.run({"NVIDIA GeForce RTX 5090",12,0},argv[2],mock,[]{});
            check(opened==2 && test.stage()==AfxStage::Opened && test.percent()==100);
            std::cout<<"Verified download and mock handoff OK"<<std::endl;
        }
    }
};
}
int wmain(int argc,wchar_t** argv) try {
    if(FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED))) return 1;
    vc::AfxDownloadTest::run(argc,argv);
    CoUninitialize();
    return 0;
} catch(vc::AfxStage stage) {
    std::cerr<<"Stage error "<<int(stage)<<" win32 "<<GetLastError()<<'\n';
    return 1;
} catch(const std::exception& ex) {
    std::cerr<<ex.what()<<'\n';
    return 1;
}
