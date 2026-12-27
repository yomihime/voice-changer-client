#pragma once
#include "session.hpp"
#include "close_action.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace vc {

struct WindowBounds {
    int x=0, y=0, width=0, height=0;
    bool operator==(const WindowBounds& b) const {
        return x==b.x && y==b.y && width==b.width && height==b.height;
    }
};

enum class ThemeMode { System, Light, Dark };

struct DesktopSettings {
    unsigned short port=18888;
    int page=0;
    WindowBounds bounds;
    int language=3; // 0 zh-CN, 1 ja, 2 en, 3 follow system
    CloseAction closeAction=CloseAction::Ask;
    ThemeMode theme=ThemeMode::System;
    std::string hybridProfile;
    int accent=0;
    std::string beatriceProfile;
    std::string hybridRuntime="auto";
    std::string hybridWeights; // Local selection, independent of quality tiers.
    bool firstRun=false; // Derived at load time. Never written to client.json.
};

nlohmann::json routeProfile(const Options&);
Options readRoutes(const nlohmann::json&,Options);
std::filesystem::path appDirectory();

// The UI owns the current settings. A background writer coalesces edits and
// persists only changed sections. No I/O from the audio or rendering callbacks.
class Preferences {
public:
    enum class Status { Saved, Pending, Recovered, Invalid, WriteError, ReadOnly };
    explicit Preferences(std::filesystem::path root,std::function<void()> notify={});
    ~Preferences();
    DesktopSettings load(Options&);
    void capture(const DesktopSettings&,const Options&);
    void remember(unsigned short port,const ServerInfo&);
    void transferPreset(unsigned short,const ServerInfo&,const ModelSlot&,const ModelSlot*);
    Tuning recall(unsigned short port,const ServerInfo&) const;
    ServerInfo restore(unsigned short port,BackendClient&,const ServerInfo&) const;
    Status status() const;
    void close();
private:
    using Json=nlohmann::json;
    std::filesystem::path root_;
    std::function<void()> notify_;
    std::array<Json,3> data_;
    unsigned dirty_=0, invalid_=0, failures_=0, recovered_=0;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread writer_;
    void* directoryLock_=nullptr;
    bool anotherWriter_=false;
    bool closing_=false, saving_=false;
    unsigned revision_=0;
    void changed(unsigned mask);
    void writeLoop();
};
}
