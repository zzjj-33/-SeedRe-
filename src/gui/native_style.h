#pragma once
// Shared appearance for the remaining native Win32 windows in PE.
// Use the system's real controls for focus, commands, edit, radio and progress semantics.
#include "ui_skin.h"
#include <commctrl.h>

namespace native_style {
inline int px(double scale,int n) { return static_cast<int>(lround(n*scale)); }

inline LRESULT label(WPARAM wp,bool warning=false,bool muted=false) {
    auto dc=reinterpret_cast<HDC>(wp);
    ::SetBkMode(dc,TRANSPARENT);
    ::SetTextColor(dc,warning?RGB(156,56,8):muted?RGB(79,96,121):RGB(23,34,53));
    return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
}

inline LRESULT button(LPARAM l,double scale,bool primary=false) {
    auto* item=reinterpret_cast<DRAWITEMSTRUCT*>(l);
    if (!item || item->CtlType!=ODT_BUTTON) return FALSE;
    HDC dc=item->hDC;
    const int old=SaveDC(dc);
    RECT r=item->rcItem;
    const bool inactive=(item->itemState & ODS_DISABLED)!=0;
    const bool down=(item->itemState & ODS_SELECTED)!=0;
    const bool focus=(item->itemState & ODS_FOCUS)!=0;
    DWORD bg=inactive ? 0xFFE5EBF2 : primary ? (down?0xFF00498D:0xFF0865C1)
                                          : (down?0xFFE0EDFA:0xFFFFFFFF);
    DWORD fg=inactive?0xFF53647A:primary?0xFFFFFFFF:0xFF172235;
    FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    const int radius=px(scale,6);
    InflateRect(&r,-1,-1);
    ui_skin::FillRound(dc,r,radius,bg);
    if (!primary && !inactive) ui_skin::StrokeRound(dc,r,radius,1.0f,0xFFB9C8DA);
    if (focus) {
        RECT inner=r;
        const int pad=px(scale,3);
        InflateRect(&inner,-pad,-pad);
        ui_skin::StrokeRound(dc,inner,radius-2,1.2f,primary?0xFFFFFFFF:0xFF0764BC);
    }
    wchar_t text[256]{};
    GetWindowTextW(item->hwndItem,text,256);
    int size=px(scale,15);
    while (size>px(scale,12) && ui_skin::TextW(dc,text,size)>r.right-r.left-px(scale,6)) --size;
    ui_skin::TextIn(dc,text,r,size,fg,1);
    if (old) RestoreDC(dc,old);
    return TRUE;
}

inline void progress(HWND bar) {
    if (!bar) return;
    // Themed controls use the Windows progress colour. Classic PE uses these fallbacks.
    SendMessageW(bar,PBM_SETBARCOLOR,0,RGB(7,100,192));
    SendMessageW(bar,PBM_SETBKCOLOR,0,RGB(226,235,245));
}

inline RECT workArea(HWND owner) {
    MONITORINFO info{};
    info.cbSize=sizeof(info);
    if (::GetMonitorInfoW(::MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST),&info)) return info.rcWork;
    RECT r{0,0,GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA,0,&r,0);
    return r;
}

inline RECT centered(HWND owner,int w,int h,DWORD style,DWORD exStyle) {
    RECT r{0,0,w,h};
    using AdjustFn=BOOL (WINAPI*)(LPRECT,DWORD,BOOL,DWORD,UINT);
    FARPROC proc=GetProcAddress(GetModuleHandleW(L"user32.dll"),"AdjustWindowRectExForDpi");
    AdjustFn adjust=nullptr;
    static_assert(sizeof(proc)==sizeof(adjust));
    memcpy(&adjust,&proc,sizeof(adjust));
    if (!adjust || !adjust(&r,style,FALSE,exStyle,DpiForWindow(owner))) {
        r={0,0,w,h};
        AdjustWindowRectEx(&r,style,FALSE,exStyle);
    }
    w=r.right-r.left;
    h=r.bottom-r.top;
    auto area=workArea(owner);
    int x=area.left+(area.right-area.left-w)/2;
    int y=area.top+(area.bottom-area.top-h)/2;
    return {x,y,x+w,y+h};
}
} // namespace native_style
