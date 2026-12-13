#pragma once
#include <cstdint>
#include <cstdlib>

namespace lr {

// WASAPI reports the first frame of a packet in 100 ns QPC units. Some
// endpoints return a continuous clock with a different epoch and no error
// flag. Keep its useful deltas without letting it stall or skip the stream.
struct AudioClock {
    static constexpr int64_t rate = 48'000;
    static constexpr int64_t ticks = 10'000'000;
    int64_t origin = 0;
    int64_t shift = 0;

    int64_t position(int64_t stamp, int64_t target, int64_t capacity,
                     int64_t written, int64_t previousEnd, bool gap, bool bad) {
        if (bad) return written;
        const auto dt = stamp - origin;
        // Divide first so even an unrelated clock cannot overflow on conversion.
        const auto raw = dt / ticks * rate + dt % ticks * rate / ticks;
        // Packets cannot be older than the endpoint buffer. Allow one video
        // interval ahead for capture and render scheduling differences.
        auto plausible = [&](int64_t t) { return t >= target - capacity && t <= target + rate / 60; };
        if (plausible(raw)) shift = 0;
        // A GPU stall can cause a temporary backlog or a gap. Never keep a
        // translated clock behind already-encoded silence: that would discard
        // every subsequent packet even after the capture thread recovers.
        else if (!plausible(raw + shift) || raw + shift < written - rate / 200)
            shift = written - raw;
        const auto start = raw + shift;
        if (!gap && previousEnd == written && std::abs(start - previousEnd) <= rate / 200)
            return previousEnd;
        return start;
    }
};
}
