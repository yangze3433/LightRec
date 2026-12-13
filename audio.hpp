#pragma once
#include "sound_options.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace lr {

// Use on one COM/MF capture thread. Counts are cumulative stereo frames at 48 kHz.
// Emit receives the first sample index and one headerless 1024-frame AAC-LC packet.
// finish() drains the encoder and pads the final packet with silence.
class Audio {
public:
    using Emit = std::function<void(int64_t, std::vector<uint8_t>&&)>;
    explicit Audio(Emit emit, bool testTone = false, const SoundOptions& sound = {},
                   const std::vector<unsigned long>& pids = {});
    ~Audio();

    void start(int64_t qpcStart);
    void pump(int64_t targetSamples);
    // Maximum absolute PCM value submitted to AAC since the previous poll.
    int takePeak();
    int takeMicPeak();
    void finish(int64_t targetSamples);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
