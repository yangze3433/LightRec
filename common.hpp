#pragma once
#include <windows.h>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>

namespace lr {
inline void check(HRESULT hr, const char* where) {
    if (FAILED(hr)) throw std::runtime_error(std::format("{} (0x{:08X})", where, static_cast<DWORD>(hr)));
}
inline void winError(const char* where, DWORD error = GetLastError()) {
    throw std::runtime_error(std::format("{} (Windows {})", where, error));
}
inline int64_t qpc() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
inline int64_t freq() {
    static const auto hz = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    return hz;
}
inline std::string utf8(std::wstring_view str) {
    if (str.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, str.data(), int(str.size()), nullptr, 0, nullptr, nullptr);
    if (!n) winError("UTF-8");
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, str.data(), int(str.size()), out.data(), n, nullptr, nullptr);
    return out;
}
inline std::wstring wide(std::string_view str) {
    if (str.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str.data(), int(str.size()), nullptr, 0);
    if (!n) winError("UTF-16");
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str.data(), int(str.size()), out.data(), n);
    return out;
}
}
