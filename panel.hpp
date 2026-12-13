#pragma once
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace panel {
using namespace Gdiplus;
using Ink = DWORD;
constexpr Ink BG = 0x101418, SURFACE = 0x20262d, HOVER = 0x2a333e, DOWN = 0x182128,
              TEXT = 0xf0f4f7, SECOND = 0xa3aeb9, DIM = 0x7a8894, EDGE = 0x283039,
              TEAL = 0x66e4c0, RED = 0xff686e, DARK = 0x18191d;
constexpr COLORREF rgb(Ink c) { return RGB((c >> 16) & 255, (c >> 8) & 255, c & 255); }
constexpr int W = 552, H = 460;
enum Id : int {
    Record = 200, Replay, Save, Fit, Bitrate, Duration, Sound, Pointer, Folder, Open,
    Play, Restore, Exit, Keybinds, InputSource, OutputFormat, ErrorLog
};
struct Box { Id id; int x, y, w, h; const wchar_t* label; };
constexpr Box buttons[] {
    {OutputFormat, 132, 7, 134, 32, L"分辨率与帧率"},
    {InputSource, 276, 7, 252, 32, L"选择录制源"},
    {Record,   334,  46, 194, 62, L"开始录制"},
    {Replay,    24, 144, 289, 34, L"即时回放"},
    {Save,     334, 146, 194, 62, L"保存回放"},
    {Fit,       24, 263, 177, 42, L"画面适配"},
    {Bitrate,  213, 263, 151, 42, L"视频码率"},
    {Duration, 376, 263, 152, 42, L"回放时长"},
    {Sound,     24, 318, 177, 36, L"录制声源"},
    {Pointer,  213, 317, 145, 39, L"录制鼠标"},
    {Keybinds, 376, 318, 152, 36, L"更改键位"},
    {Folder,    24, 377, 395, 38, L"更改保存位置"},
    {Open,     430, 377,  98, 38, L"打开目录"},
    {Play,     354, 419,  86, 31, L"播放上段"},
    {ErrorLog, 442, 419,  86, 31, L"报错日志"}
};

inline int px(int logical, UINT dpi) { return MulDiv(logical, int(dpi), 96); }

class Canvas {
    HDC dest, dc;
    HBITMAP bitmap;
    HGDIOBJ old;
    int width, height;
    UINT dpi;
    static Color color(Ink ink) { return Color(ink | 0xff000000); }
    int p(int v) const { return px(v, dpi); }
    float dip(float v) const { return v * dpi / 96.f; }
public:
    Canvas(HDC hdc, const RECT& r, UINT scale) :
        dest(hdc), dc(CreateCompatibleDC(hdc)), width(r.right-r.left), height(r.bottom-r.top), dpi(scale) {
        bitmap = CreateCompatibleBitmap(hdc,width,height);
        old = SelectObject(dc, bitmap);
        SetBkMode(dc, TRANSPARENT);
        SetDCBrushColor(dc, rgb(BG));
        RECT full{0,0,width,height};
        FillRect(dc, &full, HBRUSH(GetStockObject(DC_BRUSH)));
    }
    ~Canvas() {
        BitBlt(dest,0,0,width,height,dc,0,0,SRCCOPY);
        SelectObject(dc,old);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }
    void text(std::wstring_view s, int x,int y,int w,int h,int size,Ink ink,
              int weight = 400, UINT align = DT_LEFT, const wchar_t* font = L"Microsoft YaHei UI") {
        auto face = CreateFontW(-p(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, font);
        auto previous = SelectObject(dc,face);
        SetTextColor(dc, rgb(ink));
        RECT r{p(x),p(y),p(x+w),p(y+h)};
        DrawTextW(dc, s.data(), int(s.size()), &r, align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, previous);
        DeleteObject(face);
    }
    void box(float x, float y, float w, float h, float radius, Ink ink) {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.ScaleTransform(dip(1),dip(1));
        GraphicsPath path;
        float d = std::min({radius * 2, w, h});
        path.AddArc(x, y, d,d,180,90);
        path.AddArc(x+w-d, y, d,d,270,90);
        path.AddArc(x+w-d, y+h-d, d,d,0,90);
        path.AddArc(x, y+h-d, d,d,90,90);
        path.CloseFigure();
        SolidBrush b(color(ink));
        g.FillPath(&b,&path);
    }
    void dot(float x,float y,float r, Ink ink) {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        SolidBrush b(color(ink));
        g.FillEllipse(&b, dip(x-r),dip(y-r),dip(r*2),dip(r*2));
    }
    void line(int x,int y,int w,int h, Ink ink) {
        SetDCBrushColor(dc, rgb(ink));
        RECT r{p(x),p(y),p(x+w),p(y+h)};
        FillRect(dc,&r,HBRUSH(GetStockObject(DC_BRUSH)));
    }
    void glyph(Id icon, int x, int y, Ink ink) {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.ScaleTransform(dip(1),dip(1));
        g.TranslateTransform(float(x),float(y));
        Pen pen(color(ink),1.65f);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        pen.SetLineJoin(LineJoinRound);
        if (icon == Save) {
            g.DrawArc(&pen, 2,2,16,16,198,306);
            g.DrawLine(&pen,2,1,2,8);
            g.DrawLine(&pen,2,8,8,8);
            g.DrawLine(&pen,10,6,10,10);
            g.DrawLine(&pen,10,10,13,12);
        } else if (icon == Folder) {
            PointF pts[]{{1,4},{8,4},{10,6},{19,6},{19,17},{1,17},{1,4}};
            g.DrawLines(&pen,pts,7);
            g.DrawLine(&pen,1,9,19,9);
        } else if (icon == Keybinds) {
            g.DrawRectangle(&pen,0,3,21,14);
            for (int row : {7,10})
                for (int col : {4,8,12,16}) g.DrawLine(&pen,col,row,col+1,row);
            g.DrawLine(&pen,7,13,14,13);
        } else if (icon == Open) {
            g.DrawLine(&pen,4,16,16,4);
            g.DrawLine(&pen,6,4,16,4);
            g.DrawLine(&pen,16,4,16,14);
        } else {
            g.DrawLine(&pen,5,8,10,13);
            g.DrawLine(&pen,10,13,15,8);
        }
    }
    void toggle(int x, int y, bool on, bool disabled, bool hover) {
        box(float(x),float(y),38,22,11,
            disabled ? (on ? 0x31574f : 0x282f37) : on ? (hover ? 0x85eed2 : TEAL) : (hover ? 0x526171 : 0x3b4854));
        dot(float(x+(on ? 27 : 11)),float(y+11),8,disabled ? DIM : on ? 0x112c25 : TEXT);
    }
    void focus() {
        RECT r{1,1,width-1,height-1};
        DrawFocusRect(dc, &r);
    }
};
}
