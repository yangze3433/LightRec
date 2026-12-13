#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace lr {
constexpr int FPS = 60, WIDTH = 1920, HEIGHT = 1080;
constexpr int SAMPLES_PER_FRAME = 48000 / FPS;
enum class Source { Desktop, Pattern, Still, Stress };

struct VideoOptions {
    int mbps = 12;
    bool crop = false;
    bool pointer = false;
    Source source = Source::Desktop;
    uintptr_t window{};
    uint32_t process{};
    std::wstring monitor;
    int width = WIDTH, height = HEIGHT, fps = FPS;
};

struct Frame {
    std::vector<uint8_t> bytes;
    bool idr;
    bool fresh;
};

class Video {
public:
    explicit Video(VideoOptions options);
    ~Video();
    Frame next(bool forceIdr, bool repeat = false, int64_t deadline = 0);
    std::string description() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
