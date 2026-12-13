#pragma once
#include <nvEncodeAPI.h>
#include <format>
#include <stdexcept>
#include <string>

namespace lr {
inline const char* nvStatusName(NVENCSTATUS status) {
    switch (status) {
#define LR_NV_STATUS(code) case NV_ENC_ERR_##code: return "NV_ENC_ERR_" #code
    LR_NV_STATUS(NO_ENCODE_DEVICE);
    LR_NV_STATUS(UNSUPPORTED_DEVICE);
    LR_NV_STATUS(INVALID_ENCODERDEVICE);
    LR_NV_STATUS(INVALID_DEVICE);
    LR_NV_STATUS(DEVICE_NOT_EXIST);
    LR_NV_STATUS(INVALID_PTR);
    LR_NV_STATUS(INVALID_EVENT);
    LR_NV_STATUS(INVALID_PARAM);
    LR_NV_STATUS(INVALID_CALL);
    LR_NV_STATUS(OUT_OF_MEMORY);
    LR_NV_STATUS(ENCODER_NOT_INITIALIZED);
    LR_NV_STATUS(UNSUPPORTED_PARAM);
    LR_NV_STATUS(LOCK_BUSY);
    LR_NV_STATUS(NOT_ENOUGH_BUFFER);
    LR_NV_STATUS(INVALID_VERSION);
    LR_NV_STATUS(MAP_FAILED);
    LR_NV_STATUS(NEED_MORE_INPUT);
    LR_NV_STATUS(ENCODER_BUSY);
    LR_NV_STATUS(EVENT_NOT_REGISTERD);
    LR_NV_STATUS(GENERIC);
    LR_NV_STATUS(INCOMPATIBLE_CLIENT_KEY);
    LR_NV_STATUS(UNIMPLEMENTED);
    LR_NV_STATUS(RESOURCE_REGISTER_FAILED);
    LR_NV_STATUS(RESOURCE_NOT_REGISTERED);
    LR_NV_STATUS(RESOURCE_NOT_MAPPED);
    LR_NV_STATUS(NEED_MORE_OUTPUT);
#undef LR_NV_STATUS
    default: return "NVENCSTATUS";
    }
}

inline const char* nvPictureName(NV_ENC_PIC_TYPE type) {
    switch (type) {
    case NV_ENC_PIC_TYPE_P: return "P";
    case NV_ENC_PIC_TYPE_B: return "B";
    case NV_ENC_PIC_TYPE_I: return "I";
    case NV_ENC_PIC_TYPE_IDR: return "IDR";
    case NV_ENC_PIC_TYPE_BI: return "BI";
    case NV_ENC_PIC_TYPE_SKIPPED: return "SKIP";
    case NV_ENC_PIC_TYPE_INTRA_REFRESH: return "INTRA_REFRESH";
    case NV_ENC_PIC_TYPE_NONREF_P: return "NONREF_P";
    default: return "UNKNOWN";
    }
}

// Inspect metadata only after a successful synchronous NvEncLockBitstream.
// The hardware status is separate from the return code. A non-zero status by
// itself does not establish a missing frame or a presentation-order change.
struct NvencOutput {
    bool reportedStatus = false;

    void validate(const NV_ENC_LOCK_BITSTREAM& b, uint64_t pts, bool key, std::string& warning) {
        const char* reason = nullptr;
        if (!b.bitstreamBufferPtr) reason = "驱动没有返回码流缓冲区";
        else if (!b.bitstreamSizeInBytes) reason = "输出码流长度为零";
        else if (b.pictureType == NV_ENC_PIC_TYPE_B || b.pictureType == NV_ENC_PIC_TYPE_BI)
            reason = "禁用 B 帧后仍返回 B 类帧";
        else if (b.outputTimeStamp != pts) reason = "输入输出时间戳不一致";
        if (!reason && (!b.hwEncodeStatus || reportedStatus)) return;

        auto details = std::format("NVENC {} | api=NvEncLockBitstream sdk=12.1 mode=sync preset=P1 "
            "lock=NV_ENC_SUCCESS inputPTS={} outputPTS={} frameIdx={} duration={} "
            "pictureType={}({}) hwEncodeStatus={} (0x{:08X}) bytes={} bufferPresent={} forceIDR={}",
            reason ? reason : "硬件状态非零",pts,b.outputTimeStamp,b.frameIdx,b.outputDuration,
            nvPictureName(b.pictureType),int(b.pictureType),b.hwEncodeStatus,b.hwEncodeStatus,
            b.bitstreamSizeInBytes,b.bitstreamBufferPtr != nullptr,key);
        if (reason) throw std::runtime_error(details);
        reportedStatus = true;
        warning = std::move(details);
    }
};
}
