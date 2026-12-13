#ifdef LR_CURSOR_SHADER
// Compiled into the application by fxc. The viewport is the cursor rectangle.
Texture2D<float4> image : register(t0);
Texture2D<float4> behind : register(t1);
struct Vertex { float4 pos : SV_Position; float2 uv : TEXCOORD; };

Vertex VS(uint id : SV_VertexID) {
    Vertex v;
    v.uv = float2((id << 1) & 2, id & 2);
    v.pos = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return v;
}
int3 pixel(Vertex v) {
    uint w, h;
    image.GetDimensions(w,h);
    return int3(v.uv * float2(w,h),0);
}
float4 ColorPS(Vertex v) : SV_Target {
    return image.Load(pixel(v));
}
float4 MaskPS(Vertex v) : SV_Target {
    int3 p = pixel(v);
    float4 src = image.Load(p);
    uint3 a = uint3(round(src.rgb * 255.0));
    uint3 b = uint3(round(behind.Load(p).rgb * 255.0));
    return float4(src.a ? float3(a ^ b) / 255.0 : src.rgb, 1);
}
#else

#include "cursor.hpp"
#include "common.hpp"
#include "cursor_VS.h"
#include "cursor_ColorPS.h"
#include "cursor_MaskPS.h"
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <vector>

namespace lr {
using Microsoft::WRL::ComPtr;

struct Cursor::Impl {
    ID3D11Device* dev;
    ID3D11DeviceContext* ctx;
    const int sw, sh;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> colorPS, maskPS;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11Texture2D> canvas, image, behind;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11ShaderResourceView> shapeView, behindView;
    std::vector<uint8_t> raw;
    std::vector<uint32_t> pixels;
    DXGI_OUTDUPL_POINTER_POSITION mouse{};
    D3D11_BOX previous{};
    int width = 0, height = 0;
    bool masked = false;

    Impl(ID3D11Device* d, ID3D11DeviceContext* c, int w, int h)
        : dev(d), ctx(c), sw(w), sh(h) {
        check(dev->CreateVertexShader(kCursorVS, sizeof(kCursorVS), nullptr, &vs), "鼠标顶点着色器");
        check(dev->CreatePixelShader(kCursorColorPS, sizeof(kCursorColorPS), nullptr, &colorPS), "鼠标透明着色器");
        check(dev->CreatePixelShader(kCursorMaskPS, sizeof(kCursorMaskPS), nullptr, &maskPS), "鼠标蒙版着色器");
        D3D11_BLEND_DESC b{};
        auto& rt = b.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
        rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
        rt.DestBlendAlpha = D3D11_BLEND_ONE;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        check(dev->CreateBlendState(&b, &blend), "鼠标混合状态");
    }

    ComPtr<ID3D11Texture2D> texture(int w, int h, UINT bind) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w; td.Height = h;
        td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.BindFlags = bind;
        ComPtr<ID3D11Texture2D> result;
        check(dev->CreateTexture2D(&td, nullptr, &result), "分配鼠标合成纹理");
        return result;
    }

    void shape(IDXGIOutputDuplication* dup, UINT size) {
        raw.resize(size);
        DXGI_OUTDUPL_POINTER_SHAPE_INFO s{};
        UINT bytes = 0;
        check(dup->GetFramePointerShape(size, raw.data(), &bytes, &s), "获取鼠标形状失败");
        const bool mono = s.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
        masked = mono || s.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR;
        if (!masked && s.Type != DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR)
            throw std::runtime_error("未知的 DXGI 鼠标格式");
        if (!s.Width || !s.Height || (mono && (s.Height % 2)) ||
            s.Pitch < (mono ? (s.Width + 7) / 8 : s.Width * 4) || size_t(s.Height)*s.Pitch > bytes)
            throw std::runtime_error("DXGI 鼠标形状数据不完整");
        const int h = int(mono ? s.Height / 2 : s.Height);
        if (int(s.Width) != width || h != height) {
            width = int(s.Width);
            height = h;
            image = texture(width, height, D3D11_BIND_SHADER_RESOURCE);
            check(dev->CreateShaderResourceView(image.Get(), nullptr, shapeView.ReleaseAndGetAddressOf()),
                  "创建鼠标形状视图");
            behindView.Reset();
            behind.Reset();
        }
        if (masked && !behind) {
            behind = texture(width, height, D3D11_BIND_SHADER_RESOURCE);
            check(dev->CreateShaderResourceView(behind.Get(), nullptr, &behindView), "创建鼠标背景视图");
        }
        if (mono) {
            // Expand the two 1-bit planes into masked BGRA once per shape change.
            // AND bit 1 selects background XOR; AND bit 0 selects replacement.
            pixels.resize(size_t(width) * height);
            for (int y = 0; y < height; ++y) {
                auto* a = raw.data() + size_t(y) * s.Pitch;
                auto* b = a + size_t(height) * s.Pitch;
                for (int x = 0; x < width; ++x) {
                    auto bit = 0x80u >> (x % 8);
                    pixels[size_t(y)*width + x] = (a[x/8] & bit ? 0xff000000u : 0u) |
                                                   (b[x/8] & bit ? 0x00ffffffu : 0u);
                }
            }
            ctx->UpdateSubresource(image.Get(), 0, nullptr, pixels.data(), width * 4, 0);
        } else {
            ctx->UpdateSubresource(image.Get(), 0, nullptr, raw.data(), s.Pitch, 0);
        }
    }

    ID3D11Texture2D* draw(IDXGIOutputDuplication* dup, const DXGI_OUTDUPL_FRAME_INFO& frame,
                          ID3D11Texture2D* desktop) {
        if (frame.LastMouseUpdateTime.QuadPart) mouse = frame.PointerPosition;
        if (frame.PointerShapeBufferSize) shape(dup, frame.PointerShapeBufferSize);
        // DXGI reports the shape's top left, not its hot spot.
        const int x = mouse.Position.x, y = mouse.Position.y;
        if (!mouse.Visible || !image || x >= sw || y >= sh || x <= -width || y <= -height) {
            previous = {};
            return desktop;
        }
        if (!canvas) {
            canvas = texture(sw, sh, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
            check(dev->CreateRenderTargetView(canvas.Get(), nullptr, &target), "创建鼠标合成视图");
        }
        if (!previous.right || frame.LastPresentTime.QuadPart) {
            ctx->CopyResource(canvas.Get(), desktop);
        } else {
            // A pointer-only update needs just the old rectangle erased.
            ctx->CopySubresourceRegion(canvas.Get(), 0, previous.left, previous.top, 0, desktop, 0, &previous);
        }
        previous = {UINT(std::max(x,0)), UINT(std::max(y,0)), 0,
                    UINT(std::min(x+width,sw)), UINT(std::min(y+height,sh)), 1};
        if (masked)
            ctx->CopySubresourceRegion(behind.Get(), 0, std::max(-x,0), std::max(-y,0), 0, desktop, 0, &previous);
        D3D11_VIEWPORT vp{float(x), float(y), float(width), float(height), 0, 1};
        ctx->RSSetViewports(1,&vp);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(masked ? maskPS.Get() : colorPS.Get(), nullptr, 0);
        ID3D11ShaderResourceView* views[]{shapeView.Get(), masked ? behindView.Get() : nullptr};
        ctx->PSSetShaderResources(0, 2, views);
        ctx->OMSetBlendState(masked ? nullptr : blend.Get(), nullptr, UINT_MAX);
        ctx->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
        ctx->Draw(3,0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView* empty[2]{};
        ctx->PSSetShaderResources(0, 2, empty);
        return canvas.Get();
    }
};

Cursor::Cursor(ID3D11Device* d, ID3D11DeviceContext* c, int w, int h)
    : impl_(std::make_unique<Impl>(d, c, w, h)) {}
Cursor::~Cursor() = default;
ID3D11Texture2D* Cursor::draw(IDXGIOutputDuplication* dup, const DXGI_OUTDUPL_FRAME_INFO& frame,
                             ID3D11Texture2D* desktop) {
    return impl_->draw(dup, frame, desktop);
}
}
#endif
