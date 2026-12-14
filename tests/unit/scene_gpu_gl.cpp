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
    // (options.uploadBlockSize), and any context number will do.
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
    // VDP1 stays in software (AttachContext): there is never VDP1 work alone to submit.
    if (!gl.HasPendingFrame() || !gl.RecordPendingFrame(context)) {
        error = "frame " + std::to_string(frame) + ": recording or submission failed";
        return false;
    }
    m_context->Gl().glFinish(); // as the Vulkan harness waits for each submit
    return true;
}

uint32_t GlSceneGpu::BackHalfScale(gpu::GpuVdpRendererCore &renderer) {
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    return gl.Backend() != nullptr ? gl.Backend()->Scale() : 0;
}

std::vector<uint32_t> GlSceneGpu::ReadComposite(gpu::GpuVdpRendererCore &renderer, uint32_t words) {
    const gpu::gl::GlFunctions &gl = m_context->Gl();
    const GLuint buffer = Renderer(renderer).CompositeBuffer();
    std::vector<uint32_t> out;
    if (buffer == 0 || words == 0) {
        return out;
    }
    gl.glFinish();
    // The compose shader wrote the buffer; the map reads it.
    gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    gl.glBindBuffer(GL_COPY_READ_BUFFER, buffer);
    const void *mapped =
        gl.glMapBufferRange(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(words) * 4, GL_MAP_READ_BIT);
    if (mapped != nullptr) {
        out.resize(words);
        std::memcpy(out.data(), mapped, size_t{words} * 4);
        gl.glUnmapBuffer(GL_COPY_READ_BUFFER);
    }
    gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
    return out;
}

void GlSceneGpu::Detach(gpu::GpuVdpRendererCore &renderer) {
    // The back half's objects go now, on the current context (the renderer is destroyed next).
    gpu::gl::GlVDPRenderer &gl = Renderer(renderer);
    if (gl.Attached()) {
        gl.DetachContext(false);
    }
}

void GlSceneGpu::CloseAndCheck() {
    if (m_context) {
        CloseAndCheckGlErrors(m_context);
    }
}

} // namespace brimir::test
