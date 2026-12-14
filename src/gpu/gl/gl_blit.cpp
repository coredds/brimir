#include "gl_blit.hpp"

#include "gl_context_probe.hpp"

#include <algorithm>

namespace brimir::gpu::gl {

namespace {

// A full-screen triangle without a vertex buffer: vertices 0, 1, 2 at (-1, -1), (3, -1), (-1, 3), counter-clockwise,
// covering the viewport.
constexpr const char *kVertexShader = R"glsl(#version 330 core
void main()
{
    vec2 corner = vec2(float((gl_VertexID & 1) << 2), float((gl_VertexID & 2) << 1)) - 1.0;
    gl_Position = vec4(corner, 0.0, 1.0);
}
)glsl";

// The texel of the frame (XBGR: R in the low byte) as opaque RGBA. bottom_left_origin: framebuffer row y gets the
// frame's row uHeight - 1 - y, so the frame's top row (0) lands at the top of the picture (y = uHeight - 1). uFrame
// reads texture unit 0 (a sampler uniform's initial value).
constexpr const char *kFragmentShader = R"glsl(#version 330 core
uniform usampler2D uFrame;
uniform int uHeight;
layout(location = 0) out vec4 oColor;
void main()
{
    ivec2 texel = ivec2(int(gl_FragCoord.x), uHeight - 1 - int(gl_FragCoord.y));
    uint word = texelFetch(uFrame, texel, 0).r;
    oColor = vec4(uvec3(word, word >> 8u, word >> 16u) & 0xFFu, 255u) / 255.0;
}
)glsl";

// A shader's or program's info log without the trailing NUL and newlines.
template <typename GetIv, typename GetLog>
std::string InfoLog(GLuint object, GetIv getIv, GetLog getLog) {
    GLint length = 0;
    getIv(object, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1) {
        return {};
    }
    std::string log(static_cast<size_t>(length), '\0');
    GLsizei written = 0;
    getLog(object, length, &written, log.data());
    log.resize(static_cast<size_t>(std::max<GLsizei>(written, 0)));
    while (!log.empty() && (log.back() == '\n' || log.back() == '\r' || log.back() == '\0')) {
        log.pop_back();
    }
    return log;
}

// A compiled shader, or 0 with `error`.
GLuint Compile(const GlFunctions &gl, GLenum stage, const char *source, std::string &error) {
    const char *name = stage == GL_VERTEX_SHADER ? "vertex" : "fragment";
    const GLuint shader = gl.glCreateShader(stage);
    if (shader == 0) {
        error = std::string("blit: glCreateShader failed (") + name + ")";
        return 0;
    }
    gl.glShaderSource(shader, 1, &source, nullptr);
    gl.glCompileShader(shader);
    GLint status = GL_FALSE;
    gl.glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (status != GL_TRUE) {
        error = std::string("blit: ") + name + " compile failed: " +
                InfoLog(shader, gl.glGetShaderiv, gl.glGetShaderInfoLog);
        gl.glDeleteShader(shader);
        return 0;
    }
    return shader;
}

} // namespace

GlBlit::GlBlit(const GlFunctions &gl) : m_gl(gl), m_context(GlCurrentContextHandle()) {
    m_error = Init();
    if (!m_error.empty()) {
        Destroy();
    }
}

GlBlit::~GlBlit() {
    if (m_program == 0 && m_vertexArray == 0) {
        return;
    }
    const void *current = GlCurrentContextHandle();
    if (current != nullptr && current == m_context) {
        Destroy();
        return;
    }
    // Deleting needs their own context: left to its destruction, which frees them.
    Abandon();
}

std::string GlBlit::Init() {
    std::string error;
    const GLuint vertex = Compile(m_gl, GL_VERTEX_SHADER, kVertexShader, error);
    if (vertex == 0) {
        return error;
    }
    const GLuint fragment = Compile(m_gl, GL_FRAGMENT_SHADER, kFragmentShader, error);
    if (fragment == 0) {
        m_gl.glDeleteShader(vertex);
        return error;
    }
    m_program = m_gl.glCreateProgram();
    if (m_program != 0) {
        m_gl.glAttachShader(m_program, vertex);
        m_gl.glAttachShader(m_program, fragment);
        m_gl.glLinkProgram(m_program);
    }
    // Flagged for deletion; freed with the program.
    m_gl.glDeleteShader(vertex);
    m_gl.glDeleteShader(fragment);
    if (m_program == 0) {
        return "blit: glCreateProgram failed";
    }
    GLint status = GL_FALSE;
    m_gl.glGetProgramiv(m_program, GL_LINK_STATUS, &status);
    if (status != GL_TRUE) {
        return "blit: link failed: " + InfoLog(m_program, m_gl.glGetProgramiv, m_gl.glGetProgramInfoLog);
    }
    m_heightLocation = m_gl.glGetUniformLocation(m_program, "uHeight");
    if (m_heightLocation < 0) {
        return "blit: no uHeight uniform";
    }
    // Core profile draws need a vertex array bound, even one without attributes.
    m_gl.glGenVertexArrays(1, &m_vertexArray);
    if (m_vertexArray == 0) {
        return "blit: glGenVertexArrays failed";
    }
    return {};
}

void GlBlit::Destroy() {
    if (m_program != 0) {
        m_gl.glDeleteProgram(m_program);
    }
    m_gl.glDeleteVertexArrays(1, &m_vertexArray); // names 0 are ignored
    m_program = 0;
    m_vertexArray = 0;
}

void GlBlit::Abandon() {
    m_program = 0;
    m_vertexArray = 0;
    m_error = "abandoned (its GL context was lost)";
}

bool GlBlit::Draw(GLuint texture, uint32_t w, uint32_t h, GLuint framebuffer) {
    if (!Ok() || texture == 0 || w == 0 || h == 0) {
        return false;
    }
    m_gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
    m_gl.glViewport(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
    for (const GLenum cap : {GL_SCISSOR_TEST, GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_STENCIL_TEST, GL_DITHER,
                             GL_FRAMEBUFFER_SRGB, GL_RASTERIZER_DISCARD}) {
        m_gl.glDisable(cap);
    }
    m_gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    m_gl.glUseProgram(m_program);
    m_gl.glUniform1i(m_heightLocation, static_cast<GLint>(h));
    // A sampler object on unit 0 would override the texture's NEAREST filters (an integer texture is incomplete with
    // linear ones).
    m_gl.glActiveTexture(GL_TEXTURE0);
    m_gl.glBindTexture(GL_TEXTURE_2D, texture);
    m_gl.glBindSampler(0, 0);
    m_gl.glBindVertexArray(m_vertexArray);
    m_gl.glDrawArrays(GL_TRIANGLES, 0, 3);
    return true;
}

} // namespace brimir::gpu::gl
