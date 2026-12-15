#include "gl_vdp_renderer.hpp"

#include <cassert>
#include <utility>

namespace brimir::gpu::gl {

using namespace ymir;
using namespace ymir::vdp;

GlVDPRenderer::GlVDPRenderer(VDPState &state, config::VDP2DebugRender &vdp2DebugRenderOptions,
                             const config::VDP2AccessPatternsConfig &vdp2AccessPatternsConfig)
    : GpuVdpRendererCore(state, vdp2DebugRenderOptions, vdp2AccessPatternsConfig, "[opengl] ") {}

GlVDPRenderer::~GlVDPRenderer() {
    DestroyGpuVdp1();
    // m_backend goes next: it deletes its objects only while its own context is current (Vdp2GlBackend)
}

// -----------------------------------------------------------------------------
// Context

bool GlVDPRenderer::AttachContext(const GlFunctions &gl, uint32_t frameContexts, std::string &error) {
    // VDP1 in software: the VDP1 create hook is never reached
    SetVdp1Mode(Vdp1Mode::Software);
    m_attachGl = &gl;
    m_attachError.clear();
    const bool attached = AttachBackHalves(frameContexts, 1); // 1x only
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
    if (m_backend) {
        m_backend->Abandon(); // no GL call, and none from its destructor
        m_backend.reset();
    }
}

bool GlVDPRenderer::RecordPendingFrame(uint32_t context) {
    const bool recorded = RecordPending(context);
    // The work this call issued is submitted already and cannot be taken back. In Software VDP1 mode Submitted keeps
    // no fence and commits nothing.
    Submitted(context, GpuFence::None);
    return recorded;
}

GLuint GlVDPRenderer::CompositeBuffer() const {
    return m_backend ? m_backend->CompositeBuffer() : 0;
}

void GlVDPRenderer::SetInfoLog(std::function<void(const std::string &)> log) {
    m_infoLog = std::move(log);
    if (m_backend) {
        m_backend->SetInfoLog(m_infoLog);
    }
}

// -----------------------------------------------------------------------------
// GpuVdpRendererCore hooks: VDP2

bool GlVDPRenderer::Vdp2Attached() const {
    return m_backend != nullptr;
}

bool GlVDPRenderer::Vdp2CreateBackend(uint32_t contexts, uint32_t scale, uint32_t fallbackScale) {
    assert(m_attachGl != nullptr);
    assert(scale == 1); // AttachContext caps it
    // One arena serves every context: Record orphans it each frame, and GL orders the frames' work.
    (void)contexts;
    (void)scale;
    (void)fallbackScale;
    auto backend = std::make_unique<Vdp2GlBackend>(*m_attachGl, LogSink());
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
    if (n == m_backend->Scale()) {
        return true;
    }
    // The back half stays as it is (Ok, 1x): the core keeps 1x
    Log("VDP2 internal resolution " + std::to_string(n) + "x is not available on OpenGL yet; staying at 1x");
    return false;
}

// No N x sprite images (1x only): nothing to release, nothing shown.
void GlVDPRenderer::Vdp2ReleaseSpriteSurfaceNx() {}

bool GlVDPRenderer::Vdp2ShowSpriteSurfaceNx(bool show) {
    return !show; // only "none" (Software VDP1 mode asks for it), which changes nothing
}

bool GlVDPRenderer::Vdp2ShowsNxSprites() const {
    return false;
}

// -----------------------------------------------------------------------------
// GpuVdpRendererCore hooks: VDP1 (in software: only Vdp1CreateBackend, Vdp1DestroyBackend and Vdp1NxScale are reached,
// the others only in Gpu VDP1 mode, which never starts)

GpuVdpRendererCore::BackendCreateResult GlVDPRenderer::Vdp1CreateBackend(uint32_t contexts) {
    (void)contexts;
    return BackendCreateResult::Failed;
}

bool GlVDPRenderer::Vdp1BeginContext(uint32_t context) {
    (void)context;
    assert(false && "no Gpu VDP1 mode on OpenGL");
    return false;
}

bool GlVDPRenderer::Vdp1RecordOps(const vdp1::Vdp1OpList &ops, uint32_t context) {
    (void)ops;
    (void)context;
    assert(false && "no Gpu VDP1 mode on OpenGL");
    return false;
}

bool GlVDPRenderer::Vdp1RecordFbramUpload(std::span<const uint8_t> fbram, uint32_t sliceMask, uint32_t context) {
    (void)fbram;
    (void)sliceMask;
    (void)context;
    assert(false && "no Gpu VDP1 mode on OpenGL");
    return false;
}

bool GlVDPRenderer::Vdp1RecordReadback(uint32_t context, uint32_t sliceMask) {
    (void)context;
    (void)sliceMask;
    assert(false && "no Gpu VDP1 mode on OpenGL");
    return false;
}

const uint8_t *GlVDPRenderer::Vdp1ReadbackData(uint32_t context, uint32_t slice) const {
    (void)context;
    (void)slice;
    return nullptr;
}

bool GlVDPRenderer::Vdp1NxWorkPending() const {
    return false;
}

bool GlVDPRenderer::Vdp1RecordNxWork(uint32_t context) {
    (void)context;
    assert(false && "no Gpu VDP1 mode on OpenGL");
    return false;
}

uint32_t GlVDPRenderer::Vdp1NxScale() const {
    return 0;
}

bool GlVDPRenderer::Vdp1SetNxScale(uint32_t scale) {
    return scale == 0;
}

std::string GlVDPRenderer::Vdp1NxFailureName() const {
    return "no VDP1 back half on OpenGL";
}

uint64_t GlVDPRenderer::Vdp1NxMemoryBytes() const {
    return 0;
}

bool GlVDPRenderer::Vdp1EnableTimestamps() {
    return false;
}

double GlVDPRenderer::Vdp1TakeGpuSeconds() {
    return 0.0;
}

void GlVDPRenderer::Vdp1DestroyBackend() {}

// -----------------------------------------------------------------------------
// GpuVdpRendererCore hooks: both halves

GpuVdpRendererCore::NxRecordStats GlVDPRenderer::CollectNxRecordStats(bool frameRecorded) const {
    (void)frameRecorded;
    return {};
}

void GlVDPRenderer::BackendsFrameDropped(bool vdp2FrameRecorded) {
    (void)vdp2FrameRecorded;
    // Only RecordedFrameDropped calls it, which an API that executes work when it is issued never calls
    assert(false && "RecordedFrameDropped is never called on OpenGL");
}

// Only Gpu VDP1 mode makes sync submits and keeps fences.
SyncSubmitOutcome GlVDPRenderer::SubmitSync(const std::function<bool()> &record) {
    (void)record;
    return {SyncSubmitResult::NotIssued};
}

bool GlVDPRenderer::FenceSignaled(GpuFence fence) {
    (void)fence;
    return true;
}

bool GlVDPRenderer::WaitFence(GpuFence fence) {
    (void)fence;
    return true;
}

void GlVDPRenderer::BackendLogChanged() {
    if (m_backend) {
        m_backend->SetLog(LogSink());
    }
}

// No pass timestamps on OpenGL yet: the probe is never fired.
void GlVDPRenderer::ReportPassProfile() {}

} // namespace brimir::gpu::gl
