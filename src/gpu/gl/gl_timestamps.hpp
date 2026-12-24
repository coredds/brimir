#pragma once

// GPU timestamps on a GL context (decision 8 of plan 4b, D9: diagnostics for brimir_vkhost --probe): spans of the GL
// work issued between Begin and End, each a pair of GL_TIMESTAMP queries (glQueryCounter). Results are read without
// stalling: Collect reads the oldest spans whose results are available (GL_QUERY_RESULT_AVAILABLE) and leaves the
// later ones for a later call. At most kMaxPending spans wait to be collected; Begin refuses another (none is lost:
// the work goes unmeasured). Off (before Enable, or when the context has no timestamps) every call makes no GL call.
//
// Query objects are made as spans need them and kept for reuse. They belong to the context of the table passed in:
// Delete deletes them (that context current), Forget forgets them without a GL call (a lost context). Either turns
// the timestamps off; Enable on the next context turns them on again.

#include "gl_functions.hpp"

#include <cstddef>
#include <deque>
#include <vector>

namespace brimir::gpu::gl {

class GlTimestamps {
public:
    // Spans waiting to be collected, at most.
    static constexpr size_t kMaxPending = 64;

    // Turns the timestamps on (true), unless GL_QUERY_COUNTER_BITS of GL_TIMESTAMP is 0: false, and they stay off.
    // True at once when on already (no GL call).
    bool Enable(const GlFunctions &gl);
    bool Enabled() const { return m_enabled; }
    // Stamps the start of a span. False, with nothing stamped (and no GL call), when off, when a span is open, or when
    // kMaxPending spans wait to be collected.
    bool Begin(const GlFunctions &gl);
    // Stamps the end of the open span (none: no GL call); it then waits to be collected.
    void End(const GlFunctions &gl);
    // The seconds of the spans whose results are available, oldest first (stopping at the first that is not: the
    // later ones wait), the counter's bits masked (a wrap between the two stamps is harmless). Never waits; no GL call
    // without a span waiting.
    std::vector<double> Collect(const GlFunctions &gl);
    // Deletes the query objects (their context current) and turns the timestamps off. No GL call without any.
    void Delete(const GlFunctions &gl);
    // Forgets the query objects without a GL call (their context is lost) and turns the timestamps off.
    void Forget();
    // Query objects are held (Delete has GL calls to make).
    bool HoldsObjects() const;

private:
    struct Span {
        GLuint begin = 0;
        GLuint end = 0;
    };

    bool m_enabled = false;
    GLuint64 m_mask = 0;
    bool m_open = false;
    Span m_current;
    std::deque<Span> m_pending;
    std::vector<GLuint> m_free;
};

// Ends `timestamps`' span (begun here when `begin`) when it goes out of scope: a span over every return.
class GlTimestampScope {
public:
    GlTimestampScope(GlTimestamps &timestamps, const GlFunctions &gl, bool begin = true)
        : m_timestamps(timestamps), m_gl(gl), m_begun(begin && timestamps.Begin(gl)) {}
    ~GlTimestampScope() {
        if (m_begun) {
            m_timestamps.End(m_gl);
        }
    }
    GlTimestampScope(const GlTimestampScope &) = delete;
    GlTimestampScope &operator=(const GlTimestampScope &) = delete;

private:
    GlTimestamps &m_timestamps;
    const GlFunctions &m_gl;
    bool m_begun;
};

} // namespace brimir::gpu::gl
