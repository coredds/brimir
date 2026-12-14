#include "gl_frame_output.hpp"

#include "gl_context_probe.hpp"
#include "gl_state.hpp"

#include "gpu/shaders/generated_gl/cs_frame_output.glsl.h"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace brimir::gpu::gl {

namespace {

constexpr uint32_t kSourceBinding = 0;  // t0 gSource
constexpr uint32_t kOutputBinding = 16; // u0 gOutput

// glGetError flags to take at most (a lost context may keep answering one).
constexpr int kMaxErrorFlags = 16;

} // namespace

bool GlFrameOutput::TakeOutOfMemory() {
    bool outOfMemory = false;
    std::string others;
    for (int i = 0; i < kMaxErrorFlags; ++i) {
        const GLenum error = m_gl.glGetError();
        if (error == GL_NO_ERROR) {
            break;
        }
        if (error == GL_OUT_OF_MEMORY) {
            outOfMemory = true;
        } else {
            char hex[16];
            std::snprintf(hex, sizeof(hex), "0x%04X", static_cast<unsigned>(error));
            others += (others.empty() ? "" : " ") + std::string(hex);
        }
    }
    if (!others.empty() && !m_otherErrorsLogged) {
        m_otherErrorsLogged = true;
        Log("OpenGL frame output: GL error flags other than GL_OUT_OF_MEMORY taken (" + others +
            "); not logged again");
    }
    return outOfMemory;
}

void GlFrameOutput::Log(const std::string &text) const {
    if (m_log) {
        m_log(text);
    } else {
        std::fprintf(stderr, "[opengl] %s\n", text.c_str());
    }
}

GlFrameOutput::GlFrameOutput(const GlFunctions &gl, bool compute) : m_gl(gl), m_context(GlCurrentContextHandle()) {
    if (compute) {
        m_program = GlProgram::Create(m_gl, shaders::kCsFrameOutputGl, m_error);
    }
}

GlFrameOutput::~GlFrameOutput() {
    if (!m_program && m_texture == 0 && m_source == 0) {
        return;
    }
    const void *current = GlCurrentContextHandle();
    if (current != nullptr && current == m_context) {
        Destroy();
        return;
    }
    // Deleting needs their own context: left to its destruction, which frees them.
    Abandon();
}

void GlFrameOutput::Destroy() {
    m_program.reset();
    m_gl.glDeleteTextures(1, &m_texture); // names 0 are ignored
    m_gl.glDeleteBuffers(1, &m_source);
    m_texture = 0;
    m_source = 0;
    m_size = {};
}

void GlFrameOutput::Abandon() {
    if (m_program) {
        m_program->Abandon();
        m_program.reset();
    }
    m_texture = 0;
    m_source = 0;
    m_size = {};
    m_abandoned = true;
    m_error = "abandoned (its GL context was lost)";
}

bool GlFrameOutput::Fit(OutputSize size) {
    if (m_texture != 0 && m_size == size) {
        return true;
    }
    // A new texture for a new size (the old one may still be read by queued work; the GL keeps it until that is done).
    // glTexImage2D, not glTexStorage2D (GL 4.2): Upload runs on a GL 3.3 context. With no pixel unpack buffer, the
    // null data allocates without reading anything.
    m_gl.glDeleteTextures(1, &m_texture);
    m_texture = 0;
    m_size = {};
    GLuint texture = 0;
    m_gl.glGenTextures(1, &texture);
    if (texture == 0) {
        return false;
    }
    SetClientUnpack(m_gl);
    // One level; integer textures read with texelFetch are complete only with NEAREST filters. On unit 0, which the
    // neutral state clears (a frontend's active unit may be past the ones it covers).
    m_gl.glActiveTexture(GL_TEXTURE0);
    m_gl.glBindTexture(GL_TEXTURE_2D, texture);
    m_gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_R32UI, static_cast<GLsizei>(size.width), static_cast<GLsizei>(size.height),
                      0, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
    m_gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    m_gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    m_gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    // The GL reports a failed allocation as an error flag (the caller took the frontend's before its frame work).
    if (TakeOutOfMemory()) {
        m_gl.glDeleteTextures(1, &texture);
        return false;
    }
    m_texture = texture;
    m_size = size;
    return true;
}

bool GlFrameOutput::Run(GLuint sourceBuffer, uint32_t w, uint32_t h, const OutputSettings &settings) {
    if (!m_program || sourceBuffer == 0 || w == 0 || h == 0 || w > kMaxSourceWidth || h > kMaxSourceHeight ||
        settings.scale > 1) {
        return false;
    }
    const OutputSize size = ComputeOutputSize(w, h, settings);
    if (!Fit(size)) {
        return false;
    }
    m_program->Use();
    m_program->BindStorageBuffer(kSourceBinding, sourceBuffer, 0, 0);
    m_program->BindImage(kOutputBinding, m_texture, 0, GL_FALSE, GL_WRITE_ONLY, GL_R32UI);
    const FrameOutputParams params = MakeFrameOutputParams(w, h, settings);
    m_program->SetPush(&params, sizeof(params));
    const uint32_t groupW = shaders::kCsFrameOutputGl.localSize[0];
    const uint32_t groupH = shaders::kCsFrameOutputGl.localSize[1];
    m_gl.glDispatchCompute((size.width + groupW - 1) / groupW, (size.height + groupH - 1) / groupH, 1);
    // The blit's texelFetch, and the crosshairs' (and a test's) texture updates
    m_gl.glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    return true;
}

bool GlFrameOutput::RunRaw(const uint32_t *xbgr, uint32_t w, uint32_t h, const OutputSettings &settings) {
    if (xbgr == nullptr || !m_program || w == 0 || h == 0 || w > kMaxSourceWidth || h > kMaxSourceHeight ||
        settings.scale > 1) {
        return false;
    }
    if (m_source == 0) {
        m_gl.glGenBuffers(1, &m_source);
        if (m_source == 0) {
            return false;
        }
    }
    // Re-specified with each frame (orphaning: the previous frame's dispatch keeps its data, no wait); the GL orders
    // the upload before the pass reads it. GL_COPY_WRITE_BUFFER: no binding a pass uses.
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_source);
    m_gl.glBufferData(GL_COPY_WRITE_BUFFER, static_cast<GLsizeiptr>(size_t{w} * h * sizeof(uint32_t)), xbgr,
                      GL_STREAM_DRAW);
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    if (TakeOutOfMemory()) {
        return false;
    }
    return Run(m_source, w, h, settings);
}

bool GlFrameOutput::Upload(const uint32_t *xbgr, uint32_t w, uint32_t h) {
    if (xbgr == nullptr || m_abandoned || w == 0 || h == 0 || w > kMaxSourceWidth || h > kMaxSourceWidth ||
        size_t{w} * h > size_t{kMaxSourceWidth} * kMaxSourceHeight) {
        return false;
    }
    if (!Fit({w, h})) {
        return false;
    }
    SetClientUnpack(m_gl);
    m_gl.glActiveTexture(GL_TEXTURE0);
    m_gl.glBindTexture(GL_TEXTURE_2D, m_texture);
    m_gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h), GL_RED_INTEGER,
                         GL_UNSIGNED_INT, xbgr);
    return true;
}

void DrawCrosshairs(const GlFunctions &gl, GLuint texture, std::span<const OverlayRect> rects, uint32_t w, uint32_t h) {
    if (texture == 0 || rects.empty()) {
        return;
    }
    std::vector<uint32_t> colour;
    bool bound = false;
    for (const OverlayRect &rect : rects) {
        const uint64_t x1 = std::min<uint64_t>(uint64_t{rect.x} + rect.w, w);
        const uint64_t y1 = std::min<uint64_t>(uint64_t{rect.y} + rect.h, h);
        if (rect.x >= x1 || rect.y >= y1) {
            continue;
        }
        const auto rw = static_cast<uint32_t>(x1 - rect.x);
        const auto rh = static_cast<uint32_t>(y1 - rect.y);
        // 0x00RRGGBB to the frame's XBGR, opaque (as the frame output writes)
        const uint32_t rgb = rect.color;
        const uint32_t word = 0xFF000000u | ((rgb & 0xFFu) << 16) | (rgb & 0xFF00u) | ((rgb >> 16) & 0xFFu);
        colour.assign(size_t{rw} * rh, word);
        if (!bound) {
            SetClientUnpack(gl);
            gl.glActiveTexture(GL_TEXTURE0);
            gl.glBindTexture(GL_TEXTURE_2D, texture);
            bound = true;
        }
        // In order (outline first): the GL applies texture updates in the order they are issued.
        gl.glTexSubImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(rect.x), static_cast<GLint>(rect.y),
                           static_cast<GLsizei>(rw), static_cast<GLsizei>(rh), GL_RED_INTEGER, GL_UNSIGNED_INT,
                           colour.data());
    }
}

} // namespace brimir::gpu::gl
