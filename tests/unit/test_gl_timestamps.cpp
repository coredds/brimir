// GPU timestamps on a GL context (gpu/gl/gl_timestamps.hpp; plan 4b decision 8, D9) on a headless context ([gl]: SKIP
// without one, FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): a span read once its results are available and
// never waited for, at most kMaxPending spans waiting, the counter's bits masked, and through gl_counting_table.hpp's
// faulting table a context without timestamps (GL_QUERY_COUNTER_BITS 0) and no GL call while off.
#include "catch_amalgamated.hpp"

#include "gl_counting_table.hpp"
#include "gl_test_context.hpp"

#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_timestamps.hpp>

#include <chrono>
#include <cstdint>
#include <vector>

using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlTimestamps;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::FaultingTable;
using brimir::test::g_faults;
using brimir::test::g_glCalls;
using brimir::test::OpenGlContext;

namespace {

constexpr GLsizeiptr kClearBytes = 32 << 20;

// GL work for a span to time: a 32 MiB glClearBufferSubData of `buffer`.
void Clear(const GlFunctions &gl, GLuint buffer, GLuint value) {
    gl.glBindBuffer(GL_COPY_WRITE_BUFFER, buffer);
    gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, 0, kClearBytes, GL_RED_INTEGER, GL_UNSIGNED_INT, &value);
    gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
}

} // namespace

TEST_CASE("GL timestamps: spans are read once available, without waiting", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        const GlFunctions faulting = FaultingTable(gl);

        // Off: no GL call at all
        GlTimestamps off;
        g_glCalls = 0;
        CHECK_FALSE(off.Begin(faulting));
        off.End(faulting);
        CHECK(off.Collect(faulting).empty());
        off.Delete(faulting);
        CHECK(g_glCalls == 0);
        CHECK_FALSE(off.HoldsObjects());

        // A context without timestamps: Enable false, and they stay off
        g_faults.timestampBits = 0;
        GlTimestamps none;
        CHECK_FALSE(none.Enable(faulting));
        CHECK_FALSE(none.Enabled());
        g_glCalls = 0;
        CHECK_FALSE(none.Begin(faulting));
        none.End(faulting);
        CHECK(none.Collect(faulting).empty());
        CHECK(g_glCalls == 0);
        CHECK_FALSE(none.HoldsObjects());
        g_faults.timestampBits = -1;

        GLint bits = 0;
        gl.glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
        INFO("GL_RENDERER " << reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)) << ", timestamp bits "
                            << bits);
        GlTimestamps timestamps;
        if (bits == 0) {
            // The context itself has none: nothing to time
            CHECK_FALSE(timestamps.Enable(gl));
            WARN("this context has no GPU timestamps (GL_QUERY_COUNTER_BITS 0): spans not checked");
        } else {
            GLuint buffer = 0;
            gl.glGenBuffers(1, &buffer);
            gl.glBindBuffer(GL_COPY_WRITE_BUFFER, buffer);
            gl.glBufferData(GL_COPY_WRITE_BUFFER, kClearBytes, nullptr, GL_DYNAMIC_COPY);
            gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);

            REQUIRE(timestamps.Enable(gl));
            CHECK(timestamps.Enabled());
            CHECK(timestamps.Enable(gl)); // on already

            // One span: collected right away (whatever is available then, never waited for), then after glFinish;
            // read exactly once. The span lies inside the wall time from Begin to glFinish, so it cannot be longer (a
            // unit error is 1000x off)
            const auto start = std::chrono::steady_clock::now();
            REQUIRE(timestamps.Begin(gl));
            CHECK_FALSE(timestamps.Begin(gl)); // one span open at a time
            Clear(gl, buffer, 1);
            timestamps.End(gl);
            std::vector<double> spans = timestamps.Collect(gl);
            gl.glFinish();
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const std::vector<double> later = timestamps.Collect(gl);
            spans.insert(spans.end(), later.begin(), later.end());
            REQUIRE(spans.size() == 1);
            CAPTURE(wall);
            CHECK(spans[0] > 0.0);
            CHECK(spans[0] <= wall + 1e-3);
            CHECK(timestamps.Collect(gl).empty());

            // kMaxPending spans waiting: the next Begin is refused; collected, there is room again
            for (size_t i = 0; i < GlTimestamps::kMaxPending; ++i) {
                REQUIRE(timestamps.Begin(gl));
                Clear(gl, buffer, static_cast<GLuint>(i));
                timestamps.End(gl);
            }
            CHECK_FALSE(timestamps.Begin(gl));
            gl.glFinish();
            const std::vector<double> all = timestamps.Collect(gl);
            CHECK(all.size() == GlTimestamps::kMaxPending);
            CHECK(timestamps.Begin(gl));
            timestamps.End(gl);
            CHECK(timestamps.HoldsObjects());
            timestamps.Delete(gl);
            CHECK_FALSE(timestamps.HoldsObjects());
            CHECK_FALSE(timestamps.Enabled());

            // The counter's bits masked: with 8 bits a span is below 256 ns
            g_faults.timestampBits = 8;
            GlTimestamps masked;
            REQUIRE(masked.Enable(faulting));
            REQUIRE(masked.Begin(faulting));
            Clear(gl, buffer, 2);
            masked.End(faulting);
            gl.glFinish();
            const std::vector<double> wrapped = masked.Collect(faulting);
            REQUIRE(wrapped.size() == 1);
            CHECK(wrapped[0] < 256e-9);
            masked.Delete(faulting);
            g_faults.timestampBits = -1;

            gl.glDeleteBuffers(1, &buffer);
        }
    }
    CloseAndCheckGlErrors(context);
}
