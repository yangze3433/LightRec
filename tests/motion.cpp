#include <windows.h>
#include <dwmapi.h>
#include <cstdio>
#include <cstdlib>

// Produce real compositor updates without moving the user's pointer, taking
// focus, opening an application, or reading any other window's pixels.
int main(int argc, char** argv) {
    const int secs = argc > 1 ? std::atoi(argv[1]) : 14;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"LightRecTestStrip";
    if (!RegisterClassW(&wc)) return 1;
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
        wc.lpszClassName, L"", WS_POPUP, GetSystemMetrics(SM_CXSCREEN)-50, GetSystemMetrics(SM_CYSCREEN)-4,
        48, 3, nullptr, nullptr, wc.hInstance, nullptr);
    if (!window) return 2;
    SetWindowPos(window,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW|SWP_NOACTIVATE);
    HDC dc = GetDC(window);
    const auto start = GetTickCount64();
    unsigned frames = 0;
    for (; GetTickCount64() < start + secs * 1000ull; ++frames) {
        MSG m;
        while (PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&m);
        RECT all{0,0,48,3};
        const int x = frames % 43;
        RECT bar{x,0,x+6,3};
        SetDCBrushColor(dc,RGB(25,30,36));
        FillRect(dc,&all,HBRUSH(GetStockObject(DC_BRUSH)));
        SetDCBrushColor(dc,RGB(55,84,79));
        FillRect(dc,&bar,HBRUSH(GetStockObject(DC_BRUSH)));
        GdiFlush();
        if (FAILED(DwmFlush())) return 3;
    }
    ReleaseDC(window,dc);
    DestroyWindow(window);
    printf("strip frames=%u elapsed=%llums\n",frames,GetTickCount64()-start);
}
