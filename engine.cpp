#include "engine.hpp"
#include "common.hpp"
#include "audio.hpp"
#include "sound_picker.hpp"
#include "mp4.hpp"
#include <mfapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace lr {
namespace {
namespace fs = std::filesystem;
constexpr size_t MiB = 1024 * 1024;

struct Media {
    bool started = false;
    void start() {
        check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "初始化声音线程失败");
        auto hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        if (FAILED(hr)) {
            CoUninitialize();
            check(hr, "系统音频服务不可用");
        }
        started = true;
    }
    ~Media() {
        if (started) {
            MFShutdown();
            CoUninitialize();
        }
    }
};

struct Block {
    Frame video;
    // At 24 fps each video frame spans 2000 PCM samples, at most two AAC packets.
    std::array<std::vector<uint8_t>, 2> audio;
    size_t size() const { return video.bytes.size() + audio[0].size() + audio[1].size(); }
};
using Ref = std::shared_ptr<const Block>;
using Batch = std::vector<Ref>;

// A replay always starts at an independently decodable frame. Retain at most
// one extra GOP beyond the requested duration, with a hard limit on payload.
class Ring {
    const size_t target;
    std::deque<Ref> queue;
    std::deque<size_t> keys;
    size_t first = 0;
public:
    size_t bytes = 0;
    Ring(int seconds, int fps) : target(size_t(seconds) * fps) {}
    size_t size() const { return queue.size(); }
    Batch snapshot() const { return {queue.begin(), queue.end()}; }
    void add(const Ref& block) {
        if (block->video.idr) keys.push_back(first + queue.size());
        if (keys.empty()) throw std::runtime_error("回放未从关键帧开始");
        queue.push_back(block);
        bytes += block->size();
        while (keys.size() > 1 && (first + queue.size() >= keys[1] + target || bytes > 256 * MiB)) {
            keys.pop_front();
            while (first < keys.front()) {
                bytes -= queue.front()->size();
                queue.pop_front();
                ++first;
            }
        }
    }
};

fs::path fileName(const fs::path& folder, bool replay) {
    SYSTEMTIME now;
    GetLocalTime(&now);
    return folder / std::format(L"{}_{:04}{:02}{:02}_{:02}{:02}{:02}_{:03}.mp4",
        replay ? L"回放" : L"录屏", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
}

struct Film {
    const fs::path path;
    const bool audio;
    const bool replay;
    const VideoOptions video;
    std::atomic<bool> failed{false};
    std::unique_ptr<Mp4> mp4; // owned by the disk thread
    int64_t count = 0;

    Film(const Options& options, bool clip)
        : path(fileName(options.folder, clip)), audio(options.audio.enabled()), replay(clip), video(options.video) {}

    void append(const Batch& blocks, bool close) {
        const auto partial = path.wstring() + L".part";
        if (!mp4 && !blocks.empty()) {
            std::error_code ec;
            fs::create_directories(path.parent_path(), ec);
            if (ec) winError("无法创建保存目录", ec.value());
            if (fs::exists(path)) throw std::runtime_error("同名录像已存在，请重新保存");
            mp4 = std::make_unique<Mp4>(partial, audio, video);
        }
        for (const auto& b : blocks) {
            mp4->video(b->video.bytes, b->video.idr);
            for (const auto& packet : b->audio)
                if (!packet.empty()) mp4->audio(packet);
            ++count;
        }
        if (close) {
            if (!mp4) throw std::runtime_error("录制时间过短，未生成文件");
            mp4->finish();
            mp4.reset();
            if (!MoveFileW(partial.c_str(), path.c_str())) winError("MP4 写完后更名失败，文件保留为 .part");
        }
    }
};

using FilmRef = std::shared_ptr<Film>;

// The disk worker exists only for a capture session. Never wait for disk writes
// on the capture path. Replay snapshots hold references to compressed packets.
class Disk {
    struct Job {
        FilmRef film;
        Batch blocks;
        size_t bytes;
        bool close;
    };
    std::function<void(Notice, bool)> announce;
    std::deque<Job> jobs;
    std::mutex mutex;
    std::condition_variable ready;
    size_t queued = 0;
    bool stopping = false;
    std::thread worker;

    void run() {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(mutex);
                ready.wait(lock, [&] { return stopping || !jobs.empty(); });
                if (jobs.empty()) return;
                job = std::move(jobs.front());
                jobs.pop_front();
                queued -= job.bytes;
            }
            auto& film = *job.film;
            if (film.failed) continue;
            try {
                film.append(job.blocks, job.close);
                if (job.close) {
                    auto msg = std::format("{}已保存 · {:.1f} 秒", film.replay ? "回放" : "录屏", double(film.count) / film.video.fps);
                    announce({false, std::move(msg), film.path}, film.replay);
                }
            } catch (const std::exception& e) {
                film.mp4.reset();
                film.failed = true;
                announce({true, std::format("{}保存失败 · {}", film.replay ? "回放" : "录屏", e.what()), {}}, film.replay);
            }
        }
    }
public:
    explicit Disk(std::function<void(Notice, bool)> notify) : announce(std::move(notify)), worker([this] { run(); }) {}
    ~Disk() {
        { std::lock_guard lock(mutex); stopping = true; }
        ready.notify_one();
        worker.join();
    }
    void send(const FilmRef& film, Batch blocks, bool close) {
        size_t bytes = 0;
        if (!film->replay) for (const auto& b : blocks) bytes += b->size();
        {
            std::lock_guard lock(mutex);
            if (!close && queued + bytes > 32 * MiB)
                throw std::runtime_error("磁盘写入跟不上录制速度，已停止采集");
            jobs.push_back({film, std::move(blocks), bytes, close});
            queued += bytes;
        }
        ready.notify_one();
    }
};

struct Command {
    Action action;
    Options options;
};

// Controls take effect at a video frame boundary. AAC output can arrive a few
// frames later, so apply the same controls to the muxer only after both tracks
// have crossed that boundary.
enum class Op { StartRecord, StopRecord, StartReplay, StopReplay, Save };
struct Boundary { int64_t frame; Op op; };

struct Session {
    Options opt;
    const int samplesPerFrame;
    Disk disk;
    Status state;
    Media media;
    Video video;
    std::unique_ptr<Audio> sound;
    std::deque<Frame> pending;
    std::deque<std::vector<uint8_t>> audio;
    std::deque<Boundary> commands;
    std::unique_ptr<Ring> ring;
    FilmRef recording;
    Batch batch;
    int64_t committed = 0;
    int64_t audioCount = 0;
    int64_t recordStart = 0;
    bool forceKey = true;
    bool dirty = true;

    explicit Session(const Options& options, std::function<void(Notice, bool)> notify)
        : opt(options), samplesPerFrame(48000 / options.video.fps), disk(std::move(notify)), video(options.video) {
        state.encoder = video.encoder();
        state.device = video.description();
        if (opt.audio.enabled()) {
            media.start();
            std::vector<DWORD> pids;
            if (!opt.audio.apps.empty() && opt.video.source == Source::Desktop)
                pids = soundProcesses(opt.audio.apps);
            sound = std::make_unique<Audio>([this](int64_t pts, std::vector<uint8_t>&& bytes) {
                if (pts != audioCount * 1024) throw std::runtime_error("声音时间戳不连续");
                ++audioCount;
                audio.push_back(std::move(bytes));
            }, opt.video.source != Source::Desktop, opt.audio, pids);
        }
    }

    void apply(Op op) {
        commands.push_back({state.frames, op});
        dirty = true;
        if (op == Op::StartRecord || op == Op::StopRecord) {
            state.recording = op == Op::StartRecord;
            state.recorded = 0;
            recordStart = state.frames;
        }
        if (op == Op::StartReplay || op == Op::StopReplay) {
            state.replay = op == Op::StartReplay;
            state.buffered = 0;
            state.bytes = 0;
        }
        if (op == Op::StartRecord || op == Op::StartReplay) forceKey = true;
    }

    void endRecord() {
        if (recording) {
            if (!recording->failed)
                disk.send(recording, std::exchange(batch, {}), true);
            batch.clear();
            recording.reset();
        }
    }

    void controls() {
        while (!commands.empty() && commands.front().frame == committed) {
            auto op = commands.front().op;
            commands.pop_front();
            switch (op) {
            case Op::StartRecord: recording = std::make_shared<Film>(opt, false); break;
            case Op::StopRecord: endRecord(); break;
            case Op::StartReplay: ring = std::make_unique<Ring>(opt.replaySeconds, opt.video.fps); break;
            case Op::StopReplay: ring.reset(); break;
            case Op::Save:
                disk.send(std::make_shared<Film>(opt, true), ring->snapshot(), true);
                break;
            }
        }
    }

    void commit() {
        controls();
        while (!pending.empty()) {
            // Round each boundary to its nearest AAC packet. At 48 kHz the
            // maximum stream-start offset is half a packet (10.67 ms).
            auto tick = [this](int64_t frame) { return (frame * samplesPerFrame + 512) / 1024; };
            const size_t packets = sound ? size_t(tick(committed + 1) - tick(committed)) : 0;
            if (audio.size() < packets) break;
            auto block = std::make_shared<Block>();
            block->video = std::move(pending.front());
            pending.pop_front();
            for (size_t i = 0; i < packets; ++i) {
                block->audio.at(i) = std::move(audio.front());
                audio.pop_front();
            }
            if (ring) {
                ring->add(block);
                if (state.replay) {
                    state.buffered = ring->size();
                    state.bytes = ring->bytes;
                }
            }
            if (recording && !recording->failed) {
                batch.push_back(block);
                if (batch.size() == 15 || (batch.size() == 1 && block->video.idr))
                    disk.send(recording, std::exchange(batch, {}), false);
            }
            ++committed;
            controls();
        }
        if (pending.size() > size_t(opt.video.fps)) throw std::runtime_error("音频编码已落后超过一秒");
    }

    void capture(bool repeat, int64_t nextDeadline) {
        auto f = video.next(forceKey, repeat, nextDeadline);
        state.fresh += f.fresh;
        state.late += repeat;
        forceKey = false;
        pending.push_back(std::move(f));
        ++state.frames;
        if (state.recording) state.recorded = state.frames - recordStart;
        if (sound) sound->pump(state.frames * samplesPerFrame);
        commit();
    }

    void finish() {
        if (sound) sound->finish(state.frames * samplesPerFrame);
        commit();
        if (committed != state.frames) throw std::runtime_error("音频收尾时缺少 AAC 数据");
        endRecord();
    }
};
} // namespace

struct Engine::Impl {
    std::function<void()> wake;
    mutable std::mutex mutex;
    std::condition_variable incoming;
    std::vector<Command> inbox;
    Status view;
    std::vector<Notice> messages;
    bool quit = false;
    std::thread thread;

    explicit Impl(std::function<void()> notify) : wake(std::move(notify)), thread([this] { run(); }) {}
    ~Impl() {
        push(Action::Exit, {});
        thread.join();
    }
    void push(Action action, const Options& options) {
        {
            std::lock_guard lock(mutex);
            if (quit) return;
            if (action == Action::Exit) quit = true;
            inbox.push_back({action, options});
        }
        incoming.notify_one();
    }
    void publish(Status s) {
        {
            std::lock_guard lock(mutex);
            s.saving = view.saving;
            view = std::move(s);
        }
        wake();
    }
    void notify(Notice event, bool replay = false) {
        {
            std::lock_guard lock(mutex);
            messages.push_back(std::move(event));
            if (replay) view.saving = false;
        }
        wake();
    }

    bool process(Session& s) {
        std::vector<Command> items;
        { std::lock_guard lock(mutex); items.swap(inbox); }
        if (s.recording && s.recording->failed && s.state.recording) s.apply(Op::StopRecord);
        for (const auto& command : items) {
            switch (command.action) {
            case Action::Record: s.apply(s.state.recording ? Op::StopRecord : Op::StartRecord); break;
            case Action::Replay: s.apply(s.state.replay ? Op::StopReplay : Op::StartReplay); break;
            case Action::Save: {
                if (!s.state.replay || !s.state.buffered) {
                    notify({true, "请先开启即时回放，等待缓存开始", {}});
                    break;
                }
                bool busy;
                {
                    std::lock_guard lock(mutex);
                    busy = view.saving;
                    view.saving = true;
                }
                if (busy) notify({true, "上一个回放仍在保存中", {}});
                else s.apply(Op::Save);
                break;
            }
            case Action::Exit: return false;
            }
        }
        return s.state.recording || s.state.replay;
    }

    void record(const Command& first) {
        Status starting;
        starting.starting = true;
        publish(starting);
        Session s(first.options, [this](Notice n, bool replay) { notify(std::move(n), replay); });
        s.apply(first.action == Action::Replay ? Op::StartReplay : Op::StartRecord);
        const int fps = s.opt.video.fps;
        auto start = qpc();
        if (s.sound) s.sound->start(start);
        try {
            for (;;) {
                const auto deadline = start + s.state.frames * freq() / fps;
                if (s.state.frames && !process(s)) break;
                const auto delay = qpc() - deadline;
                if (delay > freq() * 2)
                    throw std::runtime_error("采集暂停超过两秒，请检查显卡负载或休眠状态");
                s.capture(delay >= freq() / fps && s.state.frames > 0,
                          start + (s.state.frames + 1) * freq() / fps);
                if (s.state.encoder == Encoder::Nvenc) {
                    if (auto warning = s.video.takeWarning(); !warning.empty())
                        notify({false,std::move(warning),{},s.state.encoder,true});
                }
                if (s.dirty || s.state.frames % (fps / 2) == 0) {
                    if (s.sound) {
                        s.state.audioPeak = s.sound->takePeak();
                        s.state.micPeak = s.sound->takeMicPeak();
                    }
                    publish(s.state);
                    s.dirty = false;
                }
            }
            s.finish();
        } catch (const std::exception&) {
            // A lost display or audio endpoint must not discard the already muxable recording.
            s.endRecord();
            throw;
        }
        s.state.recording = s.state.replay = false;
        s.state.buffered = s.state.recorded = 0;
        s.state.bytes = 0;
        publish(s.state);
    }

    void run() {
        for (;;) {
            Command first;
            {
                std::unique_lock lock(mutex);
                incoming.wait(lock, [&] { return quit || !inbox.empty(); });
                if (quit) break;
                first = std::move(inbox.front());
                inbox.erase(inbox.begin());
            }
            if (first.action == Action::Save) {
                notify({true, "请先开启即时回放", {}});
                continue;
            }
            try {
                record(first);
            } catch (const VideoError& e) {
                notify({true, std::format("采集已停止 · {}", e.what()), {}, e.encoder}, true);
                publish({});
            } catch (const std::exception& e) {
                notify({true, std::format("采集已停止 · {}", e.what()), {}}, true);
                publish({});
            }
        }
        Status done;
        done.exited = true;
        publish(done);
    }
};

Engine::Engine(std::function<void()> wake) : impl_(std::make_unique<Impl>(std::move(wake))) {}
Engine::~Engine() = default;
void Engine::send(Action action, const Options& options) { impl_->push(action, options); }
Status Engine::status() const { std::lock_guard lock(impl_->mutex); return impl_->view; }
std::vector<Notice> Engine::notices() {
    std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->messages, {});
}
}
