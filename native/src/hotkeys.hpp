#pragma once
#include <windows.h>
#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vc {
enum class HotAction { ToggleLive, Previous, Next, PitchDown, PitchUp, Bypass, Record, Reset };

// Create, consume and destroy on the thread that pumps the desktop's messages.
class Hotkeys {
public:
    explicit Hotkeys(std::filesystem::path configDir);
    ~Hotkeys();
    Hotkeys(const Hotkeys&)=delete;
    Hotkeys& operator=(const Hotkeys&)=delete;

    // Called even when the GUI skips frame updates (minimized or in the tray).
    void onReady(std::function<void()> callback);
    std::optional<HotAction> poll();
    using Bindings=std::array<UINT,static_cast<int>(HotAction::Reset)+1>;
    struct Option { UINT value; std::string text; };
    static std::vector<Option> choices(bool modifier);
    static std::string actionName(int index,int language);
    Bindings bindings() const;
    std::string apply(const Bindings& next,int language);
    bool writable() const;
    void editing(bool active);
    std::string error(int language) const;

private:
    friend struct HotkeysTest;
    Hotkeys(std::filesystem::path,decltype(&RegisterHotKey),decltype(&UnregisterHotKey));
    struct State;
    std::unique_ptr<State> state_;
    std::wstring save(const Bindings& next,int language);
};
}
