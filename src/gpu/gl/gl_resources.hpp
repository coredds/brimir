#pragma once

// GL helpers the back halves (Vdp1GlBackend, Vdp2GlBackend), the frame output (GlFrameOutput) and the libretro output
// share (decision D11 of docs/superpowers/specs/2026-12-19-opengl-stage4-decisions.md): taking the error flags, the
// failure log, the end on the own context and the allocation of storage buffers and immutable textures. Every GL call
// goes through the table given, whose context is current.

#include "gl_context_probe.hpp"
#include "gl_functions.hpp"

#include <functional>
#include <span>
#include <string>

namespace brimir::gpu::gl {

// Where a GL class logs; stderr when empty.
using GlLogSink = std::function<void(const std::string &)>;

// glGetError flags to take at most (a lost context may keep answering one).
inline constexpr int kMaxGlErrorFlags = 16;

// Takes the GL error flags set (glGetError until GL_NO_ERROR, kMaxGlErrorFlags at most): whether one was
// GL_OUT_OF_MEMORY. Each flag taken is appended to `*flags` when given, as 0x%04X, space-separated (GL_OUT_OF_MEMORY
// left out when not listOutOfMemory).
bool TakeGlErrors(const GlFunctions &gl, std::string *flags = nullptr, bool listOutOfMemory = true);

// `text` to `log`, or "[opengl] <text>" on stderr when it is empty.
void LogGl(const GlLogSink &log, const std::string &text);

// The end of a class that deletes its objects only on its own context: true when `ours` is current
// (IsCurrentGlContext; the caller deletes them). Else it logs "<owner> destroyed without a current GL context; its
// objects are left to the context's destruction" (no handle current) or "<owner> destroyed while another GL context is
// current; its objects are left to their own context's destruction" and answers false (the caller forgets them).
bool DeleteOnOwnContext(const GlContextId &ours, const GlLogSink &log, const std::string &owner);

// A storage buffer: its size (0: a name without storage) and usage.
struct GlBufferSpec {
    GLsizeiptr size;
    GLenum usage;
};

// An immutable texture: GL_TEXTURE_2D (layers 1) or GL_TEXTURE_2D_ARRAY.
struct GlTextureSpec {
    GLenum target;
    GLenum format;
    GLsizei width, height, layers;
};

// Makes `buffers` into `bufferNames` and `textures` into `textureNames` (the first name of each span per spec; names
// beyond them are left alone): one glGenBuffers and one glGenTextures call; each buffer's storage specified through
// GL_COPY_WRITE_BUFFER (unbound after); each texture immutable (one level, NEAREST min and mag filters: integer formats
// read with texelFetch are complete only with them; GL_TEXTURE_MAX_LEVEL 0; unbound after). Then the error flags are
// taken once. Answers "" when everything was made, "glGenBuffers failed", "glGenTextures failed" or
// "GL_OUT_OF_MEMORY" (`*outOfMemory` true then, false otherwise). The names made stay in the spans for the caller's
// delete, also on failure. A name span shorter than its specs is refused before any GL call ("name spans shorter than
// the specs").
std::string AllocateGlStorage(const GlFunctions &gl, std::span<const GlBufferSpec> buffers,
                              std::span<GLuint> bufferNames, std::span<const GlTextureSpec> textures,
                              std::span<GLuint> textureNames, bool *outOfMemory = nullptr);

} // namespace brimir::gpu::gl
