#pragma once
#include "settings.hpp"

namespace lr {
inline fs::path errorLogPath() {
#ifdef LR_TEST_LOG
    return fs::current_path() / L"test-output" / L"logs" / L"error.log";
#else
    return settingsFile().parent_path() / L"logs" / L"error.log";
#endif
}

// Only called from the UI thread, including notices delivered by the engine.
// Keep the original error visible even when the settings volume is unavailable.
inline void logError(std::string_view area, std::wstring_view message,
                     const VideoOptions* video = nullptr, Encoder encoder = Encoder::None) noexcept {
    try {
        SYSTEMTIME t;
        GetLocalTime(&t);
        auto line = std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03} [LightRec 1.5.0] [{}] ",
            t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,area);
        if (video) {
            line += std::format("[{} {}x{} {}fps {}Mbps {}] ",
                video->window ? "window" : "display", video->width, video->height,
                video->fps, video->mbps, utf8(encoderLabel(encoder)));
        }
        // The on-screen error can contain an application name or a filesystem path.
        if (message.find(L"暂无音频会话") != message.npos)
            message = L"所选应用暂无音频会话，请播放声音或取消勾选。";
        else if (message.find(L'\\') != message.npos || message.find(L":/") != message.npos)
            message = L"错误信息可能包含路径，详见界面提示。";
        auto text = utf8(message);
        std::replace_if(text.begin(),text.end(),[](char ch){return ch=='\r' || ch=='\n';},' ');
        line += text + "\r\n";

        const auto file = errorLogPath();
        fs::create_directories(file.parent_path());
        if (fs::exists(file) && fs::file_size(file) + line.size() > 512 * 1024) {
            const auto previous = file.parent_path() / L"error.previous.log";
            if (!MoveFileExW(file.c_str(),previous.c_str(),MOVEFILE_REPLACE_EXISTING)) return;
        }
        std::ofstream(file,std::ios::binary | std::ios::app) << line;
    } catch (...) {
        // A failed log write must never trigger another error dialog.
    }
}
}
