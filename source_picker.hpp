#pragma once
#include "common.hpp"
#include "picker_style.hpp"
#include "video.hpp"
#include <dwmapi.h>
#include <optional>

namespace lr {
struct SourcePicker {
    static constexpr int monitors=601, windows=602, refreshId=603, listId=604, statusId=605;
    struct Entry {
        std::wstring title, monitor;
        HWND window{};
        DWORD pid{};
    };
    const VideoOptions& current;
    bool replay;
    int mode;
    HWND window{},list{};
    std::vector<Entry> items;
    std::optional<Entry> result;
    std::exception_ptr failure;
    bool error{};

    SourcePicker(const VideoOptions& video,bool active)
        : current(video), replay(active), mode(video.window ? windows : monitors) {}

    bool same(const Entry& e) const {
        return current.monitor==e.monitor && current.window==uintptr_t(e.window) && current.process==e.pid;
    }
    const Entry* selection() const {
        auto i=size_t(SendMessageW(list,LB_GETCURSEL,0,0));
        return i<items.size() ? &items[i] : nullptr;
    }
    void status(const wchar_t* hint,bool invalid=false) {
        error=invalid;
        SetDlgItemTextW(window,statusId,hint);
        EnableWindow(GetDlgItem(window,IDOK),!invalid && selection());
    }
    void update() {
        auto e=selection();
        if (!e) {
            status(!items.empty() ? L"请选择一个录制源。" :
                mode==windows ? L"没有可选窗口。打开游戏或程序后，请刷新列表。" : L"未找到显示器，请刷新列表。");
            return;
        }
        if (e->window) {
            DWORD pid{};
            GetWindowThreadProcessId(e->window,&pid);
            if (pid!=e->pid || !IsWindowVisible(e->window)) {
                status(L"窗口已关闭或隐藏，请刷新列表。",true);
                return;
            }
            if (IsIconic(e->window)) {
                status(L"请先还原最小化的窗口，再刷新列表。",true);
                return;
            }
        }
        status(same(*e) ? L"正在使用此录制源。" : replay ?
            L"切换后会清空未保存的回放，并重新开始缓存。" : L"切换画面不会改变录制声源。");
    }
    void refresh() {
        std::optional<Entry> previous;
        if (auto e=selection()) previous=*e;
        SendMessageW(list,WM_SETREDRAW,FALSE,0);
        SendMessageW(list,LB_RESETCONTENT,0,0);
        items.clear();
        auto dataPtr = reinterpret_cast<LPARAM>(&items);
        if (mode==monitors) EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR h,HDC,LPRECT,LPARAM data) -> BOOL {
            MONITORINFOEXW m{};
            m.cbSize = sizeof(m);
            if (!GetMonitorInfoW(h,&m)) return TRUE;
            const bool primary = (m.dwFlags & MONITORINFOF_PRIMARY) != 0;
            auto& entries = *reinterpret_cast<std::vector<Entry>*>(data);
            std::wstring title = primary ? L"主显示器" : std::wstring(m.szDevice).substr(4);
            entries.push_back({title + std::format(L"  {} × {}",m.rcMonitor.right-m.rcMonitor.left,
                              m.rcMonitor.bottom-m.rcMonitor.top),primary ? L"" : m.szDevice});
            return TRUE;
        },dataPtr);
        else EnumWindows([](HWND h,LPARAM data) -> BOOL {
            DWORD pid{};
            GetWindowThreadProcessId(h,&pid);
            if (pid == GetCurrentProcessId() || !IsWindowVisible(h) || h == GetShellWindow() ||
                (GetWindowLongPtrW(h,GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) return TRUE;
            DWORD hidden{};
            DwmGetWindowAttribute(h,DWMWA_CLOAKED,&hidden,sizeof(hidden));
            wchar_t title[160]{};
            if (!hidden && GetWindowTextW(h,title,160)) {
                auto& entries = *reinterpret_cast<std::vector<Entry>*>(data);
                entries.push_back({title,L"",h,pid});
            }
            return TRUE;
        },dataPtr);

        int choice=-1;
        for (const auto& e:items) {
            int i=int(SendMessageW(list,LB_ADDSTRING,0,LPARAM(e.title.c_str())));
            if (i<0) throw std::runtime_error("无法显示录制源列表");
            if (previous ? previous->monitor==e.monitor && previous->window==e.window && previous->pid==e.pid : same(e))
                choice=i;
        }
        SendMessageW(list,LB_SETCURSEL,WPARAM(choice),0);
        SendMessageW(list,WM_SETREDRAW,TRUE,0);
        InvalidateRect(list,nullptr,TRUE);
        for (int id:{monitors,windows}) InvalidateRect(GetDlgItem(window,id),nullptr,FALSE);
        update();
    }
    void init() {
        list=GetDlgItem(window,listId);
        stylePicker(window);
        const UINT dpi=GetDpiForWindow(window);
        SendMessageW(list,LB_SETITEMHEIGHT,0,panel::px(36,dpi));
        refresh();
    }

    void draw(const DRAWITEMSTRUCT& item) const {
        using namespace panel;
        UINT dpi = GetDpiForWindow(window);
        auto rect = item.rcItem;
        int w=MulDiv(rect.right-rect.left,96,int(dpi)),h=MulDiv(rect.bottom-rect.top,96,int(dpi));
        bool focus = (item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT);
        bool pressed = (item.itemState & ODS_SELECTED)!=0;
        int id = int(item.CtlID);
        Canvas c(item.hDC,rect,dpi);
        if (id==listId) {
            if (item.itemID>=items.size()) return;
            const auto& e=items[item.itemID];
            bool minimized=e.window && IsIconic(e.window);
            auto bg=pressed ? 0x193932u : SURFACE;
            c.line(0,0,w,h,bg);
            c.dot(18,float(h)/2,7,pressed ? TEAL : DIM);
            c.dot(18,float(h)/2,6,bg);
            if (pressed) c.dot(18,float(h)/2,4,TEAL);
            bool active=same(e);
            c.text(e.title,36,0,w-(minimized || active ? 114 : 48),h,14,minimized ? DIM : pressed ? TEAL : TEXT);
            if (minimized || active)
                c.text(minimized ? L"已最小化" : L"当前",w-74,0,62,h,13,minimized ? DIM : TEAL,500,DT_RIGHT);
        } else {
            bool disabled=(item.itemState & ODS_DISABLED)!=0;
            bool active=!disabled && (id==mode || id==IDOK);
            c.box(0,0,float(w),float(h),8,active ? TEAL : pressed ? DOWN : SURFACE);
            wchar_t title[48]{};
            GetWindowTextW(item.hwndItem,title,48);
            c.text(title,0,0,w,h,14,disabled ? DIM : active ? DARK : TEXT,active ? 600 : 500,DT_CENTER);
        }
        if (focus) c.focus();
    }
    INT_PTR handle(UINT msg,WPARAM w,LPARAM l) {
        switch (msg) {
        case WM_INITDIALOG: init(); return TRUE;
        case WM_DRAWITEM: {
            auto& item=*reinterpret_cast<DRAWITEMSTRUCT*>(l);
            int state=SaveDC(item.hDC);
            OffsetViewportOrgEx(item.hDC,item.rcItem.left,item.rcItem.top,nullptr);
            draw(item);
            RestoreDC(item.hDC,state);
            return TRUE;
        }
        case WM_CTLCOLORDLG: case WM_CTLCOLORSTATIC: case WM_CTLCOLORLISTBOX: {
            HDC dc=HDC(w);
            int id=GetDlgCtrlID(HWND(l));
            auto fg = id==statusId ? (error ? panel::RED : panel::SECOND) :
                      panel::TEXT;
            auto bg = msg==WM_CTLCOLORLISTBOX ? panel::SURFACE : panel::BG;
            SetTextColor(dc,panel::rgb(fg));
            SetBkColor(dc,panel::rgb(bg));
            SetDCBrushColor(dc,panel::rgb(bg));
            return INT_PTR(GetStockObject(DC_BRUSH));
        }

        case WM_COMMAND: {
            int id=LOWORD(w);
            if (id==IDCANCEL) EndDialog(window,IDCANCEL);
            else if (id==monitors || id==windows) {
                if (mode!=id) { mode=id; refresh(); }
            } else if (id==refreshId) refresh();
            else if (id==listId && HIWORD(w)==LBN_SELCHANGE) update();
            else if (id==IDOK || (id==listId && HIWORD(w)==LBN_DBLCLK)) {
                update();
                if (auto e=selection(); e && !error) {
                    result=*e;
                    EndDialog(window,IDOK);
                }
            }
            return TRUE;
        }
        case WM_CLOSE: EndDialog(window,IDCANCEL); return TRUE;
        }
        return FALSE;
    }
    static INT_PTR CALLBACK proc(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
        if (msg==WM_INITDIALOG) {
            SetWindowLongPtrW(hwnd,DWLP_USER,l);
            reinterpret_cast<SourcePicker*>(l)->window=hwnd;
        }
        auto self=reinterpret_cast<SourcePicker*>(GetWindowLongPtrW(hwnd,DWLP_USER));
        if (!self) return FALSE;
        try { return self->handle(msg,w,l); }
        catch (...) {
            self->failure=std::current_exception();
            EndDialog(hwnd,IDCANCEL);
            return TRUE;
        }
    }
};

inline std::optional<SourcePicker::Entry> pickSource(HWND owner,const VideoOptions& video,bool replay) {
    SourcePicker picker(video,replay);
    auto result=DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(600),owner,
                                SourcePicker::proc,LPARAM(&picker));
    if (result==-1) winError("打开录制源失败");
    if (picker.failure) std::rethrow_exception(picker.failure);
    return std::move(picker.result);
}
}
