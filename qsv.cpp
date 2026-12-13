#include "gpu_encoder.hpp"
#include "common.hpp"
#include <wrl/client.h>
#include <algorithm>
#pragma warning(push)
#pragma warning(disable:4201)
#include <vpl/mfxdispatcher.h>
#include <vpl/mfxvideo.h>
#pragma warning(pop)

namespace lr {
namespace {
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

struct QsvEncoder final : GpuEncoder {
    Qsv qsv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> encodeTarget;
    std::unique_ptr<mfxU8[]> buffer;
    mfxBitstream bits{};
    mfxSyncPoint sync{};
    bool canSkip = false;
    int fps{};

    void open(ID3D11Device* device, UINT adapterIndex, const VideoOptions& options, std::string& info) {
        fps = options.fps;
        qsv.open(device, adapterIndex);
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

    ID3D11Texture2D* target() const override { return encodeTarget.Get(); }

    void submit(bool key, int64_t index, bool fresh) override {
        auto* s = qsv.surface;
        s->Data.TimeStamp = index * (90000 / fps);
        mfxEncodeCtrl ctrl{};
        if (key) ctrl.FrameType = MFX_FRAMETYPE_IDR | MFX_FRAMETYPE_I | MFX_FRAMETYPE_REF;
        else if (!fresh && canSkip) ctrl.SkipFrame = 1;
        bits.DataLength = bits.DataOffset = 0;
        sync = nullptr;
        auto status = MFXVideoENCODE_EncodeFrameAsync(qsv.session, &ctrl, s, &bits, &sync);
        if (status == MFX_WRN_DEVICE_BUSY) {
            // A busy device has not accepted this frame. Limit backpressure to one frame period.
            const auto until = qpc() + freq() / fps;
            do {
                Sleep(1);
                status = MFXVideoENCODE_EncodeFrameAsync(qsv.session, &ctrl, s, &bits, &sync);
            } while (status == MFX_WRN_DEVICE_BUSY && qpc() < until);
        }
        vplCheck(status, "提交硬件编码帧失败");
    }

    std::vector<uint8_t> receive() override {
        vplCheck(MFXVideoCORE_SyncOperation(qsv.session, sync, 2000), "硬件编码未按时完成");
        if (qsv.surface->Data.Locked) throw std::runtime_error("QSV 未释放上帧纹理");
        if (!bits.DataLength || (bits.FrameType & MFX_FRAMETYPE_B))
            throw std::runtime_error("QSV 输出缺帧或帧顺序异常");
        const auto* start = bits.Data + bits.DataOffset;
        return std::vector<uint8_t>(start, start + bits.DataLength);
    }
};
}

std::unique_ptr<GpuEncoder> openQsv(ID3D11Device* device, UINT adapterIndex, const VideoOptions& options, std::string& info) {
    auto encoder = std::make_unique<QsvEncoder>();
    encoder->open(device, adapterIndex, options, info);
    return encoder;
}
}
