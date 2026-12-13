#include "common.hpp"
#include "error_log.hpp"
#include "panel.hpp"
#include "hotkeys.hpp"
#include "sound_picker.hpp"
#include "source_picker.hpp"
#include "format_picker.hpp"
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <utility>

namespace {
using namespace panel;
#ifdef LR_UI_TEST
constexpr auto CLASS = L"LightRec.Synthetic";
constexpr auto TITLE = L"轻录  ·  接口测试";
#else
constexpr auto CLASS = L"LightRec.Desktop";
constexpr auto TITLE = L"轻录  ·  LightRec";
#endif
constexpr auto UPDATE = WM_APP + 1, TRAY = WM_APP + 2;
constexpr DWORD STYLE = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
constexpr int TIMER_NOTICE = 1;

std::wstring duration(int64_t frames,int fps) {
    const auto s = frames / fps;
    return std::format(L"{:02}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60);
}

class Menu {
    HMENU handle = CreatePopupMenu();
public:
    Menu() { if (!handle) lr::winError("创建菜单失败"); }
    ~Menu() { DestroyMenu(handle); }
    void item(UINT id, const std::wstring& text, bool checked = false, bool disabled = false) {
        AppendMenuW(handle, MF_STRING | (checked ? MF_CHECKED : 0) | (disabled ? MF_GRAYED : 0), id, text.c_str());
    }
    void line() { AppendMenuW(handle, MF_SEPARATOR, 0, nullptr); }
    int show(HWND hwnd, POINT p, UINT alignment = TPM_LEFTALIGN) {
        SetForegroundWindow(hwnd);
        int result = TrackPopupMenuEx(handle, TPM_RETURNCMD | TPM_RIGHTBUTTON | alignment, p.x, p.y, hwnd, nullptr);
        PostMessageW(hwnd, WM_NULL, 0, 0);
        return result;
    }
};

struct App {
    HINSTANCE instance;
    HWND hwnd{};
    HWND hover{};
    UINT dpi = 96;
    UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    lr::Options options = lr::defaults();
    lr::Status status;
    std::unique_ptr<lr::Engine> engine;
    bool inTray = false;
    bool closing = false;
    bool failed = false;
    bool trayError = false;
    std::wstring notice;
    std::filesystem::path lastFile;
    lr::Hotkeys keys;
    bool restarting = false;
    std::wstring sourceName = L"主显示器";
    explicit App(HINSTANCE inst) : instance(inst) {}

    HWND button(Id id) const { return GetDlgItem(hwnd, int(id)); }
    bool locked() const { return closing || status.active(); }
    bool canSave() const { return status.replay && status.buffered > 0 && !status.saving && !closing; }
    bool enabled(Id id) const {
        if (closing || restarting) return false;
        if (id == InputSource || id == OutputFormat || id == Sound) return !status.recording && !status.starting && !status.saving;
        if (id == Record || id == Replay) return !status.starting;
        if (id == Save) return canSave();
        if (id == Play) return !lastFile.empty();
        return id == Open || id == ErrorLog || id == Keybinds || !locked();
    }
    std::wstring key(Id id) const {
        if (keys.ready(id) || !IsWindowEnabled(hwnd)) return keys.label(id);
        return L"未启用 · 请更改键位";
    }
    HICON icon(int resource, int size) const {
        return static_cast<HICON>(LoadImageW(instance,MAKEINTRESOURCEW(resource),IMAGE_ICON,
                                             size,size,LR_SHARED));
    }
    std::wstring mode() const {
        if (closing) return L"正在退出";
        if (status.starting) return L"正在准备";
        if (status.recording) return status.replay ? L"录制与回放中" : L"正在录制";
        if (status.replay) return L"回放缓存中";
        return L"待机";
    }
    void tray(bool create) {
        NOTIFYICONDATAW data{sizeof(data)};
        data.hWnd = hwnd;
        data.uID = 1;
        data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        data.uCallbackMessage = TRAY;
        int id = status.recording ? 102 : status.replay ? 103 : 101;
        data.hIcon = icon(id, GetSystemMetricsForDpi(SM_CXSMICON,dpi));
        std::wstring tip = L"轻录 · " + mode() + L"\n右键查看录制与回放操作";
        if (status.recording || status.replay)
            tip = std::format(L"轻录 · {}\n{} · {}p {} FPS\n{}",
                mode(),lr::encoderLabel(status.encoder),options.video.height,options.video.fps,
                lr::wide(status.device.substr(0,status.device.find(" | "))));
        wcsncpy_s(data.szTip, tip.c_str(), _TRUNCATE);
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, LPARAM(data.hIcon));
        if (Shell_NotifyIconW(create ? NIM_ADD : NIM_MODIFY,&data)) {
            inTray = true;
            trayError = false;
        } else {
            if (!trayError) lr::logError("托盘",L"系统托盘不可用");
            inTray = false;
            trayError = true;
            if (!IsWindowVisible(hwnd) && !create) restore();
        }
    }

    void message(std::wstring text, bool isError, bool alert = true, std::string_view area = "界面",
                 lr::Encoder encoder = lr::Encoder::None) {
        if (isError) {
            lr::logError(area,text,&options.video,encoder == lr::Encoder::None ? status.encoder : encoder);
            // Keep the notification concise. The log retains every diagnostic field.
            if (auto sep = text.find(L" | "); sep != text.npos) text.resize(sep);
        }
        notice = std::move(text);
        failed = isError;
        InvalidateRect(button(ErrorLog),nullptr,FALSE);
        KillTimer(hwnd, TIMER_NOTICE);
        if (!failed && IsWindowVisible(hwnd)) SetTimer(hwnd, TIMER_NOTICE, 6000, nullptr);
        if (closing && isError) {
            MessageBoxW(hwnd, notice.c_str(), L"轻录 · 保存问题", MB_ICONERROR);
        } else if (alert && inTray && !IsWindowVisible(hwnd)) {
            NOTIFYICONDATAW data{sizeof(data)};
            data.hWnd = hwnd;
            data.uID = 1;
            data.uFlags = NIF_INFO;
            data.dwInfoFlags = (failed ? NIIF_ERROR : NIIF_INFO) | NIIF_NOSOUND;
            wcscpy_s(data.szInfoTitle, L"轻录");
            wcsncpy_s(data.szInfo, notice.c_str(), _TRUNCATE);
            Shell_NotifyIconW(NIM_MODIFY,&data);
        }
        InvalidateRect(hwnd,nullptr,FALSE);
    }
    void restore() {
        if (!IsWindowEnabled(hwnd)) {
            SetForegroundWindow(GetLastActivePopup(hwnd));
            return;
        }
        ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
        redraw();
    }
    void minimize() {
        if (inTray) ShowWindow(hwnd, SW_HIDE);
        else ShowWindow(hwnd, SW_MINIMIZE);
    }

    void layout() {
        for (const auto& r : buttons) {
            SetWindowPos(button(r.id),nullptr,px(r.x,dpi),px(r.y,dpi),px(r.w,dpi),px(r.h,dpi),
                         SWP_NOZORDER|SWP_NOACTIVATE);
        }
    }
    void redraw() {
        for (const auto& r : buttons) {
            auto control = button(r.id);
            bool allow = enabled(r.id);
            if (bool(IsWindowEnabled(control)) != allow) EnableWindow(control,allow);
        }
        if (IsWindowVisible(hwnd) && !IsIconic(hwnd))
            RedrawWindow(hwnd,nullptr,nullptr,RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
    void update() {
        auto last = std::move(status);
        status = engine->status();
        auto notices = engine->notices();
        bool modeChanged = status.recording != last.recording || status.replay != last.replay || status.starting != last.starting;
        if (modeChanged) {
            tray(false);
            SetWindowTextW(button(Record),status.recording ? L"停止录制" : L"开始录制");
            SetWindowTextW(button(Replay),status.replay ? L"关闭即时回放" : L"开启即时回放");
        }
        for (auto& n : notices) {
            auto msg = lr::wide(n.message);
            if (n.logOnly) {
                lr::logError("编码警告",msg,&options.video,n.encoder);
                continue;
            }
            if (!n.file.empty()) {
                msg += L"    " + n.file.filename().wstring();
                lastFile = n.file;
                EnableWindow(button(Play),TRUE);
                ShowWindow(button(Play),SW_SHOWNOACTIVATE);
            }
            auto encoder = n.encoder == lr::Encoder::None ? status.encoder : n.encoder;
            message(std::move(msg), n.error, true, "录制与回放",
                    encoder == lr::Encoder::None ? last.encoder : encoder);
        }
        if (restarting && !status.active() && !closing) {
            restarting = false;
            engine->send(lr::Action::Replay,options);
        }
        if (status.exited) {
            DestroyWindow(hwnd);
            return;
        }
        if (modeChanged || status.saving != last.saving || (last.buffered > 0) != (status.buffered > 0)) {
            redraw();
        } else if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
            InvalidateRect(hwnd,nullptr,FALSE);
        }
    }

    void change(Id id) {
        auto next = options;
        if (id == panel::Folder) {
            auto selected = lr::chooseFolder(hwnd,options.folder);
            if (!selected) return;
            next.folder = *selected;
        } else if (id == Pointer) {
            next.video.pointer = !options.video.pointer;
        } else {
            Menu menu;
            if (id == Fit) {
                menu.item(1,L"完整画面 · 等比缩放",!options.video.crop);
                menu.item(2,L"裁切铺满 · 居中裁剪",options.video.crop);
            } else if (id == Bitrate) {
                for (int rate : lr::rates)
                    menu.item(rate, std::format(L"{} Mbps",rate),options.video.mbps == rate);
            } else if (id == Duration) {
                for (int secs : lr::durations)
                    menu.item(secs, std::format(L"{} 秒",secs),options.replaySeconds == secs);
            }
            RECT pos;
            GetWindowRect(button(id), &pos);
            int choice = menu.show(hwnd,{pos.left,pos.bottom});
            if (!choice) return;
            if (id == Fit) next.video.crop = choice == 2;
            if (id == Bitrate) next.video.mbps = choice;
            if (id == Duration) next.replaySeconds = choice;
        }
        if (locked()) return; // A global hotkey may have arrived while a folder dialog was open.
        lr::saveOptions(next);
        options = std::move(next);
        notice.clear();
        failed = false;
        redraw();
    }

    void chooseSource() {
        const auto choice=lr::pickSource(hwnd,options.video,status.replay);
        if (!choice || !enabled(InputSource)) return;
        auto& v=options.video;
        const auto& e=*choice;
        if (v.monitor == e.monitor && v.window == uintptr_t(e.window) && v.process == e.pid) return;
        v.monitor = e.monitor;
        v.window = uintptr_t(e.window);
        v.process = e.pid;
        sourceName = e.title;
        if (status.replay) {
            restarting = true;
            engine->send(lr::Action::Replay,options);
        }
        message(L"录制源已切换到 " + sourceName,false);
        redraw();
    }

    void invoke(Id id) {
        if (id == Restore) { restore(); return; }
        if (closing) return;
        if (id == Exit) {
            closing = true;
            engine->send(lr::Action::Exit);
            redraw();
            return;
        }
        if (!enabled(id)) {
            if (id == Save) message(status.replay ? L"请等待缓存或上一次保存完成" :
                L"请先开启即时回放    " + key(Replay), true);
            return;
        }
        switch (id) {
        case Record: case Replay: case Save:
            notice.clear();
            failed = false;
            engine->send(id == Record ? lr::Action::Record : id == Replay ? lr::Action::Replay : lr::Action::Save, options);
            break;
        case OutputFormat: case Sound: {
            if (!IsWindowVisible(hwnd)) restore();
            auto next = options;
            if (id==OutputFormat) {
                if (!lr::pickFormat(hwnd,next.video,status.replay) ||
                    (next.video.height==options.video.height && next.video.fps==options.video.fps)) break;
            } else if (!lr::pickSound(hwnd,next.audio,status.replay) || next.audio == options.audio) break;
            if (!enabled(id)) break;
            lr::saveOptions(next);
            options = std::move(next);
            if (status.replay) {
                restarting = true;
                engine->send(lr::Action::Replay,options);
            }
            message(id==OutputFormat ? std::format(L"视频规格已保存 · {}p  {} FPS",options.video.height,options.video.fps) : L"声源已保存 · " + audioName(),false);
            redraw();
            break;
        }
        case Fit: case Bitrate: case Duration: case Pointer: case panel::Folder:
            change(id); break;
        case InputSource:
            if (!IsWindowVisible(hwnd)) restore();
            chooseSource();
            break;
        case Keybinds:
            if (!IsWindowEnabled(hwnd)) break;
            if (!IsWindowVisible(hwnd)) restore();
            if (keys.edit(hwnd)) message(L"快捷键已保存，即刻生效", false);
            redraw();
            break;
        case Open: lr::openFolder(hwnd,options.folder); break;
        case ErrorLog: {
            const auto log = lr::errorLogPath();
            if (!lr::fs::exists(log)) {
                message(L"暂无报错日志，发生错误时会自动记录。",false);
            } else if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd,L"open",log.c_str(),nullptr,nullptr,SW_SHOWNORMAL)) <= 32) {
                lr::openFolder(hwnd,log.parent_path());
            }
            break;
        }
        case Play:
            if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd,L"open",lastFile.c_str(),nullptr,nullptr,SW_SHOWNORMAL)) <= 32)
                throw std::runtime_error("无法播放，请检查文件和默认播放器");
            break;
        default: break;
        }
    }

    void trayMenu() {
        Menu menu;
        menu.item(Restore,L"显示轻录");
        menu.line();
        menu.item(Record,(status.recording ? L"停止录制\t" : L"开始录制\t") + key(Record),false,!enabled(Record));
        menu.item(Replay,L"即时回放\t" + key(Replay),status.replay,!enabled(Replay));
        menu.item(Save,L"保存回放\t" + key(Save),false,!canSave());
        menu.line();
        menu.item(OutputFormat,L"视频规格",false,!enabled(OutputFormat));
        menu.item(InputSource,L"选择录制源",false,!enabled(InputSource));
        menu.item(Sound,L"录制声源",false,!enabled(Sound));
        menu.item(Keybinds,L"更改键位");
        menu.item(Open,L"打开保存目录");
        if (!lastFile.empty()) menu.item(Play,L"播放上段");
        menu.item(ErrorLog,L"报错日志");
        menu.line();
        menu.item(Exit,status.recording ? L"保存录制并退出" : L"退出轻录");
        POINT p;
        GetCursorPos(&p);
        int chosen = menu.show(hwnd,p,TPM_BOTTOMALIGN);
        if (chosen) invoke(Id(chosen));
    }

    std::wstring audioName() const {
        const auto& a = options.audio;
        std::wstring s = a.system ? L"系统" : a.apps.empty() ? L"" : std::format(L"{} 应用",a.apps.size());
        if (a.mic) s += s.empty() ? L"麦克风" : L"+麦克风";
        return s.empty() ? L"关闭" : s;
    }

    void drawAudioLevel(Canvas& c) const {
        if (!status.recording && !status.replay) return;
        if (!options.audio.enabled()) {
            c.text(L"未录制声音",24,101,230,22,12,DIM);
            return;
        }
        const int db = status.audioPeak ? int(std::round(20 * std::log10(status.audioPeak / 32768.))) : -96;
        const auto label = db > -60 ? std::format(L"录音电平   {} dB",db) : L"暂未检测到声音";
        c.text(label,24,101,120,22,12,db > -60 ? SECOND : DIM);
        const int bars = options.audio.mic ? 10 : 20;
        for (int i = 0; i < bars; ++i)
            c.line(146+i*8,109,6,6,db > i*60/bars - 60 ? (i*10 < bars*9 ? TEAL : RED) : EDGE);
        if (options.audio.mic) {
            const int mic = status.micPeak ? int(std::round(20*std::log10(status.micPeak/32768.))) : -96;
            c.text(mic > -60 ? std::format(L"麦克风 {} dB",mic) : L"麦克风无声",230,101,100,22,12,mic > -60 ? TEAL : SECOND);
        }
    }

    void paint(HDC dc) {
        RECT rect;
        GetClientRect(hwnd,&rect);
        Canvas c(dc,rect,dpi);
        Ink accent = status.recording ? RED : status.replay ? TEAL : SECOND;
        c.dot(30,24,4,accent);
        c.text(mode(),41,10,89,28,13,accent,600);
        c.text(duration(status.recorded,options.video.fps),21,38,308,78,57,TEXT,600,DT_LEFT,L"Bahnschrift");
        drawAudioLevel(c);
        c.line(24,128,504,1,EDGE);
        std::wstring detail;
        if (status.replay) {
            detail = std::format(L"已缓存 {:.1f} 秒    ·    {:.1f} MiB",double(status.buffered) / options.video.fps,status.bytes/1048576.);
        } else {
            detail = std::format(L"开启后保留最近 {} 秒，按需保存",options.replaySeconds);
        }
        c.text(detail,24,180,300,28,13,SECOND);
        c.box(24,223,504,4,2,EDGE);
        auto progress = std::min(1.f,float(status.buffered) / (options.replaySeconds*options.video.fps));
        if (progress > 0) c.box(24,223,504*progress,4,2,TEAL);
        c.text(L"画面适配",24,236,170,26,13,SECOND);
        c.text(L"视频码率",213,236,142,26,13,SECOND);
        c.text(L"回放时长",376,236,148,26,13,SECOND);
        c.line(24,364,504,1,EDGE);
        const int footerWidth = lastFile.empty() ? 410 : 322;
        if (!notice.empty()) {
            c.text(notice,24,419,footerWidth,31,12,failed ? RED : TEAL);
        } else if (trayError) {
            c.text(L"系统托盘不可用，最小化后请从任务栏恢复。",24,419,footerWidth,31,12,RED);
        } else {
            std::wstring hint = L"自动选择硬编码器    ·    最小化到托盘，关闭窗口退出。";
            if (closing) hint = L"正在完成写入，请稍候…";
            else if (locked()) {
                hint = std::format(L"{}    ·    已采集 {} 帧    ·    超时补帧 {}",
                                   lr::encoderLabel(status.encoder),status.fresh,status.late);
            }
            c.text(hint,24,419,footerWidth,31,12,DIM);
        }
    }

    void draw(const DRAWITEMSTRUCT& item) {
        Id id = Id(item.CtlID);
        Canvas c(item.hDC,item.rcItem,dpi);
        int w = MulDiv(item.rcItem.right,96,int(dpi)), h = MulDiv(item.rcItem.bottom,96,int(dpi));
        bool off = !enabled(id), hot = hover == item.hwndItem && !off;
        bool pressed = (item.itemState & ODS_SELECTED) != 0;
        Ink fill = off ? 0x1b2026 : pressed ? DOWN : hot ? HOVER : SURFACE;
        Ink fg = off ? DIM : TEXT;
        if (id == Record || id == Save) {
            bool rec = id == Record;
            if (rec && !off) {
                fill = pressed ? 0xe2555b : hot ? 0xff8288 : RED;
                fg = DARK;
            } else if (id == Save && !off) {
                fill = pressed ? 0x133931 : hot ? 0x215147 : 0x183d35;
                fg = TEAL;
            }
            c.box(0,0,float(w),float(h),11,fill);
            if (id == Save) c.glyph(Save,50,10,fg);
            else if (status.recording) c.box(52,14,13,13,3,fg);
            else c.dot(59,20,7,fg);
            const wchar_t* label = rec ? (status.recording ? L"停止录制" : L"开始录制")
                                      : (status.saving ? L"保存中…" : L"保存回放");
            c.text(label,76,6,110,29,17,fg,600);
            c.text(key(id),4,33,w-8,23,12,off ? DIM : rec ? 0x532129 : 0x9cdac9,500,DT_CENTER,L"Microsoft YaHei UI");
        } else if (id == Replay) {
            c.text(L"即时回放",0,0,78,h,17,hot ? TEAL : fg,600);
            c.toggle(84,6,status.replay,off,hot);
            c.text(key(Replay),139,0,150,h,12,DIM);
        } else if (id == Sound) {
            c.box(0,0,float(w),float(h),8,fill);
            c.text(L"声源",12,0,34,h,13,off ? DIM : TEAL,500);
            c.text(audioName(),49,0,w-74,h,13,fg,500);
            c.glyph(Fit,w-26,8,DIM);
        } else if (id == Pointer) {
            c.text(L"录制鼠标",0,0,83,h,14,hot ? TEAL : fg,500);
            c.toggle(88,8,options.video.pointer,off,hot);
        } else if (id == OutputFormat) {
            c.box(0,0,float(w),float(h),8,fill);
            c.text(std::format(L"{}p  {} FPS",options.video.height,options.video.fps),10,0,w-32,h,13,off ? DIM : TEAL,500);
            c.glyph(Fit,w-26,6,DIM);
        } else if (id == InputSource) {
            c.box(0,0,float(w),float(h),8,fill);
            c.text(L"录制源",12,0,51,h,13,off ? DIM : TEAL,500);
            c.text(sourceName,65,0,w-100,h,13,fg,500);
            c.glyph(Fit,w-26,6,DIM);
        } else if (id == Keybinds) {
            c.box(0,0,float(w),float(h),8,fill);
            c.glyph(Keybinds,29,8,hot ? TEAL : SECOND);
            c.text(L"更改键位",62,0,w-62,h,14,hot ? TEAL : fg,500);
        } else if (id == panel::Folder) {
            if (hot) c.box(0,0,float(w),float(h),8,SURFACE);
            c.glyph(panel::Folder,2,9,off ? DIM : SECOND);
            wchar_t compact[MAX_PATH]{};
            PathCompactPathExW(compact,options.folder.c_str(),38,0);
            c.text(compact,32,0,w-90,h,13,SECOND);
            c.text(L"更改",w-55,0,44,h,13,off ? DIM : TEAL,500,DT_RIGHT);
        } else if (id == Open) {
            c.box(0,0,float(w),float(h),8,fill);
            c.text(L"打开目录",0,0,w,h,14,fg,500,DT_CENTER);
        } else if (id == Play || id == ErrorLog) {
            if (hot) c.box(0,0,float(w),float(h),8,SURFACE);
            if (id == Play) c.text(L"播放上段",0,0,w,h,13,TEAL,500,DT_CENTER);
            else c.text(L"报错日志",0,0,w,h,13,failed ? RED : hot ? TEAL : SECOND,500,DT_CENTER);
        } else {
            c.box(0,0,float(w),float(h),8,fill);
            auto str = id == Fit ? std::wstring(options.video.crop ? L"裁切铺满" : L"完整画面")
                     : id == Bitrate ? std::format(L"{} Mbps",options.video.mbps)
                                     : std::format(L"{} 秒",options.replaySeconds);
            c.text(str,14,0,w-47,h,15,fg,500);
            c.glyph(Fit,w-32,11,DIM);
        }
        if ((item.itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS) c.focus();
    }

    static LRESULT CALLBACK childProc(HWND child,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
        auto& app = *reinterpret_cast<App*>(data);
        if (msg == WM_MOUSEMOVE && child != app.hover) {
            app.hover = child;
            TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,child,0};
            TrackMouseEvent(&track);
            InvalidateRect(child,nullptr,FALSE);
        } else if (msg == WM_MOUSELEAVE) {
            if (app.hover == child) app.hover = nullptr;
            InvalidateRect(child,nullptr,FALSE);
        } else if (msg == WM_SETCURSOR && IsWindowEnabled(child)) {
            SetCursor(LoadCursorW(nullptr,IDC_HAND));
            return TRUE;
        }
        return DefSubclassProc(child,msg,w,l);
    }
    void create() {
        dpi = GetDpiForWindow(hwnd);
        BOOL dark = TRUE;
        COLORREF bg = rgb(BG);
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &bg, sizeof(bg));
        for (const auto& r : buttons) {
            auto control = CreateWindowExW(0, L"BUTTON",r.label,
                (r.id == Play ? 0 : WS_VISIBLE) | WS_CHILD | WS_TABSTOP | BS_OWNERDRAW, 0,0,0,0,hwnd,HMENU(INT_PTR(r.id)),instance,nullptr);
            if (!control) lr::winError("无法创建控制按钮");
            if (!SetWindowSubclass(control,childProc,0,DWORD_PTR(this))) lr::winError("无法初始化控制按钮");
        }
        layout();
        tray(true);
        engine = std::make_unique<lr::Engine>([target=hwnd]{PostMessageW(target,UPDATE,0,0);});
        try {
            lr::loadOptions(options);
        } catch (const std::exception& e) {
            options.audio.system = false;
            message(lr::wide(e.what()),true,false,"读取设置");
        }
        try {
            keys.start(hwnd,lr::settingsFile().parent_path() / L"hotkeys.txt");
            for (auto id : {Record, Replay, Save}) {
                if (!keys.ready(id)) {
                    message(keys.label(id) + L" 已被占用，请点击“更改键位”",true,false,"快捷键");
                    break;
                }
            }
        } catch (const std::exception& e) {
            message(lr::wide(e.what()),true,false,"快捷键");
        }
        redraw();
    }

    void destroy() {
        engine.reset();
        keys.stop();
        if (inTray) {
            NOTIFYICONDATAW data{sizeof(data)};
            data.hWnd = hwnd;
            data.uID = 1;
            Shell_NotifyIconW(NIM_DELETE,&data);
        }
        PostQuitMessage(0);
    }

    LRESULT handle(UINT msg,WPARAM w,LPARAM l) {
        if (msg == taskbarCreated) { tray(true); return 0; }
        switch (msg) {
        case WM_CREATE: create(); return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            auto dc = BeginPaint(hwnd,&ps);
            paint(dc);
            EndPaint(hwnd,&ps);
            return 0;
        }
        case WM_PRINTCLIENT: paint(HDC(w)); return 0;
        case WM_PRINT: {
            auto printed = DefWindowProcW(hwnd,msg,w,l);
            GdiFlush();
            return printed;
        }
        case WM_ERASEBKGND: return TRUE;
        case WM_DRAWITEM: draw(*reinterpret_cast<const DRAWITEMSTRUCT*>(l)); return TRUE;
        case WM_DPICHANGED: {
            dpi = HIWORD(w);
            const auto& r = *reinterpret_cast<const RECT*>(l);
            SetWindowPos(hwnd,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOZORDER|SWP_NOACTIVATE);
            layout();
            redraw();
            return 0;
        }
        case WM_SYSCOMMAND:
            if ((w & 0xfff0) == SC_MINIMIZE && inTray) { minimize(); return 0; }
            break;
        case WM_COMMAND:
            if (LOWORD(w) == IDCANCEL) { minimize(); return 0; }
            if (LOWORD(w) >= Record && LOWORD(w) <= ErrorLog) invoke(Id(LOWORD(w)));
            return 0;
        case WM_HOTKEY:
            if (IsWindowEnabled(hwnd) && w >= Record && w <= Save && keys.ready(int(w))) invoke(Id(w));
            return 0;
        case WM_TIMER:
            if (w == TIMER_NOTICE) {
                KillTimer(hwnd,TIMER_NOTICE);
                notice.clear();
                InvalidateRect(hwnd,nullptr,FALSE);
                return 0;
            }
            break;
        case UPDATE: update(); return 0;
        case TRAY:
            if (!IsWindowEnabled(hwnd)) { restore(); return 0; }
            if (l == WM_LBUTTONUP || l == NIN_KEYSELECT || l == NIN_BALLOONUSERCLICK) restore();
            if (l == WM_RBUTTONUP || l == WM_CONTEXTMENU) trayMenu();
            return 0;
        case WM_ENDSESSION:
            if (w) DestroyWindow(hwnd);
            return 0;
        case WM_CLOSE: invoke(Exit); return 0;
        case WM_DESTROY: destroy(); return 0;
        }
        return DefWindowProcW(hwnd,msg,w,l);
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
        App* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            app->hwnd = hwnd;
            SetWindowLongPtrW(hwnd,GWLP_USERDATA,LONG_PTR(app));
        }
        if (!app) return DefWindowProcW(hwnd,msg,w,l);
        try {
            return app->handle(msg,w,l);
        } catch (const std::exception& e) {
            if (msg == WM_CREATE) {
                lr::logError("创建主窗口",lr::wide(e.what()));
                MessageBoxW(hwnd,lr::wide(e.what()).c_str(),TITLE,MB_ICONERROR);
                return -1;
            }
            app->message(lr::wide(e.what()),true);
            return 0;
        }
    }

    int run(int show) {
        WNDCLASSEXW cls{sizeof(cls)};
        cls.lpfnWndProc = dispatch;
        cls.hInstance = instance;
        cls.lpszClassName = CLASS;
        cls.hIcon = icon(101,32);
        cls.hIconSm = icon(101,16);
        cls.hCursor = LoadCursorW(nullptr,IDC_ARROW);
        if (!RegisterClassExW(&cls)) lr::winError("注册主窗口失败");
        dpi = GetDpiForSystem();
        RECT r{0,0,px(W,dpi),px(H,dpi)}, work;
        AdjustWindowRectExForDpi(&r,STYLE,FALSE,0,dpi);
        SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
        int width = r.right-r.left, height = r.bottom-r.top;
        int x = work.left+(work.right-work.left-width)/2, y = work.top+(work.bottom-work.top-height)/2;
        if (!CreateWindowExW(0,CLASS,TITLE,STYLE,x,y,width,height,nullptr,nullptr,instance,this))
            return 1;
        ShowWindow(hwnd,show);
        UpdateWindow(hwnd);
        MSG msg;
        for (;;) {
            int got = GetMessageW(&msg,nullptr,0,0);
            if (got < 0) lr::winError("窗口消息队列异常");
            if (got == 0) break;
            if (!IsDialogMessageW(hwnd,&msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        return int(msg.wParam);
    }
};
} // namespace

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int show) {
    const auto mutex = CreateMutexW(nullptr,FALSE,CLASS);
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (auto other = FindWindowW(CLASS,nullptr)) {
            ShowWindow(other,SW_RESTORE);
            SetForegroundWindow(other);
            PostMessageW(other, WM_COMMAND, panel::Restore, 0);
        }
        CloseHandle(mutex);
        return 0;
    }
    ULONG_PTR token{};
    Gdiplus::GdiplusStartupInput input;
    int result = 1;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    try {
        lr::check(hr, "初始化界面线程失败");
        INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        if (Gdiplus::GdiplusStartup(&token,&input,nullptr) != Gdiplus::Ok)
            throw std::runtime_error("无法初始化 GDI+");
        App app(instance);
        result = app.run(show);
    } catch (const std::exception& e) {
        lr::logError("启动",lr::wide(e.what()));
        MessageBoxW(nullptr,lr::wide(e.what()).c_str(),TITLE,MB_ICONERROR);
    }
    if (token) Gdiplus::GdiplusShutdown(token);
    if (SUCCEEDED(hr)) CoUninitialize();
    CloseHandle(mutex);
    return result;
}
