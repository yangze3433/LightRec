#include "gpu_encoder.hpp"
#include "common.hpp"
#include <bit>
#include <wrl/client.h>

#pragma warning(push, 0)
#include <core/Factory.h>
#include <components/VideoEncoderVCE.h>
#pragma warning(pop)

namespace lr {
namespace {
void amfCheck(AMF_RESULT result, const char* action) {
    if (result != AMF_OK)
        throw std::runtime_error(std::format("{} (AMD AMF {})", action, int(result)));
}

// AMF may hold the native input independently of the compressed output.
// One auto-reset event is shared by all successive wrappers of this texture.
struct SurfaceRelease final : amf::AMFSurfaceObserver {
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    SurfaceRelease() { if (!event) winError("创建 AMD 纹理释放事件失败"); }
    ~SurfaceRelease() { CloseHandle(event); }
    void AMF_STD_CALL OnSurfaceDataRelease(amf::AMFSurface*) override {
        SetEvent(event);
    }
};

struct AmfEncoder final : GpuEncoder {
    // Reverse destruction order keeps both the callback and the driver alive
    // through the final AMF Release, including a partially initialized session.
    std::unique_ptr<std::remove_pointer_t<HMODULE>,decltype(&FreeLibrary)> dll{nullptr, FreeLibrary};
    SurfaceRelease released;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    amf::AMFContextPtr context;
    amf::AMFComponentPtr encoder;
    const int fps;
    amf_pts submittedPts{};
    bool blocking = false;

    explicit AmfEncoder(int rate) : fps(rate) {}
    ~AmfEncoder() override {
        if (encoder) {
            encoder->Terminate();
            encoder.Release();
        }
        if (context) context->Terminate();
    }

    void open(ID3D11Device* device, const VideoOptions& o) {
        dll.reset(LoadLibraryExW(AMF_DLL_NAME, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
        if (!dll) winError("无法加载 AMD AMF，请安装或更新 AMD 显卡驱动");
        auto init = std::bit_cast<AMFInit_Fn>(GetProcAddress(dll.get(), AMF_INIT_FUNCTION_NAME));
        if (!init) winError("AMD 驱动缺少 AMFInit");
        amf::AMFFactory* factory{};
        amfCheck(init(AMF_FULL_VERSION, &factory), "加载 AMD AMF 运行库失败，请更新驱动");
        amfCheck(factory->CreateContext(&context), "创建 AMD AMF 上下文失败");
        amfCheck(context->InitDX11(device), "AMD 编码器无法绑定录制设备");
        amfCheck(factory->CreateComponent(context, AMFVideoEncoderVCE_AVC, &encoder),
                 "未找到 AMD H.264 编码器");

        amf::AMFCapsPtr caps;
        amfCheck(encoder->GetCaps(&caps), "查询 AMD 编码能力失败");
        if (caps->GetAccelerationType() != amf::AMF_ACCEL_HARDWARE)
            throw std::runtime_error("该 AMD 显卡未提供 H.264 硬件编码");

        auto set = [&](const wchar_t* key, const auto& value) {
            auto result = encoder->SetProperty(key, value);
            if (result != AMF_OK)
                throw std::runtime_error(std::format("AMD 编码参数 {} 设置失败 (AMF {})", utf8(key), int(result)));
        };
        // Usage configures all defaults, so it must precede explicit overrides.
        set(AMF_VIDEO_ENCODER_USAGE, AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY);
        set(AMF_VIDEO_ENCODER_QUALITY_PRESET, AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED);
        set(AMF_VIDEO_ENCODER_PROFILE, AMF_VIDEO_ENCODER_PROFILE_HIGH);
        set(AMF_VIDEO_ENCODER_PROFILE_LEVEL, AMF_H264_LEVEL__4_2);
        set(AMF_VIDEO_ENCODER_FRAMESIZE, AMFConstructSize(o.width, o.height));
        set(AMF_VIDEO_ENCODER_INPUT_QUEUE_SIZE, 1);
        set(AMF_VIDEO_ENCODER_FRAMERATE, AMFConstructRate(fps, 1));
        // AMF disallows B pictures with a single reference frame.
        set(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, 1);
        set(AMF_VIDEO_ENCODER_PRE_ANALYSIS_ENABLE, false);
        set(AMF_VIDEO_ENCODER_PREENCODE_ENABLE, AMF_VIDEO_ENCODER_PREENCODE_DISABLED);
        set(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD, AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR);
        set(AMF_VIDEO_ENCODER_TARGET_BITRATE, o.mbps * 1'000'000LL);
        set(AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE, false);
        set(AMF_VIDEO_ENCODER_IDR_PERIOD, fps);
        set(AMF_VIDEO_ENCODER_HEADER_INSERTION_SPACING, fps);
        set(AMF_VIDEO_ENCODER_INPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
        set(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
        set(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PRIMARIES, AMF_COLOR_PRIMARIES_BT709);
        set(AMF_VIDEO_ENCODER_OUTPUT_TRANSFER_CHARACTERISTIC, AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709);
        amfCheck(caps->GetProperty(AMF_VIDEO_ENCODER_CAP_QUERY_TIMEOUT_SUPPORT, &blocking),
                 "查询 AMD 输出等待能力失败");
        if (blocking) set(AMF_VIDEO_ENCODER_QUERY_TIMEOUT, 50);
        amfCheck(encoder->Init(amf::AMF_SURFACE_NV12, o.width, o.height), "初始化 AMD H.264 硬件编码失败");

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = o.width;
        desc.Height = o.height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        check(device->CreateTexture2D(&desc, nullptr, &texture), "创建 AMD NV12 显存纹理失败");
    }

    ID3D11Texture2D* target() const override { return texture.Get(); }

    void submit(bool key, int64_t index, bool) override {
        amf::AMFSurfacePtr input;
        amfCheck(context->CreateSurfaceFromDX11Native(texture.Get(), &input, &released),
                 "AMD AMF 无法使用 NV12 显存纹理");
        auto pts = index * AMF_SECOND / fps;
        submittedPts = pts;
        input->SetPts(pts);
        input->SetDuration((index + 1) * AMF_SECOND / fps - pts);
        if (key) {
            amfCheck(input->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE, AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR),
                     "AMD 无法请求 IDR 关键帧");
            amfCheck(input->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true), "AMD 无法插入 SPS");
            amfCheck(input->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true), "AMD 无法插入 PPS");
        }
        amfCheck(encoder->SubmitInput(input), "提交 AMD 硬件编码帧失败");
    }

    std::vector<uint8_t> receive() override {
        const auto deadline = GetTickCount64() + 2000;
        std::vector<uint8_t> packet;
        for (;;) {
            amf::AMFDataPtr data;
            auto result = encoder->QueryOutput(&data);
            // QueryOutput permits AMF_OK with no data as well as AMF_REPEAT.
            if (result == AMF_OK && data) {
                if (data->GetPts() != submittedPts)
                    throw std::runtime_error("AMD AMF 输出帧顺序异常");
                amf::AMFBufferPtr buffer(data);
                if (!buffer || !buffer->GetSize() || !buffer->GetNative())
                    throw std::runtime_error("AMD 编码器未输出有效数据");
                auto* start = static_cast<const uint8_t*>(buffer->GetNative());
                packet.assign(start, start + buffer->GetSize());
                break;
            }
            if (result != AMF_REPEAT) amfCheck(result, "读取 AMD 编码结果失败");
            if (GetTickCount64() >= deadline) throw std::runtime_error("AMD 硬件编码超时");
            if (!blocking || result == AMF_OK) Sleep(1);
        }
        auto now = GetTickCount64();
        auto waited = WaitForSingleObject(released.event, now >= deadline ? 0 : DWORD(deadline - now));
        if (waited == WAIT_FAILED) winError("等待 AMD 纹理释放失败");
        if (waited == WAIT_TIMEOUT) throw std::runtime_error("AMD 编码器未按时归还输入纹理");
        return packet;
    }
};
}

std::unique_ptr<GpuEncoder> openAmf(ID3D11Device* device, const VideoOptions& options) {
    auto encoder = std::make_unique<AmfEncoder>(options.fps);
    encoder->open(device, options);
    return encoder;
}
}
