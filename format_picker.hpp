#pragma once
#include "settings.hpp"
#include "picker_style.hpp"

namespace lr {
struct FormatPicker {
    VideoOptions& draft;
    bool replay;
    std::exception_ptr failure;

    bool selected(int id) const {
        if (id>=701 && id<=704) return resolutions[id-701].height==draft.height;
        if (id>=705 && id<=708) return frameRates[id-705]==draft.fps;
        return id==IDOK;
    }
    void draw(const DRAWITEMSTRUCT& item) const {
        using namespace panel;
        UINT dpi=GetDpiForWindow(item.hwndItem);
        Canvas c(item.hDC,item.rcItem,dpi);
        int w=MulDiv(item.rcItem.right,96,int(dpi)), h=MulDiv(item.rcItem.bottom,96,int(dpi));
        bool on=selected(int(item.CtlID));
        c.box(0,0,float(w),float(h),8,on ? TEAL : (item.itemState & ODS_SELECTED) ? DOWN : SURFACE);
        wchar_t title[32]{};
        GetWindowTextW(item.hwndItem,title,32);
        c.text(title,0,0,w,h,14,on ? DARK : TEXT,on ? 600 : 500,DT_CENTER);
        if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT)) c.focus();
    }
    INT_PTR handle(HWND h,UINT msg,WPARAM w,LPARAM l) {
        switch (msg) {
        case WM_INITDIALOG:
            stylePicker(h);
            SetDlgItemTextW(h,710,replay ? L"更改规格会清空未保存的回放，并重新开始缓存。" :
                L"低占用建议选 1280 × 720、30 FPS。码率在主界面调整。");
            return TRUE;
        case WM_DRAWITEM:
            draw(*reinterpret_cast<DRAWITEMSTRUCT*>(l));
            return TRUE;
        case WM_CTLCOLORDLG: case WM_CTLCOLORSTATIC: {
            int id=GetDlgCtrlID(HWND(l));
            auto color=id==710 && replay ? panel::TEAL : id==709 || id==710 ? panel::SECOND : panel::TEXT;
            SetTextColor(HDC(w),panel::rgb(color));
            SetBkColor(HDC(w),panel::rgb(panel::BG));
            SetDCBrushColor(HDC(w),panel::rgb(panel::BG));
            return INT_PTR(GetStockObject(DC_BRUSH));
        }
        case WM_COMMAND: {
            int id=LOWORD(w);
            if (id==IDCANCEL || id==IDOK) { EndDialog(h,id); return TRUE; }
            if (id>=701 && id<=704) {
                auto size=resolutions[id-701];
                draft.width=size.width;
                draft.height=size.height;
            } else if (id>=705 && id<=708) draft.fps=frameRates[id-705];
            else return FALSE;
            for (int i=701;i<=708;++i) InvalidateRect(GetDlgItem(h,i),nullptr,FALSE);
            return TRUE;
        }
        case WM_CLOSE: EndDialog(h,IDCANCEL); return TRUE;
        }
        return FALSE;
    }
    static INT_PTR CALLBACK proc(HWND h,UINT msg,WPARAM w,LPARAM l) {
        if (msg==WM_INITDIALOG) SetWindowLongPtrW(h,DWLP_USER,l);
        auto self=reinterpret_cast<FormatPicker*>(GetWindowLongPtrW(h,DWLP_USER));
        if (!self) return FALSE;
        try { return self->handle(h,msg,w,l); }
        catch (...) {
            self->failure=std::current_exception();
            EndDialog(h,IDCANCEL);
            return TRUE;
        }
    }
};
inline bool pickFormat(HWND owner,VideoOptions& draft,bool replay) {
    FormatPicker picker{draft,replay,{}};
    auto result=DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(700),owner,
                                FormatPicker::proc,LPARAM(&picker));
    if (result==-1) winError("打开视频规格失败");
    if (picker.failure) std::rethrow_exception(picker.failure);
    return result==IDOK;
}
}
