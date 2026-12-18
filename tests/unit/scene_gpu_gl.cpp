// SceneGpu on a headless GL 4.3 context (scene_gpu.hpp GlSceneGpu).

#include "scene_gpu.hpp"

#include "gl_test_context.hpp"
#include "vdp2_scene.hpp"

#include <gpu/gl/gl_vdp_renderer.hpp>
#include <gpu/gl/headless_gl_context.hpp>

#include <cstring>
#include <memory>
#include <string>

namespace brimir::test {

GlSceneGpu::GlSceneGpu(std::unique_ptr<gpu::gl::HeadlessGlContext> context)
    : m_context(std::move(context)) {}

// A scene that SKIPs or throws ends here without CloseAndCheck: the context goes without the debug output check.
GlSceneGpu::~GlSceneGpu() = default;

bool GlSceneGpu::IsCpuDevice() const {
    const auto *renderer = reinterpret_cast<const char *>(m_context->Gl().glGetString(GL_RENDERER));
    return renderer != nullptr && std::strstr(renderer, "llvmpipe") != nullptr;
}

std::unique_ptr<gpu::GpuVdpRendererCore> GlSceneGpu::CreateRenderer(
    ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &debug,
    const ymir::vdp::config::VDP2AccessPatternsConfig &access) {
    return std::make_unique<gpu::gl::GlVDPRenderer>(state, debug, access);
}

gpu::gl::GlVDPRenderer &GlSceneGpu::Renderer(gpu::GpuVdpRendererCore &renderer) {
    return static_cast<gpu::gl::GlVDPRenderer &>(renderer);
}

bool GlSceneGpu::Attach(gpu::GpuVdpRendererCore &renderer, const RenderBothOptions &options, std::string &error) {
    // One arena, grown to the largest frame so far, serves every frame context: no upload block size to set
    // (options.uploadBlockSize), and any context number will do. VDP1 stays in software (the scenes SKIP VDP1 on the
    // GPU under GL until Task 7 of plan 3a): no sync submit to count (options.syncCounter).
    std::string reason;
    if (!Renderer(renderer).AttachContext(m_context->Gl(), options.frameContexts, reason)) {
        error = "AttachContext failed: " + reason;
        return false;
    }
    return true;
}

bool GlSceneGpu::RecordAndSubmit(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                                 std::string &error) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    // VDP1 stays in software (Attach): there is never VDP1 work alone to submit.
    if (!gl.HasPendingFrame() || !gl.RecordPendingFrame(context)) {
        error = "frame " + std::to_string(frame) + ": recording or submission failed";
        return false;
    }
    m_context->Gl().glFinish(); // as the Vulkan harness waits for each submit
    return true;
}

bool GlSceneGpu::SubmitUnwaited(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                                std::string &error) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    // GL issues the frame as it records it, and RecordPendingFrame reports it (Submitted): nothing to wait for here.
    // VDP1 stays in software (Attach) until the scenes run it on the GPU under GL (Task 7 of plan 3a): there is never
    // VDP1 work alone to submit.
    if (!gl.HasPendingFrame() || !gl.RecordPendingFrame(context)) {
        error = "frame " + std::to_string(frame) + ": recording failed";
        return false;
    }
    return true;
}

void GlSceneGpu::WaitUnwaited(std::optional<uint32_t> context) {
    // GL completes its work in order: everything issued so far
    (void)context;
    m_context->Gl().glFinish();
}

void GlSceneGpu::Abandon(gpu::GpuVdpRendererCore &renderer) {
    // The back half's objects are left to the context (CloseAndCheck destroys it with them)
    Renderer(renderer).AbandonContext();
}

uint32_t GlSceneGpu::BackHalfScale(gpu::GpuVdpRendererCore &renderer) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    return gl.Backend() != nullptr ? gl.Backend()->Scale() : 0;
}

std::vector<uint32_t> GlSceneGpu::ReadComposite(gpu::GpuVdpRendererCore &renderer, uint32_t words) {
    return ReadGlComposite(m_context->Gl(), Renderer(renderer).CompositeBuffer(), words);
}

std::vector<uint8_t> GlSceneGpu::ReadFbram(gpu::GpuVdpRendererCore &renderer) {
    // VDP1 stays in software (Attach): no GPU FBRAM to read.
    (void)renderer;
    return {};
}

void GlSceneGpu::Detach(gpu::GpuVdpRendererCore &renderer, SceneDetach how) {
    // The back half's objects go now, on the current context (at the end of a run the renderer is destroyed next).
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    if (gl.Attached()) {
        gl.DetachContext(how == SceneDetach::Discard);
    }
}

void GlSceneGpu::CloseAndCheck() {
    if (m_context) {
        CloseAndCheckGlErrors(m_context);
    }
}

} // namespace brimir::test
