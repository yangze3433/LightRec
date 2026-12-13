#pragma once
#include <string>
#include <vector>
namespace lr {
struct SoundOptions {
    bool system = true, mic = false;
    std::wstring micId;
    std::vector<std::wstring> apps;
    bool enabled() const { return system || mic || !apps.empty(); }
    bool operator==(const SoundOptions&) const = default;
};
}
