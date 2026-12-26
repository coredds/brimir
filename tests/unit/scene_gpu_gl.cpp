// SceneGpu on a headless GL 4.3 context (scene_gpu.hpp GlSceneGpu).

#include "scene_gpu.hpp"

#include "gl_test_context.hpp"
#include "vdp2_scene.hpp"

#include <gpu/gl/gl_vdp_renderer.hpp>
#include <gpu/gl/headless_gl_context.hpp>
#include <gpu/vdp1/vdp1_hw_params.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

namespace brimir::test {

namespace {

// Waits for `fence` without a bound the GL sets (as the Vulkan harness waits for its fences), but fails rather than
// hang the test run: 600 s, then an error line (the scene's comparison then fails).
void WaitGlFence(const gpu::gl::GlFunctions &gl, GLsync fence) {
    constexpr GLuint64 kStep = 1'000'000'000; // 1 s
    for (uint32_t seconds = 0; seconds < 600; ++seconds) {
        const GLenum result = gl.glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, kStep);
        if (result == GL_ALREADY_SIGNALED || result == GL_CONDITION_SATISFIED) {
            return;
        }
        if (result != GL_TIMEOUT_EXPIRED) {
            break;
        }
    }
    std::fprintf(stderr, "scene_gpu_gl: a fence did not signal within 600 s (or the wait failed)\n");
}

// The first `bytes` bytes of `buffer` once the work issued before has written it: mapped for reading (the map waits).
// Empty for buffer 0 or a failed map.
std::vector<uint8_t> ReadGlBytes(const gpu::gl::GlFunctions &gl, GLuint buffer, size_t bytes) {
    std::vector<uint8_t> out;
    if (buffer == 0) {
        return out;
    }
    // Storage writes of the passes; the map reads them
    gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    gl.glBindBuffer(GL_COPY_READ_BUFFER, buffer);
    const void *mapped =
        gl.glMapBufferRange(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(bytes), GL_MAP_READ_BIT);
    if (mapped != nullptr) {
        out.resize(bytes);
        std::memcpy(out.data(), mapped, bytes);
        gl.glUnmapBuffer(GL_COPY_READ_BUFFER);
    }
    gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
    return out;
}

} // namespace

GlSceneGpu::GlSceneGpu(std::unique_ptr<gpu::gl::HeadlessGlContext> context)
    : m_context(std::move(context)) {
    const char *pipelined = std::getenv("BRIMIR_SCENE_PIPELINED");
    m_pipelined = pipelined != nullptr && std::strcmp(pipelined, "1") == 0;
}

// A scene that SKIPs or throws ends here without CloseAndCheck: the context goes without the debug output check.
GlSceneGpu::~GlSceneGpu() = default;

bool GlSceneGpu::IsCpuDevice() const {
    const auto *renderer = reinterpret_cast<const char *>(m_context->Gl().glGetString(GL_RENDERER));
    return renderer != nullptr && std::strstr(renderer, "llvmpipe") != nullptr;
}

const gpu::gl::GlFunctions &GlSceneGpu::Gl() const {
    return m_context->Gl();
}

std::unique_ptr<gpu::GpuVdpRendererCore> GlSceneGpu::CreateRenderer(
    ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &debug,
    const ymir::vdp::config::VDP2AccessPatternsConfig &access) {
    return std::make_unique<gpu::gl::GlVDPRenderer>(state, debug, access);
}

gpu::gl::GlVDPRenderer &GlSceneGpu::Renderer(gpu::GpuVdpRendererCore &renderer) {
    return static_cast<gpu::gl::GlVDPRenderer &>(renderer);
}

void GlSceneGpu::CountNxOffsetFills(gpu::gl::GlVDPRenderer &renderer) {
    // The back half's stats start again with each record call that begins a context
    if (renderer.Vdp1Backend() != nullptr) {
        m_nxOffsetFills += renderer.Vdp1Backend()->StatsForTest().nxOffsetFills;
    }
}

bool GlSceneGpu::Attach(gpu::GpuVdpRendererCore &renderer, const RenderBothOptions &options, std::string &error) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    // The sync submits, installed first (an attach over an attached renderer syncs the old back half): allowed unless
    // the counter refuses them. Counted as InstallSyncSubmit counts Vulkan's: a Completed submit as a submit; a refusal
    // (the gate) and an IssuedIncomplete one as refused; a NotIssued one whose `record` recorded nothing not at all.
    SyncSubmitCounter *counter = options.syncCounter;
    auto refusedByGate = std::make_shared<bool>(false);
    gl.SetSyncSubmitGate([counter, refusedByGate] {
        *refusedByGate = counter != nullptr && !counter->allowed;
        return !*refusedByGate;
    });
    gl.SetSyncSubmitObserverForTest([this, &gl, counter, refusedByGate](const gpu::SyncSubmitOutcome &outcome) {
        const bool refused = std::exchange(*refusedByGate, false);
        if (outcome.result != gpu::SyncSubmitResult::NotIssued) {
            CountNxOffsetFills(gl); // the work the sync submit recorded
        }
        if (counter == nullptr) {
            return;
        }
        switch (outcome.result) {
        case gpu::SyncSubmitResult::Completed: ++counter->submits; break;
        case gpu::SyncSubmitResult::IssuedIncomplete: ++counter->refused; break;
        case gpu::SyncSubmitResult::NotIssued: counter->refused += refused ? 1 : 0; break;
        }
    });
    // One arena, grown to the largest frame so far, serves every frame context: no upload block size to set
    // (options.uploadBlockSize), and any context number will do.
    m_frameContexts = options.frameContexts;
    m_nxOffsetFills = 0;
    std::string reason;
    if (!gl.AttachContext(m_context->Gl(), options.frameContexts, reason)) {
        error = "AttachContext failed: " + reason;
        return false;
    }
    return true;
}

bool GlSceneGpu::RecordAndSubmit(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                                 std::string &error) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    const bool vdp1Pending = gl.HasPendingVdp1Work(); // the record call begins a context (its stats start again)
    if (m_pipelined && vdp1Pending) {
        ++m_vdp1Records;
        const auto running = [&](uint32_t c) {
            const GLsync fence = gl.FenceForTest(c);
            return fence != nullptr && m_context->Gl().glClientWaitSync(fence, 0, 0) == GL_TIMEOUT_EXPIRED;
        };
        // Counted only when the core will not wait (CompleteContext) for the context's own last work, still running,
        // before it issues the record: then earlier VDP1 work still running (a fence of another frame context or the
        // sync context not signaled to a poll) is still running when the copies are issued
        if (!running(context)) {
            for (uint32_t c = 0; c <= m_frameContexts; ++c) {
                if (c != context && running(c)) {
                    ++m_vdp1RecordsInFlight;
                    break;
                }
            }
        }
    }
    // The frame (with the VDP1 work around it), or the VDP1 work alone (no VDP2 frame ended: the ops-only submit)
    const bool recorded = gl.HasPendingFrame() ? gl.RecordPendingFrame(context) : gl.RecordPendingVdp1Work(context);
    if (!recorded) {
        error = "frame " + std::to_string(frame) + ": recording or submission failed";
        return false;
    }
    if (vdp1Pending) {
        CountNxOffsetFills(gl);
    }
    if (!m_pipelined) {
        m_context->Gl().glFinish(); // as the Vulkan harness waits for each submit
    }
    return true;
}

bool GlSceneGpu::SubmitUnwaited(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                                std::string &error) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    if (m_unwaitedRenderer != &gl) {
        m_unwaitedPending.clear();
        m_unwaitedRenderer = &gl;
    }
    // The context's previous submit first, as a frontend waits before it reuses a context
    WaitUnwaited(context);
    // GL issues the work as it records it, and the record call reports it with the renderer's fence (Submitted):
    // nothing to submit and nothing to wait for here. GL never drops it.
    const bool vdp1Pending = gl.HasPendingVdp1Work();
    const bool recorded = gl.HasPendingFrame() ? gl.RecordPendingFrame(context) : gl.RecordPendingVdp1Work(context);
    if (!recorded && !gl.RecordedVdp1Work()) {
        error = "frame " + std::to_string(frame) + ": recording failed";
        return false;
    }
    if (vdp1Pending) {
        CountNxOffsetFills(gl);
    }
    if (m_unwaitedPending.size() <= context) {
        m_unwaitedPending.resize(context + 1, false);
    }
    m_unwaitedPending[context] = true;
    return true;
}

void GlSceneGpu::WaitUnwaited(std::optional<uint32_t> context) {
    for (uint32_t i = 0; i < m_unwaitedPending.size(); ++i) {
        if (!m_unwaitedPending[i] || (context && *context != i)) {
            continue;
        }
        // The context's last VDP1 fence: the renderer's, made by its last record call that began VDP1 work in the
        // context (none: no such call since the renderer deleted its fences, so no readback of it is outstanding). A
        // submit that recorded only a VDP2 frame made no fence and is not covered by this wait.
        if (const GLsync fence = m_unwaitedRenderer->FenceForTest(i); fence != nullptr) {
            WaitGlFence(m_context->Gl(), fence);
        }
        m_unwaitedPending[i] = false;
    }
}

void GlSceneGpu::Abandon(gpu::GpuVdpRendererCore &renderer) {
    // The back half's objects are left to the context (CloseAndCheck destroys it with them), and so is the work
    // issued: the renderer forgot its fences, and the GL completes that work before anything issued later
    Renderer(renderer).AbandonContext();
    m_unwaitedPending.clear();
}

uint32_t GlSceneGpu::BackHalfScale(gpu::GpuVdpRendererCore &renderer) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    return gl.Backend() != nullptr ? gl.Backend()->Scale() : 0;
}

std::vector<uint32_t> GlSceneGpu::ReadComposite(gpu::GpuVdpRendererCore &renderer, uint32_t words) {
    return ReadGlComposite(m_context->Gl(), Renderer(renderer).CompositeBuffer(), words);
}

std::vector<uint8_t> GlSceneGpu::ReadFbram(gpu::GpuVdpRendererCore &renderer) {
    // The GPU FBRAM is the VDP2 back half's sprite framebuffer (the VDP1 back half draws into it)
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    if (gl.Backend() == nullptr) {
        return {};
    }
    return ReadGlBytes(m_context->Gl(), gl.Backend()->SpriteFBBuffer(), gpu::vdp1::kFbramBufferSize);
}

std::vector<uint8_t> GlSceneGpu::ReadNxSurface(gpu::GpuVdpRendererCore &renderer, uint32_t scale) {
    // Only the surface of that scale is mapped (a larger range than the buffer would be a GL error)
    const gpu::gl::Vdp1GlBackend *vdp1 = Renderer(renderer).Vdp1Backend();
    if (vdp1 == nullptr || scale < 2 || vdp1->NxScale() != scale) {
        return {};
    }
    return ReadGlBytes(m_context->Gl(), vdp1->NxSurfaceBuffer(), gpu::vdp1::Vdp1NxFbramBufferSize(scale));
}

std::vector<uint8_t> GlSceneGpu::ReadNxCover(gpu::GpuVdpRendererCore &renderer, uint32_t scale, uint32_t fb) {
    const gpu::gl::Vdp1GlBackend *vdp1 = Renderer(renderer).Vdp1Backend();
    if (vdp1 == nullptr || !vdp1->CrackFill() || vdp1->NxScale() != scale) {
        return {};
    }
    return ReadGlBytes(m_context->Gl(), vdp1->CoverBuffer(fb), gpu::vdp1::Vdp1NxCoverBufferSize(scale));
}

SceneNxStats GlSceneGpu::NxStats(gpu::GpuVdpRendererCore &renderer) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    SceneNxStats stats;
    if (gl.Backend() != nullptr) {
        stats.vdp2NxComposes = gl.Backend()->LastRecordStatsForTest().nxComposes;
    }
    if (const gpu::gl::Vdp1GlBackend *vdp1 = gl.Vdp1Backend(); vdp1 != nullptr) {
        const gpu::gl::Vdp1GlBackend::RecordStats &s = vdp1->StatsForTest();
        stats.vdp1NxScale = vdp1->NxScale();
        stats.vdp1NxMemoryBytes = vdp1->NxMemoryBytes();
        stats.vdp1NxSurface = vdp1->NxSurfaceBuffer() != 0;
        stats.vdp1Batches = s.batches;
        stats.vdp1NxPasses = s.nxSubBatches + s.nxErases + s.nxFbWriteRuns + s.nxRebuilds;
        stats.vdp1NxSubBatches = s.nxSubBatches;
        stats.vdp1NxMaxSubBatchesPerBatch = s.nxMaxSubBatchesPerBatch;
        stats.vdp1NxOffsetFills = m_nxOffsetFills;
        stats.vdp1CrackFills = s.crackFills;
        stats.pathTotals = vdp1->NxPathTotalsForTest();
    }
    return stats;
}

void GlSceneGpu::SetCoverId(gpu::GpuVdpRendererCore &renderer, uint32_t next) {
    Renderer(renderer).SetVdp1CoverIdForTest(next);
}

void GlSceneGpu::SetNxFaults(gpu::GpuVdpRendererCore &renderer, uint64_t vdp1NxBytes, bool failVdp2SpriteNx) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    gl.SetVdp1NxAllocationLimitForTest(vdp1NxBytes);
    if (gl.Backend() != nullptr) {
        gl.Backend()->FailSpriteNxAllocationForTest(failVdp2SpriteNx);
    }
}

bool GlSceneGpu::Reattach(gpu::GpuVdpRendererCore &renderer, std::string &error,
                          const std::function<void()> &detached) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    WaitUnwaited(std::nullopt); // as a frontend waits for its own submits before a detach
    m_unwaitedPending.clear();
    gl.DetachContext(false);
    if (detached) {
        detached();
    }
    std::string reason;
    if (!gl.AttachContext(m_context->Gl(), m_frameContexts, reason)) {
        error = "AttachContext failed: " + reason;
        return false;
    }
    return true;
}

void GlSceneGpu::Detach(gpu::GpuVdpRendererCore &renderer, SceneDetach how) {
    // The back half's objects go now, on the current context (at the end of a run the renderer is destroyed next).
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    if (gl.Attached()) {
        gl.DetachContext(how == SceneDetach::Discard);
    }
    m_unwaitedPending.clear();
    m_unwaitedRenderer = nullptr;
}

void GlSceneGpu::CloseAndCheck() {
    m_unwaitedPending.clear();
    m_unwaitedRenderer = nullptr;
    if (m_context) {
        CloseAndCheckGlErrors(m_context);
    }
}

} // namespace brimir::test
