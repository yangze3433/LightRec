#pragma once
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace lr {
constexpr int FPS = 60, WIDTH = 1920, HEIGHT = 1080;
constexpr int SAMPLES_PER_FRAME = 48000 / FPS;
enum class Encoder { None, Qsv, Nvenc, Amf };
constexpr Encoder encoderFor(uint32_t vendor) {
    switch (vendor) {
    case 0x8086: return Encoder::Qsv;
    case 0x10de: return Encoder::Nvenc;
    case 0x1002: return Encoder::Amf;
    default: return Encoder::None;
    }
}
constexpr const wchar_t* encoderLabel(Encoder encoder) {
    switch (encoder) {
    case Encoder::Qsv: return L"Intel QSV";
    case Encoder::Nvenc: return L"NVIDIA NVENC";
    case Encoder::Amf: return L"AMD AMF（实验性）";
    default: return L"自动硬编码";
    }
}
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

struct VideoError : std::runtime_error {
    Encoder encoder;
    VideoError(Encoder kind, const std::string& text) : std::runtime_error(text), encoder(kind) {}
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
    std::string diagnostic() const;
    std::string takeWarning();
    Encoder encoder() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
