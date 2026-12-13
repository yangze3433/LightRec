#include "cursor.hpp"
#include "common.hpp"
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;
using lr::check;

// No desktop duplication session is opened. All pixels belong to the test.
struct Shapes final : IDXGIOutputDuplication {
    DXGI_OUTDUPL_POINTER_SHAPE_INFO info{};
    std::vector<uint8_t> data;
    int reads = 0;
    HRESULT STDMETHODCALLTYPE GetFramePointerShape(UINT size, void* out, UINT* used,
                                                   DXGI_OUTDUPL_POINTER_SHAPE_INFO* s) override {
        if (data.size() != size) return E_INVALIDARG;
        ++reads;
        *s = info;
        *used = size;
        std::memcpy(out, data.data(), size);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT*,void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID,void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetDesc(DXGI_OUTDUPL_DESC*) override {}
    HRESULT STDMETHODCALLTYPE AcquireNextFrame(UINT,DXGI_OUTDUPL_FRAME_INFO*,IDXGIResource**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFrameDirtyRects(UINT,RECT*,UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFrameMoveRects(UINT,DXGI_OUTDUPL_MOVE_RECT*,UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MapDesktopSurface(DXGI_MAPPED_RECT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnMapDesktopSurface() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ReleaseFrame() override { return E_NOTIMPL; }
};

int main() {
    try {
        constexpr int w = 64, h = 48;
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> ctx;
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx), "D3D11CreateDevice");
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w; d.Height = h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        ComPtr<ID3D11Texture2D> desktop, staging;
        check(dev->CreateTexture2D(&d,nullptr,&desktop), "test background");
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check(dev->CreateTexture2D(&d,nullptr,&staging), "test readback");
        ComPtr<ID3D11VideoDevice> video;
        check(dev.As(&video), "video device");
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC spec{};
        spec.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        spec.InputFrameRate = spec.OutputFrameRate = {60,1};
        spec.InputWidth = spec.OutputWidth = w;
        spec.InputHeight = spec.OutputHeight = h;
        ComPtr<ID3D11VideoProcessorEnumerator> vp;
        check(video->CreateVideoProcessorEnumerator(&spec,&vp), "video processor");
        std::vector<uint32_t> bg(w*h);
        auto background = [&](uint32_t seed) {
            for (int i = 0; i < w*h; ++i) bg[i] = 0xff000000 | (0xffffff & (i*15259u + seed));
            ctx->UpdateSubresource(desktop.Get(),0,nullptr,bg.data(),w*4,0);
        };
        background(15343);
        Shapes source;
        lr::Cursor cursor(dev.Get(),ctx.Get(),w,h);
        DXGI_OUTDUPL_FRAME_INFO frame{};
        auto show = [&](int x, int y, bool visible, bool update) {
            frame.LastMouseUpdateTime.QuadPart = 1;
            frame.PointerPosition = {{x, y}, visible};
            if (update) frame.PointerShapeBufferSize = UINT(source.data.size());
        };
        int tested = 0;
        auto expect = [&](const char* name, bool overlay, int x, int y, int count, auto pixelAt) {
            auto* out = cursor.draw(&source,frame,desktop.Get());
            frame = {};
            if ((out != desktop.Get()) != overlay) throw std::runtime_error("Unexpected pass-through");
            if (overlay) {
                D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input{};
                input.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
                ComPtr<ID3D11VideoProcessorInputView> view;
                check(video->CreateVideoProcessorInputView(out,vp.Get(),&input,&view), "cursor input view");
            }
            ctx->CopyResource(staging.Get(),out);
            D3D11_MAPPED_SUBRESOURCE map{};
            check(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&map), "synthetic readback");
            for (int row = 0; row < h; ++row) for (int col = 0; col < w; ++col) {
                auto p = static_cast<const uint8_t*>(map.pData) + row*map.RowPitch + col*4;
                uint32_t expected = bg[row*w+col];
                if (row == y && col >= x && col < x+count) expected = pixelAt(col-x, expected);
                for (unsigned i=0; i<4; ++i) if (std::abs(int(p[i]) - int((expected>>(i*8))&255))>1)
                    throw std::runtime_error(std::format("{} at {},{} channel {} want 0x{:08X} got 0x{:08X}",
                                             name,col,row,i,expected,*reinterpret_cast<const uint32_t*>(p)));
            }
            ctx->Unmap(staging.Get(),0);
            ++tested;
        };
        auto same = [](int,uint32_t bgPixel){ return bgPixel; };
        expect("initially hidden",false,0,0,0,same);
        source.info = {DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR,3,1,16,{2,0}};
        source.data = {0x33,0x22,0x11,255,0xaa,0xaa,0xaa,0,0xff,0xff,0xff,128,0,0,0,0};
        auto color = [](int x,uint32_t old) {
            if (x == 0) return 0xff112233u;
            if (x == 1) return old;
            uint32_t result = 0xff000000;
            for (int shift : {0,8,16}) result |= (128 + (((old>>shift)&255)*127+127)/255) << shift;
            return result;
        };
        show(8,5,true,true);
        expect("alpha",true,8,5,3,color);
        show(-1,7,true,false);
        expect("left clip and restore",true,-1,7,3,color);
        background(985745);
        frame.LastPresentTime.QuadPart = 42;
        expect("new desktop unchanged pointer",true,-1,7,3,color);
        show(0,0,false,false);
        expect("hide",false,0,0,0,same);
        show(w-1,h-1,true,false);
        expect("bottom right clip",true,w-1,h-1,3,color);

        source.info = {DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR,3,1,12,{0,0}};
        source.data = {0xfe,0x82,0xab,0,0x11,0x88,0x99,0xff,0,0,0,0xff};
        auto mask = [](int x, uint32_t old){ return x==0 ? 0xffab82feu : old ^ (x==1 ? 0x998811u : 0u); };
        show(12,20,true,true);
        expect("masked colour",true,12,20,3,mask);
        show(-1,22,true,false);
        expect("masked edge",true,-1,22,3,mask);

        source.info = {DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME,9,4,4,{0,0}};
        source.data = {0x33,0,0,0, 0x33,0,0,0, 0x55,0,0,0, 0x55,0,0,0};
        auto mono = [](int x, uint32_t old) {
            switch (x%4) {
                case 0: return 0xff000000u;
                case 1: return 0xffffffffu;
                case 2: return old;
                default:return old ^ 0xffffffu;
            }
        };
        show(12,-1,true,true);
        expect("mono top clip",true,12,0,9,mono);
        show(22,h-1,true,false);
        expect("mono bottom clip",true,22,h-1,9,mono);
        show(w+5,h,true,false);
        expect("fully offscreen",false,0,0,0,same);
        if (source.reads != 3) throw std::runtime_error("Redundant pointer uploads");
        printf("PASS %d synthetic cursor frames, %d pixels, %d shape reads\n",tested,tested*w*h,source.reads);
        return 0;
    } catch (const std::exception& e) {
        fprintf(stderr,"FAIL %s\n",e.what());
        return 1;
    }
}
