#pragma once
#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>
#include <cmath>

namespace vc {
// GLFW still owns the work-area limits, DPI, activation and system menu.
// All hit rectangles below use physical client coordinates, including on mixed-DPI monitors.
struct WindowFrame {
    RECT tools{}, buttons{};
    int edge=5, height=0;
    void (*themeChanged)()=nullptr;
    DWORD lastClick=0;
    POINT lastPoint{};

    void layout(HWND hwnd,float width,float barHeight,float left,float top,float right,float bottom,float controls) {
        RECT rc{};
        if(!GetClientRect(hwnd,&rc) || !rc.right || width<=0) return;
        const float scale=rc.right/width;
        auto px=[scale](float x){return LONG(std::lround(x*scale));};
        edge=px(5);
        height=px(barHeight);
        tools={px(left),px(top),px(right),px(bottom)};
        buttons={px(controls),px(top),rc.right,px(bottom)};
    }

    LRESULT hit(HWND hwnd,POINT p) const {
        RECT r{};
        GetClientRect(hwnd,&r);
        if(!IsZoomed(hwnd)) {
            const bool l=p.x<edge, right=p.x>=r.right-edge;
            if(p.y<edge) return l?HTTOPLEFT:right?HTTOPRIGHT:HTTOP;
            if(p.y>=r.bottom-edge) return l?HTBOTTOMLEFT:right?HTBOTTOMRIGHT:HTBOTTOM;
            if(l || right) return l?HTLEFT:HTRIGHT;
        }
        if(p.y<height && !PtInRect(&tools,p) && !PtInRect(&buttons,p)) return HTCAPTION;
        return HTCLIENT;
    }

    static LRESULT CALLBACK message(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR data) {
        auto& frame=*reinterpret_cast<WindowFrame*>(data);
        if((msg==WM_SETTINGCHANGE || msg==WM_THEMECHANGED) && frame.themeChanged)
            frame.themeChanged();
        if(msg==WM_NCDESTROY) RemoveWindowSubclass(hwnd,message,id);
        if(msg==WM_NCCALCSIZE) return 0;
        if(msg==WM_NCHITTEST) {
            POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd,&pt);
            return frame.hit(hwnd,pt);
        }
        // GLFW does not register CS_DBLCLKS. Keep client-area clicks unchanged.
        if(msg==WM_NCLBUTTONDOWN && wp==HTCAPTION) {
            POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            const DWORD now=GetMessageTime();
            if(frame.lastClick && now-frame.lastClick<=GetDoubleClickTime() &&
               std::abs(pt.x-frame.lastPoint.x)<=GetSystemMetrics(SM_CXDOUBLECLK)/2 &&
               std::abs(pt.y-frame.lastPoint.y)<=GetSystemMetrics(SM_CYDOUBLECLK)/2) {
                frame.lastClick=0;
                PostMessageW(hwnd,WM_SYSCOMMAND,IsZoomed(hwnd)?SC_RESTORE:SC_MAXIMIZE,0);
                return 0;
            }
            frame.lastClick=now;
            frame.lastPoint=pt;
        }
        if(msg==WM_MOVING) frame.lastClick=0;
        return DefSubclassProc(hwnd,msg,wp,lp);
    }

    bool attach(HWND hwnd) {
        if(!SetWindowSubclass(hwnd,message,0x564346,reinterpret_cast<DWORD_PTR>(this))) return false;
        auto style=GetWindowLongPtrW(hwnd,GWL_STYLE);
        SetWindowLongPtrW(hwnd,GWL_STYLE,style|WS_THICKFRAME|WS_MAXIMIZEBOX);
        SetWindowPos(hwnd,nullptr,0,0,0,0,SWP_FRAMECHANGED|SWP_NOZORDER|SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        return true;
    }
};
} // namespace vc
