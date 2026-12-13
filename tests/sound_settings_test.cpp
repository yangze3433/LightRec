// Exercise migration and persistence in a new, isolated UI-test folder.
#define LR_UI_TEST
#include "settings.hpp"
#include <cstdio>
int main() try {
    auto root = lr::fs::temp_directory_path() / std::format(L"LightRecSettings-{}-{}",GetCurrentProcessId(),GetTickCount64());
    lr::fs::create_directories(root/L"ui-test");
    lr::fs::current_path(root);
    auto test = lr::defaults();
    std::ofstream(lr::settingsFile(),std::ios::binary) << "LightRec-1 16 120 1 1 0\nD:\\回放\n";
    lr::loadOptions(test);
    if (!test.audio.system || test.audio.mic || !test.audio.apps.empty() ||
        test.folder!=L"D:\\回放" || test.replaySeconds!=120) throw std::runtime_error("old settings");
    auto verify = [&] {
        lr::saveOptions(test);
        auto read = lr::defaults();
        lr::loadOptions(read);
        if (read.audio != test.audio || read.folder != test.folder || read.replaySeconds != 120 ||
            read.video.height!=test.video.height || read.video.width!=test.video.width ||
            read.video.fps!=test.video.fps || read.video.mbps!=test.video.mbps)
            throw std::runtime_error("sound settings mismatch");
    };
    std::ofstream(lr::settingsFile(),std::ios::binary) << "LightRec-2 12 120 0 1 0\nD:\\回放\n0 \"\" 0\n";
    lr::loadOptions(test);
    if (test.video.height!=1080 || test.video.fps!=60) throw std::runtime_error("legacy format");
    test.video.mbps=4;
    for (auto size : lr::resolutions) for (auto fps : lr::frameRates) {
        test.video.width=size.width;
        test.video.height=size.height;
        test.video.fps=fps;
        verify();
    }
    test.audio.system=false;
    verify();
    test.audio.mic=true;
    test.audio.micId=L"{0.0.1.00000000}.{device-guid}";
    verify();
    test.audio.apps={L"A player.exe",L"游戏.exe"};
    verify();
    test.audio.mic=false;
    verify();
    std::ofstream(lr::settingsFile(),std::ios::binary) << "LightRec-2 16 120 1 0 0\nD:\\回放\n0 \"\" 2\n\"app.exe\"\n";
    try { lr::loadOptions(test); }
    catch(const std::runtime_error&) { puts("PASS legacy, muted, mic, multi-source, unicode, incomplete selection"); return 0; }
    throw std::runtime_error("partial selection accepted");
} catch(const std::exception& e) {
    std::fprintf(stderr,"%s\n",e.what());
    return 1;
}
