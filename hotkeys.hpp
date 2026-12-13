#pragma once

#include <windows.h>
#include <array>
#include <filesystem>
#include <string>

namespace lr {
class Hotkeys {
public:
    // Called on the window thread. WM_HOTKEY uses the main panel's action IDs.
    void start(HWND target, const std::filesystem::path& path);
    void stop();
    std::wstring label(int actionId) const;
    bool ready(int actionId) const;
    bool edit(HWND owner);

private:
    struct Binding {
        UINT mods, vk;
        bool operator==(const Binding&) const = default;
        std::wstring label() const;
        const wchar_t* error() const;
    };
    using Bindings = std::array<Binding,3>;
    static constexpr Bindings defaults{{
        {MOD_CONTROL | MOD_ALT,VK_F9},
        {MOD_CONTROL | MOD_ALT,VK_F8},
        {MOD_CONTROL | MOD_ALT,VK_F10}
    }};
    struct Editor;
    HWND target_{};
    std::filesystem::path path_;
    Bindings keys_ = defaults;
    std::array<bool,3> active_{};

    bool bind(size_t index, Binding binding);
    void commit(const Bindings& next);
};
}
