#pragma once
#include "close_action.hpp"
#include <windows.h>
#include <shellapi.h>
#include <functional>
#include <string>

namespace vc {

bool systemUsesDarkTheme();
void startupWarning(const wchar_t* message);

// Lives on the GLFW message thread. No ownership of the audio session.
class Tray {
public:
    Tray(HWND window,CloseAction& action,std::function<void()> save,
         std::function<void()> quit,std::function<std::string()> status,std::function<void()> prompt,
         std::function<bool()> dark);
    void confirm(CloseAction action,bool remember);
    ~Tray();
    Tray(const Tray&)=delete;
    Tray& operator=(const Tray&)=delete;
    void minimize();
    void setAction(CloseAction action);

private:
    friend struct TrayTest;
    static LRESULT CALLBACK message(HWND,UINT,WPARAM,LPARAM,UINT_PTR,DWORD_PTR);
    static constexpr UINT callback=WM_APP+317;
    static constexpr UINT_PTR subclass=0x564354;
    // Keep IDOK and IDCANCEL free for the dialog manager.
    enum Command : UINT { Show=10, Hide, Ask, ToTray, ExitAlways, Quit };
    HWND window_;
    CloseAction& action_;
    std::function<void()> save_, quit_;
    std::function<std::string()> status_;
    NOTIFYICONDATAW data_{};
    HICON icon_=nullptr, previousSmall_=nullptr;
    UINT taskbarCreated_=0;
    UINT_PTR timer_=0;
    bool installed_=false, hidden_=false, modal_=false, exiting_=false;
    decltype(&Shell_NotifyIconW) notify_=Shell_NotifyIconW;
    decltype(&ShowWindow) show_=ShowWindow;
    std::function<void()> prompt_;
    std::function<bool()> dark_=systemUsesDarkTheme;
    bool updateIcon(bool verify);
    void restore(bool focus=true);
    void close();
    void menu();
    void populate(class TrayDialog& dialog) const;
    void execute(UINT id);
    Tray(HWND,CloseAction&,std::function<void()>,std::function<void()>,std::function<std::string()>,
         decltype(notify_),decltype(show_),decltype(prompt_));
};
}
