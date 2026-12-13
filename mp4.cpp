#include "mp4.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace lr {
namespace {
using Bytes = std::span<const uint8_t>;
using Buffer = std::vector<uint8_t>;
constexpr uint32_t clockRate = 48000;

[[noreturn]] void ioError(const char* message) {
    const DWORD code = GetLastError();
    throw std::runtime_error(std::string(message) + " (Win32 " + std::to_string(code) + ")");
}

// Coalesce small NAL units, lengths and AAC samples into large sequential writes.
class Output {
    HANDLE file;
    std::array<uint8_t, 128 * 1024> pending;
    size_t used = 0;
    uint64_t total = 0;

    void write(Bytes bytes) {
        DWORD written = 0;
        if (!WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr))
            ioError("写入 MP4 失败");
        if (written != bytes.size()) throw std::runtime_error("MP4 写入不完整，请检查磁盘空间");
    }

    void flush() {
        if (used) write({pending.data(), used});
        used = 0;
    }

public:
    explicit Output(const std::filesystem::path& path)
        : file(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        if (file == INVALID_HANDLE_VALUE) ioError("无法新建 MP4");
    }

    ~Output() {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }

    uint64_t position() const { return total; }

    void put(Bytes bytes) {
        if (bytes.size() > pending.size() - used) flush();
        if (bytes.size() >= pending.size()) {
            write(bytes);
        } else {
            std::memcpy(pending.data() + used, bytes.data(), bytes.size());
            used += bytes.size();
        }
        total += bytes.size();
    }

    void commit(uint64_t mdat, uint64_t length) {
        flush();
        LARGE_INTEGER pos;
        pos.QuadPart = static_cast<LONGLONG>(mdat + 8);
        if (!SetFilePointerEx(file, pos, nullptr, FILE_BEGIN)) ioError("无法定位 MP4 数据头");
        const auto size = _byteswap_uint64(length);
        write({reinterpret_cast<const uint8_t*>(&size), sizeof(size)});
        if (!FlushFileBuffers(file)) ioError("MP4 写盘失败");
        if (!CloseHandle(file)) ioError("MP4 关闭失败");
        file = INVALID_HANDLE_VALUE;
    }
};

struct Chunk {
    uint64_t offset;
    uint32_t samples;
};

struct Track {
    std::vector<uint32_t> sizes;
    std::vector<Chunk> chunks;
};

// Build the metadata only when closing. A sample needs just a 32-bit size
// while recording; time intervals are constant and nearby samples share offsets.
struct Boxes {
    const uint32_t width, height;
    Buffer data;
    explicit Boxes(const VideoOptions& opt) : width(opt.width), height(opt.height) {}
    void u8(unsigned n) { data.push_back(static_cast<uint8_t>(n)); }
    void u16(unsigned n) { u8(n >> 8); u8(n); }
    void u32(uint32_t n) { u16(n >> 16); u16(n); }
    void u64(uint64_t n) { u32(static_cast<uint32_t>(n >> 32)); u32(static_cast<uint32_t>(n)); }
    void zeros(size_t n) { data.insert(data.end(), n, 0); }
    void append(Bytes s) { data.insert(data.end(), s.begin(), s.end()); }
    void type(const char* name) { data.insert(data.end(), name, name + 4); }

    void patch(size_t at, uint32_t n) {
        const auto value = _byteswap_ulong(n);
        std::memcpy(data.data() + at, &value, 4);
    }

    template<class Write>
    void box(const char* name, Write body) {
        const size_t start = data.size();
        u32(0);
        type(name);
        body();
        patch(start, static_cast<uint32_t>(data.size() - start));
    }

    void matrix() {
        u32(0x10000); zeros(12);
        u32(0x10000); zeros(12);
        u32(0x40000000);
    }

    void timeHeader(uint64_t duration, uint32_t trackId = 0) {
        const bool wide = duration > UINT32_MAX;
        u32((wide ? 0x01000000 : 0) | (trackId ? 7 : 0));
        zeros(wide ? 16 : 8); // creation/modification dates
        if (trackId) { u32(trackId); u32(0); }
        else u32(clockRate);
        if (wide) u64(duration);
        else u32(static_cast<uint32_t>(duration));
    }

    void videoEntry(Bytes sps, Bytes pps) {
        box("avc1", [&] {
            zeros(6); u16(1); zeros(16);
            u16(width); u16(height);
            u32(72 << 16); u32(72 << 16);
            u32(0); u16(1); zeros(32);
            u16(24); u16(0xffff);
            box("avcC", [&] {
                u8(1); append(sps.subspan(1, 3)); // profile, constraints and level
                u8(0xff); u8(0xe1); // four-byte NAL lengths and one SPS
                u16(static_cast<unsigned>(sps.size())); append(sps);
                u8(1); u16(static_cast<unsigned>(pps.size())); append(pps);
                if (sps[1] == 100) { // High profile, NV12 (8-bit 4:2:0)
                    u8(0xfd); u8(0xf8); u8(0xf8); u8(0);
                }
            });
            box("pasp", [&] { u32(1); u32(1); });
        });
    }

    void audioEntry() {
        box("mp4a", [&] {
            zeros(6); u16(1); zeros(8);
            u16(2); u16(16); u32(0); u32(clockRate << 16);
            box("esds", [&] {
                u32(0);
                u8(3); u8(25); u16(2); u8(0); // ES descriptor
                u8(4); u8(17); u8(0x40); u8(0x15); // MPEG-4 audio
                u8(0); u16(1536); u32(128000); u32(128000);
                u8(5); u8(2); u16(0x1190); // AAC-LC, 48 kHz, stereo
                u8(6); u8(1); u8(2);
            });
        });
    }

    void index(const Track& track, uint32_t step, std::span<const uint32_t> sync) {
        const auto count = static_cast<uint32_t>(track.sizes.size());
        box("stts", [&] { u32(0); u32(1); u32(count); u32(step); });
        if (!sync.empty()) box("stss", [&] {
            u32(0); u32(static_cast<uint32_t>(sync.size()));
            for (auto key : sync) u32(key);
        });
        box("stsc", [&] {
            u32(0);
            const size_t entryCount = data.size();
            u32(0);
            uint32_t entries = 0, last = 0, chunk = 0;
            for (const auto& c : track.chunks) {
                ++chunk;
                if (last == c.samples) continue;
                u32(chunk); u32(c.samples); u32(1);
                last = c.samples;
                ++entries;
            }
            patch(entryCount, entries);
        });
        box("stsz", [&] {
            u32(0); u32(0); u32(count);
            for (auto size : track.sizes) u32(size);
        });
        const bool wide = track.chunks.back().offset > UINT32_MAX;
        box(wide ? "co64" : "stco", [&] {
            u32(0); u32(static_cast<uint32_t>(track.chunks.size()));
            for (const auto& c : track.chunks) {
                if (wide) u64(c.offset);
                else u32(static_cast<uint32_t>(c.offset));
            }
        });
    }

    template<class Entry>
    void track(const Track& t, uint32_t step, std::span<const uint32_t> sync, Entry entry) {
        const bool video = !sync.empty();
        const uint64_t duration = t.sizes.size() * uint64_t(step);
        box("trak", [&] {
            box("tkhd", [&] {
                timeHeader(duration, video ? 1 : 2);
                zeros(12); u16(video ? 0 : 0x100); u16(0);
                matrix();
                u32(video ? (width << 16) : 0); u32(video ? (height << 16) : 0);
            });
            box("mdia", [&] {
                box("mdhd", [&] { timeHeader(duration); u16(0x55c4); u16(0); });
                box("hdlr", [&] {
                    u32(0); u32(0); type(video ? "vide" : "soun"); zeros(12);
                    type(video ? "H264" : "AAC "); u8(0);
                });
                box("minf", [&] {
                    if (video) box("vmhd", [&] { u32(1); zeros(8); });
                    else box("smhd", [&] { u32(0); u32(0); });
                    box("dinf", [&] {
                        box("dref", [&] {
                            u32(0); u32(1);
                            box("url ", [&] { u32(1); });
                        });
                    });
                    box("stbl", [&] {
                        box("stsd", [&] { u32(0); u32(1); entry(); });
                        index(t, step, sync);
                    });
                });
            });
        });
    }
};

// Return the first byte after a 00 00 01 or 00 00 00 01 delimiter.
const uint8_t* nextNal(const uint8_t* p, const uint8_t* end) {
    if (end - p < 3) return nullptr;
    for (p += 2; p < end; ++p) {
        p = static_cast<const uint8_t*>(std::memchr(p, 1, end - p));
        if (!p) break;
        if (!p[-1] && !p[-2]) return p + 1;
    }
    return nullptr;
}

void parameter(Buffer& saved, Bytes nal) {
    if (nal.size() > UINT16_MAX) throw std::runtime_error("H.264 参数集长度无效");
    if (saved.empty()) saved.assign(nal.begin(), nal.end());
    else if (!std::equal(saved.begin(), saved.end(), nal.begin(), nal.end()))
        throw std::runtime_error("录制过程中 H.264 编码参数发生变化");
}
} // namespace

struct Mp4::Impl {
    Output out;
    bool withAudio;
    const VideoOptions format;
    uint64_t mdat;
    Track v, a;
    std::vector<uint32_t> sync;
    Buffer sps, pps, audioBlock;
    uint32_t audioCount = 0;
    uint64_t videoEnd = 0;

    Impl(const std::filesystem::path& path, bool sound, const VideoOptions& opt)
        : out(path), withAudio(sound), format(opt) {
        Boxes head(format);
        head.box("ftyp", [&] {
            head.type("isom"); head.u32(512);
            head.type("isom"); head.type("iso2"); head.type("avc1"); head.type("mp41");
        });
        mdat = head.data.size();
        head.u32(1); head.type("mdat"); head.u64(0);
        out.put(head.data);
    }

    void video(Bytes data, bool idr) {
        if (v.sizes.empty() && !idr) throw std::runtime_error("MP4 首帧必须为 IDR");
        if (data.empty()) throw std::runtime_error("收到空 H.264 帧");
        const uint64_t offset = out.position();
        const auto* end = data.data() + data.size();
        bool haveSlice = false, haveIdr = false;
        for (auto* p = nextNal(data.data(), end); p; ) {
            const auto* next = nextNal(p, end);
            auto* stop = next ? next - 3 : end;
            while (stop > p && !stop[-1]) --stop;
            if (stop == p) throw std::runtime_error("H.264 NAL 单元为空");
            const Bytes nal(p, stop);
            const unsigned type = p[0] & 31;
            if (type == 7) parameter(sps, nal);
            else if (type == 8) parameter(pps, nal);
            else if (type != 9 && type != 12) { // omit AUD and filler
                haveSlice |= type == 1 || type == 5;
                haveIdr |= type == 5;
                const auto len = _byteswap_ulong(static_cast<unsigned long>(nal.size()));
                out.put({reinterpret_cast<const uint8_t*>(&len), 4});
                out.put(nal);
            }
            p = next;
        }
        if (!haveSlice || haveIdr != idr) throw std::runtime_error("H.264 帧缺失或 IDR 标记不符");
        if (sps.size() < 4 || pps.size() < 2) throw std::runtime_error("H.264 首帧缺少有效的 SPS/PPS");
        if (offset != videoEnd || v.chunks.back().samples == uint32_t(format.fps)) v.chunks.push_back({offset, 0});
        ++v.chunks.back().samples;
        videoEnd = out.position();
        v.sizes.push_back(static_cast<uint32_t>(videoEnd - offset));
        if (idr) sync.push_back(static_cast<uint32_t>(v.sizes.size()));
    }

    void flushAudio() {
        if (!audioCount) return;
        a.chunks.push_back({out.position(), audioCount});
        out.put(audioBlock);
        audioBlock.clear();
        audioCount = 0;
    }

    void audio(Bytes data) {
        if (!withAudio || v.sizes.empty()) throw std::runtime_error("MP4 音轨未启用或缺少视频首帧");
        if (data.empty()) throw std::runtime_error("收到空 AAC 包");
        a.sizes.push_back(static_cast<uint32_t>(data.size()));
        audioBlock.insert(audioBlock.end(), data.begin(), data.end());
        if (++audioCount == 24) flushAudio(); // 512 ms per audio chunk
    }

    void finish() {
        if (v.sizes.empty()) throw std::runtime_error("没有可保存的视频帧");
        if (withAudio && a.sizes.empty()) throw std::runtime_error("启用声音但未收到 AAC 包");
        flushAudio();
        const uint64_t length = out.position() - mdat;
        Boxes meta(format);
        const uint32_t videoStep = clockRate / format.fps;
        meta.data.reserve(1200 + (v.sizes.size() + a.sizes.size() + sync.size()) * 4
                          + (v.chunks.size() + a.chunks.size()) * 20);
        meta.box("moov", [&] {
            meta.box("mvhd", [&] {
                meta.timeHeader(std::max(v.sizes.size() * uint64_t(videoStep), a.sizes.size() * 1024ull));
                meta.u32(0x10000); meta.u16(0x100); meta.zeros(10);
                meta.matrix(); meta.zeros(24); meta.u32(withAudio ? 3 : 2);
            });
            meta.track(v, videoStep, sync, [&] { meta.videoEntry(sps, pps); });
            if (withAudio) meta.track(a, 1024, {}, [&] { meta.audioEntry(); });
        });
        out.put(meta.data);
        out.commit(mdat, length);
    }
};

Mp4::Mp4(const std::filesystem::path& path, bool withAudio, const VideoOptions& opt)
    : impl_(std::make_unique<Impl>(path, withAudio, opt)) {}
Mp4::~Mp4() = default;

Mp4::Impl& Mp4::active() {
    if (!impl_) throw std::runtime_error("MP4 已关闭");
    return *impl_;
}

void Mp4::video(Bytes annexB, bool idr) { active().video(annexB, idr); }
void Mp4::audio(Bytes rawAac) { active().audio(rawAac); }
void Mp4::finish() {
    active().finish();
    impl_.reset();
}
} // namespace lr
