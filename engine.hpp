#pragma once
#include "video.hpp"
#include "sound_options.hpp"
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace lr {
struct Options {
    VideoOptions video;
    SoundOptions audio;
    int replaySeconds = 30;
    std::filesystem::path folder;
};

enum class Action { Record, Replay, Save, Exit };
struct Status {
    bool starting{}, recording{}, replay{}, saving{}, exited{};
    int64_t frames{}, fresh{}, late{}, recorded{}, buffered{};
    int audioPeak{}, micPeak{};
    size_t bytes{};
    Encoder encoder = Encoder::None;
    std::string device;
    bool active() const { return starting || recording || replay; }
};
struct Notice {
    bool error;
    std::string message;
    std::filesystem::path file;
    Encoder encoder = Encoder::None;
    bool logOnly = false;
};

class Engine {
public:
    // The callback only signals a change. UI operations remain on the UI thread.
    explicit Engine(std::function<void()> wake);
    ~Engine();
    void send(Action action, const Options& options = {});
    Status status() const;
    std::vector<Notice> notices();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
