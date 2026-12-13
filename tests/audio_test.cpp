#include "../audio.hpp"
#include "../audio_clock.hpp"
#include <windows.h>
#include <mfapi.h>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <chrono>
#include <fcntl.h>
#include <io.h>
#include <algorithm>

static void checkClock() {
    constexpr int64_t origin = 74'420'892'000;
    // 48 kHz, 10 ms packets in a 200 ms endpoint buffer, 60 Hz video.
    for (int64_t offset : {0LL, 1'288'490'188'800'000LL, -70'000'000'000LL}) {
        lr::AudioClock clock{origin};
        int64_t end = 0;
        for (int64_t i = 0; i < 6000; ++i) {
            auto frame = i * 480;
            auto target = (frame / 800 + 1) * 800;
            auto start = clock.position(origin + offset + i * 100'000, target, 9600,
                                        frame, end, i == 0, false);
            if (start != frame) throw std::runtime_error("WASAPI packet displaced by clock epoch");
            end = start + 480;
        }
        // Resume after two idle seconds without advancing through missing packets.
        auto t = clock.position(origin + offset + 620'000'000, 62 * 48000 + 800, 9600,
                                62 * 48000 - 640, end, true, false);
        if (t != 62 * 48000) throw std::runtime_error("Audio gap not preserved");
    }
    lr::AudioClock clock{origin};
    if (clock.position(0, 800, 9600, 420, 0, false, true) != 420 ||
        clock.position(origin + 5'000, 800, 9600, 0, 0, false, false) != 0 ||
        clock.position(origin + 1'288'490'188'900'000, 800, 9600, 480, 480, false, false) != 480 ||
        clock.position(origin + 200'000, 1600, 9600, 960, 960, false, false) != 960)
        throw std::runtime_error("Audio discontinuity / timestamp error");
    constexpr auto epoch = origin + 1'288'490'188'800'000;
    lr::AudioClock stalled{origin};
    if (stalled.position(epoch, 800, 9600, 0, 0, true, false) != 0 ||
        stalled.position(epoch + 1'200'000, 1600, 9600, 480, 480, true, false) != 480 ||
        stalled.position(epoch + 1'300'000, 7200, 9600, 5760, 960, false, false) != 5760 ||
        stalled.position(epoch + 1'400'000, 7200, 9600, 6240, 6240, false, false) != 6240)
        throw std::runtime_error("A late GPU frame caused persistent silent packets");
    std::fprintf(stderr,"PASS audio clock, 60s x 3 epochs, idle gap, GPU stall and recovery\n");
}

// Synthetic audio can be piped to a decoder. Real loopback is never written.
static void adts(const std::vector<uint8_t>& bytes) {
    const auto n = bytes.size() + 7;
    const uint8_t header[] = {0xff, 0xf1, 0x4c, uint8_t(0x80 | n >> 11), uint8_t(n >> 3),
                              uint8_t((n << 5) | 0x1f), 0xfc};
    if (std::fwrite(header, 1, 7, stdout) != 7 ||
        std::fwrite(bytes.data(), 1, bytes.size(), stdout) != bytes.size())
        throw std::runtime_error("ADTS output failed");
}

static void run(int64_t target, bool tone, bool output) {
    int count = 0, first = -1, frames = 0, peak = 0, active = 0;
    lr::Audio audio([&](int64_t pts, std::vector<uint8_t>&& bytes) {
        if (pts != count * 1024LL || bytes.empty() || bytes.size() > 1536)
            throw std::runtime_error("Invalid AAC packet or timestamp");
        if (count == 0) first = frames;
        ++count;
        if (output && tone) adts(bytes);
    }, tone);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    audio.start(now.QuadPart);
    const auto start = std::chrono::steady_clock::now();
    for (int64_t t = 800; t <= target; t += 800) {
        ++frames;
        if (!tone) std::this_thread::sleep_until(start + std::chrono::microseconds(t * 1'000'000 / 48'000));
        audio.pump(t);
        int level = audio.takePeak();
        peak = std::max(peak,level);
        if (level > 32) ++active;
    }
    const int before = count;
    audio.finish(target);
    peak = std::max(peak,audio.takePeak());
    if (audio.takePeak() != 0 || (tone && target > 1024 && peak != 4096))
        throw std::runtime_error("PCM meter mismatch");
    std::fprintf(stderr, "%s samples=%lld firstAt=%d beforeDrain=%d packets=%d expected=%lld peak=%d active=%d\n",
                 tone ? "tone" : "loopback", target, first, before, count, (target + 1023) / 1024,peak,active);
    if (count != (target + 1023) / 1024)
        throw std::runtime_error("AAC duration or drain mismatch");
}

int main(int argc, char** argv) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;
    if (FAILED(MFStartup(MF_VERSION))) return 3;
    int status = 0;
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--loopback") {
            run(144'000, false, false);
        } else if (argc == 2 && std::string_view(argv[1]) == "--tone") {
            _setmode(_fileno(stdout), _O_BINARY);
            run(144'000, true, true);
        } else {
            checkClock();
            for (int n : {0, 1, 800, 1024, 1025, 4096, 48000, 144000, 1440001}) run(n, true, false);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        status = 1;
    }
    MFShutdown();
    CoUninitialize();
    return status;
}
