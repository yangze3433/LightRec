#pragma once
#include "video.hpp"
#include <d3d11.h>

namespace lr {
// One frame in flight. The caller writes an NV12 frame into this device's
// texture only before submit or after receive completes.
struct GpuEncoder {
    std::string warning;
    virtual ~GpuEncoder() = default;
    virtual ID3D11Texture2D* target() const = 0;
    virtual void submit(bool key, int64_t index, bool fresh) = 0;
    virtual std::vector<uint8_t> receive() = 0;
};
std::unique_ptr<GpuEncoder> openQsv(ID3D11Device*, UINT adapterIndex, const VideoOptions&, std::string& info);
std::unique_ptr<GpuEncoder> openNvenc(ID3D11Device*, const VideoOptions&);
std::unique_ptr<GpuEncoder> openAmf(ID3D11Device*, const VideoOptions&);
}
