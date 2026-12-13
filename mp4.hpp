#pragma once
#include "video.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

namespace lr {

// Constant frame rate H.264 without B-frames, optional 48 kHz stereo AAC-LC.
// The first video sample must include SPS, PPS and IDR. Each track starts at 0.
// Call finish before publishing the file. An exception leaves it incomplete.
class Mp4 {
public:
    Mp4(const std::filesystem::path& path, bool withAudio, const VideoOptions& opt = {});
    ~Mp4();
    void video(std::span<const uint8_t> annexB, bool idr);
    void audio(std::span<const uint8_t> rawAac);
    void finish();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    Impl& active();
};

} // namespace lr
