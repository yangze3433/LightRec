#pragma once
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>

namespace lr {
// Return the first byte after a 00 00 01 or 00 00 00 01 delimiter.
inline const uint8_t* nextNal(const uint8_t* p, const uint8_t* end) {
    if (end - p < 3) return nullptr;
    for (p += 2; p < end; ++p) {
        p = static_cast<const uint8_t*>(std::memchr(p, 1, end - p));
        if (!p) break;
        if (!p[-1] && !p[-2]) return p + 1;
    }
    return nullptr;
}

// Check only the leading headers, not the slice payload. Every replay GOP
// must start with its own SPS, PPS and IDR even after earlier GOPs expire.
inline bool checkAccessUnit(std::span<const uint8_t> data, bool requestedKey) {
    if (data.empty()) throw std::runtime_error("硬编码器返回空帧");
    const auto end = data.data() + data.size();
    bool sps = false, pps = false;
    for (auto p = nextNal(data.data(), end); p && p < end; p = nextNal(p, end)) {
        switch (*p & 31) {
        case 7: sps = true; break;
        case 8: pps = true; break;
        case 5:
            if (!sps || !pps) throw std::runtime_error("硬编码关键帧缺少 SPS/PPS，无法独立回放");
            return true;
        case 1:
            if (requestedKey) throw std::runtime_error("硬编码器未按要求生成 IDR 关键帧");
            return false;
        }
    }
    throw std::runtime_error("硬编码器输出缺少 H.264 视频帧");
}
}
