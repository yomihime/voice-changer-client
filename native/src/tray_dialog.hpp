#pragma once
#include "palette.hpp"
#include "locale.hpp"
#include <windows.h>
#include <commctrl.h>
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace vc {

// The GLFW surface stops painting while minimized. Use a separate dialog
// with real, named focusable buttons so the tray also works in that state.
class TrayDialog {
    friend struct TrayTest;
    struct Template {
        DLGTEMPLATE dialog{};
        WORD menu=0, windowClass=0, title=0;
    } layout;
    struct Item { UINT id; std::wstring text; bool checked, danger; };
    std::vector<Item> items;
    static constexpr COLORREF color(unsigned n) { return RGB(n>>16,n>>8,n); }
    Palette<COLORREF,color> colors;
    COLORREF header=color(colors.tone.nav),heading=RGB(255,255,255);
    HICON icon;
    POINT anchor;
    std::wstring section,warning;
    int group=-1,sectionY=0,dividerY=0,dpi=96;
    static constexpr int menuWidth=220, headerHeight=36, rowHeight=30, inset=6;
    static constexpr int sectionHeight=30, dividerHeight=10;
    HFONT normal=nullptr,bold=nullptr;
    HWND hovered=nullptr;
    bool highContrast=false;
    int px(int n) const { return MulDiv(n,dpi,96); }

    static void fill(HDC dc,RECT box,COLORREF bg) {
        SetDCBrushColor(dc,bg);
        FillRect(dc,&box,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    void text(HDC dc,const std::wstring& value,RECT box,COLORREF fg,bool strong=false,
              UINT format=DT_LEFT|DT_SINGLELINE|DT_VCENTER) const {
        const int saved=SaveDC(dc);
        SetBkMode(dc,TRANSPARENT);
        SetTextColor(dc,fg);
        SelectObject(dc,strong?bold:normal);
        DrawTextW(dc,value.c_str(),-1,&box,format|DT_NOPREFIX);
        RestoreDC(dc,saved);
    }
    void background(HWND dialog,HDC dc) const {
        RECT box{};
        GetClientRect(dialog,&box);
        fill(dc,box,colors.line);
        fill(dc,{1,1,box.right-1,box.bottom-1},colors.paper);
        const bool menu=warning.empty();
        const int top=px(menu?headerHeight:48), logo=px(menu?24:32);
        fill(dc,{0,0,box.right,top},header);
        if(icon) DrawIconEx(dc,px(menu?10:14),(top-logo)/2,icon,logo,logo,0,nullptr,DI_NORMAL);
        text(dc,L"Voice Changer  ·  Native",{px(menu?42:56),0,box.right,top},heading,true);
        if(!warning.empty()) {
            text(dc,warning,{px(20),px(64),box.right-px(20),px(143)},colors.ink,false,DT_WORDBREAK);
        } else {
            text(dc,section,{px(16),px(sectionY),box.right,px(sectionY+sectionHeight-4)},colors.muted,true);
            for(int y:{sectionY,dividerY}) fill(dc,{px(13),px(y),box.right-px(13),px(y)+1},colors.line);
        }
    }
    void button(const DRAWITEMSTRUCT& b) const {
        auto it=std::find_if(items.begin(),items.end(),[&](const Item& item){return item.id==b.CtlID;});
        if(it==items.end()) return;
        const bool focus=b.itemState&ODS_FOCUS, down=b.itemState&ODS_SELECTED;
        const bool hot=hovered==b.hwndItem;
        const bool active=down||hot||focus;
        const auto bg=down?colors.pressed:active?colors.hover:it->checked?colors.tint:colors.paper;
        const auto fg=highContrast&&active?GetSysColor(COLOR_HIGHLIGHTTEXT):
            it->danger?colors.red:it->checked?colors.accent:colors.ink;
        const auto dc=b.hDC;
        const int saved=SaveDC(dc);
        RECT box=b.rcItem;
        fill(dc,box,colors.paper);
        SelectObject(dc,GetStockObject(DC_BRUSH));
        SelectObject(dc,GetStockObject(DC_PEN));
        SetDCBrushColor(dc,bg);
        SetDCPenColor(dc,focus?colors.accent:bg);
        const int corner=px(warning.empty()?12:18);
        RoundRect(dc,0,0,box.right,box.bottom,corner,corner);
        if(warning.empty()) box.left=px(10);
        if(it->checked) {
            auto pen=CreatePen(PS_SOLID,px(2),fg);
            auto old=SelectObject(dc,pen);
            const int right=box.right-px(11),y=box.bottom/2;
            MoveToEx(dc,right-px(11),y,nullptr);
            LineTo(dc,right-px(7),y+px(4));
            LineTo(dc,right,y-px(4));
            box.right=right-px(16);
            SelectObject(dc,old);
            DeleteObject(pen);
        }
        text(dc,it->text,box,fg,it->checked||it->danger,
             DT_SINGLELINE|DT_VCENTER|(warning.empty()?DT_LEFT:DT_CENTER));
        RestoreDC(dc,saved);
    }
    UINT next(size_t row,WPARAM key) const {
        if(key==VK_HOME) return items.front().id;
        if(key==VK_END) return items.back().id;
        size_t n=items.size();
        return items[(row+(key==VK_UP?n-1:1))%n].id;
    }
    static LRESULT CALLBACK keys(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR data) {
        auto& dialog=*reinterpret_cast<TrayDialog*>(data);
        if(msg==WM_NCDESTROY) RemoveWindowSubclass(hwnd,keys,id);
        if(msg==WM_GETDLGCODE && (wp==VK_HOME || wp==VK_END || wp==VK_RETURN || wp==VK_UP || wp==VK_DOWN))
            return DLGC_WANTMESSAGE;
        if(msg==WM_KEYDOWN) {
            if(wp==VK_HOME || wp==VK_END || wp==VK_UP || wp==VK_DOWN) {
                SetFocus(GetDlgItem(GetParent(hwnd),dialog.next(id,wp)));
                return 0;
            }
            if(wp==VK_RETURN) {
                SendMessageW(hwnd,BM_CLICK,0,0);
                return 0;
            }
        }
        // Classic BUTTON controls may not repaint for hover in an unthemed host.
        if(msg==WM_MOUSEMOVE && dialog.hovered!=hwnd) {
            dialog.hovered=hwnd;
            TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,hwnd};
            TrackMouseEvent(&track);
            InvalidateRect(hwnd,nullptr,FALSE);
        }
        if(msg==WM_MOUSELEAVE) {
            if(dialog.hovered==hwnd) dialog.hovered=nullptr;
            InvalidateRect(hwnd,nullptr,FALSE);
        }
        return DefSubclassProc(hwnd,msg,wp,lp);
    }
    RECT bounds(RECT work,int targetDpi) {
        const bool menu=warning.empty();
        const int width=menu?menuWidth:404;
        const int height=menu?headerHeight+2*inset+rowHeight*int(items.size())+sectionHeight+dividerHeight:196;
        dpi=std::min({targetDpi,MulDiv(work.right-work.left,96,width),MulDiv(work.bottom-work.top,96,height)});
        int w=std::min<int>(px(width),work.right-work.left), h=std::min<int>(px(height),work.bottom-work.top);
        int x=menu?anchor.x-w+px(12):(work.left+work.right-w)/2;
        int y=menu?(anchor.y-h-px(6)>=work.top?anchor.y-h-px(6):anchor.y+px(6)):(work.top+work.bottom-h)/2;
        x=std::clamp<LONG>(x,work.left,work.right-w);
        y=std::clamp<LONG>(y,work.top,work.bottom-h);
        return {x,y,x+w,y+h};
    }
    bool initialize(HWND dialog) {
        MONITORINFO info{sizeof(info)};
        if(!GetMonitorInfoW(MonitorFromPoint(anchor,MONITOR_DEFAULTTONEAREST),&info)) return false;
        // Resolve the tray monitor's DPI independently of the hidden main window.
        SetWindowPos(dialog,nullptr,anchor.x,anchor.y,1,1,SWP_NOACTIVATE|SWP_NOZORDER);
        auto r=bounds(info.rcWork,GetDpiForWindow(dialog));
        int w=r.right-r.left,h=r.bottom-r.top;
        SetWindowPos(dialog,nullptr,r.left,r.top,w,h,SWP_NOACTIVATE|SWP_NOZORDER);
        const bool menu=warning.empty();
        const int corner=px(menu?18:24);
        auto region=CreateRoundRectRgn(0,0,w+1,h+1,corner,corner);
        if(region && !SetWindowRgn(dialog,region,FALSE)) DeleteObject(region);
        SetWindowTextW(dialog,L"Voice Changer · Native");
        const int language=app::language.load();
        const auto family=menu && language==1?L"Yu Gothic UI":
                          menu && language==0?L"Microsoft YaHei UI":L"Segoe UI";
        auto font=[&](int weight) {
            return CreateFontW(-px(menu?13:15),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,
                               ANTIALIASED_QUALITY,0,family);
        };
        normal=font(FW_NORMAL);bold=font(FW_SEMIBOLD);
        const int edge=px(menu?inset:8), row=menu?rowHeight:40;
        int y=menu?headerHeight+inset:146;
        for(size_t i=0;i<items.size();++i) {
            if(int(i)==group) {sectionY=y+4;y+=sectionHeight;}
            if(items[i].danger) {dividerY=y+dividerHeight/2;y+=dividerHeight;}
            const auto& item=items[i];
            auto child=CreateWindowExW(0,L"BUTTON",item.text.c_str(),WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_OWNERDRAW,
                edge,px(y),w-2*edge,px(y+row)-px(y),dialog,reinterpret_cast<HMENU>(UINT_PTR(item.id)),
                GetModuleHandleW(nullptr),nullptr);
            if(!child || !SetWindowSubclass(child,keys,i,reinterpret_cast<DWORD_PTR>(this))) return false;
            y+=row;
        }
        return true;
    }
    static INT_PTR CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
        auto* d=reinterpret_cast<TrayDialog*>(GetWindowLongPtrW(hwnd,DWLP_USER));
        if(msg==WM_INITDIALOG) {
            d=reinterpret_cast<TrayDialog*>(lp);
            SetWindowLongPtrW(hwnd,DWLP_USER,lp);
            if(!d->initialize(hwnd)) EndDialog(hwnd,-1);
            return FALSE;
        }
        if(!d) return FALSE;
        switch(msg) {
        case WM_WINDOWPOSCHANGED:
            // DialogBox can drain messages before its first ShowWindow.
            // Only request keyboard focus once the dialog is on screen.
            if(reinterpret_cast<WINDOWPOS*>(lp)->flags&SWP_SHOWWINDOW) PostMessageW(hwnd,WM_APP+1,0,0);
            return FALSE;
        case WM_APP+1:
            if(IsWindowVisible(hwnd)) {
                SetForegroundWindow(hwnd);
                if(d->warning.empty() && GetForegroundWindow()!=hwnd) EndDialog(hwnd,0);
                else SetFocus(GetDlgItem(hwnd,d->items.front().id));
            }
            return TRUE;
        case WM_ERASEBKGND: d->background(hwnd,reinterpret_cast<HDC>(wp));return TRUE;
        case WM_DRAWITEM: d->button(*reinterpret_cast<DRAWITEMSTRUCT*>(lp));return TRUE;
        case WM_ACTIVATE:
            if(LOWORD(wp)!=WA_INACTIVE || !d->warning.empty()) return FALSE;
            [[fallthrough]];
        case WM_CLOSE: EndDialog(hwnd,0);return TRUE;
        case WM_COMMAND:
            if(LOWORD(wp)==IDCANCEL) EndDialog(hwnd,0);
            else if(HIWORD(wp)==BN_CLICKED) EndDialog(hwnd,LOWORD(wp));
            return TRUE;
        }
        return FALSE;
    }
public:
    TrayDialog(HICON logo,POINT point,bool dark,std::wstring message={})
        : colors{dark}, icon(logo),anchor(point),warning(std::move(message)) {
        // The shell icon is only 16 px at 100%. Use the larger embedded logo for the header.
        if(auto brand=LoadImageW(GetModuleHandleW(nullptr),L"GLFW_ICON",IMAGE_ICON,64,64,LR_SHARED))
            icon=static_cast<HICON>(brand);
        layout.dialog.style=WS_POPUP|DS_NOIDLEMSG|DS_NOFAILCREATE;
        if(warning.empty()) layout.dialog.dwExtendedStyle=WS_EX_TOOLWINDOW|WS_EX_TOPMOST;
        HIGHCONTRASTW hc{sizeof(hc)};
        if(SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(hc),&hc,0) && (hc.dwFlags&HCF_HIGHCONTRASTON)) {
            highContrast=true;
            header=colors.paper=colors.tint=GetSysColor(COLOR_WINDOW);
            colors.hover=colors.pressed=GetSysColor(COLOR_HIGHLIGHT);
            heading=colors.muted=colors.line=colors.ink=colors.red=colors.accent=GetSysColor(COLOR_WINDOWTEXT);
        }
    }
    ~TrayDialog() { if(normal) DeleteObject(normal); if(bold) DeleteObject(bold); }
    TrayDialog(const TrayDialog&)=delete;
    TrayDialog& operator=(const TrayDialog&)=delete;
    void add(UINT id,std::wstring text,bool checked=false,bool danger=false) {
        items.push_back({id,std::move(text),checked,danger});
    }
    void headingForChoices(std::wstring title) { group=int(items.size());section=std::move(title); }
    INT_PTR run() {
        return DialogBoxIndirectParamW(GetModuleHandleW(nullptr),&layout.dialog,nullptr,proc,reinterpret_cast<LPARAM>(this));
    }
};
}
