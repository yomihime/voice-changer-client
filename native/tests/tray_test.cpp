// Hidden owner and dialog controls, no live taskbar or application settings.
#include "tray.hpp"
#include "tray_dialog.hpp"
#include "desktop.hpp"
#include "locale.hpp"
#include <cassert>
#include <fstream>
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
    static inline bool render=false;
    static void checkDialog(Tray& t,bool dark,const char* name,const wchar_t* warning=L"") {
        TrayDialog d(t.icon_,{0,0},dark,warning);
        if(*warning) d.add(IDOK,L"OK");
        else {
            t.populate(d);
            assert(d.items.size()==(t.hidden_?5:6));
            assert(d.next(0,VK_UP)==Tray::Quit && d.next(d.items.size()-1,VK_DOWN)==Tray::Show);
            assert(d.next(0,VK_END)==Tray::Quit && d.next(1,VK_HOME)==Tray::Show);
            assert(d.next(0,VK_DOWN)==(t.hidden_?Tray::Ask:Tray::Hide));
            assert(d.items[d.group+int(t.action_)].checked);
        }
        for(int dpi:{96,120,144,192,288}) {
            RECT work{-1920,-250,0,800};
            for(auto pt:{POINT{-1920,-250},POINT{-1,799}}) {
                d.anchor=pt;
                auto r=d.bounds(work,dpi);
                assert(r.left>=work.left && r.top>=work.top && r.right<=work.right && r.bottom<=work.bottom);
                assert(r.right-r.left==d.px(*warning?404:220));
                assert(r.bottom-r.top==d.px(*warning?196:t.hidden_?238:268));
            }
        }
        d.anchor={0,0};
        // Create the production controls without showing or activating the dialog.
        HWND popup=CreateDialogIndirectParamW(GetModuleHandleW(nullptr),&d.layout.dialog,nullptr,
            d.proc,reinterpret_cast<LPARAM>(&d));
        assert(popup && !IsWindowVisible(popup) && d.normal && d.bold);
        RECT box{};
        GetClientRect(popup,&box);
        BITMAPINFO info{};
        info.bmiHeader={sizeof(BITMAPINFOHEADER),box.right,-box.bottom,1,32,BI_RGB};
        void* pixels=nullptr;
        HDC dc=CreateCompatibleDC(nullptr);
        auto bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
        assert(bitmap && pixels);
        auto old=SelectObject(dc,bitmap);
        SendMessageW(popup,WM_ERASEBKGND,reinterpret_cast<WPARAM>(dc),0);
        int bottom=d.px(*warning?48:36);
        for(const auto& item:d.items) {
            HWND button=GetDlgItem(popup,item.id);
            assert(button && (GetWindowLongW(button,GWL_STYLE)&WS_TABSTOP));
            assert(SendMessageW(button,WM_GETDLGCODE,VK_UP,0)==DLGC_WANTMESSAGE);
            RECT r{};
            GetWindowRect(button,&r);
            MapWindowPoints(nullptr,popup,reinterpret_cast<POINT*>(&r),2);
            assert(r.top>=bottom && r.bottom<=box.bottom && r.left>=0 && r.right<=box.right);
            bottom=r.bottom;
            if(!*warning) {
                RECT needed{};
                auto previous=SelectObject(dc,item.checked||item.danger?d.bold:d.normal);
                DrawTextW(dc,item.text.c_str(),-1,&needed,DT_CALCRECT|DT_SINGLELINE|DT_NOPREFIX);
                SelectObject(dc,previous);
                assert(needed.right+d.px(item.checked?37:20)<=r.right-r.left && needed.bottom<=r.bottom-r.top);
            }
            DRAWITEMSTRUCT draw{ODT_BUTTON,item.id,0,ODA_DRAWENTIRE,
                item.id==d.items.front().id?UINT(ODS_FOCUS):0,button,dc};
            GetClientRect(button,&draw.rcItem);
            SetViewportOrgEx(dc,r.left,r.top,nullptr);
            SendMessageW(popup,WM_DRAWITEM,item.id,reinterpret_cast<LPARAM>(&draw));
        }
        GdiFlush();
        if(render) {
            std::ofstream out(std::string(name)+".ppm",std::ios::binary);
            out<<"P6\n"<<box.right<<" "<<box.bottom<<"\n255\n";
            for(int i=0;i<box.right*box.bottom;++i) {
                auto* b=static_cast<const char*>(pixels)+4*i;
                out.put(b[2]).put(b[1]).put(b[0]);
            }
            assert(out);
        }
        SelectObject(dc,old);
        DeleteObject(bitmap);
        DeleteDC(dc);
        assert(!IsWindowVisible(popup));
        DestroyWindow(popup);
    }
    static void run() {
        HWND window=CreateWindowExW(0,L"STATIC",L"tray-test",WS_OVERLAPPEDWINDOW,
            0,0,100,100,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        assert(window && !IsWindowVisible(window));
        auto previousSmall=SendMessageW(window,WM_GETICON,ICON_SMALL,0);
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
            assert(SendMessageW(window,WM_GETICON,ICON_SMALL,0)==reinterpret_cast<LRESULT>(t.icon_));
            assert(SendMessageW(window,WM_GETICON,ICON_SMALL2,0));
            assert(t.installed_ && adds==1);
            checkDialog(t,false,"tray-zh");
            checkDialog(t,true,"startup-ja",L"バージョンを切り替え中です。後でもう一度お試しください。");
            remember=true;
            close(); // Cancel, even with remember checked.
            assert(!saves && !exits && visibility.empty());
            app::setLanguage(1);
            choice=CloseAction::Tray;
            remember=false;
            close();
            assert(t.hidden_ && !saves && action==CloseAction::Ask && !exits);
            checkDialog(t,true,"tray-hidden-ja");
            action=CloseAction::Exit;
            checkDialog(t,false,"tray-exit-ja");
            action=CloseAction::Ask;
            assert((visibility==std::vector<int>{SW_MINIMIZE,SW_HIDE}));
            SendMessageW(window,desktop::activate,0,0);
            assert(!t.hidden_ && visibility.back()==SW_RESTORE);
            app::setLanguage(2);
            remember=true;
            close();
            assert(saves==1 && action==CloseAction::Tray && prompts==3);
            t.restore(false);
            checkDialog(t,true,"tray-en");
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
        assert(SendMessageW(window,WM_GETICON,ICON_SMALL,0)==previousSmall);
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
int main(int argc,char** argv) {
    vc::TrayTest::render=argc==2 && std::string(argv[1])=="--render";
    vc::TrayTest::run();
}
