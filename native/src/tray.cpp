#include "tray.hpp"
#include "tray_dialog.hpp"
#include "desktop.hpp"
#include "locale.hpp"
#include <commctrl.h>
#include <filesystem>
#include <utility>

namespace vc {
namespace {
std::wstring label(const char* source) {
    return std::filesystem::u8path(app::tr(source)).wstring();
}

}

Tray::Tray(HWND hwnd,CloseAction& action,std::function<void()> save,
           std::function<void()> quit,std::function<std::string()> status,std::function<void()> prompt,
           std::function<bool()> dark)
    : Tray(hwnd,action,std::move(save),std::move(quit),std::move(status),
           Shell_NotifyIconW,ShowWindow,std::move(prompt)) {dark_=std::move(dark);}

Tray::Tray(HWND hwnd,CloseAction& action,std::function<void()> save,
           std::function<void()> quit,std::function<std::string()> status,
           decltype(notify_) notify,decltype(show_) show,decltype(prompt_) prompt)
    : window_(hwnd),action_(action),save_(std::move(save)),quit_(std::move(quit)),
      status_(std::move(status)),notify_(notify),show_(show),prompt_(std::move(prompt)) {
    taskbarCreated_=RegisterWindowMessageW(L"TaskbarCreated");
    if(!taskbarCreated_ || !SetWindowSubclass(hwnd,message,subclass,reinterpret_cast<DWORD_PTR>(this)))
        throw std::runtime_error("Cannot observe window close");
    data_.cbSize=sizeof data_;
    data_.hWnd=window_;
    data_.uID=1;
    data_.uCallbackMessage=callback;
    data_.uFlags=NIF_ICON|NIF_TIP|NIF_MESSAGE;
    icon_=static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),L"GLFW_ICON",IMAGE_ICON,
                                       GetSystemMetrics(SM_CXSMICON),GetSystemMetrics(SM_CYSMICON),0));
    // GLFW supplies the class icon. Set the small window icon explicitly, too.
    if(icon_) previousSmall_=reinterpret_cast<HICON>(
        SendMessageW(hwnd,WM_SETICON,ICON_SMALL,reinterpret_cast<LPARAM>(icon_)));
    data_.hIcon=icon_?icon_:LoadIconW(GetModuleHandleW(nullptr),L"GLFW_ICON");
    updateIcon(true);
    timer_=SetTimer(hwnd,reinterpret_cast<UINT_PTR>(this),1000,nullptr);
}

Tray::~Tray() {
    RemoveWindowSubclass(window_,message,subclass);
    if(timer_) KillTimer(window_,timer_);
    if(installed_) notify_(NIM_DELETE,&data_);
    if(icon_) {
        if(IsWindow(window_) && SendMessageW(window_,WM_GETICON,ICON_SMALL,0)==reinterpret_cast<LRESULT>(icon_))
            SendMessageW(window_,WM_SETICON,ICON_SMALL,reinterpret_cast<LPARAM>(previousSmall_));
        DestroyIcon(icon_);
    }
}

bool Tray::updateIcon(bool verify) {
    std::wstring tip=L"Voice Changer";
    const auto state=status_();
    if(!state.empty()) tip+=L"  ·  "+std::filesystem::u8path(state).wstring();
    if(installed_ && !verify && tip==data_.szTip) return true;
    wcsncpy_s(data_.szTip,tip.c_str(),_TRUNCATE);
    if(installed_ && notify_(NIM_MODIFY,&data_)) return true;
    installed_=notify_(NIM_ADD,&data_)!=FALSE;
    return installed_;
}

void Tray::setAction(CloseAction action) {
    action_=action;
    save_();
}

void Tray::minimize() {
    if(hidden_ || exiting_) return;
    // A missing notification area must never leave an unreachable window.
    if(!updateIcon(true)) {
        show_(window_,SW_MINIMIZE);
        return;
    }
    // GLFW uses IsIconic to suspend rendering while retaining its event pump.
    hidden_=true;
    if(!IsIconic(window_)) show_(window_,SW_MINIMIZE);
    show_(window_,SW_HIDE);
}

void Tray::restore(bool focus) {
    if(hidden_ || IsIconic(window_)) {
        hidden_=false;
        show_(window_,SW_RESTORE);
    }
    if(focus) SetForegroundWindow(window_);
}

void Tray::close() {
    if(hidden_ || modal_ || exiting_ || !IsWindowEnabled(window_)) return;
    if(action_==CloseAction::Ask) {
        if(IsIconic(window_)) restore();
        prompt_();
    } else confirm(action_,false);
}

void Tray::confirm(CloseAction action,bool remember) {
    if(action==CloseAction::Ask || exiting_) return;
    if(remember) setAction(action);
    if(action==CloseAction::Tray) minimize();
    else execute(Quit);
}

void Tray::execute(UINT id) {
    switch(id) {
    case Show: restore(); break;
    case Hide: minimize(); break;
    case Ask: setAction(CloseAction::Ask); break;
    case ToTray: setAction(CloseAction::Tray); break;
    case ExitAlways: setAction(CloseAction::Exit); break;
    case Quit:
        if(!exiting_) { exiting_=true; quit_(); }
        break;
    }
}

bool systemUsesDarkTheme() {
    DWORD light=1, size=sizeof(light);
    return RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",RRF_RT_REG_DWORD,nullptr,&light,&size)==ERROR_SUCCESS && light==0;
}

void startupWarning(const wchar_t* message) {
    POINT pt{};
    GetCursorPos(&pt);
    TrayDialog dialog(LoadIconW(GetModuleHandleW(nullptr),L"GLFW_ICON"),pt,systemUsesDarkTheme(),message);
    dialog.add(IDOK,L"OK");
    if(dialog.run()==-1) MessageBoxW(nullptr,message,L"Voice Changer",MB_OK|MB_ICONWARNING);
}

void Tray::menu() {
    POINT pt{};
    if(!GetCursorPos(&pt)) return;
    TrayDialog dialog(data_.hIcon,pt,dark_());
    populate(dialog);
    modal_=true;
    auto id=dialog.run();
    modal_=false;
    if(id==-1) restore();
    else execute(static_cast<UINT>(id));
}

void Tray::populate(TrayDialog& dialog) const {
    dialog.add(Show,label("显示主窗口"));
    if(!hidden_) dialog.add(Hide,label("收起到托盘"));
    dialog.headingForChoices(label("关闭窗口时"));
    dialog.add(Ask,label("每次询问"),action_==CloseAction::Ask);
    dialog.add(ToTray,label("最小化到系统托盘"),action_==CloseAction::Tray);
    dialog.add(ExitAlways,label("总是退出客户端"),action_==CloseAction::Exit);
    dialog.add(Quit,label("退出客户端"),false,true);
}

LRESULT CALLBACK Tray::message(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR context) {
    auto& t=*reinterpret_cast<Tray*>(context);
    if(msg==WM_NCDESTROY) RemoveWindowSubclass(hwnd,message,id);
    if(msg==desktop::activate) { if(!t.exiting_) t.restore(); return 0; }
    if(msg==WM_CLOSE) { t.close(); return 0; }
    if(msg==t.taskbarCreated_ || (msg==WM_TIMER && t.timer_ && wp==t.timer_)) {
        if(msg==t.taskbarCreated_) t.installed_=false;
        if(!t.updateIcon(false) && t.hidden_) t.restore(false);
        return 0;
    }
    if(msg==callback && wp==t.data_.uID) {
        if(t.modal_ || t.exiting_ || !IsWindowEnabled(hwnd)) return 0;
        if(lp==WM_LBUTTONUP || lp==WM_LBUTTONDBLCLK || lp==NIN_KEYSELECT) t.restore();
        else if(lp==WM_RBUTTONUP || lp==WM_CONTEXTMENU) t.menu();
        return 0;
    }
    return DefSubclassProc(hwnd,msg,wp,lp);
}
}
