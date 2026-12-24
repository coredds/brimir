#pragma once

// The OpenGL form of a compute shader, as tools/shaders/build_shaders.cmake generates it in
// src/gpu/shaders/generated_gl/<name>.glsl.h (decisions 1-3 of docs/superpowers/specs/2026-12-13-opengl-stage2-decisions.md):
// the GLSL 430 source, its binding table, its push-constant array and its workgroup size. No GL types, so the generated
// headers compile without a GL header.

#include <cstdint>

namespace brimir::gpu::shaders {

// What a Vulkan binding is in GL: a shader storage buffer binding point, an image unit or a texture unit.
enum class GlResourceKind : uint8_t { StorageBuffer, Image, Texture };

// One resource of a program. vulkanBinding is the binding in the Vulkan module (set 0; t registers 0-15, u registers
// 16-31); unit is its GL binding point or unit, numbered per program and per kind from 0 in ascending Vulkan-binding
// order.
struct GlBinding {
    uint32_t vulkanBinding;
    GlResourceKind kind;
    uint32_t unit;
};

struct GlProgramSource {
    // The generated name, e.g. "vdp2_compose".
    const char *name;
    // The GLSL source in pieces for glShaderSource, split after a newline, each at most 16,000 bytes.
    const char *const *chunks;
    uint32_t chunkCount;
    // Sorted by vulkanBinding.
    const GlBinding *bindings;
    uint32_t bindingCount;
    // The push-constant block as `uniform uvec4 <pushName>[pushVec4Count]`: the Vulkan push-constant bytes padded to a
    // multiple of 16. nullptr and 0 when the shader has no push-constant block.
    const char *pushName;
    uint32_t pushVec4Count;
    uint32_t localSize[3];
};

} // namespace brimir::gpu::shaders
