#pragma once

// The OpenGL baseline the GL renderer requires (decision 7 of
// docs/superpowers/specs/2026-12-13-opengl-stage2-decisions.md), like gpu_version.hpp's for Vulkan: OpenGL 4.3, the
// core profile, and the limits below. A context that misses any falls back to the software renderer with the reason
// UnmetGlRequirement gives.

#include "gl_functions.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace brimir::gpu::gl {

inline constexpr int kRequiredGlMajor = 4;
inline constexpr int kRequiredGlMinor = 3;

// A limit the renderer needs (read with glGetInteger64v), as "<GL_NAME> <value> < <minimum>" when unmet.
struct RequiredGlLimit {
    const char *name;
    GLenum pname;
    GLint64 minimum;
};

// The renderer programs' largest needs (gl_program_list.hpp, every generated program but the test-only ones;
// gl_version.cpp checks these against their binding tables and workgroup sizes, and test_gl_programs.cpp the shared
// memory against their GLSL). Binding points and units are numbered per program and per kind (decision 2), so a
// program's count of a kind is both its per-stage count and its binding points.
inline constexpr GLint64 kRequiredGlStorageBuffers = 7;   // vdp2_render_bgs, vdp1_resolve*
inline constexpr GLint64 kRequiredGlImages = 3;           // vdp2_render_bgs
inline constexpr GLint64 kRequiredGlTextures = 5;         // vdp2_compose
inline constexpr GLint64 kRequiredGlOutputResources = 10; // vdp2_render_bgs' 7 storage buffers and 3 images
inline constexpr GLint64 kRequiredGlWorkgroupInvocations = 64;
// Not in the tables: the NBG fetch pass's shared arrays (vdp2::kNBGFetchSharedMemorySize; the VDP1 resolve passes need
// 11,536 bytes).
inline constexpr GLint64 kRequiredGlSharedMemorySize = 14208;
// The largest range VDP2 binds: the NBG character table (vdp2::kNBGCharBufferSize, 5.5 MiB). Not raised for VDP1, whose
// fragment buffer needs 32 MiB (above GL 4.3's guaranteed 16 MiB): VDP1 on the GPU checks its own
// (Vdp1GlBackend::CheckLimits) and stays in software below it, with VDP2 still on the GPU.
inline constexpr GLint64 kRequiredGlStorageBlockSize = 5767168;

// The design's four (storage blocks, combined output resources, shared memory, image units) first, then the binding
// points and per-stage counts, the workgroup size and the block size. All but the combined output resources are within
// GL 4.3's guarantees; a context with only the guaranteed 8 output resources cannot run vdp2_render_bgs.
inline constexpr std::array<RequiredGlLimit, 9> kRequiredGlLimits{{
    {"GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS", GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, kRequiredGlStorageBuffers},
    {"GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES", GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES, kRequiredGlOutputResources},
    {"GL_MAX_COMPUTE_SHARED_MEMORY_SIZE", GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, kRequiredGlSharedMemorySize},
    {"GL_MAX_IMAGE_UNITS", GL_MAX_IMAGE_UNITS, kRequiredGlImages},
    {"GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS", GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, kRequiredGlStorageBuffers},
    {"GL_MAX_COMPUTE_IMAGE_UNIFORMS", GL_MAX_COMPUTE_IMAGE_UNIFORMS, kRequiredGlImages},
    {"GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS", GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS, kRequiredGlTextures},
    {"GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS", GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, kRequiredGlWorkgroupInvocations},
    // A 64-bit state: glGetIntegerv would clamp it to the largest GLint.
    {"GL_MAX_SHADER_STORAGE_BLOCK_SIZE", GL_MAX_SHADER_STORAGE_BLOCK_SIZE, kRequiredGlStorageBlockSize},
}};

// Empty when the current context is OpenGL 4.3 or later with the core profile and meets kRequiredGlLimits, else the
// first unmet requirement: "OpenGL <major>.<minor> < 4.3", "not a core profile context" or "<GL_NAME> <value> <
// <minimum>". Uses gl.glGetString, gl.glGetIntegerv and gl.glGetInteger64v only.
std::string UnmetGlRequirement(const GlFunctions &gl);

// The largest internal resolution (1 to vdp2::kMaxRenderScale) whose VDP2 composite (vdp2::CompositeBufferSize, bound
// whole as one storage block) fits a GL_MAX_SHADER_STORAGE_BLOCK_SIZE of `bytes`; 1 below that (the baseline's
// kRequiredGlStorageBlockSize covers 1x).
uint32_t MaxInternalScaleForBlockSize(GLint64 bytes);
// MaxInternalScaleForBlockSize of the current context's GL_MAX_SHADER_STORAGE_BLOCK_SIZE (gl.glGetInteger64v only).
uint32_t GlMaxInternalScale(const GlFunctions &gl);

// What presenting a frame alone needs (GlBlit, GlFrameOutput::Upload, the GL functions of tier 33): OpenGL 3.3, either
// profile. A context below the renderer's baseline but at this one still shows the core's frames.
inline constexpr int kPresentGlMajor = 3;
inline constexpr int kPresentGlMinor = 3;

// The current context's GL_VERSION as major and minor (gl.glGetString only). False when there is none or it is not
// understood.
bool GlContextVersion(const GlFunctions &gl, int &major, int &minor);

} // namespace brimir::gpu::gl
