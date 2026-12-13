#pragma once

// The OpenGL baseline the GL renderer requires (decision 7 of
// docs/superpowers/specs/2026-12-13-opengl-stage2-decisions.md), like gpu_version.hpp's for Vulkan: OpenGL 4.3, the
// core profile, and the limits below. A context that misses any falls back to the software renderer with the reason
// UnmetGlRequirement gives.

#include "gl_functions.hpp"

#include <array>
#include <string>

namespace brimir::gpu::gl {

inline constexpr int kRequiredGlMajor = 4;
inline constexpr int kRequiredGlMinor = 3;

// A glGetIntegerv limit the renderer needs, as "<GL_NAME> <value> < <minimum>" when unmet.
struct RequiredGlLimit {
    const char *name;
    GLenum pname;
    GLint minimum;
};

// Placeholders until the minimums are derived from the generated binding tables: the GL 4.3 minimums, and for the
// storage block size the largest range stage 2 binds (the VDP2 NBG character buffer, 5.5 MiB). The design's four
// (storage blocks, combined output resources, shared memory, image units) first, then the binding points and
// per-stage counts of the per-program numbering (decision 2), the workgroup size and the block size.
// GL_MAX_SHADER_STORAGE_BLOCK_SIZE is a 64-bit state: glGetIntegerv clamps it to the largest GLint, which still meets
// its minimum.
inline constexpr std::array<RequiredGlLimit, 9> kRequiredGlLimits{{
    {"GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS", GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, 8},
    {"GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES", GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES, 8},
    {"GL_MAX_COMPUTE_SHARED_MEMORY_SIZE", GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, 32768},
    {"GL_MAX_IMAGE_UNITS", GL_MAX_IMAGE_UNITS, 8},
    {"GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS", GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, 8},
    {"GL_MAX_COMPUTE_IMAGE_UNIFORMS", GL_MAX_COMPUTE_IMAGE_UNIFORMS, 8},
    {"GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS", GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS, 16},
    {"GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS", GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, 1024},
    {"GL_MAX_SHADER_STORAGE_BLOCK_SIZE", GL_MAX_SHADER_STORAGE_BLOCK_SIZE, 11 << 19},
}};

// Empty when the current context is OpenGL 4.3 or later with the core profile and meets kRequiredGlLimits, else the
// first unmet requirement: "OpenGL <major>.<minor> < 4.3", "not a core profile context" or "<GL_NAME> <value> <
// <minimum>". Uses gl.glGetString and gl.glGetIntegerv only.
std::string UnmetGlRequirement(const GlFunctions &gl);

} // namespace brimir::gpu::gl
