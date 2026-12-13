#include "window_capture.hpp"
#include "common.hpp"
#include <d3d11.h>
#include <roapi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace lr {
using namespace winrt::Windows::Graphics;
using namespace Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
namespace {
struct Apartment {
    Apartment() { check(RoInitialize(RO_INIT_MULTITHREADED), "初始化窗口采集失败"); }
    ~Apartment() { RoUninitialize(); }
};
constexpr auto format = DirectXPixelFormat::B8G8R8A8UIntNormalized;
}
struct WindowCapture::Impl {
    Apartment apartment;
    HWND hwnd;
    DWORD pid;
    IDirect3DDevice device{nullptr};
    GraphicsCaptureItem item{nullptr};
    Direct3D11CaptureFramePool pool{nullptr};
    GraphicsCaptureSession session{nullptr};
    Direct3D11CaptureFrame frame{nullptr};
    winrt::com_ptr<ID3D11Texture2D> texture;
    SizeInt32 size{};
    void validate() const {
        DWORD owner{};
        if (!GetWindowThreadProcessId(hwnd,&owner) || owner != pid)
            throw std::runtime_error("目标窗口已关闭，请重新选择录制源");
    }
    Impl(HWND target,DWORD process,ID3D11Device* gpu,bool pointer) : hwnd(target),pid(process) {
        validate();
        if (IsIconic(hwnd)) throw std::runtime_error("请先还原要录制的窗口");
        auto factory = winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        check(factory->CreateForWindow(hwnd,winrt::guid_of<GraphicsCaptureItem>(),winrt::put_abi(item)),
              "无法采集这个窗口，请检查窗口权限");
        // A capture worker can still return into GraphicsCapture.dll after
        // the final WinRT apartment closes. Keep that code mapped until exit.
        HMODULE captureModule{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN,L"GraphicsCapture.dll",&captureModule))
            winError("无法保留系统窗口采集组件");
        winrt::com_ptr<IDXGIDevice> dx;
        check(gpu->QueryInterface(IID_PPV_ARGS(dx.put())), "DXGI device");
        winrt::com_ptr<IInspectable> bridge;
        check(CreateDirect3D11DeviceFromDXGIDevice(dx.get(),bridge.put()), "创建窗口采集设备失败");
        device = bridge.as<IDirect3DDevice>();
        size = item.Size();
        pool = Direct3D11CaptureFramePool::CreateFreeThreaded(device,format,2,size);
        session = pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(pointer);
        session.StartCapture();
    }
    ~Impl() {
        // Close both objects even when the first WinRT close fails during teardown.
        auto close = [](auto& object) {
            try { object.Close(); }
            catch (const winrt::hresult_error& e) { OutputDebugStringW(e.message().c_str()); }
        };
        close(session);
        close(pool);
    }
};
WindowCapture::WindowCapture(HWND target,DWORD pid,ID3D11Device* gpu,bool pointer,int& w,int& h)
try : impl(std::make_unique<Impl>(target,pid,gpu,pointer)) {
    w = impl->size.Width;
    h = impl->size.Height;
} catch (const winrt::hresult_error& e) { check(e.code(), "启动窗口采集失败"); throw; }
WindowCapture::~WindowCapture() = default;

ID3D11Texture2D* WindowCapture::acquire(bool first,int& w,int& h) try {
    auto& a = *impl;
    a.validate();
    const auto deadline = GetTickCount64() + 1500;
    for (;;) {
        a.frame = a.pool.TryGetNextFrame();
        if (a.frame) {
            const auto size = a.frame.ContentSize();
            if (size.Width == a.size.Width && size.Height == a.size.Height) break;
            a.frame.Close();
            a.frame = nullptr;
            if (size.Width > 0 && size.Height > 0) {
                a.pool.Recreate(a.device,format,2,size);
                a.size = size;
            }
        }
        if (!first) return nullptr;
        if (GetTickCount64() >= deadline) throw std::runtime_error("窗口未提供画面，请还原窗口或使用无边框模式");
        Sleep(4);
    }
    auto access = a.frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    check(access->GetInterface(IID_PPV_ARGS(a.texture.put())), "获取窗口纹理失败");
    w = a.size.Width;
    h = a.size.Height;
    return a.texture.get();
} catch (const winrt::hresult_error& e) { check(e.code(), "窗口采集已中断"); throw; }
void WindowCapture::release() try {
    impl->texture = nullptr;
    impl->frame.Close();
    impl->frame = nullptr;
} catch (const winrt::hresult_error& e) { check(e.code(), "释放窗口画面失败"); throw; }
}
