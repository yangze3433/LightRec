#include "gpu_encoder.hpp"
#include "common.hpp"
#include "nvenc_result.hpp"
#include <wrl/client.h>
#include <bit>
#include <array>
#include <algorithm>

namespace lr {
namespace {
struct Nvenc final : GpuEncoder {
    HMODULE driver{};
    NV_ENCODE_API_FUNCTION_LIST api{};
    void* session{};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    NV_ENC_REGISTERED_PTR resource{};
    NV_ENC_INPUT_PTR mapped{};
    // NvEncCreateBitstreamBuffer specifies at least 4 + B output buffers.
    // Only one input texture is in use, and no B pictures are submitted.
    std::array<NV_ENC_OUTPUT_PTR,4> streams{};
    NV_ENC_OUTPUT_PTR output{};
    bool initialized = false;
    bool locked = false;
    uint32_t width{}, height{};
    uint64_t timestamp{};
    bool requestedKey{};
    NvencOutput result;

    void nvCheck(NVENCSTATUS status, const char* operation) const {
        if (status == NV_ENC_SUCCESS) return;
        auto text = std::format("NVENC {}失败 | {}({}) sdk=12.1 mode=sync preset=P1",operation,
                                nvStatusName(status),int(status));
        if (session && api.nvEncGetLastErrorString) {
            const char* error = api.nvEncGetLastErrorString(session);
            if (error && *error) {
                // Driver diagnostics can include paths. Only keep short printable ASCII.
                std::string_view reason(error);
                if (reason.size() <= 512 && reason.find_first_of("\\/") == reason.npos &&
                    std::ranges::all_of(reason,[](unsigned char c){ return c >= 32 && c < 127; }))
                    text += std::format(" driverMessage=\"{}\"", reason);
            }
        }
        throw std::runtime_error(text);
    }

    ~Nvenc() override {
        // The factory owns this object before any driver resources are acquired.
        if (locked) api.nvEncUnlockBitstream(session, output);
        if (mapped) api.nvEncUnmapInputResource(session, mapped);
        if (initialized) {
            NV_ENC_PIC_PARAMS eos{};
            eos.version = NV_ENC_PIC_PARAMS_VER;
            eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
            api.nvEncEncodePicture(session, &eos);
        }
        for (auto stream : streams)
            if (stream) api.nvEncDestroyBitstreamBuffer(session, stream);
        if (resource) api.nvEncUnregisterResource(session, resource);
        if (session) api.nvEncDestroyEncoder(session);
        if (driver) FreeLibrary(driver);
    }

    void open(ID3D11Device* device, const VideoOptions& opt) {
        driver = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!driver) winError("无法加载 NVENC，请安装 NVIDIA 显卡驱动");
        auto create = std::bit_cast<decltype(&NvEncodeAPICreateInstance)>(
            GetProcAddress(driver, "NvEncodeAPICreateInstance"));
        if (!create) winError("找不到 NVENC 接口，请更新 NVIDIA 显卡驱动");
        api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        nvCheck(create(&api), "加载 API 12.1（请检查驱动版本）");

        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS openParams{};
        openParams.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        openParams.apiVersion = NVENCAPI_VERSION;
        openParams.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
        openParams.device = device;
        nvCheck(api.nvEncOpenEncodeSessionEx(&openParams, &session), "打开 D3D11 硬件编码器");

        width = uint32_t(opt.width);
        height = uint32_t(opt.height);
        NV_ENC_INITIALIZE_PARAMS init{};
        init.version = NV_ENC_INITIALIZE_PARAMS_VER;
        init.encodeGUID = NV_ENC_CODEC_H264_GUID;
        init.presetGUID = NV_ENC_PRESET_P1_GUID;
        init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        init.encodeWidth = init.darWidth = width;
        init.encodeHeight = init.darHeight = height;
        init.frameRateNum = opt.fps;
        init.frameRateDen = 1;
        init.enablePTD = 1;
        // Synchronous output API on the existing capture thread. Submission
        // still lets the device encode during the frame timer wait.
        init.enableEncodeAsync = 0;

        NV_ENC_PRESET_CONFIG preset{};
        preset.version = NV_ENC_PRESET_CONFIG_VER;
        preset.presetCfg.version = NV_ENC_CONFIG_VER;
        nvCheck(api.nvEncGetEncodePresetConfigEx(session, init.encodeGUID, init.presetGUID,
                init.tuningInfo, &preset), "读取 H.264 P1 预设");
        auto& config = preset.presetCfg;
        init.encodeConfig = &config;
        config.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
        config.gopLength = opt.fps;
        config.frameIntervalP = 1;
        config.frameFieldMode = NV_ENC_PARAMS_FRAME_FIELD_MODE_FRAME;
        auto& rc = config.rcParams;
        rc.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        rc.averageBitRate = opt.mbps * 1'000'000;
        rc.maxBitRate = opt.mbps * 1'500'000;
        rc.multiPass = NV_ENC_MULTI_PASS_DISABLED;
        rc.enableLookahead = 0;
        rc.lookaheadDepth = 0;
        rc.enableAQ = rc.enableTemporalAQ = 0;
        rc.zeroReorderDelay = 1;
        auto& avc = config.encodeCodecConfig.h264Config;
        avc.idrPeriod = config.gopLength;
        avc.disableSPSPPS = 0;
        avc.repeatSPSPPS = 1;
        avc.chromaFormatIDC = 1;
        avc.maxNumRefFrames = 1;
        auto& vui = avc.h264VUIParameters;
        vui.videoSignalTypePresentFlag = 1;
        vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
        vui.videoFullRangeFlag = 0;
        vui.colourDescriptionPresentFlag = 1;
        vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
        vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        nvCheck(api.nvEncInitializeEncoder(session, &init), "初始化 H.264");

        initialized = true;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        check(device->CreateTexture2D(&desc, nullptr, &texture), "创建 NVENC 视频纹理失败");
        NV_ENC_REGISTER_RESOURCE reg{};
        reg.version = NV_ENC_REGISTER_RESOURCE_VER;
        reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        reg.resourceToRegister = texture.Get();
        reg.width = width;
        reg.height = height;
        reg.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
        reg.bufferUsage = NV_ENC_INPUT_IMAGE;
        nvCheck(api.nvEncRegisterResource(session, &reg), "注册 NV12 纹理");
        resource = reg.registeredResource;

        for (auto& out : streams) {
            NV_ENC_CREATE_BITSTREAM_BUFFER stream{};
            stream.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
            nvCheck(api.nvEncCreateBitstreamBuffer(session, &stream), "创建码流缓冲区");
            out = stream.bitstreamBuffer;
        }
    }

    ID3D11Texture2D* target() const override { return texture.Get(); }

    void submit(bool key, int64_t index, bool) override {
        // Map only for the duration of NVENC's ownership of the video processor output.
        NV_ENC_MAP_INPUT_RESOURCE input{};
        input.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
        input.registeredResource = resource;
        nvCheck(api.nvEncMapInputResource(session, &input), "映射视频纹理");
        mapped = input.mappedResource;
        NV_ENC_PIC_PARAMS pic{};
        pic.version = NV_ENC_PIC_PARAMS_VER;
        pic.inputBuffer = mapped;
        pic.bufferFmt = input.mappedBufferFmt;
        pic.inputWidth = pic.inputPitch = width;
        pic.inputHeight = height;
        pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        pic.frameIdx = uint32_t(index);
        pic.inputTimeStamp = timestamp = uint64_t(index);
        requestedKey = key;
        pic.inputDuration = 1;
        output = streams[timestamp % streams.size()];
        pic.outputBitstream = output;
        if (key) pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        nvCheck(api.nvEncEncodePicture(session, &pic), "提交低延迟视频帧");
    }

    std::vector<uint8_t> receive() override {
        NV_ENC_LOCK_BITSTREAM bits{};
        bits.version = NV_ENC_LOCK_BITSTREAM_VER;
        bits.outputBitstream = output;
        // Synchronous sessions must wait for the encoder to finish the bitstream.
        bits.doNotWait = 0;
        nvCheck(api.nvEncLockBitstream(session, &bits), "读取编码结果 NvEncLockBitstream");
        locked = true;
        result.validate(bits,timestamp,requestedKey,warning);
        const auto* start = static_cast<const uint8_t*>(bits.bitstreamBufferPtr);
        std::vector<uint8_t> bytes(start, start + bits.bitstreamSizeInBytes);
        nvCheck(api.nvEncUnlockBitstream(session, output), "释放编码结果");
        locked = false;
        nvCheck(api.nvEncUnmapInputResource(session, mapped), "归还视频纹理");
        mapped = nullptr;
        return bytes;
    }
};
} // namespace

std::unique_ptr<GpuEncoder> openNvenc(ID3D11Device* device, const VideoOptions& options) {
    auto enc = std::make_unique<Nvenc>();
    enc->open(device, options);
    return enc;
}
}
