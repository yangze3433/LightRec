// Test only in a new directory. Never open a live user's log.
#ifndef LR_TEST_LOG
#error This test needs LR_TEST_LOG
#endif
#include "error_log.hpp"
#include <iostream>

namespace {
std::string read(const lr::fs::path& file) {
    std::ifstream input(file,std::ios::binary);
    return {std::istreambuf_iterator<char>(input),{}};
}
}
int main() {
    using namespace lr;
    auto test = fs::temp_directory_path() / std::format(L"LightRec-logs-{}-{}",GetCurrentProcessId(),GetTickCount64());
    if (!fs::create_directory(test)) return 1;
    fs::current_path(test);
    const auto file = errorLogPath();
    const auto previous = file.parent_path() / L"error.previous.log";
    if (fs::exists(file)) return 2;
    VideoOptions options;
    logError("采集",L"测试编码失败 (Windows 126)",&options,Encoder::Nvenc);
    logError("声源",L"PrivateApp.exe 暂无音频会话，请播放声音或取消勾选。");
    logError("写盘",LR"(无法写入 D:\PrivateFolder\clip.mp4)");
    const auto data = read(file);
    if (data.find("NVIDIA NVENC") == data.npos || data.find("Windows 126") == data.npos ||
        data.find("暂无音频会话") == data.npos || data.find("Private") != data.npos ||
        std::count(data.begin(),data.end(),'\n') != 3) return 3;
    for (int i=0; i<2; ++i) {
        fs::resize_file(file,512*1024);
        logError("回放",std::format(L"测试第{}次轮换",i));
        if (fs::file_size(previous) != 512*1024 || read(file).find(std::format("第{}次",i)) == data.npos)
            return 4;
    }
    // A non-directory at the expected log location simulates a write failure.
    fs::create_directory("blocked");
    fs::current_path("blocked");
    std::ofstream("test-output") << "keep";
    logError("回放",L"错误仍应显示");
    if (read("test-output") != "keep") return 5;
    std::cout << "PASS isolated log, redaction, two rotations, unwritable directory\n";
}
