#include "tray.hpp"
#include "locale.hpp"
#include <commctrl.h>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <utility>

namespace vc {
namespace {
std::wstring label(const char* source) {
    return std::filesystem::u8path(app::tr(source)).wstring();
}

// Match the purple equalizer in the client header without an external icon file.
HICON makeIcon() {
    constexpr int size=32;
    BITMAPINFO info{};
    auto& h=info.bmiHeader;
    h.biSize=sizeof h;
    h.biWidth=size;
    h.biHeight=-size;
    h.biPlanes=1;
    h.biBitCount=32;
    void* bits=nullptr;
    auto color=CreateDIBSection(nullptr,&info,DIB_RGB_COLORS,&bits,nullptr,0);
    BYTE maskBits[size*size/8]{};
    auto mask=CreateBitmap(size,size,1,1,maskBits);
    HICON icon=nullptr;
    if (color && mask && bits) {
        constexpr int bars[]={4,8,11,8,4};
        auto out=static_cast<std::uint32_t*>(bits);
        for(int y=0;y<size;++y) for(int x=0;x<size;++x) {
            const int dx=std::max(0,std::abs(2*x-31)-15);
            const int dy=std::max(0,std::abs(2*y-31)-15);
            bool white=false;
            for(int i=0;i<5;++i)
                if(std::abs(x-6-i*5)<=1 && std::abs(2*y-31)<2*bars[i]) white=true;
            *out++=dx*dx+dy*dy>256?0u:white?0xffffffffu:0xff6045dfu;
        }
        ICONINFO ii{TRUE,0,0,mask,color};
        icon=CreateIconIndirect(&ii);
    }
    if(mask) DeleteObject(mask);
    if(color) DeleteObject(color);
    return icon;
}
}

Tray::Tray(HWND hwnd,CloseAction& action,std::function<void()> save,
           std::function<void()> quit,std::function<std::string()> status,std::function<void()> prompt)
    : Tray(hwnd,action,std::move(save),std::move(quit),std::move(status),
           Shell_NotifyIconW,ShowWindow,std::move(prompt)) {}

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
    icon_=makeIcon();
    data_.hIcon=icon_?icon_:LoadIconW(nullptr,IDI_APPLICATION);
    updateIcon(true);
    timer_=SetTimer(hwnd,reinterpret_cast<UINT_PTR>(this),1000,nullptr);
}

Tray::~Tray() {
    RemoveWindowSubclass(window_,message,subclass);
    if(timer_) KillTimer(window_,timer_);
    if(installed_) notify_(NIM_DELETE,&data_);
    if(icon_) DestroyIcon(icon_);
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

void Tray::menu() {
    auto menu=CreatePopupMenu();
    auto actions=CreatePopupMenu();
    if(!menu || !actions) {
        if(menu) DestroyMenu(menu);
        if(actions) DestroyMenu(actions);
        return;
    }
    AppendMenuW(menu,MF_STRING,Show,label("显示主窗口").c_str());
    SetMenuDefaultItem(menu,Show,FALSE);
    if(!hidden_) AppendMenuW(menu,MF_STRING,Hide,label("最小化到系统托盘").c_str());
    AppendMenuW(actions,MF_STRING,Ask,label("每次询问").c_str());
    AppendMenuW(actions,MF_STRING,ToTray,label("最小化到系统托盘").c_str());
    AppendMenuW(actions,MF_STRING,ExitAlways,label("退出客户端").c_str());
    CheckMenuRadioItem(actions,Ask,ExitAlways,action_==CloseAction::Ask?Ask:
                       action_==CloseAction::Tray?ToTray:ExitAlways,MF_BYCOMMAND);
    if(!AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(actions),label("关闭窗口时").c_str()))
        DestroyMenu(actions);
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_STRING,Quit,label("退出客户端").c_str());
    POINT pt{};
    GetCursorPos(&pt);
    modal_=true;
    SetForegroundWindow(window_);
    const auto id=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTBUTTON,pt.x,pt.y,0,window_,nullptr);
    PostMessageW(window_,WM_NULL,0,0);
    modal_=false;
    DestroyMenu(menu);
    execute(id);
}

LRESULT CALLBACK Tray::message(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR context) {
    auto& t=*reinterpret_cast<Tray*>(context);
    if(msg==WM_NCDESTROY) RemoveWindowSubclass(hwnd,message,id);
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
