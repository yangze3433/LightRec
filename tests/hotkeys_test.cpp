// Run on an isolated, never-shown desktop. SendMessage and SetKeyboardState affect
// only this fixture's windows/thread. No user keystrokes or live recorder settings.
#include "hotkeys.hpp"
#include "common.hpp"
#include <commctrl.h>
#include <objidl.h>
#include <gdiplus.h>
#include <fstream>
#include <functional>
#include <iostream>

namespace {
using namespace lr;
namespace fs = std::filesystem;
constexpr int record = 200, replay = 201, save = 202;
constexpr int first = 401, second = 402, third = 403, resetId = 404, statusId = 405;
HWND owner{};
std::function<void(HWND)> exercise;
std::exception_ptr failed;

void verify(bool condition, const char* context) {
    if (!condition) throw std::runtime_error(context);
}

void click(HWND dialog,int id) { SendDlgItemMessageW(dialog,id,BM_CLICK,0,0); }
std::wstring label(HWND dialog,int id) {
    wchar_t text[160];
    GetDlgItemTextW(dialog,id,text,160);
    return text;
}

void type(HWND dialog,int id,UINT mods,UINT vk) {
    click(dialog,id);
    HWND field = GetDlgItem(dialog,id);
    verify(GetFocus() == field,"field did not receive keyboard focus");
    BYTE state[256]{};
    state[VK_MENU] = (mods & MOD_ALT) ? 0x80 : 0;
    state[VK_CONTROL] = (mods & MOD_CONTROL) ? 0x80 : 0;
    state[VK_SHIFT] = (mods & MOD_SHIFT) ? 0x80 : 0;
    verify(SetKeyboardState(state) != FALSE,"test keyboard state");
    MSG msg{field,UINT((mods & MOD_ALT) ? WM_SYSKEYDOWN : WM_KEYDOWN),vk,1};
    if (!IsDialogMessageW(dialog,&msg)) DispatchMessageW(&msg);
    BYTE empty[256]{};
    verify(SetKeyboardState(empty) != FALSE,"clear test keyboard state");
}

void snapshot(HWND dialog,const wchar_t* path) {
    RECT client;
    GetClientRect(dialog,&client);
    auto dc = GetDC(dialog);
    auto mem = CreateCompatibleDC(dc);
    auto bitmap = CreateCompatibleBitmap(dc,client.right,client.bottom);
    auto old = SelectObject(mem,bitmap);
    RedrawWindow(dialog,nullptr,nullptr,RDW_INVALIDATE|RDW_UPDATENOW|RDW_ALLCHILDREN);
    BOOL painted = PrintWindow(dialog,mem,PW_CLIENTONLY);
    SelectObject(mem,old);
    DeleteDC(mem);
    ReleaseDC(dialog,dc);
    verify(painted != 0,"PrintWindow on key editor");
    {
        Gdiplus::Bitmap image(bitmap,nullptr);
        CLSID png{0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0x00,0x00,0xf8,0x1e,0xf3,0x2e}};
        verify(image.Save(path,&png) == Gdiplus::Ok,"save screenshot");
    }
    DeleteObject(bitmap);
}

void CALLBACK operate(HWND,UINT,UINT_PTR timer,DWORD) {
    auto dialog = GetWindow(owner,GW_ENABLEDPOPUP);
    if (!dialog || dialog == owner || !IsWindowVisible(dialog)) return;
    KillTimer(nullptr,timer);
    try {
        exercise(dialog);
    } catch (...) {
        failed = std::current_exception();
        if (dialog && dialog != owner) SendMessageW(dialog,WM_CLOSE,0,0);
    }
}

void CALLBACK timeout(HWND,UINT,UINT_PTR,DWORD) {
    auto dialog = GetWindow(owner,GW_ENABLEDPOPUP);
    if (!failed) failed = std::make_exception_ptr(std::runtime_error("editor test timed out"));
    if (dialog && dialog != owner) SendMessageW(dialog,WM_CLOSE,0,0);
}

void edit(Hotkeys& keys,bool expectSave,std::function<void(HWND)> step) {
    failed = {};
    exercise = std::move(step);
    verify(SetTimer(nullptr,0,50,operate) != 0,"create test timer");
    auto watchdog = SetTimer(nullptr,0,8000,timeout);
    bool saved = keys.edit(owner);
    KillTimer(nullptr,watchdog);
    if (failed) std::rethrow_exception(failed);
    verify(saved == expectSave,"unexpected dialog result");
}

void trialKeys(HWND d) {
    // Registrations may conflict across Windows desktops. The actual desktop
    // recorder can keep its existing keys while we exercise these high F keys.
    type(d,first,MOD_CONTROL|MOD_ALT,VK_F21);
    type(d,second,MOD_CONTROL|MOD_ALT,VK_F22);
    type(d,third,0,VK_F23);
}

void test() {
    fs::path path = fs::current_path() / L"hotkeys-test" / std::to_wstring(GetTickCount64()) / L"hotkeys.txt";
    auto instance = GetModuleHandleW(nullptr);
    owner = CreateWindowExW(0,L"Static",L"Key test",WS_OVERLAPPEDWINDOW|WS_VISIBLE,
                            160,160,550,480,nullptr,nullptr,instance,nullptr);
    verify(owner != nullptr,"create isolated owner");
    Hotkeys keys;
    keys.start(owner,path);
    auto ready = [&] { return std::array{keys.ready(record),keys.ready(replay),keys.ready(save)}; };
    const auto original = ready();
    verify(keys.label(record) == L"Ctrl + Alt + F9" && keys.label(replay) == L"Ctrl + Alt + F8"
           && keys.label(save) == L"Ctrl + Alt + F10","default labels");

    edit(keys,false,[&](HWND d) {
        verify(!keys.ready(record) && !keys.ready(replay) && !keys.ready(save),"shortcuts active during edit");
        snapshot(d,L"hotkeys-idle.png");
        type(d,first,0,'A');
        verify(label(d,first) == L"A" && label(d,statusId).find(L"全局占用") != std::wstring::npos,"unmodified letter");
        type(d,first,0,'8');
        verify(label(d,first) == L"8","digit");
        type(d,first,0,VK_SPACE);
        verify(label(d,first) == L"Space","space");
        type(d,first,0,VK_NUMPAD8);
        verify(label(d,first) == L"Num8","number pad");
        type(d,first,0,VK_ADD);
        verify(label(d,first) == L"Num+","number pad operator");
        type(d,first,0,VK_OEM_COMMA);
        verify(label(d,first) == L",","punctuation");
        type(d,first,0,VK_LEFT);
        verify(label(d,first) == L"←","arrow");
        type(d,second,MOD_CONTROL,VK_F12);
        verify(label(d,second) == keys.label(replay) && label(d,statusId).find(L"保留") != std::wstring::npos,"reserved F12");
        type(d,third,MOD_ALT,VK_F4);
        verify(label(d,third) == keys.label(save) && label(d,statusId).find(L"关闭") != std::wstring::npos,"reserved Alt+F4");
        type(d,first,0,VK_F6);
        type(d,first,0,VK_ESCAPE);
    });
    verify(keys.label(record) == L"Ctrl + Alt + F9" && ready() == original && !fs::exists(path),"cancel");
    edit(keys,true,[&](HWND d) {
        type(d,first,MOD_CONTROL|MOD_ALT,VK_F8);
        click(d,IDOK);
        verify(label(d,statusId).find(L"相同") != std::wstring::npos && !fs::exists(path),"duplicate accepted");
        snapshot(d,L"hotkeys-duplicate.png");
        trialKeys(d);
        click(d,IDOK);
    });
    edit(keys,true,[](HWND d) {
        type(d,first,MOD_CONTROL|MOD_ALT,VK_F22);
        type(d,second,MOD_CONTROL|MOD_ALT,VK_F21);
        click(d,IDOK);
    });
    verify(keys.label(record) == L"Ctrl + Alt + F22" && keys.label(replay) == L"Ctrl + Alt + F21"
           && keys.label(save) == L"F23","swapped shortcuts");
    keys.stop();

#ifndef LR_UI_TEST
    verify(RegisterHotKey(nullptr,500,MOD_NOREPEAT,VK_F23) != FALSE,"prepare competing global shortcut");
#endif
    keys.start(owner,path);
    verify(keys.label(save) == L"F23" && keys.ready(record) && keys.ready(replay),"read persisted settings");
#ifndef LR_UI_TEST
    verify(!keys.ready(save),"startup conflict not detected");
    edit(keys,false,[&](HWND d){
        type(d,first,MOD_CONTROL|MOD_SHIFT,VK_F24);
        click(d,IDOK);
        verify(label(d,statusId).find(L"占用") != std::wstring::npos && !keys.ready(record),"failed partial registration");
        snapshot(d,L"hotkeys-busy.png");
        SendMessageW(d,WM_CLOSE,0,0);
    });
    verify(keys.ready(record) && keys.ready(replay) && !keys.ready(save),"registration rollback");
    verify(UnregisterHotKey(nullptr,500) != FALSE,"release competing shortcut");
#endif
    edit(keys,true,[&](HWND d) {
        type(d,first,MOD_CONTROL|MOD_SHIFT,'K');
        type(d,second,MOD_ALT,VK_NUMPAD8);
        type(d,third,MOD_CONTROL|MOD_ALT|MOD_SHIFT,VK_SPACE);
        snapshot(d,L"hotkeys-custom.png");
        verify(label(d,first) == L"Ctrl + Shift + K" && label(d,second) == L"Alt + Num8"
              && label(d,third) == L"Ctrl+Alt+Shift+Space","custom labels");
#ifndef LR_UI_TEST
        trialKeys(d);
#endif
        click(d,IDOK);
    });
    verify(keys.ready(record) && keys.ready(replay) && keys.ready(save),"new keys active");
#ifdef LR_UI_TEST
    edit(keys,true,[](HWND d){
        type(d,first,0,'L');
        type(d,second,0,VK_NUMPAD8);
        type(d,third,0,VK_OEM_2);
        click(d,IDOK);
    });
    keys.stop();
    keys.start(owner,path);
    verify(keys.label(record)==L"L" && keys.label(replay)==L"Num8" && keys.label(save)==L"/","single key persistence");
#endif
    auto reset = [](HWND d) {
        click(d,resetId);
        verify(label(d,first) == L"Ctrl + Alt + F9" && label(d,second) == L"Ctrl + Alt + F8"
               && label(d,third) == L"Ctrl + Alt + F10","reset");
#ifndef LR_UI_TEST
        trialKeys(d);
#endif
        click(d,IDOK);
    };
    edit(keys,true,reset);
    keys.stop();

    std::ofstream(path) << "LightRec-Hotkeys-1\n3 120\n3 120\n3 121\n";
    bool rejected = false;
    try { keys.start(owner,path); }
    catch (const std::runtime_error& e) { rejected = wide(e.what()).find(L"无效") != std::wstring::npos; }
    verify(rejected && !keys.ready(record),"corrupt configuration accepted");
    edit(keys,false,[](HWND d){ click(d,IDCANCEL); });
    verify(!keys.ready(record),"cancel activated corrupt configuration");
    edit(keys,true,reset);
    verify(keys.ready(record),"explicit repair failed");

    const auto expected = keys.label(record);
    auto locked = CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    verify(locked != INVALID_HANDLE_VALUE,"lock test settings file");
    edit(keys,false,[](HWND d) {
        type(d,first,0,VK_F6);
        click(d,IDOK);
        verify(label(d,statusId).find(L"无法保存") != std::wstring::npos,"write failure hidden");
        click(d,IDCANCEL);
    });
    CloseHandle(locked);
    verify(keys.ready(record) && keys.label(record) == expected,"failed save changed live settings");
    keys.stop();
    keys.start(owner,path);
    verify(keys.label(record) == expected,"failed save changed disk");
    keys.stop();
    DestroyWindow(owner);
}
}

int main() {
    HDESK original = GetThreadDesktop(GetCurrentThreadId());
    auto name = std::wstring(L"LightRec-Keys-") + std::to_wstring(GetCurrentProcessId());
    HDESK isolated = CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
    if (!isolated || !SetThreadDesktop(isolated)) {
        std::cerr << "Could not enter isolated test desktop. Windows " << GetLastError() << '\n';
        return 1;
    }
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token,&input,nullptr) != Gdiplus::Ok) return 1;
    int result = 0;
    try {
        test();
        std::cout << "Hotkey editor tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << "FAILED: " << e.what() << '\n';
        result = 1;
    }
    Gdiplus::GdiplusShutdown(token);
    SetThreadDesktop(original);
    CloseDesktop(isolated);
    return result;
}
