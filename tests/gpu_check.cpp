// Standalone GPU probe. Always generate the input texture in the test,
// never open desktop duplication, an audio endpoint or the user's settings.
#include "settings.hpp"
#include <cstdio>
#include <iostream>

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    const bool test = argc == 2 && std::string_view(argv[1]) == "--test";
    try {
        auto folder = test ? lr::fs::current_path() : lr::knownFolder(FOLDERID_LocalAppData) / L"LightRec" / L"logs";
        lr::fs::create_directories(folder);
        auto path = folder / L"gpu-check.txt";
        std::ofstream report;
        report.exceptions(std::ios::failbit | std::ios::badbit);
        report.open(path,std::ios::binary | std::ios::trunc);
        auto write = [&](const std::string& text) {
            report << text << "\r\n" << std::flush;
            std::cout << text << std::endl;
        };
        SYSTEMTIME t;
        GetLocalTime(&t);
        write(std::format("轻录 1.5.1 显卡自检  {:04}-{:02}-{:02} {:02}:{:02}:{:02}",
                          t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond));
        write("合成画面 1920x1080 60fps 12Mbps，每个屏幕约 3 秒。不采集桌面和声音。");
        std::vector<std::wstring> displays;
        EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR monitor,HDC,LPRECT,LPARAM arg)->BOOL {
            MONITORINFOEXW m{};
            m.cbSize = sizeof(m);
            if (GetMonitorInfoW(monitor,&m))
                reinterpret_cast<std::vector<std::wstring>*>(arg)->emplace_back(m.szDevice);
            return TRUE;
        },LPARAM(&displays));
        size_t passed = 0;
        if (displays.empty()) write("FAIL 未找到连接的显示器");
        for (size_t i=0; i<displays.size(); ++i) {
            lr::VideoOptions options;
            options.monitor = displays[i];
            options.source = lr::Source::Stress;
            write(std::format("\r\n屏幕 {} / {}",i+1,displays.size()));
            try {
                lr::Video video(options);
                write(video.diagnostic());
                const auto start = lr::qpc();
                int keys = 0;
                size_t bytes = 0;
                for (int frame=0; frame<180; ++frame) {
                    const auto packet = video.next(frame==33 || frame==105,false,start+(frame+1)*lr::freq()/60);
                    keys += packet.idr;
                    bytes += packet.bytes.size();
                    if (auto warning=video.takeWarning(); !warning.empty()) write("WARN " + warning);
                }
                write(std::format("PASS 180 帧，{} 个 IDR，{} 字节，耗时 {:.2f} 秒",
                                  keys,bytes,double(lr::qpc()-start)/lr::freq()));
                ++passed;
            } catch (const std::exception& error) {
                write(std::string("FAIL ") + error.what());
            }
        }
        write("\r\n本报告仅检查合成画面编码及帧结构。请另行验证桌面录制和回放。");
        report.close();
        if (!test && reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",path.c_str(),nullptr,nullptr,SW_SHOW)) <= 32)
            MessageBoxW(nullptr,path.c_str(),L"轻录 · 自检报告位置",MB_OK);
        return !displays.empty() && passed==displays.size() ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        if (!test) MessageBoxW(nullptr,L"无法保存显卡自检报告，请检查本地日志目录。",L"轻录",MB_ICONERROR);
        return 2;
    }
}
