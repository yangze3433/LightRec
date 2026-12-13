#include "hotkeys.hpp"
#include "error_log.hpp"
#include "panel.hpp"
#include <commctrl.h>
#include <dwmapi.h>
#include <fstream>

namespace lr {
namespace {
constexpr int dialogId = 400, firstRow = 401, resetId = 404, statusId = 405;
constexpr auto captureKey = WM_APP + 7;
constexpr auto header = "LightRec-Hotkeys-1";
constexpr auto help = L"支持单键或搭配 Ctrl、Alt、Shift。单键会被全局占用，可能影响打字和游戏。";
constexpr const wchar_t* actions[] = {L"录制",L"开关即时回放",L"保存回放"};
static_assert(panel::Replay == panel::Record + 1 && panel::Save == panel::Record + 2);

bool functionKey(UINT vk) { return vk >= VK_F1 && vk <= VK_F24; }
bool numKey(UINT vk) { return vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9; }
const wchar_t* namedKey(UINT vk) {
    switch (vk) {
    case VK_SPACE: return L"Space";
    case VK_ADD: return L"Num+";
    case VK_SUBTRACT: return L"Num-";
    case VK_MULTIPLY: return L"Num*";
    case VK_DIVIDE: return L"Num/";
    case VK_DECIMAL: return L"Num.";
    case VK_OEM_1: return L";";
    case VK_OEM_PLUS: return L"=";
    case VK_OEM_COMMA: return L",";
    case VK_OEM_MINUS: return L"-";
    case VK_OEM_PERIOD: return L".";
    case VK_OEM_2: return L"/";
    case VK_OEM_3: return L"\x60";
    case VK_OEM_4: return L"[";
    case VK_OEM_5: return L"\\";
    case VK_OEM_6: return L"]";
    case VK_OEM_7: return L"'";
    case VK_INSERT: return L"Ins";
    case VK_DELETE: return L"Del";
    case VK_HOME: return L"Home";
    case VK_END: return L"End";
    case VK_PRIOR: return L"PgUp";
    case VK_NEXT: return L"PgDn";
    case VK_LEFT: return L"←";
    case VK_RIGHT: return L"→";
    case VK_UP: return L"↑";
    case VK_DOWN: return L"↓";
    default: return nullptr;
    }
}
bool held(int vk) { return (GetKeyState(vk) & 0x8000) != 0; }

LRESULT CALLBACK keyField(HWND hwnd,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR) {
    if (msg == WM_GETDLGCODE && l && w != VK_TAB && w != VK_ESCAPE)
        return DLGC_WANTMESSAGE;
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        if (w == VK_RETURN) {
            SendMessageW(GetParent(hwnd),WM_COMMAND,IDOK,0);
        } else if (w != VK_SHIFT && w != VK_CONTROL && w != VK_MENU && !(l & (1 << 30))) {
            UINT mods = (held(VK_CONTROL) ? MOD_CONTROL : 0) | (held(VK_SHIFT) ? MOD_SHIFT : 0)
                      | (held(VK_MENU) ? MOD_ALT : 0) | (held(VK_LWIN) || held(VK_RWIN) ? MOD_WIN : 0);
            SendMessageW(GetParent(hwnd),captureKey,GetDlgCtrlID(hwnd),MAKELPARAM(mods,w));
        }
        return 0;
    }
    if (msg == WM_CHAR || msg == WM_SYSCHAR) return 0;
    if (msg == WM_SETCURSOR) {
        SetCursor(LoadCursorW(nullptr,IDC_HAND));
        return TRUE;
    }
    return DefSubclassProc(hwnd,msg,w,l);
}
}

const wchar_t* Hotkeys::Binding::error() const {
    if (vk == VK_F12 || (mods & MOD_WIN) || vk == VK_LWIN || vk == VK_RWIN)
        return L"F12 和 Win 键由系统保留，请换一个快捷键。";
    if (mods == MOD_ALT && vk == VK_F4) return L"Alt + F4 用于关闭窗口，请换一个快捷键。";
    if (mods & ~(MOD_CONTROL | MOD_SHIFT | MOD_ALT)) return L"组合键无效。";
    if (functionKey(vk) || numKey(vk) || namedKey(vk) || (vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z'))
        return nullptr;
    return L"请使用字母、数字、标点、空格、小键盘、方向键、导航键或 F 键。";
}

std::wstring Hotkeys::Binding::label() const {
    std::wstring name;
    if (mods & MOD_CONTROL) name += L"Ctrl + ";
    if (mods & MOD_ALT) name += L"Alt + ";
    if (mods & MOD_SHIFT) name += L"Shift + ";
    if (functionKey(vk)) name += std::format(L"F{}",vk - VK_F1 + 1);
    else if (numKey(vk)) name += std::format(L"Num{}",vk - VK_NUMPAD0);
    else if (auto text = namedKey(vk)) name += text;
    else name += wchar_t(vk);
    if (name.size() > 18) std::erase(name,L' ');
    return name;
}

void Hotkeys::start(HWND target, const std::filesystem::path& path) {
    target_ = target;
    path_ = path;
    keys_ = defaults;
    if (std::filesystem::exists(path)) {
        std::ifstream in(path,std::ios::binary);
        std::string version;
        Bindings read{};
        bool valid = (in >> version) && version == header;
        for (size_t i = 0; valid && i < read.size(); ++i) {
            auto& item = read[i];
            valid = (in >> item.mods >> item.vk) && !item.error()
                 && std::find(read.begin(),read.begin()+i,item) == read.begin()+i;
        }
        if (!valid || !(in >> std::ws).eof())
            throw std::runtime_error("快捷键文件无效，已暂停快捷键，请打开快捷键设置重新保存");
        keys_ = read;
    }
    for (size_t i = 0; i < keys_.size(); ++i) bind(i,keys_[i]);
}

bool Hotkeys::bind(size_t index,Binding binding) {
#ifdef LR_UI_TEST
    (void)binding; // The synthetic UI may run alongside the desktop recorder.
#else
    if (!RegisterHotKey(target_,panel::Record + int(index),binding.mods | MOD_NOREPEAT,binding.vk)) {
        DWORD error = GetLastError();
        if (error == ERROR_HOTKEY_ALREADY_REGISTERED) return false;
        winError("无法注册全局快捷键",error);
    }
#endif
    active_[index] = true;
    return true;
}

void Hotkeys::stop() {
    for (size_t i = 0; i < active_.size(); ++i) {
#ifndef LR_UI_TEST
        if (active_[i]) UnregisterHotKey(target_,panel::Record + int(i));
#endif
        active_[i] = false;
    }
}

std::wstring Hotkeys::label(int actionId) const { return keys_[actionId-panel::Record].label(); }
bool Hotkeys::ready(int actionId) const { return active_[actionId-panel::Record]; }

void Hotkeys::commit(const Bindings& next) {
    for (size_t i = 0; i < next.size(); ++i) {
        if (auto error = next[i].error()) throw std::runtime_error(utf8(error));
        for (size_t j = 0; j < i; ++j)
            if (next[i] == next[j])
                throw std::runtime_error(utf8(std::format(L"“{}”和“{}”不能使用相同的快捷键。",actions[j],actions[i])));
    }
    for (size_t i = 0; i < next.size(); ++i) {
        if (!bind(i,next[i]))
            throw std::runtime_error(utf8(std::format(L"{} 已被其他程序占用，请更改“{}”。",next[i].label(),actions[i])));
    }

    std::error_code ec;
    std::filesystem::create_directories(path_.parent_path(),ec);
    if (ec) winError("无法创建快捷键目录",ec.value());
    auto tmp = path_.wstring() + L".new";
    std::ofstream file(std::filesystem::path(tmp),std::ios::binary);
    file << header << '\n';
    for (const auto& key : next) file << key.mods << ' ' << key.vk << '\n';
    file.close();
    if (!file) throw std::runtime_error("无法写入快捷键文件，请检查保存权限和可用空间。");
    if (!MoveFileExW(tmp.c_str(),path_.c_str(),MOVEFILE_REPLACE_EXISTING))
        winError("无法保存快捷键");
    keys_ = next;
}

struct Hotkeys::Editor {
    Hotkeys& host;
    Bindings draft;
    HWND window{};
    bool error{};
    std::exception_ptr failure{};

    void status(const wchar_t* message,bool alert) {
        error = alert;
        SetDlgItemTextW(window,statusId,message);
    }
    void display() {
        for (size_t i = 0; i < draft.size(); ++i)
            SetDlgItemTextW(window,firstRow + int(i),draft[i].label().c_str());
    }
    void init() {
        BOOL dark = TRUE;
        COLORREF bg = panel::rgb(panel::BG);
        DwmSetWindowAttribute(window,DWMWA_USE_IMMERSIVE_DARK_MODE,&dark,sizeof(dark));
        DwmSetWindowAttribute(window,DWMWA_CAPTION_COLOR,&bg,sizeof(bg));
        RECT parent,client;
        GetWindowRect(GetParent(window),&parent);
        GetWindowRect(window,&client);
        SetWindowPos(window,nullptr,(parent.left+parent.right-client.right+client.left)/2,
                     (parent.top+parent.bottom-client.bottom+client.top)/2,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        for (int row = firstRow; row < resetId; ++row)
            if (!SetWindowSubclass(GetDlgItem(window,row),keyField,0,0))
                winError("无法初始化快捷键输入");
        display();
        status(help,false);
    }

    void draw(const DRAWITEMSTRUCT& item) const {
        using namespace panel;
        const UINT dpi = GetDpiForWindow(window);
        Canvas c(item.hDC,item.rcItem,dpi);
        int w = MulDiv(item.rcItem.right,96,int(dpi)), h = MulDiv(item.rcItem.bottom,96,int(dpi));
        bool active = (item.itemState & ODS_FOCUS) != 0;
        bool pressed = (item.itemState & ODS_SELECTED) != 0;
        bool save = item.CtlID == IDOK;
        bool field = item.CtlID >= firstRow && item.CtlID < resetId;
        auto fill = save ? (pressed ? 0x4dbf9e : TEAL) : pressed ? DOWN : active ? HOVER : SURFACE;
        auto fg = save ? DARK : active && field ? TEAL : TEXT;
        c.box(0,0,float(w),float(h),8,active && field ? TEAL : fill);
        if (active && field) c.box(1,1,float(w-2),float(h-2),7,fill);
        wchar_t title[64]{};
        GetWindowTextW(item.hwndItem,title,64);
        c.text(title,0,0,w,h,14,fg,save ? 600 : 500,DT_CENTER);
        if (active && !field && !(item.itemState & ODS_NOFOCUSRECT)) c.focus();
    }

    INT_PTR handle(UINT msg,WPARAM w,LPARAM l) {
        switch (msg) {
        case WM_INITDIALOG: init(); return TRUE;
        case WM_CTLCOLORDLG: case WM_CTLCOLORSTATIC: {
            HDC dc = HDC(w);
            auto color = panel::TEXT;
            if (GetDlgCtrlID(HWND(l)) == statusId) color = error ? panel::RED : panel::SECOND;
            SetTextColor(dc,panel::rgb(color));
            SetBkColor(dc,panel::rgb(panel::BG));
            SetDCBrushColor(dc,panel::rgb(panel::BG));
            return INT_PTR(GetStockObject(DC_BRUSH));
        }
        case WM_DRAWITEM: draw(*reinterpret_cast<const DRAWITEMSTRUCT*>(l)); return TRUE;
        case captureKey: {
            if (w < firstRow || w >= resetId) return FALSE;
            Binding key{LOWORD(l),HIWORD(l)};
            if (auto reason = key.error()) {
                status(reason,true);
            } else {
                draft[w-firstRow] = key;
                SetDlgItemTextW(window,int(w),key.label().c_str());
                status(help,false);
            }
            return TRUE;
        }
        case WM_COMMAND: {
            int id = LOWORD(w);
            if (id >= firstRow && id < resetId) {
                SetFocus(GetDlgItem(window,id));
            } else if (id == resetId) {
                draft = defaults;
                display();
                status(L"已填入默认键位，点击保存后生效。",false);
            } else if (id == IDCANCEL) {
                EndDialog(window,IDCANCEL);
            } else if (id == IDOK) {
                try {
                    host.commit(draft);
                    EndDialog(window,IDOK);
                } catch (const std::exception& e) {
                    host.stop(); // Release any new keys reserved before a conflict or write failure.
                    const auto text = wide(e.what());
                    logError("快捷键",text);
                    status(text.c_str(),true);
                }
            }
            return TRUE;
        }
        case WM_CLOSE: EndDialog(window,IDCANCEL); return TRUE;
        }
        return FALSE;
    }

    static INT_PTR CALLBACK proc(HWND h,UINT msg,WPARAM w,LPARAM l) {
        if (msg == WM_INITDIALOG) {
            SetWindowLongPtrW(h,DWLP_USER,l);
            reinterpret_cast<Editor*>(l)->window = h;
        }
        auto self = reinterpret_cast<Editor*>(GetWindowLongPtrW(h,DWLP_USER));
        if (!self) return FALSE;
        try {
            return self->handle(msg,w,l);
        } catch (...) {
            self->failure = std::current_exception();
            EndDialog(h,IDCANCEL);
            return TRUE;
        }
    }
};

bool Hotkeys::edit(HWND owner) {
    // Suspending all three also allows swapping two shortcuts without a false conflict.
    auto previous = active_;
    stop();
    Editor editor{*this,keys_};
    auto result = DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(dialogId),owner,
                                  Editor::proc,LPARAM(&editor));
    if (result == IDOK) return true;
    DWORD error = GetLastError();
    bool restored = true;
    for (size_t i = 0; i < previous.size(); ++i)
        if (previous[i] && !bind(i,keys_[i])) restored = false;
    if (!restored) throw std::runtime_error("原快捷键已被占用，请打开快捷键设置重新选择");
    if (editor.failure) std::rethrow_exception(editor.failure);
    if (result == -1) winError("无法打开快捷键设置",error);
    return false;
}
}
