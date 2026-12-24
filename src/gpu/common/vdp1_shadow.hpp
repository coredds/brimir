#pragma once

// The CPU shadow of a GPU-authoritative VDP1 FBRAM and its readback bookkeeping, shared by every graphics API (the
// slice states Valid / Pending / GpuNewer and rules 1-4 at the top of gpu/common/gpu_vdp_renderer_core.hpp). The
// shadow is VDPState's main fb0/fb1, Mesh() and Alt(); slices are numbered as in vdp1_hw_params.hpp (main 0-1, alt 2-3,
// mesh[alt][fb] 4 + 2 * alt + fb). Every GPU op and CPU write is an emission (Seq). The renderer records the readbacks
// and owns the fences: it proposes a command buffer's readbacks (BeginProposal, ProposeReadback), commits them when it
// is submitted (Commit) and merges a context's readback once its command buffer has completed (Merge*), reading the
// bytes through a ReadbackSource (command buffer, submitted and completed: as defined at the top of that file). Nothing
// here includes a graphics API header.

#include "gpu/vdp1/vdp1_hw_params.hpp"

#include <ymir/hw/vdp/vdp1_defs.hpp>
#include <ymir/hw/vdp/vdp_state.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace brimir::gpu {

// Why the renderer made a sync submit or a fence wait.
enum class Vdp1SyncKind : uint32_t { Read, Save, Detach, Dump };
inline constexpr uint32_t kVdp1SyncKinds = 4;
struct Vdp1SyncStats {
    std::array<uint64_t, kVdp1SyncKinds> syncSubmits{}; // a submit and a fence wait, by kind
    // A sync's wait for submitted work (no submit), by kind. Detach: the waits made when Gpu VDP1 mode is left and
    // before the frame contexts grow. The wait for a context's earlier work when the context is reused is no sync's
    // (its owner would have made it): counted in reuseWaits, not here or in waitSeconds.
    std::array<uint64_t, kVdp1SyncKinds> fenceWaits{};
    // A record call's wait for its context's earlier work (the fence had not signaled when the context was reused),
    // failed ones included; reuseWaitSeconds: those that succeeded, with their merges.
    uint64_t reuseWaits = 0;
    double reuseWaitSeconds = 0;
    uint64_t refusedSyncs = 0;    // a sync submit was needed but refused or failed (older data used)
    uint64_t incompleteSyncs = 0; // a sync submit was issued but its wait failed (older data used until it completes)
    uint64_t readbackSlices = 0;  // slices read back at the end of committed command buffers
    uint64_t mergedSlices = 0;    // readback slices merged into the shadow
    double syncSeconds = 0, maxSyncSeconds = 0; // sync submits: record, submit, wait and merge
    double waitSeconds = 0, maxWaitSeconds = 0; // fence waits and their merges
    double mergeSeconds = 0;                    // every merge (also those in the two above)
    uint64_t stateLoads = 0;          // state loads in Gpu VDP1 mode
    uint64_t loadUploadedSlices = 0;  // main and mesh slices they uploaded (N x rebuilt from native)
    uint64_t loadKeptSlices = 0;      // ... and kept: loaded bytes equal to what the GPU holds (N x detail kept)
};

class Vdp1Shadow {
public:
    using MeshFBRAM = std::array<std::array<ymir::vdp::SpriteFB, 2>, 2>;
    using AltFBRAM = std::array<ymir::vdp::SpriteFB, 2>;

    // Slice masks
    static constexpr uint32_t kMainSlices = 0x03, kAltSlices = 0x0C, kMeshSlices = 0xF0;

    // The bytes of `slice` in `context`'s readback buffer (nullptr: no bytes).
    using ReadbackSource = std::function<const uint8_t *(uint32_t context, uint32_t slice)>;

    // Mesh and alt shadows zeroed, every slice Valid at emission 0.
    explicit Vdp1Shadow(ymir::vdp::VDPState &state);

    // The shadowed slices: main, mesh, and alt while deinterlacing.
    static uint32_t ShadowedSlices(bool deinterlace);

    // Emissions so far.
    uint64_t Seq() const { return m_seq; }
    // A GPU op is emitted: the next emission (its slices are then Touched).
    uint64_t Emit() { return ++m_seq; }
    // Rule 1: the current emission changes `slice` on the GPU (GpuNewer).
    void Touch(uint32_t slice);
    // Rule 3: a CPU write of `bytes` at `address` into main framebuffer `fb` (VDPState holds it already), an emission;
    // with `mirrorAlt` it mirrors to alt `fb` (an op on the GPU).
    void CpuWrite(uint32_t fb, uint32_t address, uint32_t bytes, bool mirrorAlt);

    // Every slice Valid, no readback pending, no proposal.
    void Reset();
    // The CPU copy of the slices in `mask` is the emulated state (uploads of it queued).
    void MarkValid(uint32_t mask);
    bool Valid(uint32_t slice) const;

    // Rule 2: `slice` is GpuNewer and a command buffer covering `covered` emissions holds every op and CPU write in it.
    bool NeedsReadback(uint32_t slice, uint64_t covered) const;
    // The readbacks of a command buffer covering `covered` emissions: the GpuNewer slices of `shadowed`, plus the slices
    // of `extra` (whatever they hold) whose ops and CPU writes it covers.
    uint32_t ReadbackMask(uint32_t shadowed, uint32_t extra, uint64_t covered) const;
    // Emissions the committed command buffers cover.
    uint64_t SubmittedSeq() const { return m_submittedSeq; }

    // The readbacks the last record call appended, committed by Commit: a command buffer on `context` covering
    // `covered` emissions (no readback yet), then the slices it reads back.
    void BeginProposal(uint32_t context, uint64_t covered);
    void ProposeReadback(uint32_t mask);
    void DropProposal() { m_proposed = {}; }
    uint32_t ProposedMask() const { return m_proposed.mask; }
    // The proposal's command buffer was submitted on `context`: its readbacks are Pending.
    void Commit(uint32_t context);

    // `context`'s command buffer has completed: its readbacks are merged.
    void MergeContext(uint32_t context, const ReadbackSource &source);
    // Every readback is complete: the newest of each slice is merged (the others are behind it).
    void MergeNewest(const ReadbackSource &source);
    // The newest readback of each slice whose context's command buffer has `completed` is merged.
    void MergeCompleted(const std::function<bool(uint32_t context)> &completed, const ReadbackSource &source);

    // The slices of `mask` that are not Valid; `needSubmit` when one of them is GpuNewer (no readback holds its ops).
    uint32_t Behind(uint32_t mask, bool &needSubmit) const;
    // The context whose readback holds every op in `slice` (the newest pending one), else -1.
    int32_t CoveringContext(uint32_t slice) const;

    MeshFBRAM &Mesh() { return *m_mesh; }
    const MeshFBRAM &Mesh() const { return *m_mesh; }
    AltFBRAM &Alt() { return *m_alt; }
    const AltFBRAM &Alt() const { return *m_alt; }

    // readbackSlices, mergedSlices and mergeSeconds are the shadow's; the renderer updates the others.
    Vdp1SyncStats &Stats() { return m_stats; }
    const Vdp1SyncStats &Stats() const { return m_stats; }

private:
    // The CPU shadow's state of one FBRAM slice, in emissions.
    // Bytes of a main slice the CPU wrote since a readback was committed (rule 3).
    struct WriteMask {
        std::array<uint64_t, vdp1::kFbramSliceSize / 64> bits{};
        bool any = false;
    };
    // A committed readback not merged yet: it holds every emission up to seq, in `context`'s readback buffer.
    struct PendingReadback {
        uint64_t seq = 0;
        uint32_t context = 0;
        std::unique_ptr<WriteMask> mask; // main slices
    };
    struct SliceSync {
        uint64_t lastTouch = 0; // the last GPU op that changes the slice
        uint64_t lastWrite = 0; // the last CPU write into it (main slices)
        uint64_t valid = 0;     // the CPU copy holds every emission up to this one (Valid: valid >= lastTouch)
        std::vector<PendingReadback> pending; // oldest first
    };
    // The readback the last record call appended, committed by Commit.
    struct ProposedReadback {
        int32_t context = -1;
        uint32_t mask = 0;
        uint64_t covered = 0; // emissions the command buffer covers
        std::array<uint64_t, 8> seq{};
    };

    void ClearPending(SliceSync &s);
    // Merges pending[index] (read from `source` when newer than the Valid point), drops it and the older ones.
    void MergeEntry(uint32_t slice, size_t index, const ReadbackSource &source);

    ymir::vdp::VDPState &m_state;
    uint64_t m_seq = 0;          // emissions so far
    uint64_t m_submittedSeq = 0; // emissions the committed command buffers cover
    std::array<SliceSync, 8> m_slices{};
    std::vector<std::unique_ptr<WriteMask>> m_maskPool; // cleared masks for reuse
    std::unique_ptr<MeshFBRAM> m_mesh;                  // the mesh framebuffers' shadow
    std::unique_ptr<AltFBRAM> m_alt;                    // alt fb0, fb1
    ProposedReadback m_proposed;
    Vdp1SyncStats m_stats;
};

} // namespace brimir::gpu
