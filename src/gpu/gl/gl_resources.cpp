#include "gl_resources.hpp"

#include <algorithm>
#include <cstdio>

namespace brimir::gpu::gl {

bool TakeGlErrors(const GlFunctions &gl, std::string *flags, bool listOutOfMemory) {
    bool outOfMemory = false;
    for (int i = 0; i < kMaxGlErrorFlags; ++i) {
        const GLenum error = gl.glGetError();
        if (error == GL_NO_ERROR) {
            break;
        }
        outOfMemory = outOfMemory || error == GL_OUT_OF_MEMORY;
        if (flags != nullptr && (listOutOfMemory || error != GL_OUT_OF_MEMORY)) {
            char hex[16];
            std::snprintf(hex, sizeof(hex), "0x%04X", static_cast<unsigned>(error));
            *flags += (flags->empty() ? "" : " ") + std::string(hex);
        }
    }
    return outOfMemory;
}

void LogGl(const GlLogSink &log, const std::string &text) {
    if (log) {
        log(text);
    } else {
        std::fprintf(stderr, "[opengl] %s\n", text.c_str());
    }
}

bool DeleteOnOwnContext(const GlContextId &ours, const GlLogSink &log, const std::string &owner) {
    if (IsCurrentGlContext(ours)) {
        return true;
    }
    // Deleting needs their own context (unload after a context loss, a class destroyed at deinit, or a re-attach on a
    // new context without abandoning the old one first, where the names are the new context's objects): left to its
    // destruction, which frees them. The handle check cannot tell a new context that has the lost one's handle value:
    // after a context loss, abandoning first (GlVDPRenderer::AbandonContext) is required.
    // With a thread-only identity on another thread the probe finds no context there either: "without".
    const bool none = CurrentGlContextId().handle == nullptr;
    LogGl(log, owner + (none ? " destroyed without a current GL context; its objects are left to the context's "
                               "destruction"
                             : " destroyed while another GL context is current; its objects are left to their own "
                               "context's destruction"));
    return false;
}

std::string AllocateGlStorage(const GlFunctions &gl, std::span<const GlBufferSpec> buffers,
                              std::span<GLuint> bufferNames, std::span<const GlTextureSpec> textures,
                              std::span<GLuint> textureNames, bool *outOfMemory) {
    if (outOfMemory != nullptr) {
        *outOfMemory = false;
    }
    if (bufferNames.size() < buffers.size() || textureNames.size() < textures.size()) {
        return "name spans shorter than the specs";
    }
    // Names beyond the specs are left alone
    bufferNames = bufferNames.first(buffers.size());
    textureNames = textureNames.first(textures.size());
    auto made = [](std::span<const GLuint> names) {
        return std::none_of(names.begin(), names.end(), [](GLuint name) { return name == 0; });
    };

    if (!buffers.empty()) {
        gl.glGenBuffers(static_cast<GLsizei>(bufferNames.size()), bufferNames.data());
        if (!made(bufferNames)) {
            return "glGenBuffers failed";
        }
        // GL_COPY_WRITE_BUFFER: no binding a pass uses. A buffer without storage is bound all the same, which makes
        // its name a buffer object.
        for (size_t b = 0; b < buffers.size(); ++b) {
            gl.glBindBuffer(GL_COPY_WRITE_BUFFER, bufferNames[b]);
            if (buffers[b].size != 0) {
                gl.glBufferData(GL_COPY_WRITE_BUFFER, buffers[b].size, nullptr, buffers[b].usage);
            }
        }
        gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    }

    if (!textures.empty()) {
        gl.glGenTextures(static_cast<GLsizei>(textureNames.size()), textureNames.data());
        if (!made(textureNames)) {
            return "glGenTextures failed";
        }
        for (size_t t = 0; t < textures.size(); ++t) {
            const GlTextureSpec &spec = textures[t];
            gl.glBindTexture(spec.target, textureNames[t]);
            if (spec.target == GL_TEXTURE_2D) {
                gl.glTexStorage2D(spec.target, 1, spec.format, spec.width, spec.height);
            } else {
                gl.glTexStorage3D(spec.target, 1, spec.format, spec.width, spec.height, spec.layers);
            }
            gl.glTexParameteri(spec.target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            gl.glTexParameteri(spec.target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            gl.glTexParameteri(spec.target, GL_TEXTURE_MAX_LEVEL, 0);
            gl.glBindTexture(spec.target, 0);
        }
    }

    // The GL reports a failed allocation as an error flag (the others are not the allocation's concern here).
    if (TakeGlErrors(gl)) {
        if (outOfMemory != nullptr) {
            *outOfMemory = true;
        }
        return "GL_OUT_OF_MEMORY";
    }
    return {};
}

} // namespace brimir::gpu::gl
