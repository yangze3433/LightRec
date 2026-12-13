#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>
#include <memory>

namespace lr {
// Use once per acquired desktop frame, including mouse-only updates.
// The returned texture is borrowed for this acquisition.
class Cursor {
public:
    Cursor(ID3D11Device*, ID3D11DeviceContext*, int screenW, int screenH);
    ~Cursor();
    ID3D11Texture2D* draw(IDXGIOutputDuplication* dup, const DXGI_OUTDUPL_FRAME_INFO& frame,
                          ID3D11Texture2D* desktop);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
