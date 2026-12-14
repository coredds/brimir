#pragma once

// The presentation draw on OpenGL: the frame output's r32ui texture (gl_frame_output.hpp: packed XBGR, row 0 at the
// top) drawn into the frontend's framebuffer (libretro's get_current_framebuffer) as RGBA, a full-screen triangle whose
// fragment shader texelFetches its texel. The GLSL is hand-written in gl_blit.cpp (#version 330 core): it holds no
// emulation logic, so it is the one GLSL not generated from the HLSL (the design's anti-goals), and it runs on a GL 3.3
// context (only GL 3.3 functions are called).
//
// The core asks for bottom_left_origin (libretro.h: "conventional bottom-left origin"): the frontend takes the
// framebuffer's row 0 as the picture's bottom row. So the draw flips: framebuffer row y gets the frame's row h - 1 - y
// (the frame's top row lands at y = h - 1, its last row at y = 0).
//
// Every GL call goes through the blit's own copy of the table it was created with and needs that table's context
// current, except at the end: the destructor deletes the program and vertex array only while the context they were
// created on is current, and otherwise forgets them; Abandon forgets them without a GL call (a lost context).

#include "gl_functions.hpp"

#include <cstdint>
#include <string>

namespace brimir::gpu::gl {

class GlBlit {
public:
    // Compiles and links the program and creates the (empty) vertex array on the current context; check Ok().
    explicit GlBlit(const GlFunctions &gl);
    // See the top of this file.
    ~GlBlit();
    GlBlit(const GlBlit &) = delete;
    GlBlit &operator=(const GlBlit &) = delete;

    // Built (and not abandoned); else Error() says what failed.
    bool Ok() const { return m_error.empty(); }
    std::string Error() const { return m_error; }

    // Draws the w x h frame in `texture` (an r32ui texture of at least w x h with NEAREST filters, as GlFrameOutput's)
    // into `framebuffer`'s w x h at the origin, flipped (above). Sets what the draw needs whatever the frontend left:
    // `framebuffer` bound as GL_DRAW_FRAMEBUFFER, the viewport (0, 0, w, h), scissor, blend, depth, cull, stencil,
    // dither, sRGB writes and rasterizer discard off, colour writes on, the program, the empty vertex array, `texture`
    // on unit 0 (active) with no sampler object. Leaves that state: ResetToNeutral (gl_state.hpp) after. False,
    // nothing drawn, when not Ok, or for texture 0 or a size of 0.
    bool Draw(GLuint texture, uint32_t w, uint32_t h, GLuint framebuffer);

    // Forgets the program and vertex array without a GL call (its context is lost): the blit is no longer Ok() and its
    // destructor makes no GL call.
    void Abandon();

private:
    // Empty when everything was created, else what failed.
    std::string Init();
    void Destroy();

    GlFunctions m_gl;
    void *m_context = nullptr;
    std::string m_error;
    GLuint m_program = 0;
    GLuint m_vertexArray = 0;
    GLint m_heightLocation = -1;
};

} // namespace brimir::gpu::gl
