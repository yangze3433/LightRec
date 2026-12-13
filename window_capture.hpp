#pragma once
#include <windows.h>
#include <memory>
struct ID3D11Device;
struct ID3D11Texture2D;
namespace lr {
class WindowCapture {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    WindowCapture(HWND target, DWORD pid, ID3D11Device* device, bool pointer, int& w, int& h);
    ~WindowCapture();
    ID3D11Texture2D* acquire(bool first, int& w, int& h);
    void release();
};
}
