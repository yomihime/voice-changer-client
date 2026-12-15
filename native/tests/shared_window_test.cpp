// Two processes share the installation and recording directory. No device I/O.
#include "desktop.hpp"
#include "preferences.hpp"
#include "recorder.hpp"
#include <iostream>

namespace fs=std::filesystem;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

void exercise(const fs::path& dir,bool secondary) {
    desktop::App app(true,dir);
    desktop::Instance window;
    CHECK(window.enter(app,true)==desktop::Start::Run);
    vc::Options options;
    vc::Preferences prefs(dir);
    auto settings=prefs.load(options);
    CHECK((prefs.status()==vc::Preferences::Status::ReadOnly)==secondary);
    settings.port=secondary?12346:12345;
    options.inGain=secondary?2.f:.5f;
    prefs.capture(settings,options);
    vc::Recorder recorder;
    recorder.start(dir/"recordings");
    CHECK(recorder.active());
    const float sample=secondary?-.5f:.5f;
    recorder.push(&sample,1);
    if (!secondary) {
        auto exe=desktop::imageDirectory()/L"shared_window_test.exe";
        auto line=L"\""+exe.native()+L"\" --secondary \""+dir.native()+L"\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        CHECK(CreateProcessW(exe.c_str(),line.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
                             nullptr,nullptr,&si,&pi));
        CloseHandle(pi.hThread);
        DWORD code=1;
        CHECK(WaitForSingleObject(pi.hProcess,10000)==WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess,&code));
        CloseHandle(pi.hProcess);
        CHECK(!code);
        // Ordinary launches must still find the running shared client.
        HWND hidden=CreateWindowW(L"STATIC",L"fixture",0,0,0,100,100,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        CHECK(hidden && !IsWindowVisible(hidden));
        window.attach(hidden);
        CHECK(desktop::Instance{}.enter(app)==desktop::Start::Focused);
        DestroyWindow(hidden);
    }
    recorder.stop();
    CHECK(recorder.error().empty() && recorder.frames()==1);
    std::ifstream file(recorder.lastFile(),std::ios::binary);
    std::int16_t value=0;
    file.seekg(44);
    CHECK(file.read(reinterpret_cast<char*>(&value),2) && value==sample*32768);
}

int wmain(int argc,wchar_t** argv) try {
    if (argc==3 && std::wstring(argv[1])==L"--secondary") {
        exercise(argv[2],true);
        return 0;
    }
    auto dir=fs::temp_directory_path()/("vc-window-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    CHECK(fs::create_directory(dir));
    CHECK(fs::create_directory(dir/".desktop"));
    exercise(dir,false);
    auto update=CreateFileW((dir/".desktop/app.lock").c_str(),GENERIC_WRITE,0,nullptr,
                            OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    CHECK(update!=INVALID_HANDLE_VALUE);
    CHECK(desktop::Instance{}.enter(desktop::App(true,dir),true)==desktop::Start::Updating);
    CloseHandle(update);
    vc::Options readback;
    CHECK(vc::Preferences(dir).load(readback).port==12345 && readback.inGain==.5f);
    CHECK(std::distance(fs::directory_iterator(dir/"recordings"),fs::directory_iterator{})==2);
    fs::remove_all(dir);
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
