#include "video.hpp"
#include "window_capture.hpp"
#include "cursor.hpp"
#include "common.hpp"
#include <d3d11_1.h>
#include <d3d10.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#pragma warning(push)
#pragma warning(disable:4201)
#include <vpl/mfxdispatcher.h>
#include <vpl/mfxvideo.h>
#pragma warning(pop)
#include <algorithm>
#include <array>

using Microsoft::WRL::ComPtr;
namespace lr {
namespace {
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

void vplCheck(mfxStatus code, const char* where) {
    if (code != MFX_ERR_NONE)
        throw std::runtime_error(std::format("{} (Intel VPL {})", where, int(code)));
}

struct Qsv {
    mfxLoader loader = MFXLoad();
    mfxSession session{};
    mfxFrameSurface1* surface{};
    bool initialized = false;
    bool vppInitialized = false;
    ~Qsv() {
        if (initialized) MFXVideoENCODE_Close(session);
        if (surface) surface->FrameInterface->Release(surface);
        if (vppInitialized) MFXVideoVPP_Close(session);
        if (session) MFXClose(session);
        if (loader) MFXUnload(loader);
    }

    void property(const char* name, mfxVariant v) {
        auto config = MFXCreateConfig(loader);
        if (!config) throw std::runtime_error("无法配置 Intel 硬件编码器");
        vplCheck(MFXSetConfigFilterProperty(config, reinterpret_cast<const mfxU8*>(name), v), name);
    }
    void number(const char* name, mfxU32 value) {
        mfxVariant v{};
        v.Type = MFX_VARIANT_TYPE_U32;
        v.Data.U32 = value;
        property(name, v);
    }
    void open(ID3D11Device* device, UINT adapterIndex) {
        if (!loader) throw std::runtime_error("无法加载 Intel VPL");
        // Match the DXGI adapter driving the desktop. Only the hardware runtime is eligible.
        number("mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
        number("mfxImplDescription.VendorID", 0x8086);
        number("mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
        number("mfxImplDescription.ApiVersion.Version", (2u << 16) | 2u);
        number("DXGIAdapterIndex", adapterIndex);
        mfxVariant name{};
        name.Type = MFX_VARIANT_TYPE_PTR;
        name.Data.Ptr = const_cast<char*>("mfx-gen");
        property("mfxImplDescription.ImplName", name);
        vplCheck(MFXCreateSession(loader, 0, &session), "未找到 Intel 硬件编码器，请检查显卡驱动");
        vplCheck(MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE, device), "绑定 D3D11 设备失败");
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
    Qsv qsv;
    ComPtr<ID3D11Texture2D> encodeTarget;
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
    std::unique_ptr<mfxU8[]> buffer;
    mfxBitstream bits{};
    int64_t index = 0;
    int sinceIdr = options.fps;
    bool canSkip = false;

    explicit Impl(VideoOptions opts) : options(opts) {
        findDisplay();
        openEncoder();
        openProcessor();
        if (options.source != Source::Desktop) makePattern();
        else if (!window && options.pointer) cursor = std::make_unique<Cursor>(device.Get(),ctx.Get(),sw,sh);
    }

    void findDisplay() {
        ComPtr<IDXGIFactory1> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "创建 DXGI 工厂失败");
        const HMONITOR primary = MonitorFromPoint(POINT{0,0}, MONITOR_DEFAULTTOPRIMARY);
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            auto hr = factory->EnumAdapters1(i, &adapter);
            if (hr == DXGI_ERROR_NOT_FOUND) break;
            check(hr, "查询显卡失败");
            DXGI_ADAPTER_DESC1 desc{};
            check(adapter->GetDesc1(&desc), "读取显卡信息失败");
            if (desc.VendorId != 0x8086 || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
            for (UINT j = 0;; ++j) {
                ComPtr<IDXGIOutput> display;
                hr = adapter->EnumOutputs(j, &display);
                if (hr == DXGI_ERROR_NOT_FOUND) break;
                check(hr, "查询显示器失败");
                DXGI_OUTPUT_DESC d{};
                check(display->GetDesc(&d), "读取显示器失败");
                if (!d.AttachedToDesktop || (options.monitor.empty() ? d.Monitor != primary : options.monitor != d.DeviceName)) continue;
                if (d.Rotation != DXGI_MODE_ROTATION_IDENTITY)
                    throw std::runtime_error("目前仅支持未旋转的主显示器");
                adapterIndex = i;
                check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                    nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &ctx), "创建显卡上下文失败");
                ComPtr<ID3D10Multithread> mt;
                check(ctx.As(&mt), "D3D11 多线程保护不可用");
                mt->SetMultithreadProtected(TRUE);
                check(device.As(&video), "显卡缺少视频处理器");
                check(ctx.As(&vc), "视频处理上下文不可用");
                if (options.source == Source::Desktop && options.window) {
                    window = std::make_unique<WindowCapture>(reinterpret_cast<HWND>(options.window),
                                  options.process,device.Get(),options.pointer,sw,sh);
                } else if (options.source == Source::Desktop) {
                    ComPtr<IDXGIOutput1> out;
                    check(display.As(&out), "显示器不支持 DXGI 捕获");
                    check(out->DuplicateOutput(device.Get(), &capture.dup), "无法捕获主屏，请检查锁屏或其他采集程序");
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
        throw std::runtime_error("找不到所选显示器或设备未连接到 Intel 显卡");
    }

    void openEncoder() {
        qsv.open(device.Get(), adapterIndex);
        mfxExtVideoSignalInfo signal{};
        signal.Header = {MFX_EXTBUFF_VIDEO_SIGNAL_INFO, sizeof(signal)};
        signal.VideoFormat = 5;
        signal.ColourDescriptionPresent = 1;
        signal.ColourPrimaries = signal.TransferCharacteristics = signal.MatrixCoefficients = 1; // BT.709
        mfxExtCodingOption2 coding{};
        coding.Header = {MFX_EXTBUFF_CODING_OPTION2, sizeof(coding)};
        coding.SkipFrame = MFX_SKIPFRAME_INSERT_DUMMY;
        mfxExtBuffer* ext[] = {&signal.Header, &coding.Header};

        mfxVideoParam p{};
        p.AsyncDepth = 1;
        p.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY;
        p.NumExtParam = 2;
        p.ExtParam = ext;
        auto& m = p.mfx;
        m.CodecId = MFX_CODEC_AVC;
        m.CodecProfile = MFX_PROFILE_AVC_HIGH;
        m.CodecLevel = MFX_LEVEL_AVC_42;
        m.TargetUsage = MFX_TARGETUSAGE_BEST_SPEED;
        m.LowPower = MFX_CODINGOPTION_ON;
        m.GopPicSize = mfxU16(options.fps);
        m.GopRefDist = 1;
        m.GopOptFlag = MFX_GOP_CLOSED;
        m.NumRefFrame = 1;
        m.IdrInterval = 0;
        m.RateControlMethod = MFX_RATECONTROL_VBR;
        m.TargetKbps = mfxU16(options.mbps * 1000);
        m.MaxKbps = mfxU16(options.mbps * 1500);
        auto& f = m.FrameInfo;
        f.FourCC = MFX_FOURCC_NV12;
        f.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
        f.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
        // AVC surfaces are macroblock-aligned. Keep the visible area exact.
        f.Width = mfxU16((options.width + 15) & ~15);
        f.Height = mfxU16((options.height + 15) & ~15);
        f.CropW = mfxU16(options.width);
        f.CropH = mfxU16(options.height);
        f.FrameRateExtN = mfxU32(options.fps);
        f.FrameRateExtD = 1;
        f.AspectRatioW = f.AspectRatioH = 1;
        auto query = MFXVideoENCODE_Query(qsv.session, &p, &p);
        if (query != MFX_WRN_INCOMPATIBLE_VIDEO_PARAM) vplCheck(query, "查询硬件 H.264 参数失败");
        auto init = MFXVideoENCODE_Init(qsv.session, &p);
        if (init != MFX_WRN_INCOMPATIBLE_VIDEO_PARAM) vplCheck(init, "初始化硬件 H.264 失败");
        qsv.initialized = true;
        vplCheck(MFXVideoENCODE_GetVideoParam(qsv.session, &p), "核对硬件编码参数失败");
        if (m.CodecId != MFX_CODEC_AVC || m.GopRefDist != 1 || f.CropW != options.width || f.CropH != options.height ||
            f.FrameRateExtN != mfxU32(options.fps) * f.FrameRateExtD || f.FourCC != MFX_FOURCC_NV12 ||
            m.LowPower != MFX_CODINGOPTION_ON || p.IOPattern != MFX_IOPATTERN_IN_VIDEO_MEMORY)
            throw std::runtime_error(std::format("驱动不支持 {}×{} {} FPS 低功耗硬件编码",
                                                options.width, options.height, options.fps));
        canSkip = coding.SkipFrame == MFX_SKIPFRAME_INSERT_DUMMY;
        bits.MaxLength = std::max(1024u * 1024u, unsigned(m.BufferSizeInKB) * 1024u * std::max(1u, unsigned(m.BRCParamMultiplier)));
        buffer = std::make_unique_for_overwrite<mfxU8[]>(bits.MaxLength);
        bits.Data = buffer.get();
        mfxVersion ver{};
        vplCheck(MFXQueryVersion(qsv.session, &ver), "读取 Intel 编码器版本失败");
        // Allocate from the VPP output pool: unlike encoder-owned NV12 inputs,
        // these surfaces are D3D11 render targets and can be fed directly to QSV.
        // D3D11 performs the actual blit, so VPL never runs a second conversion.
        mfxVideoParam vpp{};
        vpp.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY | MFX_IOPATTERN_OUT_VIDEO_MEMORY;
        vpp.AsyncDepth = 1;
        vpp.vpp.In = vpp.vpp.Out = f;
        vpp.vpp.In.FourCC = MFX_FOURCC_RGB4;
        vpp.vpp.In.ChromaFormat = MFX_CHROMAFORMAT_YUV444;
        vplCheck(MFXVideoVPP_Init(qsv.session, &vpp), "初始化显卡视频处理器失败");
        qsv.vppInitialized = true;
        vplCheck(MFXMemory_GetSurfaceForVPPOut(qsv.session, &qsv.surface), "获取共享 NV12 纹理失败");
        mfxHDL handle{};
        mfxResourceType type{};
        vplCheck(qsv.surface->FrameInterface->GetNativeHandle(qsv.surface, &handle, &type), "读取显卡纹理失败");
        if (type != MFX_RESOURCE_DX11_TEXTURE) throw std::runtime_error("显卡未提供 D3D11 纹理");
        D3D11_TEXTURE2D_DESC td{};
        encodeTarget = static_cast<ID3D11Texture2D*>(handle);
        encodeTarget->GetDesc(&td);
        info += std::format(" | Intel QSV H.264 LP TU{} {}kbps | VPL {}.{} NV12 {}x{} shared | skip={} q={} i={}",
            m.TargetUsage, m.TargetKbps, ver.Major, ver.Minor, td.Width, td.Height, canSkip, int(query), int(init));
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
        check(video->CreateVideoProcessorOutputView(encodeTarget.Get(),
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
        // Let DWM produce the next image while QSV encodes. Holding the frame
        // until the next acquisition halved the update rate on the 75 Hz Arc display.
        if (window) window->release();
        else capture.release();
        return true;
    }

    Frame next(bool forceIdr, bool repeat, int64_t deadline) {
        // AsyncDepth 1 and no B frames. Only overwrite this surface after SyncOperation.
        auto* s = qsv.surface;
        if (s->Data.Locked) throw std::runtime_error("编码器未释放上帧纹理");
        bool fresh = !repeat && update();
        bool key = forceIdr || sinceIdr >= options.fps;
        s->Data.TimeStamp = index * (90000 / options.fps);
        mfxEncodeCtrl ctrl{};
        if (key) ctrl.FrameType = MFX_FRAMETYPE_IDR | MFX_FRAMETYPE_I | MFX_FRAMETYPE_REF;
        else if (!fresh && canSkip) ctrl.SkipFrame = 1;
        bits.DataLength = bits.DataOffset = 0;
        mfxSyncPoint sync{};
        auto status = MFXVideoENCODE_EncodeFrameAsync(qsv.session, &ctrl, s, &bits, &sync);
        if (status == MFX_WRN_DEVICE_BUSY) {
            // A busy device has not accepted this frame. Limit backpressure to one frame period.
            const auto until = qpc() + freq() / options.fps;
            do {
                Sleep(1);
                status = MFXVideoENCODE_EncodeFrameAsync(qsv.session, &ctrl, s, &bits, &sync);
            } while (status == MFX_WRN_DEVICE_BUSY && qpc() < until);
        }
        vplCheck(status, "提交硬件编码帧失败");
        // Let the hardware work during the existing frame wait before polling completion.
        if (deadline) timer.until(deadline);
        vplCheck(MFXVideoCORE_SyncOperation(qsv.session, sync, 2000), "硬件编码未按时完成");
        bool idr = (bits.FrameType & MFX_FRAMETYPE_IDR) != 0;
        if (!bits.DataLength || (key && !idr) || (bits.FrameType & MFX_FRAMETYPE_B))
            throw std::runtime_error("编码器输出缺帧或关键帧异常");
        sinceIdr = idr ? 1 : sinceIdr + 1;
        ++index;
        const auto* start = bits.Data + bits.DataOffset;
        return {std::vector<uint8_t>(start, start + bits.DataLength), idr, fresh};
    }
};

Video::Video(VideoOptions options) : impl_(std::make_unique<Impl>(options)) {}
Video::~Video() = default;
Frame Video::next(bool forceIdr, bool repeat, int64_t deadline) { return impl_->next(forceIdr, repeat, deadline); }
std::string Video::description() const { return impl_->info; }
}
