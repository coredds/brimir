#include "gl_vdp_renderer.hpp"

#include "gl_context_probe.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <utility>

namespace brimir::gpu::gl {

using namespace ymir;
using namespace ymir::vdp;

namespace {

// GpuFence holds a GLsync's pointer bits (GLsync is a pointer on every platform brimir-gl builds for).
GpuFence ToGpuFence(GLsync fence) {
    return static_cast<GpuFence>(reinterpret_cast<std::uintptr_t>(fence));
}

GLsync FromGpuFence(GpuFence fence) {
    return reinterpret_cast<GLsync>(static_cast<std::uintptr_t>(fence));
}

// The longest single glClientWaitSync of a fence wait (decision 4 of plan 3a).
constexpr std::chrono::milliseconds kFenceWaitStep{100};

} // namespace

GlVDPRenderer::GlVDPRenderer(VDPState &state, config::VDP2DebugRender &vdp2DebugRenderOptions,
                             const config::VDP2AccessPatternsConfig &vdp2AccessPatternsConfig)
    : GpuVdpRendererCore(state, vdp2DebugRenderOptions, vdp2AccessPatternsConfig, "[opengl] ") {}

GlVDPRenderer::~GlVDPRenderer() {
    DestroyGpuVdp1();
    // m_backend goes next: it deletes its objects only while its own context is current (Vdp2GlBackend)
}

// -----------------------------------------------------------------------------
// Context

bool GlVDPRenderer::AttachContext(const GlFunctions &gl, uint32_t frameContexts, std::string &error,
                                  uint32_t maxScale) {
    // VDP1 in the mode the caller set (the libretro core sets Gpu unless BRIMIR_VDP1_GPU=0: vdp1_mode_requested())
    m_fenceWaitFailed = false;
    m_attachGl = &gl;
    m_attachError.clear();
    const bool attached = AttachBackHalves(frameContexts, maxScale);
    m_attachGl = nullptr;
    if (!attached) {
        error = m_attachError;
    }
    return attached;
}

void GlVDPRenderer::DetachContext(bool discardState) {
    DetachBackHalves(discardState);
}

void GlVDPRenderer::AbandonContext() {
    AbandonGpuState();
    // No GL call: the fences and the objects are forgotten (their context is gone)
    m_fences.clear();
    m_ourContext = {};
    if (m_vdp1Backend) {
        m_vdp1Backend->Abandon();
        m_vdp1Backend.reset();
    }
    if (m_backend) {
        m_backend->Abandon(); // no GL call, and none from its destructor
        m_backend.reset();
    }
}

bool GlVDPRenderer::RecordPendingFrame(uint32_t context) {
    m_begun = false;
    const bool recorded = RecordPending(context);
    ReportSubmitted(context);
    return recorded;
}

bool GlVDPRenderer::RecordPendingVdp1Work(uint32_t context) {
    m_begun = false;
    const bool recorded = RecordPendingVdp1(context);
    ReportSubmitted(context);
    return recorded;
}

void GlVDPRenderer::ReportSubmitted(uint32_t context) {
    // The work this call issued is submitted already and cannot be taken back.
    if (!GpuVdp1()) {
        Submitted(context, GpuFence::None); // Software VDP1 mode: keeps no fence and commits nothing
        return;
    }
    if (!m_begun) {
        // Nothing was issued (no command buffer begun): the context's earlier fence stays its last
        return;
    }
    // After the call, so the fence covers the readback copies; the context's earlier one was deleted at its begin
    assert(context < m_fences.size() && m_fences[context] == nullptr);
    const GLsync fence = CreateFence();
    if (fence == nullptr) {
        // A GL that cannot create a fence (a lost context): the work completes first, as GpuFence::None means
        m_gl.glFinish();
        Submitted(context, GpuFence::None);
        return;
    }
    m_fences[context] = fence;
    Submitted(context, ToGpuFence(fence));
}

void GlVDPRenderer::SetSyncSubmitGate(std::function<bool()> allowed) {
    m_syncSubmitGate = std::move(allowed);
}

double GlVDPRenderer::Vdp1CompileSeconds() const {
    return m_vdp1Backend ? m_vdp1Backend->CompileSeconds() : 0.0;
}

uint32_t GlVDPRenderer::LiveFencesForTest() const {
    return static_cast<uint32_t>(
        std::count_if(m_fences.begin(), m_fences.end(), [](GLsync fence) { return fence != nullptr; }));
}

bool GlVDPRenderer::OurContextCurrent() const {
    return IsCurrentGlContext(m_ourContext);
}

GLsync GlVDPRenderer::CreateFence() {
    const GLsync fence = m_gl.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    // Without a flush a poll may never see it signal (the spec allows it; AMD takes 5-10 ms, research §3.4)
    m_gl.glFlush();
    return fence;
}

void GlVDPRenderer::DeleteFence(uint32_t context) {
    if (context < m_fences.size() && m_fences[context] != nullptr) {
        m_gl.glDeleteSync(m_fences[context]);
        m_fences[context] = nullptr;
    }
}

bool GlVDPRenderer::WaitSync(GLsync fence) {
    // A hung GPU means a driver reset and a lost context on GL: the wait gives up rather than block for ever. After
    // one wait has given up, none waits again until the next attach: a hang costs one stall, not one per wait
    if (m_fenceWaitFailed) {
        return false;
    }
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        const auto left = m_fenceTimeout - (std::chrono::steady_clock::now() - start);
        const auto step = std::clamp<std::chrono::nanoseconds>(left, std::chrono::nanoseconds(0), kFenceWaitStep);
        const GLenum result =
            m_gl.glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, static_cast<GLuint64>(step.count()));
        if (result == GL_ALREADY_SIGNALED || result == GL_CONDITION_SATISFIED) {
            return true;
        }
        if (result != GL_TIMEOUT_EXPIRED || std::chrono::steady_clock::now() - start >= m_fenceTimeout) {
            m_fenceWaitFailed = true;
            return false; // GL_WAIT_FAILED, or the time limit
        }
    }
}

GLuint GlVDPRenderer::CompositeBuffer() const {
    return m_backend ? m_backend->CompositeBuffer() : 0;
}

void GlVDPRenderer::SetInfoLog(std::function<void(const std::string &)> log) {
    m_infoLog = std::move(log);
    if (m_backend) {
        m_backend->SetInfoLog(m_infoLog);
    }
    if (m_vdp1Backend) {
        m_vdp1Backend->SetInfoLog(m_infoLog);
    }
}

void GlVDPRenderer::SetVdp1NxAllocationLimitForTest(uint64_t bytes) {
    m_vdp1NxAllocationLimit = bytes;
    if (m_vdp1Backend) {
        m_vdp1Backend->SetNxAllocationLimitForTest(bytes);
    }
}

// -----------------------------------------------------------------------------
// GpuVdpRendererCore hooks: VDP2

bool GlVDPRenderer::Vdp2Attached() const {
    return m_backend != nullptr;
}

bool GlVDPRenderer::Vdp2CreateBackend(uint32_t contexts, uint32_t scale, uint32_t fallbackScale) {
    assert(m_attachGl != nullptr);
    // One arena serves every context: Record orphans it each frame, and GL orders the frames' work.
    (void)contexts;
    auto backend = std::make_unique<Vdp2GlBackend>(*m_attachGl, LogSink(), scale, fallbackScale);
    if (!backend->Ok()) {
        m_attachError = backend->Error(); // logged by the back half
        return false;
    }
    backend->SetInfoLog(m_infoLog);
    m_backend = std::move(backend);
    return true;
}

void GlVDPRenderer::Vdp2DestroyBackend() {
    m_backend.reset();
}

bool GlVDPRenderer::Vdp2Ok() const {
    return m_backend != nullptr && m_backend->Ok();
}

uint32_t GlVDPRenderer::Vdp2Scale() const {
    return m_backend->Scale();
}

bool GlVDPRenderer::Vdp2Record(const vdp2::Vdp2FrameRecord &frame, uint32_t context) {
    (void)context; // one arena (Vdp2CreateBackend)
    return m_backend->Record(frame);
}

bool GlVDPRenderer::Vdp2SetScale(uint32_t n) {
    return m_backend->SetScale(n);
}

void GlVDPRenderer::Vdp2ReleaseSpriteSurfaceNx() {
    m_backend->SetSpriteSurfaceNx(0);
}

bool GlVDPRenderer::Vdp2ShowSpriteSurfaceNx(bool show) {
    // Shown only in Gpu VDP1 mode with an N x surface (the core asks for none otherwise)
    const GLuint surface = show ? m_vdp1Backend->NxSurfaceBuffer() : 0;
    if (m_backend->SpriteSurfaceNx() == surface) {
        return true;
    }
    return m_backend->SetSpriteSurfaceNx(surface);
}

bool GlVDPRenderer::Vdp2ShowsNxSprites() const {
    return m_backend->SpriteSurfaceNx() != 0;
}

// -----------------------------------------------------------------------------
// GpuVdpRendererCore hooks: VDP1 (Vdp1CreateBackend in Gpu VDP1 mode's attach, Vdp1DestroyBackend and Vdp1NxScale in
// both modes, the others only in Gpu VDP1 mode: the VDP1 back half exists)

GpuVdpRendererCore::BackendCreateResult GlVDPRenderer::Vdp1CreateBackend(uint32_t contexts) {
    assert(m_attachGl != nullptr && m_backend != nullptr);
    // The fragment buffer needs a storage block size above GL 4.3's guarantee (decision 8 of plan 3a)
    const std::string limits = Vdp1GlBackend::CheckLimits(*m_attachGl);
    if (!limits.empty()) {
        if (!m_blockSizeLogged) {
            m_blockSizeLogged = true;
            Log(limits);
        }
        return BackendCreateResult::Failed;
    }
    // On the VDP2 back half's sprite framebuffer, the GPU FBRAM (its programs are compiled now)
    auto backend = std::make_unique<Vdp1GlBackend>(*m_attachGl, contexts, m_backend->SpriteFBBuffer(), LogSink());
    if (!backend->Ok()) {
        // Logged by the back half; nothing of it is left
        return backend->OutOfMemory() ? BackendCreateResult::OutOfMemory : BackendCreateResult::Failed;
    }
    // The N x programs' compile line is information; the test limit is only stored (used from the N x surface on,
    // which the core's BeginGpuVdp1 sets up after this)
    backend->SetInfoLog(m_infoLog);
    backend->SetNxAllocationLimitForTest(m_vdp1NxAllocationLimit);
    m_vdp1Backend = std::move(backend);
    m_gl = *m_attachGl;
    m_ourContext = CurrentGlContextId();
    if (m_ourContext.handle == nullptr && !m_contextUnknownLogged) {
        // Neither the platform's symbols nor the frontend's get_proc_address answer one: our context is this thread's
        m_contextUnknownLogged = true;
        Log("OpenGL: the current GL context could not be identified (no context function found); GL work outside "
            "retro_run is limited to the thread that ran context_reset");
    }
    m_fences.assign(contexts, nullptr);
    // Before any record: the first one uploads FBRAM (BeginGpuVdp1), which a pending zero fill of a new VDP2 back half
    // would wipe in the same stream (research §2.5)
    m_backend->SetSpriteFBExternal(true);
    return BackendCreateResult::Ok;
}

bool GlVDPRenderer::Vdp1BeginContext(uint32_t context) {
    // The core has forgotten the context's previous fence (it polled or waited for it): deleted now
    DeleteFence(context);
    // Only a command buffer begun gets a fence (false: a context out of range, nothing issued)
    m_begun = m_vdp1Backend->BeginContext(context);
    return m_begun;
}

bool GlVDPRenderer::Vdp1RecordOps(const vdp1::Vdp1OpList &ops, uint32_t context) {
    return m_vdp1Backend->Record(ops, context);
}

bool GlVDPRenderer::Vdp1RecordFbramUpload(std::span<const uint8_t> fbram, uint32_t sliceMask, uint32_t context) {
    return m_vdp1Backend->RecordFbramUpload(fbram, sliceMask, context);
}

bool GlVDPRenderer::Vdp1RecordReadback(uint32_t context, uint32_t sliceMask) {
    // False when the readback buffer cannot be created (nothing issued; the back half does not log it): the core logs
    // it, leaves the slices GpuNewer and reads them back with a later record call, as with Vulkan's back half.
    return m_vdp1Backend->RecordReadback(context, sliceMask);
}

const uint8_t *GlVDPRenderer::Vdp1ReadbackData(uint32_t context, uint32_t slice) const {
    // The first call after a completion maps the buffer: our context only (a save outside retro_run)
    if (m_vdp1Backend == nullptr || !OurContextCurrent()) {
        return nullptr;
    }
    return m_vdp1Backend->ReadbackData(context, slice);
}

bool GlVDPRenderer::Vdp1NxWorkPending() const {
    return m_vdp1Backend->HasPendingWork();
}

bool GlVDPRenderer::Vdp1RecordNxWork(uint32_t context) {
    return m_vdp1Backend->RecordPendingWork(context);
}

uint32_t GlVDPRenderer::Vdp1NxScale() const {
    return m_vdp1Backend ? m_vdp1Backend->NxScale() : 0;
}

bool GlVDPRenderer::Vdp1SetNxScale(uint32_t scale) {
    return m_vdp1Backend->SetNxScale(scale);
}

std::string GlVDPRenderer::Vdp1NxFailureName() const {
    return m_vdp1Backend->NxFailure();
}

uint64_t GlVDPRenderer::Vdp1NxMemoryBytes() const {
    return m_vdp1Backend->NxMemoryBytes();
}

bool GlVDPRenderer::Vdp1SetCrackFill(bool enabled) {
    return m_vdp1Backend->SetCrackFill(enabled);
}

bool GlVDPRenderer::Vdp1CrackFill() const {
    return m_vdp1Backend && m_vdp1Backend->CrackFill();
}

std::string GlVDPRenderer::Vdp1CrackFillFailureName() const {
    return m_vdp1Backend->CrackFillFailure();
}

bool GlVDPRenderer::Vdp1EnableTimestamps() {
    return m_vdp1Backend != nullptr && m_vdp1Backend->EnableTimestamps();
}

double GlVDPRenderer::Vdp1TakeGpuSeconds() {
    return m_vdp1Backend != nullptr ? m_vdp1Backend->TakeGpuSeconds() : 0.0;
}

void GlVDPRenderer::Vdp1DestroyBackend() {
    if (m_backend) {
        // The N x surface dies with the VDP1 back half: VDP2's N x sprite layers go first (deleted on their context,
        // else forgotten)
        m_backend->DropSpriteSurfaceNx();
    }
    // Deleted on our context; with no context or another one current, forgotten: their context's destruction frees
    // them (the VDP1 back half logs it, once)
    if (OurContextCurrent()) {
        for (uint32_t context = 0; context < m_fences.size(); ++context) {
            DeleteFence(context);
        }
    }
    m_fences.clear();
    m_vdp1Backend.reset();
    m_ourContext = {};
    if (m_backend) {
        // The sprite framebuffer is the VDP2 back half's again: zeroed with its next Record, which copies in the
        // display slices it reads (Software VDP1 mode captures them every frame)
        m_backend->SetSpriteFBExternal(false);
    }
}

// -----------------------------------------------------------------------------
// GpuVdpRendererCore hooks: both halves

GpuVdpRendererCore::NxRecordStats GlVDPRenderer::CollectNxRecordStats(bool frameRecorded) const {
    NxRecordStats stats{};
    if (frameRecorded && m_backend) {
        stats.spritePasses = m_backend->LastRecordStatsForTest().nxSpritePasses;
    }
    if (m_vdp1Backend && m_vdp1Backend->NxScale() != 0) {
        const auto &s = m_vdp1Backend->StatsForTest();
        stats.vdp1Passes = s.nxSubBatches + s.nxErases + s.nxFbWriteRuns + s.nxRebuilds;
    }
    return stats;
}

void GlVDPRenderer::BackendsFrameDropped(bool vdp2FrameRecorded) {
    (void)vdp2FrameRecorded;
    // Only RecordedFrameDropped calls it, which an API that executes work when it is issued never calls
    assert(false && "RecordedFrameDropped is never called on OpenGL");
}

SyncSubmitOutcome GlVDPRenderer::SubmitSync(const std::function<bool()> &record) {
    const SyncSubmitOutcome outcome = SubmitSyncWork(record);
    if (m_syncSubmitObserver) {
        m_syncSubmitObserver(outcome);
    }
    return outcome;
}

SyncSubmitOutcome GlVDPRenderer::SubmitSyncWork(const std::function<bool()> &record) {
    // Refused, `record` not called, when GPU work is not allowed now or our context is not current (a save outside
    // retro_run), and after a failed fence wait (no new work for a GPU that may be hung, and no wait for it); only Gpu
    // VDP1 mode makes sync submits.
    if (m_fenceWaitFailed || m_vdp1Backend == nullptr || !m_syncSubmitGate || !m_syncSubmitGate() ||
        !OurContextCurrent()) {
        return {SyncSubmitResult::NotIssued};
    }
    // The sync context's fence, if any, is given up now (an earlier IssuedIncomplete's stays until the detach: its
    // failed wait refuses every later sync submit above)
    const uint32_t sync = FrameContexts();
    DeleteFence(sync);
    ++m_syncRecordCalls;
    if (!record()) {
        return {SyncSubmitResult::NotIssued}; // nothing was issued
    }
    // Issued: it cannot be taken back, so after a true `record` the answer is Completed or IssuedIncomplete (a replay
    // would run the ops twice; research §4.3)
    const GLsync fence = CreateFence();
    if (fence == nullptr) {
        m_gl.glFinish(); // a GL that cannot create a fence: the work completes first
        return {SyncSubmitResult::Completed};
    }
    if (WaitSync(fence)) {
        m_gl.glDeleteSync(fence);
        return {SyncSubmitResult::Completed};
    }
    // The wait failed (a hung GPU, a driver reset): the fence stays the sync context's until the detach or destruction
    // (no sync submit is made before the next attach)
    assert(sync < m_fences.size());
    m_fences[sync] = fence;
    return {SyncSubmitResult::IssuedIncomplete, ToGpuFence(fence)};
}

bool GlVDPRenderer::FenceSignaled(GpuFence fence) {
    if (!OurContextCurrent()) {
        return false;
    }
    const GLenum result = m_gl.glClientWaitSync(FromGpuFence(fence), 0, 0);
    return result == GL_ALREADY_SIGNALED || result == GL_CONDITION_SATISFIED;
}

bool GlVDPRenderer::WaitFence(GpuFence fence) {
    return !m_fenceWaitFailed && OurContextCurrent() && WaitSync(FromGpuFence(fence));
}

void GlVDPRenderer::BackendLogChanged() {
    if (m_backend) {
        m_backend->SetLog(LogSink());
    }
    if (m_vdp1Backend) {
        m_vdp1Backend->SetLog(LogSink());
    }
}

// No pass timestamps on OpenGL yet: the probe is never fired.
void GlVDPRenderer::ReportPassProfile() {}

} // namespace brimir::gpu::gl
