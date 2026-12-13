#pragma once
#include "common.hpp"
#include "engine.hpp"
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <fstream>
#include <iomanip>
#include <optional>
#include <sstream>

namespace lr {
namespace fs = std::filesystem;
constexpr std::array rates{4,8,12,16,24};
struct Resolution { int width, height; };
constexpr std::array<Resolution,4> resolutions{{{1920,1080},{1600,900},{1280,720},{960,540}}};
constexpr std::array frameRates{60,50,30,24};
constexpr std::array durations{10,15,30,60,120};

inline fs::path takePath(PWSTR text) {
    fs::path path(text);
    CoTaskMemFree(text);
    return path;
}
inline fs::path knownFolder(REFKNOWNFOLDERID id) {
    PWSTR path{};
    check(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &path), "无法定位用户文件夹");
    return takePath(path);
}
inline fs::path settingsFile() {
#ifdef LR_UI_TEST
    return fs::current_path() / L"ui-test" / L"settings.txt";
#else
    return knownFolder(FOLDERID_LocalAppData) / L"LightRec" / L"settings.txt";
#endif
}

inline Options defaults() {
    Options opts;
#ifdef LR_UI_TEST
    opts.folder = fs::current_path() / L"ui-test" / L"clips";
    opts.video.source = Source::Pattern;
#else
    opts.folder = knownFolder(FOLDERID_Videos) / L"轻录";
#endif
    return opts;
}

inline void loadOptions(Options& opt) {
    auto path = settingsFile();
    if (!fs::exists(path)) return;
    std::ifstream file(path, std::ios::binary);
    std::string version, folder;
    Options loaded = opt;
    auto& v = loaded.video;
    if (!(file >> version >> v.mbps >> loaded.replaySeconds >> v.crop >> loaded.audio.system >> v.pointer)
        || (version != "LightRec-1" && version != "LightRec-2" && version != "LightRec-3") || std::ranges::find(rates,v.mbps) == rates.end()
        || std::ranges::find(durations,loaded.replaySeconds) == durations.end()
        || !std::getline(file >> std::ws, folder) || !fs::path(wide(folder)).is_absolute())
        throw std::runtime_error("设置文件不可读，本次已关闭声音，请重新设置");
    loaded.folder = wide(folder);
    if (version == "LightRec-3") {
        if (!(file >> v.width >> v.height >> v.fps) ||
            !std::ranges::any_of(resolutions,[&](auto size){return size.width==v.width && size.height==v.height;}) ||
            std::ranges::find(frameRates,v.fps)==frameRates.end())
            throw std::runtime_error("视频规格无效，请重新设置");
    }
    if (version != "LightRec-1") {
        auto& a = loaded.audio;
        std::string id, name;
        size_t count;
        if (!(file >> a.mic >> std::quoted(id) >> count) || (a.system && count))
            throw std::runtime_error("声源设置无效，请重新设置");
        a.micId = wide(id);
        a.apps.clear();
        for (size_t i = 0; i < count; ++i) {
            if (!(file >> std::quoted(name)) || name.empty())
                throw std::runtime_error("应用列表不完整，请重新设置");
            a.apps.push_back(wide(name));
        }
    }
    opt = std::move(loaded);
}

inline void saveOptions(const Options& opt) {
    auto file = settingsFile();
    std::error_code ec;
    fs::create_directories(file.parent_path(),ec);
    if (ec) winError("无法创建设置目录", ec.value());
    auto tmp = file.wstring() + L".new";
    std::ofstream stream(fs::path(tmp), std::ios::binary);
    stream << "LightRec-3 " << opt.video.mbps << ' ' << opt.replaySeconds << ' ' << opt.video.crop
           << ' ' << opt.audio.system << ' ' << opt.video.pointer << '\n' << utf8(opt.folder.wstring()) << '\n';
    stream << opt.video.width << ' ' << opt.video.height << ' ' << opt.video.fps << '\n';
    stream << opt.audio.mic << ' ' << std::quoted(utf8(opt.audio.micId)) << ' ' << opt.audio.apps.size() << '\n';
    for (const auto& name : opt.audio.apps) stream << std::quoted(utf8(name)) << '\n';
    stream.close();
    if (!stream) throw std::runtime_error("本次设置无法写入磁盘");
    if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING))
        winError("无法保存设置");
}

inline std::optional<fs::path> chooseFolder(HWND owner, const fs::path& current) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileOpenDialog> picker;
    check(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker)),
          "无法打开文件夹选择器");
    FILEOPENDIALOGOPTIONS flags;
    check(picker->GetOptions(&flags), "读取文件夹选项失败");
    check(picker->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_DONTADDTORECENT),
          "设置文件夹选项失败");
    check(picker->SetTitle(L"选择录屏和回放的保存位置"), "设置选择器标题失败");
    if (fs::is_directory(current)) {
        ComPtr<IShellItem> initial;
        check(SHCreateItemFromParsingName(current.c_str(), nullptr, IID_PPV_ARGS(&initial)), "无法定位当前目录");
        check(picker->SetFolder(initial.Get()), "无法设置初始目录");
    }
    HRESULT hr = picker->Show(owner);
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return {};
    check(hr, "选择保存目录失败");
    ComPtr<IShellItem> selection;
    check(picker->GetResult(&selection), "读取目录失败");
    PWSTR text{};
    check(selection->GetDisplayName(SIGDN_FILESYSPATH, &text), "保存目录不是本地路径");
    return takePath(text);
}

inline void openFolder(HWND owner, const fs::path& path) {
    std::error_code ec;
    fs::create_directories(path, ec);
    if (ec) winError("无法创建保存目录", ec.value());
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        throw std::runtime_error("无法打开保存目录");
}
}
