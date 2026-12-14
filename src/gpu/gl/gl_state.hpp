#pragma once

// The GL state the core hands back to a libretro frontend sharing its context (decision 5 of the stage 2c plan,
// docs/superpowers/plans/2026-12-14-opengl-stage2c-core-on-gl.md): the core owns every GL state change it makes, and
// after its frame work (the VDP2 passes, the frame output, the crosshairs, the blit) it leaves the neutral state
// ResetToNeutral sets. The frontend sets what it draws with itself; this is what it can count on.

#include "gl_functions.hpp"

namespace brimir::gpu::gl {

// Texture, sampler and image units, and indexed storage buffer bindings, the neutral state covers: 0-7. The core's
// programs use fewer (kRequiredGlLimits), and GL 4.3 has at least 8 of each.
inline constexpr GLuint kNeutralUnits = 8;

// Sets the neutral state, `framebuffer` bound (the one the blit drew into, libretro's contract):
// - no program; GL_TEXTURE0 active, units 0-7 with no 2D or 2D array texture and no sampler object;
// - no vertex array; no buffer on the generic bindings (array, copy read and write, pixel pack and unpack, uniform);
// - with `compute` (a GL 4.3 context): image units 0-7 and storage buffer bindings 0-7 (indexed and generic) and the
//   dispatch indirect binding empty; without (a GL 3.3 context, which has none of these), they are not touched;
// - GL_SCISSOR_TEST, GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_STENCIL_TEST, GL_DITHER, GL_FRAMEBUFFER_SRGB and
//   GL_RASTERIZER_DISCARD disabled (the blit draws with them off, and off is what the frontend gets; GL_DITHER is on
//   in a new context, but it has no effect on 8-bit colour), colour writes on for every channel;
// - the viewport the blit set (the frame's w x h at the origin).
void ResetToNeutral(const GlFunctions &gl, GLuint framebuffer, bool compute = true);

// The bindings of ResetToNeutral alone (program, texture, sampler, image and buffer units, vertex array): after GL work
// that drew nothing (the VDP2 passes of a hidden frame), which binds no framebuffer and enables nothing.
void ResetBindingsToNeutral(const GlFunctions &gl, bool compute = true);

// The state an upload from client memory needs whatever the frontend left: no pixel unpack buffer, rows tightly
// packed (4-byte aligned) from the first pixel, bytes in their order. These are GL's initial values: left as set.
void SetClientUnpack(const GlFunctions &gl);

} // namespace brimir::gpu::gl
