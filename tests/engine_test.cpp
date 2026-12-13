#include "settings.hpp"
#include "common.hpp"
#include <psapi.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
using namespace std::chrono;
struct Meter {
    double proc = 0;
    int64_t clock = 0;
    ULONGLONG write = 0;
    Meter() {
        FILETIME a, b, k, u;
        GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
        auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
        proc = (ticks(k) + ticks(u)) / 1e7;
        clock = lr::qpc();
        IO_COUNTERS io;
        GetProcessIoCounters(GetCurrentProcess(), &io);
        write = io.WriteTransferCount;
    }
    void report(const lr::Status& s, const lr::Status& first) const {
        Meter end;
        PROCESS_MEMORY_COUNTERS_EX mem{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof(mem));
        auto elapsed = double(end.clock - clock) / lr::freq();
        printf("elapsed=%.3f cpu_total=%.3f%% cpu_one_core=%.3f%% working=%.2fMiB private=%.2fMiB write=%lluB frames=%lld fresh=%lld late=%lld ring=%lld payload=%.3fMiB\n",
               elapsed, (end.proc-proc)*100/elapsed/GetActiveProcessorCount(ALL_PROCESSOR_GROUPS),
               (end.proc-proc)*100/elapsed, mem.WorkingSetSize/1048576., mem.PrivateUsage/1048576.,
               end.write-write, s.frames-first.frames, s.fresh-first.fresh, s.late-first.late, s.buffered, s.bytes/1048576.);
    }
};

struct Test {
    struct Event {
        HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        ~Event() { CloseHandle(handle); }
    } event;
    lr::Engine engine{[this] { SetEvent(event.handle); }};
    lr::Options config;
    int files = 0;
    int expectErrors = 0;

    void send(lr::Action action) { engine.send(action, config); }
    template<class Fn>
    lr::Status wait(Fn pred, int seconds = 12) {
        auto deadline = steady_clock::now() + std::chrono::seconds(seconds);
        while (steady_clock::now() < deadline) {
            auto s = engine.status();
            for (auto& n : engine.notices()) {
                if (n.logOnly) { printf("warning %s\n",n.message.c_str()); continue; }
                if (n.error) {
                    if (!expectErrors) throw std::runtime_error(n.message);
                    printf("expected error: %s\n", n.message.c_str());
                    --expectErrors;
                    continue;
                }
                ++files;
                printf("saved %s %s\n", n.message.c_str(), lr::utf8(n.file.wstring()).c_str());
            }
            if (pred(s)) return s;
            WaitForSingleObject(event.handle, 500);
        }
        throw std::runtime_error("Timeout waiting for engine");
    }

    void edgeCases() {
        config.video.source = lr::Source::Pattern;
        config.folder = std::filesystem::current_path() / L"engine_test.exe"; // existing file, not a directory
        expectErrors = 1;
        send(lr::Action::Save);
        wait([&](auto s) { return !s.active() && !expectErrors; });
        send(lr::Action::Replay);
        wait([](auto s) { return s.replay && s.buffered > 10; });
        expectErrors = 1;
        send(lr::Action::Save);
        wait([&](auto s) { return !expectErrors && s.replay && !s.saving; });
        expectErrors = 1;
        send(lr::Action::Record);
        wait([&](auto s) { return !expectErrors && s.replay && !s.recording; });
        send(lr::Action::Replay);
        wait([](auto s) { return !s.active(); });
        if (files) throw std::runtime_error("Failed operation announced success");
        config.folder = std::filesystem::current_path() / L"test-output" / L"edge";
        for (int i = 0; i < 4; ++i) {
            config.video.mbps = std::array{8,12,16,24}[i];
            config.audio.system = (i%2) == 0;
            send(lr::Action::Record);
            wait([](auto s) { return s.recording && s.recorded >= 30; });
            send(lr::Action::Replay);
            wait([](auto s) { return s.replay && s.recording && s.buffered > 15; });
            send(lr::Action::Save);
            send(lr::Action::Replay);
            send(i == 3 ? lr::Action::Exit : lr::Action::Record);
            wait([&](auto s) { return files == 2*(i+1) && !s.active() && !s.saving; });
        }
        wait([](auto s) { return s.exited; });
        printf("PASS edge cases, %d files\n", files);
    }
    void run(std::string mode, int length, int replaySeconds) {
        if (mode == "edge") return edgeCases();
        // Only memory modes read the desktop. They never send any command that writes a file.
        bool desktop = mode == "memory" || mode == "mute-memory" || mode == "cursor-memory";
        bool memoryOnly = desktop || mode == "stress-memory";
        config.video.source = desktop ? lr::Source::Desktop :
                              mode.starts_with("stress") ? lr::Source::Stress :
                              mode == "still" ? lr::Source::Still : lr::Source::Pattern;
        config.video.crop = mode == "crop";
        config.video.pointer = mode == "cursor-memory";
        config.audio.system = mode != "mute" && mode != "mute-memory";
        config.folder = std::filesystem::current_path() / L"test-output";
        config.replaySeconds = replaySeconds;
        send(lr::Action::Replay);
        auto first = wait([](auto s) {return s.replay && s.frames >= 60;});
        printf("%s\n",first.device.c_str());
        fflush(stdout);
        Meter meter;
        int64_t limit = first.frames + length * config.video.fps;
        if (mode == "stress-memory") {
            while (length > 30) {
                auto tick = wait([&](auto s) { return s.frames >= first.frames+30*config.video.fps; },40);
                meter.report(tick,first);
                fflush(stdout);
                first = tick;
                meter = Meter();
                length -= 30;
            }
        }
        auto final = wait([&](auto s) {return s.frames >= limit;}, length + 6);
        meter.report(final,first);
        printf("audioPeak=%d (sampled over last 0.5s)\n",final.audioPeak);
        if (!desktop && final.audioPeak != (config.audio.enabled() ? 4096 : 0))
            throw std::runtime_error("Audio meter does not match the active track");
        if (final.buffered < std::min<int64_t>(final.frames, replaySeconds * config.video.fps) - 12 ||
            final.buffered >= (replaySeconds + 1) * config.video.fps)
            throw std::runtime_error("Replay buffer out of bounds");
        if (!memoryOnly) {
            send(lr::Action::Save);
            wait([&](auto s) { return files == 1 && !s.saving; });
            send(lr::Action::Record);
            wait([](auto s){return s.recording && s.recorded >= 80 && s.replay;});
            send(lr::Action::Save);
            wait([&](auto s) { return files == 2 && !s.saving && s.recording; });
            send(lr::Action::Replay);
            wait([](auto s) {return s.recording && !s.replay && s.recorded >= 151;});
            send(lr::Action::Record);
            wait([&](auto s) {return !s.active() && files == 3;});
            send(lr::Action::Record);
            wait([](auto s) {return s.recording && !s.replay && s.recorded >= 60;});
        } else {
            send(lr::Action::Replay);
            wait([](auto s) { return !s.active(); });
            if (files) throw std::runtime_error("Unexpected file in memory-only mode");
        }
        send(lr::Action::Exit);
        wait([](auto s){return s.exited;});
        if (!memoryOnly && files != 4) throw std::runtime_error("Missing file");
        printf("PASS %s files=%d\n", mode.c_str(), files);
    }
};
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    try {
        Test test;
        if (argc == 7 || argc == 8) {
            if (argc == 8) test.config.video.mbps=std::stoi(argv[7]);
            test.config.video.width=std::stoi(argv[4]);
            test.config.video.height=std::stoi(argv[5]);
            test.config.video.fps=std::stoi(argv[6]);
            auto& v=test.config.video;
            if (!std::ranges::any_of(lr::resolutions,[&](auto r){return r.width==v.width && r.height==v.height;}) ||
                std::ranges::find(lr::frameRates,v.fps)==lr::frameRates.end() ||
                std::ranges::find(lr::rates,v.mbps)==lr::rates.end())
                throw std::runtime_error("Unsupported test format");
        }
        test.run(argc > 1 ? argv[1] : "pattern", argc > 2 ? std::stoi(argv[2]) : 4, argc > 3 ? std::stoi(argv[3]) : 3);
        return 0;
    } catch (const std::exception& e) {
        fprintf(stderr, "FAIL %s\n", e.what());
        return 1;
    }
}
