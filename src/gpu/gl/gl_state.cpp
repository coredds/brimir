#include "gl_state.hpp"

#include "gl_version.hpp"

namespace brimir::gpu::gl {

static_assert(kRequiredGlStorageBuffers <= kNeutralUnits && kRequiredGlImages <= kNeutralUnits &&
                  kRequiredGlTextures <= kNeutralUnits,
              "a program may bind a unit the neutral state does not cover");

void ResetToNeutral(const GlFunctions &gl, GLuint framebuffer, bool compute) {
    ResetBindingsToNeutral(gl, compute);
    gl.glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    for (const GLenum cap : {GL_SCISSOR_TEST, GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_STENCIL_TEST, GL_DITHER,
                             GL_FRAMEBUFFER_SRGB, GL_RASTERIZER_DISCARD}) {
        gl.glDisable(cap);
    }
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

void ResetBindingsToNeutral(const GlFunctions &gl, bool compute) {
    gl.glUseProgram(0);
    for (GLuint unit = 0; unit < kNeutralUnits; ++unit) {
        gl.glActiveTexture(GL_TEXTURE0 + unit);
        gl.glBindTexture(GL_TEXTURE_2D, 0);
        gl.glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        gl.glBindSampler(unit, 0);
    }
    gl.glActiveTexture(GL_TEXTURE0);

    if (compute) {
        for (GLuint unit = 0; unit < kNeutralUnits; ++unit) {
            gl.glBindImageTexture(unit, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R32UI);
            // Also sets the generic binding: cleared below
            gl.glBindBufferBase(GL_SHADER_STORAGE_BUFFER, unit, 0);
        }
        gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        gl.glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    }
    for (const GLenum target : {GL_ARRAY_BUFFER, GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, GL_PIXEL_PACK_BUFFER,
                                GL_PIXEL_UNPACK_BUFFER, GL_UNIFORM_BUFFER}) {
        gl.glBindBuffer(target, 0);
    }
    gl.glBindVertexArray(0);
}

void SetClientUnpack(const GlFunctions &gl) {
    gl.glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    gl.glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    gl.glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    gl.glPixelStorei(GL_UNPACK_SWAP_BYTES, GL_FALSE);
}

} // namespace brimir::gpu::gl
