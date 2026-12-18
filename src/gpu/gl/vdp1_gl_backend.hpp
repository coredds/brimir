#pragma once

// The OpenGL back half of the GPU VDP1 renderer (stage 3a): owns the VDP1 resources on a GL 4.3 context, as
// Vdp1VulkanBackend (gpu/vdp1/vdp1_vulkan_backend.hpp) does on a device, at native resolution: the ten native VDP1
// programs (raster, batch_range, bucket, bucket_sums, scatter, resolve, erase, fb_write_mark, fb_write and
// fb_write_clear; GlProgram) and the storage buffers they bind (gpu/vdp1/vdp1_bindings.hpp).
//
// Every GL call goes through the back half's own copy of the GlFunctions table it was created with (the caller's
// table need not outlive the constructor) and needs that table's context current, except at the end (below).
//
// Resources: storage buffers specified once with glBufferData(size, nullptr, GL_DYNAMIC_COPY), the sizes
// Vdp1VulkanBackend allocates: the commands, spans, VDP1 VRAM and CPU write records (copied in per op), the fragments,
// unit counts, bucket, scan sums, unit offsets, batch state (also the bucket and resolve passes' indirect dispatch
// arguments) and the CPU write winners, 67.8 MiB in all. Each is zeroed at creation (glClearBufferSubData), as the
// bindings contract wants. FBRAM is not owned: it is the VDP2 back half's sprite framebuffer
// (Vdp2GlBackend::SpriteFBBuffer, set external there), which the VDP2 sprite pass reads at the display framebuffer.
// The fragment buffer needs a storage block size of 32 MiB, above GL 4.3's guaranteed 16 MiB: CheckLimits says
// whether the context has it, and the caller keeps VDP1 in software when it does not.
//
// The end: the destructor deletes the objects only while the context they were created on is current (its handle,
// GlCurrentContextHandle, recorded at creation); with no context or another one current it forgets them and logs it
// (their context's destruction frees them; on another context the names would be that context's objects). Abandon
// forgets them without a GL call (a lost context).

#include "gl_functions.hpp"
#include "gl_program.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace brimir::gpu::gl {

class Vdp1GlBackend {
public:
    // The fragment buffer's size (vdp1::kFragmentBufferSize), the largest range a VDP1 program binds.
    static constexpr GLint64 kRequiredStorageBlockSize = 33554432;
    // Empty when the current context's GL_MAX_SHADER_STORAGE_BLOCK_SIZE (gl.glGetInteger64v) is at least
    // kRequiredStorageBlockSize, else "VDP1 on the GPU needs GL_MAX_SHADER_STORAGE_BLOCK_SIZE of 33554432 bytes; this
    // context has <N>: VDP1 stays in software".
    static std::string CheckLimits(const GlFunctions &gl);

    // Creates the programs and the buffers on the current context (`gl`'s, copied). `contexts`: the owner's contexts
    // (frame contexts and the sync context), at least one. `fbram`: the GPU FBRAM (vdp1::kFbramBufferSize bytes; the
    // VDP2 back half's sprite framebuffer), owned by the caller and alive as long as this back half. Check Ok(): on
    // failure Error() says what failed (logged too: to `log`, stderr when empty) and nothing is left of what was
    // created. GL error flags the caller left set are taken first (logged), so a GL_OUT_OF_MEMORY flag after the
    // allocations is their own: OutOfMemory().
    Vdp1GlBackend(const GlFunctions &gl, uint32_t contexts, GLuint fbram,
                  std::function<void(const std::string &)> log);
    // See the top of this file.
    ~Vdp1GlBackend();
    // The programs refer to the back half's table: neither copied nor moved.
    Vdp1GlBackend(const Vdp1GlBackend &) = delete;
    Vdp1GlBackend &operator=(const Vdp1GlBackend &) = delete;

    bool Ok() const { return m_error.empty(); }
    std::string Error() const { return m_error; }
    // The creation failed because the buffers could not be allocated (GL_OUT_OF_MEMORY).
    bool OutOfMemory() const { return m_outOfMemory; }
    uint32_t Contexts() const { return m_contexts; }
    // The GPU FBRAM it was created with.
    GLuint Fbram() const { return m_fbram; }
    // Wall time of the programs' compiles and links.
    double CompileSeconds() const;

    // Where failures are logged; stderr when unset.
    void SetLog(std::function<void(const std::string &)> log) { m_log = std::move(log); }

    // Forgets every object without a GL call (its context is lost): the back half is no longer Ok() and its destructor
    // makes no GL call.
    void Abandon();

    // The owned buffers, for tests: what buffer `index` (below kBufferCount) holds, its name and the size it was
    // specified with.
    struct TestBuffer {
        const char *name;
        GLuint buffer;
        GLsizeiptr size;
    };
    static constexpr uint32_t kBufferCount = 11;
    TestBuffer BufferForTest(uint32_t index) const;

private:
    enum Program : uint32_t {
        kRaster,
        kBatchRange,
        kBucket,
        kBucketSums,
        kScatter,
        kResolve,
        kErase,
        kFbWriteMark,
        kFbWrite,
        kFbWriteClear,
        kProgramCount
    };
    enum Buffer : uint32_t {
        kCommands,
        kSpans,
        kVRAM,
        kFbWrites,
        kFragments,
        kUnitCounts,
        kBucketBuffer,
        kScanSums,
        kUnitOffsets,
        kBatchState,
        kFbWinners,
    };
    static_assert(kFbWinners + 1 == kBufferCount);

    // Empty when everything was created, else what failed.
    std::string Init();
    // Takes the GL error flags set (glGetError until GL_NO_ERROR, 16 at most: a lost context may keep answering one):
    // whether one was GL_OUT_OF_MEMORY, and the flags taken, in hex, in `flags` when given.
    bool TakeErrors(std::string *flags = nullptr) const;
    // Deletes every object (a context is current).
    void Destroy();
    bool HoldsObjects() const;
    void Log(const std::string &text) const;

    GlFunctions m_gl; // before the programs, which refer to it
    std::function<void(const std::string &)> m_log;
    std::string m_error;
    bool m_outOfMemory = false;
    uint32_t m_contexts = 0;
    // The GPU FBRAM: not owned
    GLuint m_fbram = 0;
    // The context the objects were created on (GlCurrentContextHandle at creation): the only one they are deleted on
    void *m_context = nullptr;

    std::array<std::unique_ptr<GlProgram>, kProgramCount> m_programs;
    std::array<GLuint, kBufferCount> m_buffers{};
};

} // namespace brimir::gpu::gl
