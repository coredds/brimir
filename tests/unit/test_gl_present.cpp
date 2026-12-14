// The presentation pieces on OpenGL (gpu/gl/gl_frame_output.hpp, gl_blit.hpp, gl_state.hpp) on a headless context
// ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): the blit into a framebuffer read back
// with glReadPixels (rows flipped for bottom_left_origin, RGB unpacked from XBGR), also over GL state a frontend left;
// the frame output pass into its texture and the blit for every frame path case against the software bridge; the
// crosshairs at the edges against the software frame's (DrawCrosshair); the neutral state ResetToNeutral leaves; no GL
// call from an abandoned frame output or blit (a counting table), or from one destroyed without a current context.
#include "catch_amalgamated.hpp"

#include "frame_output_reference.hpp"
#include "frame_path_cases.hpp"
#include "gl_test_context.hpp"
#include "gl_trap_table.hpp"

#include <brimir/peripheral_input.hpp>
#include <gpu/common/output_policy.hpp>
#include <gpu/gl/gl_blit.hpp>
#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_frame_output.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_state.hpp>
#include <gpu/gl/gl_version.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

using namespace brimir::gpu;
using brimir::Crosshair;
using brimir::CrosshairStyle;
using brimir::OverlayRect;
using brimir::gpu::gl::GlBlit;
using brimir::gpu::gl::GlContextCurrent;
using brimir::gpu::gl::GlFrameOutput;
using brimir::gpu::gl::GlFunctions;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::CountMismatches;
using brimir::test::CpuFramePath;
using brimir::test::Describe;
using brimir::test::FramePathCase;
using brimir::test::MakePatternFrame;
using brimir::test::OpenGlContext;
using brimir::test::SettingsOf;

namespace {

// GL calls made through a counting table (CountingTable) since the last reset.
std::atomic<uint64_t> g_glCalls{0};

// A wrapper of one GL function that counts its calls and forwards them to `real` (one per function: Tag).
template <typename Pfn, typename Tag>
struct Counted;

template <typename R, typename... Args, typename Tag>
struct Counted<R(BRIMIR_GL_APIENTRY *)(Args...), Tag> {
    static inline R(BRIMIR_GL_APIENTRY *real)(Args...) = nullptr;
    static R BRIMIR_GL_APIENTRY Call(Args... args) {
        ++g_glCalls;
        return real(args...);
    }
};

#define BRIMIR_COUNTED_TAG(type, name, tier) struct name##Tag {};
BRIMIR_GL_FUNCTIONS(BRIMIR_COUNTED_TAG)
#undef BRIMIR_COUNTED_TAG

// `real` with every function counted. The wrappers are global: one counting table at a time.
GlFunctions CountingTable(const GlFunctions &real) {
    GlFunctions counting;
#define BRIMIR_COUNTED_ENTRY(type, name, tier)                                                                        \
    Counted<type, name##Tag>::real = real.name;                                                                       \
    counting.name = &Counted<type, name##Tag>::Call;
    BRIMIR_GL_FUNCTIONS(BRIMIR_COUNTED_ENTRY)
#undef BRIMIR_COUNTED_ENTRY
    return counting;
}

// The libretro frontend's framebuffer: an RGBA8 colour texture of w x h, no depth or stencil.
struct TestFramebuffer {
    TestFramebuffer(const GlFunctions &gl, uint32_t w, uint32_t h) : gl(gl) {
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

    const GlFunctions &gl;
    GLuint texture = 0;
    GLuint framebuffer = 0;
    bool complete = false;
};

// XBGR (0xAABBGGRR) to XRGB (0x00RRGGBB).
uint32_t ToXrgb(uint32_t xbgr) {
    return ((xbgr & 0xFFu) << 16) | (xbgr & 0xFF00u) | ((xbgr >> 16) & 0xFFu);
}

std::vector<uint32_t> ToXrgb(const std::vector<uint32_t> &xbgr) {
    std::vector<uint32_t> out(xbgr.size());
    for (size_t i = 0; i < xbgr.size(); ++i) {
        out[i] = ToXrgb(xbgr[i]);
    }
    return out;
}

// A GL function the renderer's table does not hold (state a frontend may leave), from the context's getter.
template <typename Pfn>
Pfn Extra(const brimir::gpu::gl::HeadlessGlContext &context, const char *name) {
    return reinterpret_cast<Pfn>(context.ProcAddress()(name));
}

} // namespace

TEST_CASE("GL blit: the frame drawn into the frontend's framebuffer, rows flipped, RGB unpacked", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        GlFrameOutput output(gl);
        GlBlit blit(gl);
        INFO(output.Error() << blit.Error());
        REQUIRE(output.Ok());
        REQUIRE(blit.Ok());
        // The frontend's framebuffer is the largest geometry; the frame goes to its bottom-left w x h.
        TestFramebuffer target(gl, 704, 512);
        REQUIRE(target.complete);

        struct Size {
            uint32_t w, h;
        };
        for (const Size size : {Size{320, 224}, Size{13, 7}, Size{704, 512}}) {
            INFO(size.w << "x" << size.h);
            const std::vector<uint32_t> frame = MakePatternFrame(size.w, size.h);
            REQUIRE(output.Upload(frame.data(), size.w, size.h));
            CHECK(output.Size() == OutputSize{size.w, size.h});
            REQUIRE(output.Texture() != 0);
            REQUIRE(blit.Draw(output.Texture(), size.w, size.h, target.framebuffer));

            // The framebuffer's bottom row (y 0) holds the frame's last row.
            const std::vector<uint32_t> rows = target.ReadRows(size.w, size.h);
            size_t mismatches = 0;
            for (uint32_t y = 0; y < size.h; ++y) {
                for (uint32_t x = 0; x < size.w; ++x) {
                    const uint32_t want = frame[size_t{size.h - 1 - y} * size.w + x] | 0xFF000000u;
                    const uint32_t got = rows[size_t{y} * size.w + x];
                    if (got != want && mismatches++ == 0) {
                        UNSCOPED_INFO("first mismatch at framebuffer (" << x << ", " << y << "): 0x" << std::hex
                                                                        << got << " want 0x" << want << std::dec);
                    }
                }
            }
            CHECK(mismatches == 0);
        }
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL blit: state a frontend left does not change the picture", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        GlFrameOutput output(gl);
        GlBlit blit(gl);
        REQUIRE(output.Ok());
        REQUIRE(blit.Ok());
        TestFramebuffer target(gl, 352, 240);
        REQUIRE(target.complete);
        const std::vector<uint32_t> frame = MakePatternFrame(352, 240);

        // A frontend's leftovers: a small pixel unpack buffer bound and odd unpack parameters, another framebuffer
        // bound, a small viewport and scissor box, blending to zero, the front face culled (the triangle is
        // counter-clockwise), colour writes off, sRGB writes on, a linear sampler on unit 0 (an integer texture is
        // incomplete with it), another unit active, a vertex array bound.
        GLuint unpack = 0;
        gl.glGenBuffers(1, &unpack);
        gl.glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpack);
        gl.glBufferData(GL_PIXEL_UNPACK_BUFFER, 64, nullptr, GL_STREAM_DRAW);
        gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
        gl.glPixelStorei(GL_UNPACK_ROW_LENGTH, 400);
        gl.glPixelStorei(GL_UNPACK_SKIP_ROWS, 3);
        gl.glPixelStorei(GL_UNPACK_SKIP_PIXELS, 5);
        TestFramebuffer other(gl, 16, 16);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, other.framebuffer);
        gl.glViewport(3, 5, 7, 9);
        gl.glScissor(1, 1, 2, 2);
        gl.glEnable(GL_SCISSOR_TEST);
        Extra<PFNGLBLENDFUNCPROC>(*context, "glBlendFunc")(GL_ZERO, GL_ZERO);
        gl.glEnable(GL_BLEND);
        Extra<PFNGLCULLFACEPROC>(*context, "glCullFace")(GL_FRONT);
        gl.glEnable(GL_CULL_FACE);
        gl.glEnable(GL_DEPTH_TEST);
        gl.glEnable(GL_FRAMEBUFFER_SRGB);
        gl.glEnable(GL_RASTERIZER_DISCARD);
        gl.glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        GLuint sampler = 0;
        Extra<PFNGLGENSAMPLERSPROC>(*context, "glGenSamplers")(1, &sampler);
        Extra<PFNGLSAMPLERPARAMETERIPROC>(*context, "glSamplerParameteri")(sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        Extra<PFNGLSAMPLERPARAMETERIPROC>(*context, "glSamplerParameteri")(sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl.glBindSampler(0, sampler);
        gl.glActiveTexture(GL_TEXTURE5);
        GLuint vao = 0;
        gl.glGenVertexArrays(1, &vao);
        gl.glBindVertexArray(vao);

        REQUIRE(output.Upload(frame.data(), 352, 240));
        REQUIRE(blit.Draw(output.Texture(), 352, 240, target.framebuffer));
        gl::ResetToNeutral(gl, target.framebuffer);
        bool opaque = false;
        CHECK(CountMismatches(target.ReadShown(352, 240, opaque), ToXrgb(frame), 352) == 0);
        CHECK(opaque);

        gl.glDeleteBuffers(1, &unpack);
        gl.glDeleteVertexArrays(1, &vao);
        Extra<PFNGLDELETESAMPLERSPROC>(*context, "glDeleteSamplers")(1, &sampler);
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL frame output and blit: crop and rotation against the software bridge", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        GlFrameOutput output(gl);
        GlBlit blit(gl);
        REQUIRE(output.Ok());
        REQUIRE(blit.Ok());
        // Room for every output: 704 x 512, or 512 x 704 rotated.
        TestFramebuffer target(gl, 704, 704);
        REQUIRE(target.complete);
        GLuint source = 0;
        gl.glGenBuffers(1, &source);

        size_t failures = 0;
        for (const FramePathCase &c : brimir::test::AllFramePathCases()) {
            INFO(Describe(c));
            uint32_t w = 0;
            uint32_t h = 0;
            const std::vector<uint32_t> expected = CpuFramePath(c, &w, &h);
            const std::vector<uint32_t> frame = MakePatternFrame(c.w, c.h);
            // A software frame (RunRaw), then the same frame as the renderer's composite in a storage buffer (Run).
            REQUIRE(output.RunRaw(frame.data(), c.w, c.h, SettingsOf(c)));
            CHECK(output.Size() == OutputSize{w, h});
            REQUIRE(blit.Draw(output.Texture(), w, h, target.framebuffer));
            bool opaque = false;
            size_t mismatches = CountMismatches(target.ReadShown(w, h, opaque), expected, w);
            CHECK(mismatches == 0);
            CHECK(opaque);
            failures += mismatches != 0 || !opaque;

            gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, source);
            gl.glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(frame.size() * sizeof(uint32_t)),
                            frame.data(), GL_STREAM_DRAW);
            gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
            REQUIRE(output.Run(source, c.w, c.h, SettingsOf(c)));
            CHECK(output.Size() == OutputSize{w, h});
            REQUIRE(blit.Draw(output.Texture(), w, h, target.framebuffer));
            mismatches = CountMismatches(target.ReadShown(w, h, opaque), expected, w);
            CHECK(mismatches == 0);
            CHECK(opaque);
            failures += mismatches != 0 || !opaque;
        }
        CHECK(failures == 0);

        // What cannot be run
        const std::vector<uint32_t> frame = MakePatternFrame(705, 513);
        CHECK_FALSE(output.Run(0, 320, 224, {}));
        CHECK_FALSE(output.Run(source, 0, 224, {}));
        CHECK_FALSE(output.Run(source, 705, 224, {}));
        CHECK_FALSE(output.Run(source, 320, 513, {}));
        CHECK_FALSE(output.RunRaw(nullptr, 320, 224, {}));
        CHECK_FALSE(output.RunRaw(frame.data(), 705, 224, {}));
        CHECK_FALSE(output.Upload(nullptr, 320, 224));
        CHECK_FALSE(output.Upload(frame.data(), 0, 224));
        CHECK_FALSE(output.Upload(frame.data(), 705, 512));
        CHECK_FALSE(blit.Draw(0, 320, 224, target.framebuffer));
        CHECK_FALSE(blit.Draw(output.Texture(), 0, 224, target.framebuffer));
        gl.glDeleteBuffers(1, &source);
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL crosshairs: the software frame's marks, at the edges", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        GlFrameOutput output(gl);
        GlBlit blit(gl);
        REQUIRE(output.Ok());
        REQUIRE(blit.Ok());
        TestFramebuffer target(gl, 704, 512);
        REQUIRE(target.complete);

        struct Size {
            uint32_t w, h;
        };
        // 1 px lines at 224, 2 px at 480
        for (const Size size : {Size{320, 224}, Size{704, 480}}) {
            for (const CrosshairStyle style : {CrosshairStyle::Cross, CrosshairStyle::Dot}) {
                INFO(size.w << "x" << size.h << (style == CrosshairStyle::Cross ? " cross" : " dot"));
                // Corners (clipped), an edge's middle, and port 2's colour over port 1's
                const std::array<Crosshair, 5> crosshairs{{
                    {style, -0x7FFF, -0x7FFF, brimir::kCrosshairColors[0]},
                    {style, 0x7FFF, 0x7FFF, brimir::kCrosshairColors[1]},
                    {style, 0x7FFF, -0x7FFF, brimir::kCrosshairColors[0]},
                    {style, -0x7FFF, 0, brimir::kCrosshairColors[1]},
                    {style, 0, 0x7FFF, brimir::kCrosshairColors[0]},
                }};
                const std::vector<uint32_t> frame = MakePatternFrame(size.w, size.h);
                std::vector<uint32_t> expected = ToXrgb(frame);
                std::vector<OverlayRect> rects;
                for (const Crosshair &crosshair : crosshairs) {
                    brimir::DrawCrosshair(crosshair, expected.data(), size.w, size.h, size.w);
                    std::array<OverlayRect, brimir::kMaxCrosshairRects> some;
                    const size_t count = brimir::CrosshairRects(crosshair, size.w, size.h, some);
                    rects.insert(rects.end(), some.begin(), some.begin() + static_cast<ptrdiff_t>(count));
                }
                REQUIRE(output.Upload(frame.data(), size.w, size.h));
                gl::DrawCrosshairs(gl, output.Texture(), rects, size.w, size.h);
                REQUIRE(blit.Draw(output.Texture(), size.w, size.h, target.framebuffer));
                bool opaque = false;
                CHECK(CountMismatches(target.ReadShown(size.w, size.h, opaque), expected, size.w) == 0);
                CHECK(opaque);

                // After the frame output pass too
                REQUIRE(output.RunRaw(frame.data(), size.w, size.h, {}));
                gl::DrawCrosshairs(gl, output.Texture(), rects, size.w, size.h);
                REQUIRE(blit.Draw(output.Texture(), size.w, size.h, target.framebuffer));
                CHECK(CountMismatches(target.ReadShown(size.w, size.h, opaque), expected, size.w) == 0);
                CHECK(opaque);
            }
        }
        // A rectangle past the texture is clipped to it, none at all draws nothing.
        const std::vector<uint32_t> frame = MakePatternFrame(64, 32);
        REQUIRE(output.Upload(frame.data(), 64, 32));
        const std::array<OverlayRect, 1> outside{{{60, 30, 10, 10, 0x123456}}};
        gl::DrawCrosshairs(gl, output.Texture(), outside, 64, 32);
        gl::DrawCrosshairs(gl, output.Texture(), {}, 64, 32);
        REQUIRE(blit.Draw(output.Texture(), 64, 32, target.framebuffer));
        std::vector<uint32_t> expected = ToXrgb(frame);
        for (uint32_t y = 30; y < 32; ++y) {
            for (uint32_t x = 60; x < 64; ++x) {
                expected[size_t{y} * 64 + x] = 0x123456;
            }
        }
        bool opaque = false;
        CHECK(CountMismatches(target.ReadShown(64, 32, opaque), expected, 64) == 0);
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL state: ResetToNeutral leaves the frontend the neutral state", "[gl]") {
    static_assert(gl::kRequiredGlStorageBuffers <= gl::kNeutralUnits && gl::kRequiredGlImages <= gl::kNeutralUnits &&
                  gl::kRequiredGlTextures <= gl::kNeutralUnits);
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        GlFrameOutput output(gl);
        GlBlit blit(gl);
        REQUIRE(output.Ok());
        REQUIRE(blit.Ok());
        TestFramebuffer target(gl, 64, 64);
        TestFramebuffer other(gl, 16, 16);
        const std::vector<uint32_t> frame = MakePatternFrame(64, 64);

        // A frame's work, then everything the core's passes touch left bound or enabled, on every unit.
        REQUIRE(output.RunRaw(frame.data(), 64, 64, {}));
        REQUIRE(blit.Draw(output.Texture(), 64, 64, target.framebuffer));
        GLuint sampler = 0;
        Extra<PFNGLGENSAMPLERSPROC>(*context, "glGenSamplers")(1, &sampler);
        GLuint arrayTexture = 0;
        gl.glGenTextures(1, &arrayTexture);
        gl.glBindTexture(GL_TEXTURE_2D_ARRAY, arrayTexture);
        gl.glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_R32UI, 4, 4, 2);
        GLuint buffer = 0;
        gl.glGenBuffers(1, &buffer);
        gl.glBindBuffer(GL_COPY_WRITE_BUFFER, buffer);
        gl.glBufferData(GL_COPY_WRITE_BUFFER, 256, nullptr, GL_DYNAMIC_COPY);
        for (GLuint unit = 0; unit < gl::kNeutralUnits; ++unit) {
            gl.glActiveTexture(GL_TEXTURE0 + unit);
            gl.glBindTexture(GL_TEXTURE_2D, output.Texture());
            gl.glBindTexture(GL_TEXTURE_2D_ARRAY, arrayTexture);
            gl.glBindSampler(unit, sampler);
            gl.glBindImageTexture(unit, output.Texture(), 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
            gl.glBindBufferBase(GL_SHADER_STORAGE_BUFFER, unit, buffer);
        }
        for (const GLenum target : {GL_ARRAY_BUFFER, GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, GL_PIXEL_PACK_BUFFER,
                                    GL_PIXEL_UNPACK_BUFFER, GL_UNIFORM_BUFFER, GL_SHADER_STORAGE_BUFFER,
                                    GL_DISPATCH_INDIRECT_BUFFER}) {
            gl.glBindBuffer(target, buffer);
        }
        gl.glActiveTexture(GL_TEXTURE3);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, other.framebuffer);
        const std::array<GLenum, 8> caps{GL_SCISSOR_TEST, GL_BLEND,          GL_DEPTH_TEST,         GL_CULL_FACE,
                                         GL_DITHER,       GL_FRAMEBUFFER_SRGB, GL_RASTERIZER_DISCARD, GL_STENCIL_TEST};
        for (const GLenum cap : caps) {
            gl.glEnable(cap);
        }
        gl.glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);

        gl::ResetToNeutral(gl, target.framebuffer);

        auto get = [&](GLenum name) {
            GLint value = -1;
            gl.glGetIntegerv(name, &value);
            return value;
        };
        auto getIndexed = [&](GLenum name, GLuint index) {
            GLint value = -1;
            gl.glGetIntegeri_v(name, index, &value);
            return value;
        };
        CHECK(get(GL_CURRENT_PROGRAM) == 0);
        CHECK(get(GL_VERTEX_ARRAY_BINDING) == 0);
        CHECK(get(GL_DRAW_FRAMEBUFFER_BINDING) == static_cast<GLint>(target.framebuffer));
        CHECK(get(GL_READ_FRAMEBUFFER_BINDING) == static_cast<GLint>(target.framebuffer));
        for (const GLenum cap : caps) {
            INFO("capability 0x" << std::hex << cap);
            CHECK(get(cap) == GL_FALSE);
        }
        std::array<GLint, 4> mask{};
        gl.glGetIntegerv(GL_COLOR_WRITEMASK, mask.data());
        CHECK(mask == std::array<GLint, 4>{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE});
        for (const GLenum binding :
             {GL_ARRAY_BUFFER_BINDING, GL_COPY_READ_BUFFER_BINDING, GL_COPY_WRITE_BUFFER_BINDING,
              GL_PIXEL_PACK_BUFFER_BINDING, GL_PIXEL_UNPACK_BUFFER_BINDING, GL_UNIFORM_BUFFER_BINDING,
              GL_SHADER_STORAGE_BUFFER_BINDING, GL_DISPATCH_INDIRECT_BUFFER_BINDING}) {
            INFO("binding 0x" << std::hex << binding);
            CHECK(get(binding) == 0);
        }
        for (GLuint unit = 0; unit < gl::kNeutralUnits; ++unit) {
            INFO("unit " << unit);
            CHECK(getIndexed(GL_IMAGE_BINDING_NAME, unit) == 0);
            CHECK(getIndexed(GL_SHADER_STORAGE_BUFFER_BINDING, unit) == 0);
            CHECK(getIndexed(GL_SAMPLER_BINDING, unit) == 0);
        }
        // Texture bindings are read per active unit: the active unit is checked first, then restored.
        CHECK(get(GL_ACTIVE_TEXTURE) == GL_TEXTURE0);
        for (GLuint unit = 0; unit < gl::kNeutralUnits; ++unit) {
            INFO("unit " << unit);
            gl.glActiveTexture(GL_TEXTURE0 + unit);
            CHECK(get(GL_TEXTURE_BINDING_2D) == 0);
            CHECK(get(GL_TEXTURE_BINDING_2D_ARRAY) == 0);
            CHECK(get(GL_SAMPLER_BINDING) == 0);
        }
        gl.glActiveTexture(GL_TEXTURE0);

        gl.glDeleteBuffers(1, &buffer);
        gl.glDeleteTextures(1, &arrayTexture);
        Extra<PFNGLDELETESAMPLERSPROC>(*context, "glDeleteSamplers")(1, &sampler);
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL presentation: abandoned or destroyed without a current context, no GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions counting = CountingTable(context->Gl());
    const std::vector<uint32_t> frame = MakePatternFrame(320, 224);
    {
        auto output = std::make_unique<GlFrameOutput>(counting);
        auto blit = std::make_unique<GlBlit>(counting);
        REQUIRE(output->Ok());
        REQUIRE(blit->Ok());
        TestFramebuffer target(context->Gl(), 320, 224);
        g_glCalls = 0;
        REQUIRE(output->RunRaw(frame.data(), 320, 224, {}));
        REQUIRE(blit->Draw(output->Texture(), 320, 224, target.framebuffer));
        REQUIRE(g_glCalls > 0); // both call GL through the table they were given

        g_glCalls = 0;
        output->Abandon();
        blit->Abandon();
        CHECK_FALSE(output->Ok());
        CHECK_FALSE(blit->Ok());
        CHECK(output->Texture() == 0);
        CHECK_FALSE(output->RunRaw(frame.data(), 320, 224, {}));
        CHECK_FALSE(output->Upload(frame.data(), 320, 224));
        CHECK_FALSE(blit->Draw(1, 320, 224, target.framebuffer));
        output.reset();
        blit.reset();
        CHECK(g_glCalls == 0);
    }
    {
        auto output = std::make_unique<GlFrameOutput>(counting);
        auto blit = std::make_unique<GlBlit>(counting);
        REQUIRE(output->Upload(frame.data(), 320, 224));
        context->ReleaseCurrent();
        REQUIRE_FALSE(GlContextCurrent());
        g_glCalls = 0;
        output.reset();
        blit.reset();
        CHECK(g_glCalls == 0);
        REQUIRE(context->MakeCurrent());
    }
    // The objects were left to the context, which frees them now.
    CloseAndCheckGlErrors(context);
}

// A GL 3.3 context (the DrawOnly output) has none of the GL 4.x functions: the output built without compute, the blit
// and the neutral state without compute call none of them (a table whose GL 4.x functions trap), and the picture is
// the frame, crosshairs included.
TEST_CASE("GL presentation: without compute, no GL 4.x function is called", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions trapping = brimir::test::TrappingTable(context->Gl());
    {
        brimir::test::TrappedGlCalls() = 0;
        GlFrameOutput output(trapping, false);
        GlBlit blit(trapping);
        INFO(output.Error() << blit.Error());
        REQUIRE(output.Ok());
        REQUIRE(blit.Ok());
        TestFramebuffer target(context->Gl(), 320, 240);
        REQUIRE(target.complete);

        const std::vector<uint32_t> frame = MakePatternFrame(320, 240);
        std::vector<uint32_t> expected = ToXrgb(frame);
        const Crosshair crosshair{CrosshairStyle::Cross, 0, 0, brimir::kCrosshairColors[0]};
        brimir::DrawCrosshair(crosshair, expected.data(), 320, 240, 320);
        std::array<OverlayRect, brimir::kMaxCrosshairRects> rects;
        const size_t count = brimir::CrosshairRects(crosshair, 320, 240, rects);
        for (const uint32_t w : {320u, 64u, 320u}) { // a size change reallocates the texture
            const std::vector<uint32_t> sized = MakePatternFrame(w, 240);
            REQUIRE(output.Upload(w == 320 ? frame.data() : sized.data(), w, 240));
        }
        gl::DrawCrosshairs(trapping, output.Texture(), std::span(rects.data(), count), 320, 240);
        REQUIRE(blit.Draw(output.Texture(), 320, 240, target.framebuffer));
        gl::ResetToNeutral(trapping, target.framebuffer, false);
        CHECK_FALSE(output.Run(1, 320, 240, {})); // no pass to run
        CHECK_FALSE(output.RunRaw(frame.data(), 320, 240, {}));
        INFO("last trapped call: " << (brimir::test::LastTrappedGlCall().load() ? brimir::test::LastTrappedGlCall().load()
                                                                                 : "none"));
        CHECK(brimir::test::TrappedGlCalls() == 0);
        bool opaque = false;
        CHECK(CountMismatches(target.ReadShown(320, 240, opaque), expected, 320) == 0);
        CHECK(opaque);
    }
    CloseAndCheckGlErrors(context);
}

// The neutral state clears texture units 0-7: a frontend that left a unit past them active must not find the frame's
// texture bound there after the core's frame work.
TEST_CASE("GL presentation: the frame's texture never lands on a frontend's active unit past 7", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        GlFrameOutput output(gl);
        GlBlit blit(gl);
        REQUIRE(output.Ok());
        REQUIRE(blit.Ok());
        TestFramebuffer target(gl, 64, 32);
        const std::vector<uint32_t> frame = MakePatternFrame(64, 32);
        const std::array<OverlayRect, 1> rect{{{1, 1, 4, 4, 0x123456}}};
        auto boundOnUnit9 = [&] {
            gl.glActiveTexture(GL_TEXTURE9);
            GLint texture = -1;
            gl.glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
            gl.glActiveTexture(GL_TEXTURE0);
            return texture;
        };
        // An upload (a new texture, then the upload), the frame output pass at a new size (a new texture), and the
        // crosshairs alone (the upload before them from unit 0, the same size: no new texture).
        for (int path = 0; path < 3; ++path) {
            CAPTURE(path);
            gl.glActiveTexture(GL_TEXTURE9);
            if (path == 0) {
                REQUIRE(output.Upload(frame.data(), 64, 32));
            } else if (path == 1) {
                REQUIRE(output.RunRaw(frame.data(), 32, 32, {}));
            } else {
                gl.glActiveTexture(GL_TEXTURE0);
                REQUIRE(output.Upload(frame.data(), 32, 32));
                gl.glActiveTexture(GL_TEXTURE9);
                gl::DrawCrosshairs(gl, output.Texture(), rect, 32, 32);
            }
            gl.glActiveTexture(GL_TEXTURE9);
            REQUIRE(blit.Draw(output.Texture(), output.Size().width, output.Size().height, target.framebuffer));
            gl::ResetToNeutral(gl, target.framebuffer);
            CHECK(boundOnUnit9() == 0);
        }
    }
    CloseAndCheckGlErrors(context);
}

// The frame output takes the error flags after an allocation to find GL_OUT_OF_MEMORY; any other flag there is not
// the allocation's: it is taken all the same, and logged the first time only.
TEST_CASE("GL frame output: error flags other than out of memory are logged once", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        GlFrameOutput output(gl);
        REQUIRE(output.Ok());
        std::vector<std::string> log;
        output.SetLog([&](const std::string &line) { log.push_back(line); });
        // A flag set the way a frontend's stray call would (debug output off: not one of the core's errors).
        auto setFlag = [&] {
            gl.glDisable(GL_DEBUG_OUTPUT);
            gl.glEnable(0x7FFF); // GL_INVALID_ENUM
            gl.glEnable(GL_DEBUG_OUTPUT);
        };
        for (const uint32_t w : {32u, 48u}) {
            const std::vector<uint32_t> frame = MakePatternFrame(w, 16);
            setFlag();
            CHECK(output.Upload(frame.data(), w, 16)); // a new size: an allocation, and the check after it
        }
        REQUIRE(log.size() == 1);
        CHECK(log[0].find("0x0500") != std::string::npos);
        CHECK(gl.glGetError() == GL_NO_ERROR); // taken
    }
    CloseAndCheckGlErrors(context);
}