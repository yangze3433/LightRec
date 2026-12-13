#include "video.hpp"
#include "window_capture.hpp"
#include "cursor.hpp"
#include "common.hpp"
#include <d3d11_1.h>
#include <d3d10.h>
#include <dxgi1_2.h>
#include <dxcore.h>
#include <utility>
#include <wrl/client.h>
#include "gpu_encoder.hpp"
#include "h264.hpp"
#include <algorithm>
#include <array>

using Microsoft::WRL::ComPtr;
namespace lr {
namespace {
// Read the selected adapter's version only when a diagnostic is requested.
std::string driverVersion(const LUID& id) {
    ComPtr<IDXCoreAdapterFactory> factory;
    ComPtr<IDXCoreAdapter> adapter;
    uint64_t version{};
    auto hr = DXCoreCreateAdapterFactory(factory.GetAddressOf());
    if (SUCCEEDED(hr)) hr = factory->GetAdapterByLuid(id, adapter.GetAddressOf());
    if (SUCCEEDED(hr)) hr = adapter->GetProperty(DXCoreAdapterProperty::DriverVersion, &version);
    if (FAILED(hr)) return std::format("unknown(0x{:08X})",DWORD(hr));
    return std::format("{}.{}.{}.{}", version >> 48, (version >> 32) & 65535,
                       (version >> 16) & 65535, version & 65535);
}

struct Timer {
    HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_MODIFY_STATE | SYNCHRONIZE);
    Timer() { if (!handle) winError("创建高精度录屏时钟失败"); }
    ~Timer() { CloseHandle(handle); }
    void until(int64_t deadline) const {
        int64_t remaining = deadline - qpc();
        if (remaining <= 0) return;
        LARGE_INTEGER wait;
        wait.QuadPart = -std::max<int64_t>(1, remaining * 10'000'000 / freq());
        if (!SetWaitableTimer(handle, &wait, 0, nullptr, nullptr, FALSE)) winError("启动录屏时钟失败");
        if (WaitForSingleObject(handle, INFINITE) != WAIT_OBJECT_0) winError("录屏时钟异常");
    }
};

struct Capture {
    ComPtr<IDXGIOutputDuplication> dup;
    bool acquired = false;
    ~Capture() { if (acquired) dup->ReleaseFrame(); }
    void release() {
        if (acquired) {
            acquired = false;
            check(dup->ReleaseFrame(), "桌面已切换，请重新启动录制");
        }
    }
};

int even(int value) { return value & ~1; }
RECT fit(int w, int h, int ratioW, int ratioH) {
    int dw = std::min(w, even(h * ratioW / ratioH));
    int dh = std::min(h, even(w * ratioH / ratioW));
    int x = even((w - dw) / 2), y = even((h - dh) / 2);
    return {x, y, x + dw, y + dh};
}
}

struct Video::Impl {
    VideoOptions options;
    Timer timer;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VideoDevice> video;
    ComPtr<ID3D11VideoContext> vc;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    ComPtr<ID3D11VideoProcessor> proc;
    Capture capture;
    std::unique_ptr<WindowCapture> window;
    std::unique_ptr<Cursor> cursor;
    Encoder kind = Encoder::None;
    std::unique_ptr<GpuEncoder> encoder;
    ComPtr<ID3D11VideoProcessorOutputView> output;
    ComPtr<ID3D11VideoProcessorInputView> input;
    ID3D11Texture2D* inputResource{}; // kept alive by the input view
    ComPtr<ID3D11Texture2D> pattern;
    ComPtr<ID3D11Texture2D> detail;
    ComPtr<ID3D11RenderTargetView> patternView;
    ComPtr<ID3D11DeviceContext1> patternContext;
    int sw{}, sh{};
    UINT adapterIndex{};
    std::string info;
    DXGI_ADAPTER_DESC1 adapterDesc{};
    int64_t index = 0;
    int sinceIdr = options.fps;

    std::string diagnostic(const char* stage) const {
        auto text = std::format("stage={} framesCompleted={} source={}x{} output={}x{}@{} encoder={}",
            stage,index,sw,sh,options.width,options.height,options.fps,utf8(encoderLabel(kind)));
        if (adapterDesc.VendorId) {
            text += std::format(" gpu=\"{}\" pci={:04X}:{:04X} driver={}",
                utf8(adapterDesc.Description),adapterDesc.VendorId,adapterDesc.DeviceId,
                driverVersion(adapterDesc.AdapterLuid));
        }
        if (device) text += std::format(" deviceRemoved=0x{:08X}",DWORD(device->GetDeviceRemovedReason()));
        return text;
    }

    explicit Impl(VideoOptions opts) : options(opts) {
        auto stage = "capture-init";
        try {
            findDisplay();
            stage = "encoder-init";
            openEncoder();
            stage = "processor-init";
            openProcessor();
            if (options.source != Source::Desktop) makePattern();
            else if (!window && options.pointer) cursor = std::make_unique<Cursor>(device.Get(),ctx.Get(),sw,sh);
        } catch (const std::exception& e) {
            throw VideoError(kind,std::format("{} | {}",e.what(),diagnostic(stage)));
        }
    }

    void findDisplay() {
        ComPtr<IDXGIFactory1> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "创建 DXGI 工厂失败");
        const bool byWindow = options.source == Source::Desktop && options.window;
        const HMONITOR target = byWindow
            ? MonitorFromWindow(reinterpret_cast<HWND>(options.window), MONITOR_DEFAULTTONULL)
            : MonitorFromPoint(POINT{0,0}, MONITOR_DEFAULTTOPRIMARY);
        if (!target) throw std::runtime_error("目标窗口已关闭，请重新选择录制源");
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            auto hr = factory->EnumAdapters1(i, &adapter);
            if (hr == DXGI_ERROR_NOT_FOUND) break;
            check(hr, "查询显卡失败");
            DXGI_ADAPTER_DESC1 desc{};
            check(adapter->GetDesc1(&desc), "读取显卡信息失败");
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            for (UINT j = 0;; ++j) {
                ComPtr<IDXGIOutput> display;
                hr = adapter->EnumOutputs(j, &display);
                if (hr == DXGI_ERROR_NOT_FOUND) break;
                check(hr, "查询显示器失败");
                DXGI_OUTPUT_DESC d{};
                check(display->GetDesc(&d), "读取显示器失败");
                if (!d.AttachedToDesktop || ((byWindow || options.monitor.empty()) ? d.Monitor != target : options.monitor != d.DeviceName)) continue;
                adapterDesc = desc;
                kind = encoderFor(desc.VendorId);
                if (kind == Encoder::None)
                    throw std::runtime_error(std::format("所选屏幕的显卡 {} 不支持 QSV、NVENC 或 AMF", utf8(desc.Description)));
                if (!byWindow && d.Rotation != DXGI_MODE_ROTATION_IDENTITY)
                    throw std::runtime_error("目前仅支持未旋转的显示器");
                adapterIndex = i;
                check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                    nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &ctx), "创建显卡上下文失败");
                ComPtr<ID3D10Multithread> mt;
                check(ctx.As(&mt), "D3D11 多线程保护不可用");
                mt->SetMultithreadProtected(TRUE);
                check(device.As(&video), "显卡缺少视频处理器");
                check(ctx.As(&vc), "视频处理上下文不可用");
                if (byWindow) {
                    window = std::make_unique<WindowCapture>(reinterpret_cast<HWND>(options.window),
                                  options.process,device.Get(),options.pointer,sw,sh);
                } else if (options.source == Source::Desktop) {
                    ComPtr<IDXGIOutput1> out;
                    check(display.As(&out), "显示器不支持 DXGI 捕获");
                    check(out->DuplicateOutput(device.Get(), &capture.dup), "无法捕获所选屏幕，请检查锁屏或其他采集程序");
                    DXGI_OUTDUPL_DESC dd{};
                    capture.dup->GetDesc(&dd);
                    sw = int(dd.ModeDesc.Width);
                    sh = int(dd.ModeDesc.Height);
                } else {
                    sw = 1920;
                    sh = 1200; // Exercise the actual 16:10 to 16:9 path without using desktop pixels.
                }
                info = std::format("{} | {}x{} -> {}x{}p{}", utf8(desc.Description), sw, sh,
                                   options.width, options.height, options.fps);
                return;
            }
        }
        throw std::runtime_error("找不到所选显示器对应的硬件显卡，请检查显示连接");
    }

    void openEncoder() {
        // The encoder must consume this device's video-processor output directly.
        switch (kind) {
        case Encoder::Qsv: encoder = openQsv(device.Get(), adapterIndex, options, info); return;
        case Encoder::Nvenc: encoder = openNvenc(device.Get(), options); break;
        case Encoder::Amf: encoder = openAmf(device.Get(), options); break;
        default: throw std::runtime_error("未找到受支持的硬编码器");
        }
        info += std::format(" | {} H.264 {}kbps | D3D11 NV12 shared",
                            utf8(encoderLabel(kind)), options.mbps * 1000);
    }

    void openProcessor() {
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC spec{};
        spec.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        spec.InputFrameRate = spec.OutputFrameRate = {UINT(options.fps), 1};
        spec.InputWidth = sw;
        spec.InputHeight = sh;
        spec.OutputWidth = options.width;
        spec.OutputHeight = options.height;
        spec.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        check(video->CreateVideoProcessorEnumerator(&spec, &enumerator), "显卡不支持当前缩放规格");
        check(video->CreateVideoProcessor(enumerator.Get(), 0, &proc), "创建视频处理器失败");
        auto vp = proc.Get();
        vc->VideoProcessorSetStreamAutoProcessingMode(vp, 0, FALSE);
        vc->VideoProcessorSetStreamFrameFormat(vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        const RECT full{0,0,options.width,options.height};
        const RECT src = options.crop ? fit(sw,sh,options.width,options.height) : RECT{0,0,sw,sh};
        const RECT dst = options.crop ? full : fit(options.width,options.height,sw,sh);
        vc->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &src);
        vc->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &dst);
        vc->VideoProcessorSetOutputTargetRect(vp, TRUE, &full);
        D3D11_VIDEO_COLOR black{};
        black.RGBA.A = 1.0f;
        vc->VideoProcessorSetOutputBackgroundColor(vp, FALSE, &black);
        ComPtr<ID3D11VideoContext1> vc1;
        check(vc.As(&vc1), "显卡不支持 BT.709 色彩转换");
        vc1->VideoProcessorSetStreamColorSpace1(vp, 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        vc1->VideoProcessorSetOutputColorSpace1(vp, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
        od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        check(video->CreateVideoProcessorOutputView(encoder->target(),
                                                    enumerator.Get(), &od, &output), "创建 NV12 视频视图失败");
    }

    void inputView(ID3D11Texture2D* texture) {
        if (texture == inputResource) return;
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{};
        id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        check(video->CreateVideoProcessorInputView(texture, enumerator.Get(), &id, input.ReleaseAndGetAddressOf()),
              "创建桌面视频视图失败");
        inputResource = texture;
    }

    void makePattern() {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = sw; td.Height = sh; td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        check(device->CreateTexture2D(&td, nullptr, &pattern), "Test texture");
        check(device->CreateRenderTargetView(pattern.Get(), nullptr, &patternView), "Test RTV");
        check(ctx.As(&patternContext), "Test context");
        inputView(pattern.Get());
        if (options.source == Source::Stress) {
            td.Width += 320;
            td.Height += 180;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            td.Usage = D3D11_USAGE_IMMUTABLE;
            std::vector<uint32_t> rgb(size_t(td.Width) * td.Height);
            uint32_t seed = 23;
            for (UINT y = 0; y < td.Height; ++y) {
                for (UINT x = 0; x < td.Width; ++x) {
                    seed = 1664525 * seed + 1013904223;
                    auto grain = seed >> 26;
                    auto r = ((x / 3 + y / 8) % 186) + grain;
                    auto g = ((y / 2 + x / 7) % 173) + grain;
                    auto b = (((x >> 4) ^ (y >> 5)) % 190) + grain;
                    rgb[size_t(y)*td.Width+x] = 0xff000000u | r << 16 | g << 8 | b;
                }
            }
            D3D11_SUBRESOURCE_DATA init{rgb.data(), td.Width*4, 0};
            check(device->CreateTexture2D(&td,&init,&detail),"Stress texture");
        }
    }

    void drawPattern() {
        if (detail) {
            UINT x = (index * 17) % 320u, y = (index * 11) % 180u;
            D3D11_BOX src{x,y,0,x+sw,y+sh,1};
            ctx->CopySubresourceRegion(pattern.Get(),0,0,0,0,detail.Get(),0,&src);
            return;
        }
        constexpr float colors[][4] = {{1,1,1,1},{1,1,0,1},{0,1,1,1},{0,1,0,1},{1,0,1,1},{1,0,0,1},{0,0,1,1},{0,0,0,1}};
        for (int i=0; i<8; ++i) {
            RECT stripe{i*sw/8,0,(i+1)*sw/8,sh};
            patternContext->ClearView(patternView.Get(), colors[i], &stripe, 1);
        }
        int x = int((index * 13) % (sw - 60));
        RECT bar{x,sh/3,x+60,2*sh/3};
        constexpr float accent[]{0.1f,0.45f,0.84f,1};
        patternContext->ClearView(patternView.Get(), accent, &bar, 1);
    }

    bool update() {
        if (window) {
            const int oldW = sw, oldH = sh;
            auto* texture = window->acquire(index == 0,sw,sh);
            if (!texture) return false;
            if (oldW != sw || oldH != sh) {
                input.Reset();
                inputResource = nullptr;
                output.Reset();
                proc.Reset();
                enumerator.Reset();
                openProcessor();
            }
            inputView(texture);
        } else if (options.source == Source::Desktop) {
            DXGI_OUTDUPL_FRAME_INFO frame{};
            ComPtr<IDXGIResource> resource;
            auto hr = capture.dup->AcquireNextFrame(index ? 3 : 1500, &frame, &resource);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT && index) return false;
            check(hr, "无法获取桌面帧，切换显示模式或解锁后请重新开始");
            capture.acquired = true;
            if (!cursor && frame.LastPresentTime.QuadPart == 0 && index) {
                capture.release();
                return false;
            }
            ComPtr<ID3D11Texture2D> texture;
            check(resource.As(&texture), "桌面纹理不可用");
            auto* source = cursor ? cursor->draw(capture.dup.Get(),frame,texture.Get()) : texture.Get();
            // A hidden cursor can update its shape without changing the desktop.
            // The first transition from the composited canvas must still erase it.
            if (!frame.LastPresentTime.QuadPart && source == texture.Get() && source == inputResource) {
                capture.release();
                return false;
            }
            inputView(source);
        } else {
            if (options.source == Source::Still && index) return false;
            drawPattern();
        }
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = input.Get();
        check(vc->VideoProcessorBlt(proc.Get(), output.Get(), 0, 1, &stream), "显卡缩放及色彩转换失败");
        // Let DWM produce the next image while the GPU encodes. Holding the frame
        // until the next acquisition halved the update rate on the 75 Hz Arc display.
        if (window) window->release();
        else capture.release();
        return true;
    }

    Frame next(bool forceIdr, bool repeat, int64_t deadline) {
        const bool key = forceIdr || sinceIdr >= options.fps;
        auto stage = "capture";
        try {
            const bool fresh = !repeat && update();
            stage = "submit";
            encoder->submit(key, index, fresh);
            if (deadline) timer.until(deadline);
            stage = "receive";
            auto bytes = encoder->receive();
            stage = "h264";
            const bool idr = checkAccessUnit(bytes, key);
            sinceIdr = idr ? 1 : sinceIdr + 1;
            ++index;
            return {std::move(bytes), idr, fresh};
        } catch (const std::exception& e) {
            auto text = std::format("{} | {} requestIDR={} repeat={}",e.what(),diagnostic(stage),key,repeat);
            if (!encoder->warning.empty()) text += " | " + encoder->warning;
            throw VideoError(kind,text);
        }
    }
};

Video::Video(VideoOptions options) : impl_(std::make_unique<Impl>(options)) {}
Video::~Video() = default;
Frame Video::next(bool forceIdr, bool repeat, int64_t deadline) { return impl_->next(forceIdr, repeat, deadline); }
std::string Video::takeWarning() {
    auto& warning = impl_->encoder->warning;
    if (warning.empty()) return {};
    return std::exchange(warning,{}) + " | " + impl_->diagnostic("validated");
}
Encoder Video::encoder() const { return impl_->kind; }
std::string Video::description() const { return impl_->info; }
std::string Video::diagnostic() const { return impl_->diagnostic("ready"); }
}
