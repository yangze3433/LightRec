#pragma once
#include "common.hpp"
#include "panel.hpp"
#include <dwmapi.h>

namespace lr {
inline void stylePicker(HWND window) {
    BOOL dark = TRUE;
    COLORREF bg = panel::rgb(panel::BG);
    DwmSetWindowAttribute(window,DWMWA_USE_IMMERSIVE_DARK_MODE,&dark,sizeof(dark));
    DwmSetWindowAttribute(window,DWMWA_CAPTION_COLOR,&bg,sizeof(bg));
    RECT owner,r;
    GetWindowRect(GetParent(window),&owner);
    GetWindowRect(window,&r);
    MONITORINFO mon{sizeof(mon)};
    if (!GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&mon))
        winError("无法读取显示器工作区");
    const auto& work=mon.rcWork;
    long width=r.right-r.left,height=r.bottom-r.top;
    int x=std::max(work.left,std::min((owner.left+owner.right-width)/2,work.right-width));
    int y=std::max(work.top,std::min((owner.top+owner.bottom-height)/2,work.bottom-height));
    SetWindowPos(window,nullptr,x,y,0,0,SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}
}
