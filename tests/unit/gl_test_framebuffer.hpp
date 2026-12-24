// A libretro frontend's framebuffer for [gl] tests: an RGBA8 colour texture in a framebuffer object, read back as the
// frontend shows it with bottom_left_origin.
#pragma once

#include <gpu/gl/gl_functions.hpp>

#include <cstdint>
#include <vector>

namespace brimir::test {

// The libretro frontend's framebuffer: an RGBA8 colour texture of w x h, no depth or stencil.
struct TestFramebuffer {
    TestFramebuffer(const gpu::gl::GlFunctions &gl, uint32_t w, uint32_t h) : gl(gl) {
        gl.glGenTextures(1, &texture);
        gl.glBindTexture(GL_TEXTURE_2D, texture);
        gl.glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
        gl.glBindTexture(GL_TEXTURE_2D, 0);
        gl.glGenFramebuffers(1, &framebuffer);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        complete = gl.glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        gl.glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    ~TestFramebuffer() {
        gl.glBindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.glDeleteFramebuffers(1, &framebuffer);
        gl.glDeleteTextures(1, &texture);
    }
    TestFramebuffer(const TestFramebuffer &) = delete;
    TestFramebuffer &operator=(const TestFramebuffer &) = delete;

    // The w x h pixels at the framebuffer's origin as the frontend shows them with bottom_left_origin (row 0 at the
    // top: the framebuffer's row h - 1), XRGB; `opaque` is false when an alpha byte is not 0xFF.
    std::vector<uint32_t> ReadShown(uint32_t w, uint32_t h, bool &opaque) const {
        std::vector<uint32_t> rows = ReadRows(w, h);
        std::vector<uint32_t> shown(rows.size());
        opaque = true;
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t px = rows[size_t{y} * w + x]; // RGBA bytes: 0xAABBGGRR
                opaque = opaque && (px >> 24) == 0xFFu;
                shown[size_t{h - 1 - y} * w + x] = ((px & 0xFFu) << 16) | (px & 0xFF00u) | ((px >> 16) & 0xFFu);
            }
        }
        return shown;
    }

    // glReadPixels' rows (row 0 is the framebuffer's bottom row), RGBA bytes.
    std::vector<uint32_t> ReadRows(uint32_t w, uint32_t h) const {
        std::vector<uint32_t> rows(size_t{w} * h);
        gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
        gl.glPixelStorei(GL_PACK_ALIGNMENT, 4);
        gl.glReadPixels(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h), GL_RGBA, GL_UNSIGNED_BYTE,
                        rows.data());
        gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        return rows;
    }

    const gpu::gl::GlFunctions &gl;
    GLuint texture = 0;
    GLuint framebuffer = 0;
    bool complete = false;
};

// XBGR (0xAABBGGRR) to XRGB (0x00RRGGBB).
inline uint32_t ToXrgb(uint32_t xbgr) {
    return ((xbgr & 0xFFu) << 16) | (xbgr & 0xFF00u) | ((xbgr >> 16) & 0xFFu);
}

inline std::vector<uint32_t> ToXrgb(const std::vector<uint32_t> &xbgr) {
    std::vector<uint32_t> out(xbgr.size());
    for (size_t i = 0; i < xbgr.size(); ++i) {
        out[i] = ToXrgb(xbgr[i]);
    }
    return out;
}

} // namespace brimir::test
