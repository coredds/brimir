#include "vdp1_gl_backend.hpp"

#include "gl_context_probe.hpp"

#include "gpu/shaders/generated_gl/vdp1_batch_range.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_bucket.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_bucket_sums.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_erase.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write_clear.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write_mark.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_scatter.glsl.h"
#include "gpu/vdp1/vdp1_bindings.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <string>

namespace brimir::gpu::gl {

using namespace vdp1;

namespace {

struct BufferDesc {
    const char *name;
    GLsizeiptr size;
};

// In Buffer order: the sizes Vdp1VulkanBackend::Init allocates.
constexpr std::array<BufferDesc, Vdp1GlBackend::kBufferCount> kBuffers{{
    {"commands", kCommandBufferSize},
    {"spans", kSpanBufferSize},
    {"VDP1 VRAM", kVRAMBufferSize},
    {"CPU write records", kFbWriteBufferSize},
    {"fragments", kFragmentBufferSize},
    {"unit counts", kUnitCountsBufferSize},
    {"bucket", kBucketBufferSize},
    {"scan sums", kScanSumsBufferSize},
    {"unit offsets", kUnitOffsetsBufferSize},
    {"batch state", kBatchStateBufferSize},
    {"CPU write winners", kFbWinnersBufferSize},
}};

constexpr GLsizeiptr LargestBuffer() {
    GLsizeiptr largest = kFbramBufferSize;
    for (const BufferDesc &buffer : kBuffers) {
        largest = std::max(largest, buffer.size);
    }
    return largest;
}
static_assert(LargestBuffer() == Vdp1GlBackend::kRequiredStorageBlockSize,
              "the block size VDP1 needs is its largest buffer's, bound whole");

// glGetError flags to take at most (a lost context may keep answering one).
constexpr int kMaxErrorFlags = 16;

} // namespace

std::string Vdp1GlBackend::CheckLimits(const GlFunctions &gl) {
    // A 64-bit state: glGetIntegerv would clamp it to the largest GLint.
    GLint64 blockSize = 0;
    gl.glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &blockSize);
    if (blockSize >= kRequiredStorageBlockSize) {
        return {};
    }
    return "VDP1 on the GPU needs GL_MAX_SHADER_STORAGE_BLOCK_SIZE of " + std::to_string(kRequiredStorageBlockSize) +
           " bytes; this context has " + std::to_string(blockSize) + ": VDP1 stays in software";
}

Vdp1GlBackend::Vdp1GlBackend(const GlFunctions &gl, uint32_t contexts, GLuint fbram,
                             std::function<void(const std::string &)> log)
    : m_gl(gl), m_log(std::move(log)), m_contexts(contexts), m_fbram(fbram), m_context(GlCurrentContextHandle()) {
    m_error = Init();
    if (!m_error.empty()) {
        Log("OpenGL VDP1 back half: " + m_error);
        Destroy();
    }
}

Vdp1GlBackend::~Vdp1GlBackend() {
    if (!HoldsObjects()) {
        return;
    }
    const void *current = GlCurrentContextHandle();
    if (current != nullptr && current == m_context) {
        Destroy();
        return;
    }
    // Deleting needs their own context (unload after a context loss, a renderer destroyed at deinit, or a re-attach on
    // a new context without abandoning the old one first, where the names are the new context's objects): left to its
    // destruction, which frees them. The handle check cannot tell a new context that has the lost one's handle value:
    // after a context loss, abandoning first (GlVDPRenderer::AbandonContext) is required.
    Log(current == nullptr ? "OpenGL VDP1 back half destroyed without a current GL context; its objects are left to "
                             "the context's destruction"
                           : "OpenGL VDP1 back half destroyed while another GL context is current; its objects are "
                             "left to their own context's destruction");
    Abandon();
}

double Vdp1GlBackend::CompileSeconds() const {
    double seconds = 0.0;
    for (const auto &program : m_programs) {
        seconds += program ? program->CompileSeconds() : 0.0;
    }
    return seconds;
}

bool Vdp1GlBackend::TakeErrors(std::string *flags) const {
    bool outOfMemory = false;
    for (int i = 0; i < kMaxErrorFlags; ++i) {
        const GLenum error = m_gl.glGetError();
        if (error == GL_NO_ERROR) {
            break;
        }
        outOfMemory = outOfMemory || error == GL_OUT_OF_MEMORY;
        if (flags != nullptr) {
            char hex[16];
            std::snprintf(hex, sizeof(hex), "0x%04X", static_cast<unsigned>(error));
            *flags += (flags->empty() ? "" : " ") + std::string(hex);
        }
    }
    return outOfMemory;
}

std::string Vdp1GlBackend::Init() {
    if (m_contexts == 0) {
        return "no contexts";
    }
    if (m_fbram == 0) {
        return "no FBRAM buffer";
    }

    // Error flags left set before the creation are the caller's, not a failure of it: taken now, so the check after
    // the allocations sees only theirs.
    std::string stale;
    TakeErrors(&stale);
    if (!stale.empty()) {
        Log("OpenGL VDP1 back half: GL error flags left set before its creation (" + stale + "), taken");
    }

    // In Program order
    const std::array<const shaders::GlProgramSource *, kProgramCount> sources{
        &shaders::kVdp1RasterGl,      &shaders::kVdp1BatchRangeGl, &shaders::kVdp1BucketGl,
        &shaders::kVdp1BucketSumsGl,  &shaders::kVdp1ScatterGl,    &shaders::kVdp1ResolveGl,
        &shaders::kVdp1EraseGl,       &shaders::kVdp1FbWriteMarkGl, &shaders::kVdp1FbWriteGl,
        &shaders::kVdp1FbWriteClearGl};
    for (uint32_t p = 0; p < kProgramCount; ++p) {
        std::string error;
        m_programs[p] = GlProgram::Create(m_gl, *sources[p], error);
        if (!m_programs[p]) {
            return error;
        }
    }

    m_gl.glGenBuffers(kBufferCount, m_buffers.data());
    for (uint32_t b = 0; b < kBufferCount; ++b) {
        if (m_buffers[b] == 0) {
            return "glGenBuffers failed";
        }
        // GL_COPY_WRITE_BUFFER: no binding a pass uses
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
        m_gl.glBufferData(GL_COPY_WRITE_BUFFER, kBuffers[b].size, nullptr, GL_DYNAMIC_COPY);
    }

    // The GL reports a failed allocation as an error flag (the others are not this back half's concern here). Checked
    // before the zero fills, which would fail on a buffer without storage.
    if (TakeErrors()) {
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        m_outOfMemory = true;
        return "allocating the VDP1 buffers failed (GL_OUT_OF_MEMORY)";
    }

    // Every buffer starts zeroed (the bindings contract, vdp1_bindings.hpp): the sizes are multiples of 4, as
    // glClearBufferSubData with GL_R32UI needs. The passes that later read them come after: the GL orders them.
    const GLuint zero = 0;
    for (uint32_t b = 0; b < kBufferCount; ++b) {
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
        m_gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, 0, kBuffers[b].size, GL_RED_INTEGER,
                                  GL_UNSIGNED_INT, &zero);
    }
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    return {};
}

void Vdp1GlBackend::Destroy() {
    for (auto &program : m_programs) {
        program.reset();
    }
    m_gl.glDeleteBuffers(kBufferCount, m_buffers.data()); // names 0 are ignored
    m_buffers.fill(0);
}

void Vdp1GlBackend::Abandon() {
    for (auto &program : m_programs) {
        if (program) {
            program->Abandon();
            program.reset();
        }
    }
    m_buffers.fill(0);
    m_error = "abandoned (its GL context was lost)";
}

bool Vdp1GlBackend::HoldsObjects() const {
    return std::any_of(m_programs.begin(), m_programs.end(), [](const auto &program) { return program != nullptr; }) ||
           std::any_of(m_buffers.begin(), m_buffers.end(), [](GLuint buffer) { return buffer != 0; });
}

void Vdp1GlBackend::Log(const std::string &text) const {
    if (m_log) {
        m_log(text);
    } else {
        std::fprintf(stderr, "[opengl] %s\n", text.c_str());
    }
}

Vdp1GlBackend::TestBuffer Vdp1GlBackend::BufferForTest(uint32_t index) const {
    assert(index < kBufferCount);
    return {kBuffers[index].name, m_buffers[index], kBuffers[index].size};
}

} // namespace brimir::gpu::gl
