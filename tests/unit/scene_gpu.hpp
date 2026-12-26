#pragma once

// The GPU half of the VDP2 scene harness (vdp2_scene.hpp RenderBoth): what RenderBoth needs of a graphics API to run a
// scene on a GPU renderer (GpuVdpRendererCore plus that API's back halves), behind SceneGpu. OpenSceneGpu opens the API
// BRIMIR_SCENE_API selects (vulkan or gl; default vulkan when the Vulkan renderer is built, else gl). The Vulkan
// implementation (VulkanSceneGpu, scene_gpu_vulkan.cpp) also carries the Vulkan-only RenderBoth options (the hooks
// with Vulkan types, dropped frames, timestamps, poisoned images); the OpenGL one (GlSceneGpu, scene_gpu_gl.cpp) runs
// the API-neutral scenes on a headless GL 4.3 context, at 1x-4x, VDP1 upscaling included.

#include <gpu/vdp1/vdp1_nx_path.hpp>

#include <ymir/hw/vdp/vdp_configs.hpp>
#include <ymir/hw/vdp/vdp_state.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#if BRIMIR_VULKAN
    #include <volk.h>
#endif

namespace brimir::gpu {
class GpuVdpRendererCore;
#if BRIMIR_VULKAN
class VulkanDevice;
class VulkanVDPRenderer;
#endif
#if BRIMIR_OPENGL
namespace gl {
struct GlFunctions;
class GlVDPRenderer;
class HeadlessGlContext;
} // namespace gl
#endif
} // namespace brimir::gpu

namespace brimir::test {

struct RenderBothOptions;

enum class SceneApi { Vulkan, Gl };

inline const char *SceneApiName(SceneApi api) {
    return api == SceneApi::Vulkan ? "Vulkan" : "OpenGL";
}

/// @brief BRIMIR_SCENE_API: vulkan or gl; unset, Vulkan when the Vulkan renderer is built, else GL. Any other value
/// FAILs the test, naming it.
SceneApi SelectedSceneApi();

/// @brief How SceneGpu::Detach leaves the renderer.
enum class SceneDetach {
    /// The end of a run (RenderBoth's; the renderer is destroyed next): Vulkan leaves the back halves to the renderer's
    /// destructor, as before the harness had SceneGpu; OpenGL detaches as Sync does, so with VDP1 on the GPU it may
    /// make one more sync submit (counted in the options' syncCounter) after the run's last checkpoint. No case's
    /// counts differ from Vulkan's by it: the cases that count sync submits leave nothing for that sync to read back
    /// (only the random tables, which count none, end with one).
    EndOfRun,
    /// A detach mid-game (Vulkan DetachDevice, OpenGL DetachContext): VDP1 is synced and continues in software.
    Sync,
    /// A detach that throws the emulation state away (an unload): no sync.
    Discard,
};

/// @brief VDP1 upscaling as the attached back halves report it (SceneGpu::NxStats): the VDP1 back half's N x surface,
/// what its record calls since the last one that began a context issued (batches, N x passes: sub-batches, erases, CPU
/// write runs and rebuilds; sub-batches; the most per native batch), its N x sub-batches by path since its creation,
/// and the VDP2 back half's last frame's composes that read the N x sprite layers. Zero without the back half.
/// OpenGL only (0 on Vulkan): vdp1NxOffsetFills, the zero fills of a half of the N x unit offsets in every record call
/// with VDP1 work since the Attach (RecordAndSubmit's, SubmitUnwaited's and the issued sync submits').
struct SceneNxStats {
    uint32_t vdp1NxScale = 0;
    uint64_t vdp1NxMemoryBytes = 0;
    bool vdp1NxSurface = false;
    uint32_t vdp1Batches = 0, vdp1NxPasses = 0, vdp1NxSubBatches = 0, vdp1NxMaxSubBatchesPerBatch = 0;
    uint32_t vdp1NxOffsetFills = 0;
    uint32_t vdp1CrackFills = 0; // the last record call's CrackFill ops
    gpu::vdp1::Vdp1NxPathTotals pathTotals;
    uint32_t vdp2NxComposes = 0;
};

/// @brief One graphics API under RenderBoth. RenderBoth calls, per scene: CreateRenderer, Attach (once), then per
/// frame with pending work RecordAndSubmit, per FBRAM checkpoint ReadFbram (and, with VDP1 upscaling, ReadNxSurface),
/// per compared frame BackHalfScale and ReadComposite, and Detach (EndOfRun) at its end (before the renderer is
/// destroyed), every run on one SceneGpu in turn; a scene's hooks may call NxStats, SetNxFaults and Reattach. The
/// hand-built rigs (test_gpu_vdp1_scenes.cpp) submit as a frontend does instead (SubmitUnwaited, WaitUnwaited) and
/// detach, attach again and abandon mid-game. CloseAndCheck ends the SceneGpu.
class SceneGpu {
public:
    virtual ~SceneGpu() = default;

    virtual SceneApi Api() const = 0;
    /// @brief The device renders on the CPU (Vulkan: a CPU device such as lavapipe; OpenGL: llvmpipe): the random
    /// tables run fewer seeds there.
    virtual bool IsCpuDevice() const = 0;
    /// @brief The highest internal resolution the API's renderer renders at: RenderBoth SKIPs a scene asking for more
    /// (up to kMaxRenderScale; a scene asking for more than that fails).
    virtual uint32_t MaxScale() const = 0;
    /// @brief The API's renderer on `state` (not attached yet).
    virtual std::unique_ptr<gpu::GpuVdpRendererCore> CreateRenderer(
        ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &debug,
        const ymir::vdp::config::VDP2AccessPatternsConfig &access) = 0;
    /// @brief Attaches the renderer (after its VDP1 mode is set, before its internal resolution) with the options'
    /// frame contexts and upload block size, installs its sync submits (counted into the options' syncCounter when
    /// set) and prepares the run's submits. False with `error` set when it failed.
    virtual bool Attach(gpu::GpuVdpRendererCore &renderer, const RenderBothOptions &options, std::string &error) = 0;
    /// @brief Records the pending frame with the VDP1 work around it (or the pending VDP1 work alone when no frame is
    /// pending) for `context`, submits it and waits for it (not OpenGL with BRIMIR_SCENE_PIPELINED=1). False with
    /// `error` set ("frame N...") when it failed.
    virtual bool RecordAndSubmit(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                                 std::string &error) = 0;
    /// @brief As a frontend submits (e.g. VulkanOutput): records the pending frame with the VDP1 work around it (or the
    /// pending VDP1 work alone when no frame is pending) for `context` and issues it without waiting, reported to the
    /// renderer with a real fence. The context's previous unwaited submit is waited for first; a command buffer whose
    /// submission failed is reported dropped. False with `error` set ("frame N...") when nothing was recorded or the
    /// submission failed.
    virtual bool SubmitUnwaited(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                                std::string &error) = 0;
    /// @brief Waits for the last SubmitUnwaited of `context`, or of every context (nullopt). The renderer is not told
    /// (GpuVdpRendererCore::OwnWorkCompleted is the caller's). OpenGL waits for the context's last VDP1 fence (the
    /// renderer's, made by its last record call that began VDP1 work in the context): a submit that recorded only a
    /// VDP2 frame is not covered.
    virtual void WaitUnwaited(std::optional<uint32_t> context) = 0;
    /// @brief The device or context is lost (Vulkan AbandonDevice, OpenGL AbandonContext): the renderer forgets its back
    /// halves without an API call. CloseAndCheck then expects their objects leaked (Vulkan: it checks the validation
    /// errors reported before the device is destroyed; OpenGL: the objects go with the context).
    virtual void Abandon(gpu::GpuVdpRendererCore &renderer) = 0;
    /// @brief The internal resolution the attached back half renders at (the renderer's InternalScale must agree).
    virtual uint32_t BackHalfScale(gpu::GpuVdpRendererCore &renderer) = 0;
    /// @brief The first `words` words of the attached back half's composite (empty when the readback failed).
    virtual std::vector<uint32_t> ReadComposite(gpu::GpuVdpRendererCore &renderer, uint32_t words) = 0;
    /// @brief The attached VDP1 back half's FBRAM after all work submitted so far: the eight slices (main fb0/fb1, alt
    /// fb0/fb1, mesh[alt][fb]), kFbramBufferSize bytes in slice order (empty when the readback failed).
    virtual std::vector<uint8_t> ReadFbram(gpu::GpuVdpRendererCore &renderer) = 0;
    /// @brief The attached VDP1 back half's N x surface after all work submitted so far: Vdp1NxFbramBufferSize(scale)
    /// bytes in its layout (vdp1_hw_params.hpp), `scale` its N x scale; empty without a surface or when the readback
    /// failed.
    virtual std::vector<uint8_t> ReadNxSurface(gpu::GpuVdpRendererCore &renderer, uint32_t scale) = 0;
    /// @brief ... and framebuffer `fb`'s cover map of the VDP1 crack fill (Vdp1NxCoverBufferSize(scale) bytes); empty
    /// without one.
    virtual std::vector<uint8_t> ReadNxCover(gpu::GpuVdpRendererCore &renderer, uint32_t scale, uint32_t fb) = 0;
    /// @brief The attached back halves' VDP1 upscaling figures (SceneNxStats).
    virtual SceneNxStats NxStats(gpu::GpuVdpRendererCore &renderer) = 0;
    /// @brief Test faults of VDP1 upscaling: the VDP1 back half's N x resources fail above `vdp1NxBytes` (0: no limit;
    /// kept across back halves), and the VDP2 back half's N x sprite layers fail to allocate (`failVdp2SpriteNx`).
    virtual void SetNxFaults(gpu::GpuVdpRendererCore &renderer, uint64_t vdp1NxBytes, bool failVdp2SpriteNx) = 0;
    /// @brief The VDP1 crack fill's next command number in the attached back half (RenderBothOptions::coverId).
    virtual void SetCoverId(gpu::GpuVdpRendererCore &renderer, uint32_t next) = 0;
    /// @brief A detach mid-game (with a sync, as Detach's Sync) and an attach again with Attach's frame contexts,
    /// inside a RenderBoth run (from its hooks). `detached`, if set, runs between the detach and the attach. False with
    /// `error` set when the attach failed.
    virtual bool Reattach(gpu::GpuVdpRendererCore &renderer, std::string &error,
                          const std::function<void()> &detached = {}) = 0;
    /// @brief Frees what Attach prepared and leaves the renderer as `how` says. Sync and Discard need the caller's
    /// unwaited submits completed (WaitUnwaited), as a frontend waits for its own before a detach.
    virtual void Detach(gpu::GpuVdpRendererCore &renderer, SceneDetach how) = 0;
    /// @brief Closes the API (device or context) and checks that its validation or debug output reported no error.
    virtual void CloseAndCheck() = 0;
};

/// @brief The selected API's SceneGpu (SelectedSceneApi): SKIPs as that API's fixture does without one (FAILs with
/// BRIMIR_REQUIRE_VULKAN=1 for Vulkan, BRIMIR_REQUIRE_GL=1 for OpenGL), and SKIPs when the API is not built.
std::unique_ptr<SceneGpu> OpenSceneGpu();

#if BRIMIR_VULKAN

/// @brief SceneGpu on a Vulkan device: the VulkanVDPRenderer recorded into one reused command buffer per run (a
/// one-shot submit each, waited for), its sync submits installed (InstallSyncSubmit).
class VulkanSceneGpu final : public SceneGpu {
public:
    /// @brief On the caller's device: CloseAndCheck does nothing (the caller closes it).
    explicit VulkanSceneGpu(gpu::VulkanDevice &device);
    /// @brief Owns the device: CloseAndCheck destroys it and checks that validation reported no error.
    explicit VulkanSceneGpu(std::unique_ptr<gpu::VulkanDevice> device);
    ~VulkanSceneGpu() override;
    VulkanSceneGpu(const VulkanSceneGpu &) = delete;
    VulkanSceneGpu &operator=(const VulkanSceneGpu &) = delete;

    SceneApi Api() const override {
        return SceneApi::Vulkan;
    }
    bool IsCpuDevice() const override;
    uint32_t MaxScale() const override;
    std::unique_ptr<gpu::GpuVdpRendererCore> CreateRenderer(
        ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &debug,
        const ymir::vdp::config::VDP2AccessPatternsConfig &access) override;
    bool Attach(gpu::GpuVdpRendererCore &renderer, const RenderBothOptions &options, std::string &error) override;
    bool RecordAndSubmit(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                         std::string &error) override;
    bool SubmitUnwaited(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                        std::string &error) override;
    void WaitUnwaited(std::optional<uint32_t> context) override;
    void Abandon(gpu::GpuVdpRendererCore &renderer) override;
    uint32_t BackHalfScale(gpu::GpuVdpRendererCore &renderer) override;
    std::vector<uint32_t> ReadComposite(gpu::GpuVdpRendererCore &renderer, uint32_t words) override;
    std::vector<uint8_t> ReadFbram(gpu::GpuVdpRendererCore &renderer) override;
    std::vector<uint8_t> ReadNxSurface(gpu::GpuVdpRendererCore &renderer, uint32_t scale) override;
    std::vector<uint8_t> ReadNxCover(gpu::GpuVdpRendererCore &renderer, uint32_t scale, uint32_t fb) override;
    SceneNxStats NxStats(gpu::GpuVdpRendererCore &renderer) override;
    void SetNxFaults(gpu::GpuVdpRendererCore &renderer, uint64_t vdp1NxBytes, bool failVdp2SpriteNx) override;
    void SetCoverId(gpu::GpuVdpRendererCore &renderer, uint32_t next) override;
    bool Reattach(gpu::GpuVdpRendererCore &renderer, std::string &error,
                  const std::function<void()> &detached = {}) override;
    void Detach(gpu::GpuVdpRendererCore &renderer, SceneDetach how) override;
    void CloseAndCheck() override;

    // For the Vulkan-only RenderBoth options:
    gpu::VulkanDevice &Device() {
        return *m_device;
    }
    /// @brief The renderer CreateRenderer made.
    static gpu::VulkanVDPRenderer &Renderer(gpu::GpuVdpRendererCore &renderer);
    /// @brief Records into the run's command buffer, submits it and waits (vk_util::SubmitOneShot's contract).
    VkResult Submit(const std::function<void(VkCommandBuffer)> &record);
    /// @brief RenderBothOptions::dropFrame: records as RecordAndSubmit would into a command buffer that is never
    /// submitted, then RecordedFrameDropped. False with `error` set when recording failed.
    bool RecordAndDrop(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context, std::string &error);

private:
    // buffer's first bytes bytes, after the work submitted before (empty on failure)
    std::vector<uint8_t> ReadNxBuffer(VkBuffer buffer, VkDeviceSize bytes);

    struct Run;      // what Attach prepares for one RenderBoth run
    struct Unwaited; // SubmitUnwaited's command buffer and fence per context (they outlive runs: kept until closed)

    std::unique_ptr<gpu::VulkanDevice> m_ownedDevice;
    gpu::VulkanDevice *m_device = nullptr;
    std::unique_ptr<Run> m_run;
    std::unique_ptr<Unwaited> m_unwaited;
    bool m_abandoned = false; // a renderer abandoned the device (its objects leaked)
};

#endif // BRIMIR_VULKAN

#if BRIMIR_OPENGL

/// @brief SceneGpu on a headless GL 4.3 core context (gl_test_context.hpp OpenGlContext: debug output on, its errors
/// counted): the GlVDPRenderer at RenderBoth's internal resolution (1x-4x; with VDP1 upscaling when RenderBoth asks for
/// it) in the VDP1 mode RenderBoth set, its sync submits gated by the options' syncCounter (SetSyncSubmitGate) and
/// counted through its observer. Each frame, or the VDP1 work alone, is recorded (RecordPendingFrame or
/// RecordPendingVdp1Work, which issue it and report it with the renderer's fence) and finished (glFinish; not by
/// SubmitUnwaited, which waits for the renderer's fence of the context it reuses instead); the composite, the FBRAM
/// and the N x surface are read by mapping them.
/// BRIMIR_SCENE_PIPELINED=1 or SetPipelined (the pipelined mode, evidence for the back halves' barriers) drops that
/// glFinish: a frame's work may still run when the next one is issued, and the only waits left are ReadComposite's and
/// ReadFbram's and the core's own fence polls and waits.
/// Every call needs the context current on the calling thread (the thread that opened it).
class GlSceneGpu final : public SceneGpu {
public:
    /// @brief Owns the context (current): CloseAndCheck destroys it and checks that its debug output reported no error.
    explicit GlSceneGpu(std::unique_ptr<gpu::gl::HeadlessGlContext> context);
    ~GlSceneGpu() override;
    GlSceneGpu(const GlSceneGpu &) = delete;
    GlSceneGpu &operator=(const GlSceneGpu &) = delete;

    SceneApi Api() const override {
        return SceneApi::Gl;
    }
    bool IsCpuDevice() const override;
    uint32_t MaxScale() const override {
        return 4;
    }
    std::unique_ptr<gpu::GpuVdpRendererCore> CreateRenderer(
        ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &debug,
        const ymir::vdp::config::VDP2AccessPatternsConfig &access) override;
    bool Attach(gpu::GpuVdpRendererCore &renderer, const RenderBothOptions &options, std::string &error) override;
    bool RecordAndSubmit(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                         std::string &error) override;
    bool SubmitUnwaited(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                        std::string &error) override;
    void WaitUnwaited(std::optional<uint32_t> context) override;
    void Abandon(gpu::GpuVdpRendererCore &renderer) override;
    uint32_t BackHalfScale(gpu::GpuVdpRendererCore &renderer) override;
    std::vector<uint32_t> ReadComposite(gpu::GpuVdpRendererCore &renderer, uint32_t words) override;
    std::vector<uint8_t> ReadFbram(gpu::GpuVdpRendererCore &renderer) override;
    std::vector<uint8_t> ReadNxSurface(gpu::GpuVdpRendererCore &renderer, uint32_t scale) override;
    std::vector<uint8_t> ReadNxCover(gpu::GpuVdpRendererCore &renderer, uint32_t scale, uint32_t fb) override;
    SceneNxStats NxStats(gpu::GpuVdpRendererCore &renderer) override;
    void SetNxFaults(gpu::GpuVdpRendererCore &renderer, uint64_t vdp1NxBytes, bool failVdp2SpriteNx) override;
    void SetCoverId(gpu::GpuVdpRendererCore &renderer, uint32_t next) override;
    bool Reattach(gpu::GpuVdpRendererCore &renderer, std::string &error,
                  const std::function<void()> &detached = {}) override;
    void Detach(gpu::GpuVdpRendererCore &renderer, SceneDetach how) override;
    void CloseAndCheck() override;

    /// @brief The renderer CreateRenderer made.
    static gpu::gl::GlVDPRenderer &Renderer(gpu::GpuVdpRendererCore &renderer);
    /// @brief The context's GL table (for the GL-only cases).
    const gpu::gl::GlFunctions &Gl() const;
    /// @brief The pipelined mode on or off from now on, whatever BRIMIR_SCENE_PIPELINED says.
    void SetPipelined(bool pipelined) {
        m_pipelined = pipelined;
    }
    /// @brief In the pipelined mode: the RecordAndSubmit calls with VDP1 work pending whose own context's fence was
    /// null or signaled (so the core did not wait for it before issuing them) while the renderer's fence of another
    /// context was not signaled yet (glClientWaitSync answering GL_TIMEOUT_EXPIRED to a poll): their copies were
    /// issued with that earlier VDP1 work still running.
    uint64_t Vdp1RecordsInFlight() const {
        return m_vdp1RecordsInFlight;
    }
    /// @brief In the pipelined mode: every RecordAndSubmit call with VDP1 work pending.
    uint64_t Vdp1Records() const {
        return m_vdp1Records;
    }

private:
    std::unique_ptr<gpu::gl::HeadlessGlContext> m_context;
    bool m_pipelined = false; // BRIMIR_SCENE_PIPELINED=1 or SetPipelined: RecordAndSubmit does not glFinish
    uint32_t m_frameContexts = 0; // Attach's; the renderer's sync context is the one after them
    uint64_t m_vdp1RecordsInFlight = 0;
    uint64_t m_vdp1Records = 0;
    uint32_t m_nxOffsetFills = 0; // NxStats' vdp1NxOffsetFills since the Attach

    // After a record call that began a context: its N x unit offsets' fills into m_nxOffsetFills.
    void CountNxOffsetFills(gpu::gl::GlVDPRenderer &renderer);
    // SubmitUnwaited's renderer and its contexts submitted but not waited for (WaitUnwaited), until Detach or Abandon
    gpu::gl::GlVDPRenderer *m_unwaitedRenderer = nullptr;
    std::vector<bool> m_unwaitedPending;
};

#endif // BRIMIR_OPENGL

} // namespace brimir::test
