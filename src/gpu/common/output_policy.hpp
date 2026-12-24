#pragma once

// The GPU renderers' output policies, shared by every graphics API: the output size of a native frame (the bridge's
// overscan crop and rotation, at internal resolution N), the retry backoff for output images that could not be
// created, and when to try the requested internal resolution again after a downgrade. Nothing here includes a
// graphics API header.

#include <algorithm>
#include <array>
#include <cstdint>

namespace brimir::gpu {

struct OutputSettings {
    // Total overscan crop per axis (left/top get half, rounded down), as CoreWrapper::SetOverscanCrop. The bridge's
    // crops are int: values above INT_MAX never apply (like any crop the frame is too small for).
    uint32_t cropH = 0, cropV = 0;
    // 0, 90 (clockwise), 180 or 270 (counter-clockwise); anything else is 0.
    uint32_t rotation = 0;
    // Internal resolution N of the source (PresentDevice: an N x frame of the native w x h, pitch N * w): the output
    // is N x the native output. The crop guard is decided on the native size and the crop offsets are N * (crop / 2).
    // 0 is 1.
    uint32_t scale = 1;
};

struct OutputSize {
    uint32_t width = 0, height = 0;
    bool operator==(const OutputSize &) const = default;
};

// The bridge's output size for a w x h native frame, times settings.scale. The crop applies only when the native frame
// exceeds it by more than 32 px on both axes; otherwise the frame passes through uncropped. 90/270 swap the axes.
OutputSize ComputeOutputSize(uint32_t w, uint32_t h, const OutputSettings &settings);

// The bridge's crop guard: crop only when the frame exceeds the crop by more than 32 px on both axes. The bridge's
// crops are int; larger values never apply.
bool CropApplies(uint32_t w, uint32_t h, const OutputSettings &settings);

// The rotation the output applies: 90, 180 or 270 as given, anything else 0.
uint32_t EffectiveRotation(uint32_t rotation);

// The frame output pass's push-constant block (cs_frame_output.hlsl Params, 28 bytes), the same bytes for every
// graphics API: the source pitch, the crop rectangle's left, top and width in the source, the output size and the
// rotation.
struct FrameOutputParams {
    uint32_t srcWidth;
    uint32_t cropLeft;
    uint32_t cropTop;
    uint32_t cropWidth;
    uint32_t outWidth;
    uint32_t outHeight;
    uint32_t rotation;
};

// The pass's parameters for a w x h native frame at settings.scale (an N x source of pitch N * w): every quantity is
// N x the native one, the crop guard is native, the output size is ComputeOutputSize's.
FrameOutputParams MakeFrameOutputParams(uint32_t w, uint32_t h, const OutputSettings &settings);

// Retry backoff for output images that could not be created: after a failure of (extent, scale) the identical request
// is refused without trying for 1, 2, 4 ... kMaxDelay frames (doubling per failure), until another extent is requested
// at that scale or a creation succeeds. Each scale keeps its own last failure, so a failed size change and the
// fallback to lower scales after it (each failing too) are all backed off, instead of each failure making the others
// fresh again every frame. Frames are the caller's counter (retro_run calls).
class OutputRetryBackoff {
public:
    static constexpr uint64_t kMaxDelay = 120;
    static constexpr uint32_t kScales = 8; // scales 1 .. kScales - 1 have their own entry; larger ones share the last

    // Whether creating images of (extent, scale) may be tried at `frame` (counted as backed off when not).
    bool MayTry(OutputSize extent, uint32_t scale, uint64_t frame);
    // The same without counting (a caller's check before work that only pays off with a try).
    bool WouldTry(OutputSize extent, uint32_t scale, uint64_t frame) const;
    // A creation of (extent, scale) failed at `frame`. True when it is a new failure (another request than the last
    // failed one at that scale): the caller logs it, once.
    bool Failed(OutputSize extent, uint32_t scale, uint64_t frame);
    // A creation succeeded: the backoff is forgotten (at every scale).
    void Succeeded() { m_entries = {}; }
    // The circumstances of a scale's last failure changed (memory was freed): its next request is tried at once.
    void Forget(uint32_t scale) { At(scale) = {}; }

    uint64_t Failures() const { return m_failures; }
    uint64_t BackedOff() const { return m_backedOff; }

private:
    struct Entry {
        bool active = false;
        OutputSize extent{};
        uint64_t delay = 0;
        uint64_t retryAt = 0;
    };
    Entry &At(uint32_t scale) { return m_entries[std::min(scale, kScales - 1)]; }
    const Entry &At(uint32_t scale) const { return m_entries[std::min(scale, kScales - 1)]; }
    std::array<Entry, kScales> m_entries{};
    uint64_t m_failures = 0;
    uint64_t m_backedOff = 0;
};

// When to try the requested internal resolution again after the output ran below it (a fallback on a failed size
// change, a sync mask growth or an attach): on the next native size change, or kFirstDelay frames after the downgrade
// (then double that after each attempt), at most kMaxAttempts times until the request changes (Reset).
class ScaleRestoreSchedule {
public:
    static constexpr uint64_t kFirstDelay = 600;
    static constexpr uint32_t kMaxAttempts = 3;

    // Call every frame with whether the output is below the request: starts the schedule at a downgrade, ends it when
    // the request is met. True when an attempt should be made now (counted).
    bool Update(bool degraded, bool sizeChanged, uint64_t frame);
    // The request changed (an option change): attempts start over.
    void Reset();

    bool Degraded() const { return m_degraded; }
    uint32_t AttemptsThisRequest() const { return m_attempts; }
    uint64_t Attempts() const { return m_totalAttempts; }

private:
    bool m_degraded = false;
    uint32_t m_attempts = 0;
    uint64_t m_nextAt = 0;
    uint64_t m_totalAttempts = 0;
};

} // namespace brimir::gpu
