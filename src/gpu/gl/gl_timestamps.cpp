#include "gl_timestamps.hpp"

#include <array>
#include <utility>

namespace brimir::gpu::gl {

bool GlTimestamps::Enable(const GlFunctions &gl) {
    if (m_enabled) {
        return true;
    }
    GLint bits = 0;
    gl.glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
    if (bits <= 0) {
        return false;
    }
    m_mask = bits >= 64 ? ~GLuint64{0} : (GLuint64{1} << bits) - 1;
    m_enabled = true;
    return true;
}

bool GlTimestamps::Begin(const GlFunctions &gl) {
    if (!m_enabled || m_open || m_pending.size() >= kMaxPending) {
        return false;
    }
    if (m_free.size() < 2) {
        std::array<GLuint, 2> names{};
        gl.glGenQueries(2, names.data());
        for (const GLuint name : names) {
            if (name != 0) {
                m_free.push_back(name);
            }
        }
        if (m_free.size() < 2) {
            return false;
        }
    }
    m_current.end = m_free.back();
    m_free.pop_back();
    m_current.begin = m_free.back();
    m_free.pop_back();
    gl.glQueryCounter(m_current.begin, GL_TIMESTAMP);
    m_open = true;
    return true;
}

void GlTimestamps::End(const GlFunctions &gl) {
    if (!m_open) {
        return;
    }
    gl.glQueryCounter(m_current.end, GL_TIMESTAMP);
    m_pending.push_back(m_current);
    m_open = false;
}

std::vector<double> GlTimestamps::Collect(const GlFunctions &gl) {
    std::vector<double> seconds;
    while (!m_pending.empty()) {
        const Span span = m_pending.front();
        // Both stamps' results, without waiting: a span not complete yet stops the collection (the later ones wait)
        GLint endAvailable = 0, beginAvailable = 0;
        gl.glGetQueryObjectiv(span.end, GL_QUERY_RESULT_AVAILABLE, &endAvailable);
        if (endAvailable == 0) {
            break;
        }
        gl.glGetQueryObjectiv(span.begin, GL_QUERY_RESULT_AVAILABLE, &beginAvailable);
        if (beginAvailable == 0) {
            break;
        }
        GLuint64 begin = 0, end = 0;
        gl.glGetQueryObjectui64v(span.begin, GL_QUERY_RESULT, &begin);
        gl.glGetQueryObjectui64v(span.end, GL_QUERY_RESULT, &end);
        // GL timestamps count nanoseconds
        seconds.push_back(static_cast<double>((end - begin) & m_mask) * 1e-9);
        m_free.push_back(span.begin);
        m_free.push_back(span.end);
        m_pending.pop_front();
    }
    return seconds;
}

void GlTimestamps::Delete(const GlFunctions &gl) {
    std::vector<GLuint> names = std::move(m_free);
    for (const Span &span : m_pending) {
        names.push_back(span.begin);
        names.push_back(span.end);
    }
    if (m_open) {
        names.push_back(m_current.begin);
        names.push_back(m_current.end);
    }
    if (!names.empty()) {
        gl.glDeleteQueries(static_cast<GLsizei>(names.size()), names.data());
    }
    Forget();
}

void GlTimestamps::Forget() {
    m_enabled = false;
    m_mask = 0;
    m_open = false;
    m_current = {};
    m_pending.clear();
    m_free.clear();
}

bool GlTimestamps::HoldsObjects() const {
    return m_open || !m_pending.empty() || !m_free.empty();
}

} // namespace brimir::gpu::gl
