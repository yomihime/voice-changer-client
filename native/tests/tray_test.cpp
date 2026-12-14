// Hidden owner and dialog controls, no live taskbar or application settings.
#include "tray.hpp"
#include "desktop.hpp"
#include "locale.hpp"
#include <cassert>
#include <vector>

namespace vc {
struct TrayTest {
    static inline std::vector<int> visibility;
    static inline int adds=0, removes=0, prompts=0;
    static inline bool available=true, remember=false;
    static inline CloseAction choice=CloseAction::Ask;
    static BOOL WINAPI show(HWND,int mode) {
        visibility.push_back(mode);
        return TRUE;
    }
    static BOOL WINAPI notify(DWORD op,PNOTIFYICONDATAW data) {
        assert(data->hIcon && data->szTip[0] && data->uCallbackMessage==Tray::callback);
        if(op==NIM_ADD) ++adds;
        if(op==NIM_DELETE) ++removes;
        return available;
    }
    static void ask() { ++prompts; }
    static void run() {
        HWND window=CreateWindowExW(0,L"STATIC",L"tray-test",WS_OVERLAPPEDWINDOW,
            0,0,100,100,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        assert(window && !IsWindowVisible(window));
        auto action=CloseAction::Ask;
        int saves=0,exits=0;
        Tray* current=nullptr;
        auto close=[&]{
            auto before=prompts;
            SendMessageW(window,WM_CLOSE,0,0);
            if(prompts!=before) current->confirm(choice,remember);
        };
        {
            Tray t(window,action,[&]{++saves;},[&]{++exits;},[]{return "Live";},notify,show,ask);
            current=&t;
            assert(t.icon_ && t.data_.hIcon==t.icon_);
            assert(t.installed_ && adds==1);
            remember=true;
            close(); // Cancel, even with remember checked.
            assert(!saves && !exits && visibility.empty());
            app::setLanguage(1);
            choice=CloseAction::Tray;
            remember=false;
            close();
            assert(t.hidden_ && !saves && action==CloseAction::Ask && !exits);
            assert((visibility==std::vector<int>{SW_MINIMIZE,SW_HIDE}));
            SendMessageW(window,desktop::activate,0,0);
            assert(!t.hidden_ && visibility.back()==SW_RESTORE);
            app::setLanguage(2);
            remember=true;
            close();
            assert(saves==1 && action==CloseAction::Tray && prompts==3);
            t.restore(false);
            close();
            assert(t.hidden_ && prompts==3);
            SendMessageW(window,t.taskbarCreated_,0,0);
            assert(t.hidden_ && adds==2);
            available=false;
            SendMessageW(window,t.taskbarCreated_,0,0);
            assert(!t.hidden_ && visibility.back()==SW_RESTORE);
            close();
            assert(!t.hidden_ && visibility.back()==SW_MINIMIZE && !exits);
            available=true;
            t.execute(Tray::Ask);
            choice=CloseAction::Exit;
            close();
            assert(prompts==4 && action==CloseAction::Exit && exits==1 && saves==3);
        }
        {
            Tray t(window,action,[&]{++saves;},[&]{++exits;},[]{return "";},notify,show,ask);
            current=&t;
            close();
            assert(exits==2 && prompts==4);
        }
        {
            Tray t(window,action,[&]{++saves;},[&]{++exits;},[]{return "";},notify,show,ask);
            current=&t;
            t.execute(Tray::ToTray);
            t.execute(Tray::Hide);
            t.execute(Tray::Quit);
            assert(exits==3 && action==CloseAction::Tray && prompts==4);
        }
        assert(removes==2 && IsWindow(window) && !IsWindowVisible(window));
        DestroyWindow(window);
    }
};
}
int main() { vc::TrayTest::run(); }
