#include "sound_picker.hpp"
#include "error_log.hpp"
#include "panel.hpp"
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <tlhelp32.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <map>
#include <set>
#include <utility>

namespace lr {
namespace {
using Microsoft::WRL::ComPtr;
constexpr int dialogId=500, systemId=501, selectedId=502, noneId=503, listId=504,
              refreshId=505, micId=506, deviceId=507, hintId=508, statusId=509;

struct ByName {
    bool operator()(const std::wstring& a,const std::wstring& b) const {
        return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_LESS_THAN;
    }
};
struct Apps {
    std::map<std::wstring,std::set<DWORD>,ByName> byName;
    std::map<DWORD,DWORD> parents;
};
struct Microphone { std::wstring id, name; };

template<class Fn>
void endpoints(EDataFlow flow,Fn visit) {
    ComPtr<IMMDeviceEnumerator> devices;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(&devices)),"创建音频设备枚举器失败");
    ComPtr<IMMDeviceCollection> list;
    check(devices->EnumAudioEndpoints(flow,DEVICE_STATE_ACTIVE,&list),"枚举音频设备失败");
    UINT count;
    check(list->GetCount(&count),"读取音频设备数量失败");
    for (UINT i=0; i<count; ++i) {
        ComPtr<IMMDevice> device;
        check(list->Item(i,&device),"读取音频设备失败");
        visit(device.Get());
    }
}

Apps applications() {
    std::set<DWORD> pids;
    endpoints(eRender,[&](IMMDevice* device) {
        ComPtr<IAudioSessionManager2> manager;
        check(device->Activate(__uuidof(IAudioSessionManager2),CLSCTX_ALL,nullptr,
                               reinterpret_cast<void**>(manager.GetAddressOf())),"访问播放设备的音频会话失败");
        ComPtr<IAudioSessionEnumerator> sessions;
        check(manager->GetSessionEnumerator(&sessions),"无法列出音频会话");
        int count;
        check(sessions->GetCount(&count),"读取会话数量失败");
        for (int i=0; i<count; ++i) {
            ComPtr<IAudioSessionControl> control;
            check(sessions->GetSession(i,&control),"读取音频会话失败");
            AudioSessionState state;
            check(control->GetState(&state),"读取播放状态失败");
            // Paused players are selectable. Expired sessions no longer identify a source.
            if (state == AudioSessionStateExpired) continue;
            ComPtr<IAudioSessionControl2> info;
            check(control.As(&info),"无法读取音频进程");
            HRESULT system = info->IsSystemSoundsSession();
            check(system,"识别系统音效失败");
            if (system == S_OK) continue;
            DWORD pid;
            check(info->GetProcessId(&pid),"获取音频进程编号失败");
            if (pid && pid != GetCurrentProcessId()) pids.insert(pid);
        }
    });
    Apps result;
    if (pids.empty()) return result;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if (snapshot == INVALID_HANDLE_VALUE) winError("无法获取应用列表");
    struct Snapshot {
        HANDLE h;
        ~Snapshot() { CloseHandle(h); }
    } handle{snapshot};
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok=Process32FirstW(snapshot,&entry);ok;ok=Process32NextW(snapshot,&entry)) {
        DWORD pid = entry.th32ProcessID;
        result.parents[pid] = entry.th32ParentProcessID;
        if (pids.contains(pid)) result.byName[entry.szExeFile].insert(pid);
    }
    if (GetLastError() != ERROR_NO_MORE_FILES) winError("读取应用列表失败");
    return result;
}

std::vector<Microphone> microphones() {
    std::vector<Microphone> result{{L"",L"系统默认麦克风"}};
    endpoints(eCapture,[&](IMMDevice* device) {
        ComPtr<IPropertyStore> props;
        check(device->OpenPropertyStore(STGM_READ,&props),"打开麦克风信息失败");
        PROPVARIANT name{};
        check(props->GetValue(PKEY_Device_FriendlyName,&name),"获取麦克风名称失败");
        if (name.vt != VT_LPWSTR) {
            PropVariantClear(&name);
            throw std::runtime_error("麦克风未提供有效名称");
        }
        std::wstring text(name.pwszVal);
        PropVariantClear(&name);
        LPWSTR key{};
        check(device->GetId(&key),"读取麦克风编号失败");
        result.push_back({key,std::move(text)});
        CoTaskMemFree(key);
    });
    return result;
}

struct Picker {
    SoundOptions draft;
    bool replay;
    int mode;
    HWND window{};
    std::vector<std::wstring> names;
    std::vector<Microphone> inputs;
    std::wstring missingMic;
    bool haveInput{};
    bool error{};
    std::exception_ptr failure;

    Picker(const SoundOptions& opts,bool buffering) : draft(opts),replay(buffering),
        mode(opts.system ? systemId : opts.apps.empty() ? noneId : selectedId) {}

    LRESULT send(int id,UINT msg,WPARAM w=0,LPARAM l=0) const {
        return SendDlgItemMessageW(window,id,msg,w,l);
    }
    void status(const std::wstring& text,bool alert) {
        error = alert;
        SetDlgItemTextW(window,statusId,text.c_str());
    }
    void display() {
        for (int id : {systemId,selectedId,noneId,listId,micId,deviceId})
            InvalidateRect(GetDlgItem(window,id),nullptr,FALSE);
        EnableWindow(GetDlgItem(window,deviceId),draft.mic);
        const wchar_t* hint = mode==systemId ? L"录制默认播放设备的声音。点击列表可改为仅录选中的应用。"
                            : mode==noneId ? L"不录电脑声音。开启下方麦克风即可只录人声。"
                            : L"可多选，同名程序及子进程都会录入。播放声音后可刷新。";
        SetDlgItemTextW(window,hintId,hint);
        std::wstring text = mode==noneId && !draft.mic ? L"只保存画面，不写入音轨。" : L"选中声源会混合成一条音轨。";
        if (replay) text += L"更换声源会清空并重启回放缓存。";
        status(text,false);
    }
    std::vector<std::wstring> selected() const {
        std::vector<std::wstring> result;
        for (size_t i=0;i<names.size();++i)
            if (send(listId,LB_GETSEL,i)>0) result.push_back(names[i]);
        return result;
    }
    void refresh() {
        auto apps = applications();
        auto devices = microphones();
        std::set<std::wstring,ByName> selectedNames(draft.apps.begin(),draft.apps.end());
        for (const auto& name : selectedNames) apps.byName.try_emplace(name);
        send(listId,LB_RESETCONTENT);
        names.clear();
        for (const auto& [name,pids] : apps.byName) {
            auto text = name;
            if (pids.empty()) text += L"    ·    暂无音频会话";
            auto row = send(listId,LB_ADDSTRING,0,LPARAM(text.c_str()));
            if (row<0) throw std::runtime_error("无法显示应用列表");
            names.push_back(name);
            if (selectedNames.contains(name)) send(listId,LB_SETSEL,TRUE,row);
        }
        send(deviceId,CB_RESETCONTENT);
        haveInput = devices.size() > 1;
        missingMic.clear();
        if (std::none_of(devices.begin(),devices.end(),[&](const auto& m){return m.id==draft.micId;})) {
            missingMic = draft.micId;
            devices.push_back({missingMic,L"原麦克风不可用，请重新选择"});
        }
        inputs = std::move(devices);
        for (const auto& m : inputs) {
            auto index = send(deviceId,CB_ADDSTRING,0,LPARAM(m.name.c_str()));
            if (index<0) throw std::runtime_error("无法显示麦克风列表");
            if (m.id==draft.micId) send(deviceId,CB_SETCURSEL,index);
        }
        display();
        if (names.empty()) SetDlgItemTextW(window,hintId,L"暂无应用声音，请让应用播放声音后点击“刷新列表”。");
    }
    void init() {
        BOOL dark = TRUE;
        COLORREF bg = panel::rgb(panel::BG);
        DwmSetWindowAttribute(window,DWMWA_USE_IMMERSIVE_DARK_MODE,&dark,sizeof(dark));
        DwmSetWindowAttribute(window,DWMWA_CAPTION_COLOR,&bg,sizeof(bg));
        const UINT dpi=GetDpiForWindow(window);
        send(listId,LB_SETITEMHEIGHT,0,panel::px(30,dpi));
        send(deviceId,CB_SETITEMHEIGHT,WPARAM(-1),panel::px(30,dpi));
        send(deviceId,CB_SETITEMHEIGHT,0,panel::px(28,dpi));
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
        refresh();
    }
    void save() {
        draft.system = mode==systemId;
        draft.apps = mode==selectedId ? selected() : std::vector<std::wstring>{};
        if (mode==selectedId) {
            if (draft.apps.empty()) throw std::runtime_error("请至少勾选一个应用，或选择“不录电脑声音”。");
            soundProcesses(draft.apps);
        }
        if (draft.mic && (!haveInput || (!missingMic.empty() && draft.micId==missingMic)))
            throw std::runtime_error("所选麦克风不可用，请连接后刷新或选择其他麦克风。");
        EndDialog(window,IDOK);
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
        if (id==listId || id==deviceId) {
            if (item.itemID==UINT(-1)) return;
            bool app = id==listId;
            bool on = app && pressed && mode==selectedId;
            c.line(0,0,w,h,on ? 0x193932 : !app && pressed ? HOVER : SURFACE);
            if (app) {
                c.box(10,float(h/2-7),15,15,4,on ? TEAL : DIM);
                if (on) c.text(L"✓",10,0,15,h,14,DARK,700,DT_CENTER,L"Segoe UI Symbol");
                else c.box(11,float(h/2-6),13,13,3,SURFACE);
                auto length = send(listId,LB_GETTEXTLEN,item.itemID);
                if (length == LB_ERR) throw std::runtime_error("应用列表条目无效");
                std::wstring title(size_t(length)+1,L'\0');
                send(listId,LB_GETTEXT,item.itemID,LPARAM(title.data()));
                title.resize(size_t(length));
                c.text(title,35,0,w-43,h,14,on ? TEAL : TEXT);
            } else {
                c.text(inputs.at(item.itemID).name,8,0,w-12,h,14,draft.mic ? TEXT : DIM);
            }
        } else if (id==micId) {
            c.text(L"麦克风",0,0,w-44,h,14,TEXT);
            c.toggle(w-40,(h-22)/2,draft.mic,false,false);
        } else {
            bool active = id==mode || id==IDOK;
            c.box(0,0,float(w),float(h),8,active ? TEAL : pressed ? DOWN : SURFACE);
            wchar_t title[48]{};
            GetWindowTextW(item.hwndItem,title,48);
            c.text(title,0,0,w,h,14,active ? DARK : TEXT,active ? 600 : 500,DT_CENTER);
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
                      id==hintId ? panel::SECOND : panel::TEXT;
            auto bg = msg==WM_CTLCOLORLISTBOX ? panel::SURFACE : panel::BG;
            SetTextColor(dc,panel::rgb(fg));
            SetBkColor(dc,panel::rgb(bg));
            SetDCBrushColor(dc,panel::rgb(bg));
            return INT_PTR(GetStockObject(DC_BRUSH));
        }
        case WM_COMMAND: {
            int id=LOWORD(w);
            if (id==IDOK || id==refreshId) {
                try {
                    if (id==IDOK) save();
                    else { draft.apps=selected(); refresh(); }
                } catch (const std::exception& e) {
                    const auto text = wide(e.what());
                    logError("声源",text);
                    status(text,true);
                }
            } else if (id==IDCANCEL) {
                EndDialog(window,IDCANCEL);
            } else if (id>=systemId && id<=noneId) {
                mode=id;
                if (mode!=selectedId) send(listId,LB_SETSEL,FALSE,-1);
                display();
            } else if (id==listId && HIWORD(w)==LBN_SELCHANGE) {
                mode=selectedId;
                display();
            } else if (id==micId) {
                draft.mic=!draft.mic;
                display();
            } else if (id==deviceId && HIWORD(w)==CBN_SELCHANGE) {
                draft.micId=inputs.at(size_t(send(deviceId,CB_GETCURSEL))).id;
                display();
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
            reinterpret_cast<Picker*>(l)->window=hwnd;
        }
        auto self=reinterpret_cast<Picker*>(GetWindowLongPtrW(hwnd,DWLP_USER));
        if (!self) return FALSE;
        try { return self->handle(msg,w,l); }
        catch (...) {
            self->failure=std::current_exception();
            EndDialog(hwnd,IDCANCEL);
            return TRUE;
        }
    }
};
}

bool pickSound(HWND owner,SoundOptions& opts,bool replay) {
    Picker picker(opts,replay);
    auto result=DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(dialogId),owner,
                                Picker::proc,LPARAM(&picker));
    if (result==-1) winError("打开声源设置失败");
    if (picker.failure) std::rethrow_exception(picker.failure);
    if (result!=IDOK) return false;
    opts=std::move(picker.draft);
    return true;
}

std::vector<DWORD> soundProcesses(const std::vector<std::wstring>& apps) {
    const auto available=applications();
    std::set<DWORD> selected;
    for (const auto& name : apps) {
        auto it=available.byName.find(name);
        if (it==available.byName.end())
            throw std::runtime_error(utf8(name + L" 暂无音频会话，请播放声音或取消勾选。"));
        selected.insert(it->second.begin(),it->second.end());
    }
    // Process loopback includes descendants, so keep only the highest selected
    // ancestors. Windows may recycle a parent PID after its process exits.
    std::vector<DWORD> roots;
    for (auto pid : selected) {
        std::set<DWORD> seen{pid};
        DWORD p=pid;
        bool covered=false;
        while (available.parents.contains(p)) {
            p=available.parents.at(p);
            if (!p || !seen.insert(p).second) break;
            if (selected.contains(p)) { covered=true; break; }
        }
        if (!covered) roots.push_back(pid);
    }
    if (!selected.empty() && roots.empty())
        throw std::runtime_error("音频进程已变化，请刷新应用列表");
    return roots;
}
}
