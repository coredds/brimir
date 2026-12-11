#include "output_policy.hpp"

#include <algorithm>
#include <cstdint>

namespace brimir::gpu {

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
