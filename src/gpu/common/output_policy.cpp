#include "output_policy.hpp"

#include "gpu/shaders/generated/cs_frame_output.layout.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace brimir::gpu {

// FrameOutputParams is the shader's Params byte for byte (the reflected layout).
static_assert(sizeof(FrameOutputParams) == shaders::kCsFrameOutput_Params_size);
static_assert(offsetof(FrameOutputParams, srcWidth) == shaders::kCsFrameOutput_Params_srcWidth &&
              offsetof(FrameOutputParams, cropLeft) == shaders::kCsFrameOutput_Params_cropLeft &&
              offsetof(FrameOutputParams, cropTop) == shaders::kCsFrameOutput_Params_cropTop &&
              offsetof(FrameOutputParams, cropWidth) == shaders::kCsFrameOutput_Params_cropWidth &&
              offsetof(FrameOutputParams, outWidth) == shaders::kCsFrameOutput_Params_outWidth &&
              offsetof(FrameOutputParams, outHeight) == shaders::kCsFrameOutput_Params_outHeight &&
              offsetof(FrameOutputParams, rotation) == shaders::kCsFrameOutput_Params_rotation);

uint32_t EffectiveRotation(uint32_t rotation) {
    return (rotation == 90 || rotation == 180 || rotation == 270) ? rotation : 0;
}

bool CropApplies(uint32_t w, uint32_t h, const OutputSettings &settings) {
    if (settings.cropH == 0 && settings.cropV == 0) {
        return false;
    }
    if (settings.cropH > uint32_t{INT32_MAX} || settings.cropV > uint32_t{INT32_MAX}) {
        return false;
    }
    return uint64_t{w} > uint64_t{settings.cropH} + 32 && uint64_t{h} > uint64_t{settings.cropV} + 32;
}

OutputSize ComputeOutputSize(uint32_t w, uint32_t h, const OutputSettings &settings) {
    OutputSize size{w, h};
    if (CropApplies(w, h, settings)) {
        size = {w - settings.cropH, h - settings.cropV};
    }
    const uint32_t rotation = EffectiveRotation(settings.rotation);
    if (rotation == 90 || rotation == 270) {
        size = {size.height, size.width};
    }
    const uint32_t scale = std::max<uint32_t>(settings.scale, 1);
    return {size.width * scale, size.height * scale};
}

FrameOutputParams MakeFrameOutputParams(uint32_t w, uint32_t h, const OutputSettings &settings) {
    const uint32_t n = std::max<uint32_t>(settings.scale, 1);
    const OutputSize size = ComputeOutputSize(w, h, settings);
    const bool crop = CropApplies(w, h, settings);
    return FrameOutputParams{
        .srcWidth = n * w,
        .cropLeft = crop ? n * (settings.cropH / 2) : 0,
        .cropTop = crop ? n * (settings.cropV / 2) : 0,
        .cropWidth = n * (crop ? w - settings.cropH : w),
        .outWidth = size.width,
        .outHeight = size.height,
        .rotation = EffectiveRotation(settings.rotation),
    };
}

// ---------------------------------------------------------------------------------------------------------------
// OutputRetryBackoff, ScaleRestoreSchedule

bool OutputRetryBackoff::MayTry(OutputSize extent, uint32_t scale, uint64_t frame) {
    if (!WouldTry(extent, scale, frame)) {
        ++m_backedOff;
        return false;
    }
    return true;
}

bool OutputRetryBackoff::WouldTry(OutputSize extent, uint32_t scale, uint64_t frame) const {
    const Entry &e = At(scale);
    return !(e.active && extent == e.extent && frame < e.retryAt);
}

bool OutputRetryBackoff::Failed(OutputSize extent, uint32_t scale, uint64_t frame) {
    ++m_failures;
    Entry &e = At(scale);
    const bool fresh = !e.active || extent != e.extent;
    e.delay = fresh ? 1 : std::min(e.delay * 2, kMaxDelay);
    e.active = true;
    e.extent = extent;
    e.retryAt = frame + e.delay;
    return fresh;
}

bool ScaleRestoreSchedule::Update(bool degraded, bool sizeChanged, uint64_t frame) {
    if (!degraded) {
        m_degraded = false;
        return false;
    }
    if (!m_degraded) {
        // The downgrade: the first attempt after the delay (or at the next size change)
        m_degraded = true;
        m_nextAt = frame + (kFirstDelay << m_attempts);
        return false;
    }
    if (m_attempts >= kMaxAttempts || (!sizeChanged && frame < m_nextAt)) {
        return false;
    }
    ++m_attempts;
    ++m_totalAttempts;
    m_nextAt = frame + (kFirstDelay << m_attempts);
    return true;
}

void ScaleRestoreSchedule::Reset() {
    m_degraded = false;
    m_attempts = 0;
}

} // namespace brimir::gpu
