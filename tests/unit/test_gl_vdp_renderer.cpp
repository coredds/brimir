// The OpenGL VDP renderer (gpu/gl/gl_vdp_renderer.hpp) and its VDP2 back half (gpu/gl/vdp2_gl_backend.hpp) on a
// headless context ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): the attach at 1x with
// VDP1 in software, the texture filters, and no GL call from a back half destroyed without a current context or
// abandoned (counted through a table of counting wrappers around the context's functions).
#include "catch_amalgamated.hpp"

#include "gl_test_context.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_vdp_renderer.hpp>
#include <gpu/gl/vdp2_gl_backend.hpp>

#include <ymir/hw/vdp/vdp_configs.hpp>
#include <ymir/hw/vdp/vdp_state.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using brimir::gpu::Vdp1Mode;
using brimir::gpu::gl::GlContextCurrent;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlVDPRenderer;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::OpenGlContext;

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

#define BRIMIR_COUNTED_TAG(type, name) struct name##Tag {};
BRIMIR_GL_FUNCTIONS(BRIMIR_COUNTED_TAG)
#undef BRIMIR_COUNTED_TAG

// `real` with every function counted. The wrappers are global: one counting table at a time.
GlFunctions CountingTable(const GlFunctions &real) {
    GlFunctions counting;
#define BRIMIR_COUNTED_ENTRY(type, name)                                                                              \
    Counted<type, name##Tag>::real = real.name;                                                                       \
    counting.name = &Counted<type, name##Tag>::Call;
    BRIMIR_GL_FUNCTIONS(BRIMIR_COUNTED_ENTRY)
#undef BRIMIR_COUNTED_ENTRY
    return counting;
}

// A renderer over its own VDP state, logging into `log`.
struct Renderer {
    std::unique_ptr<ymir::vdp::VDPState> state = std::make_unique<ymir::vdp::VDPState>();
    ymir::vdp::config::VDP2DebugRender debug{};
    ymir::vdp::config::VDP2AccessPatternsConfig access{};
    std::vector<std::string> log;
    std::unique_ptr<GlVDPRenderer> renderer = std::make_unique<GlVDPRenderer>(*state, debug, access);

    Renderer() {
        renderer->SetLog([this](const std::string &line) { log.push_back(line); });
    }

    size_t LinesWith(const std::string &text) const {
        return static_cast<size_t>(std::count_if(log.begin(), log.end(), [&](const std::string &line) {
            return line.find(text) != std::string::npos;
        }));
    }
};

} // namespace

TEST_CASE("GL renderer: attach creates the VDP2 back half at 1x with VDP1 in software", "[gl]") {
    auto context = OpenGlContext();
    {
        Renderer r;
        r.renderer->SetVdp1Mode(Vdp1Mode::Gpu); // the attach keeps VDP1 in software all the same
        std::string error;
        const bool attached = r.renderer->AttachContext(context->Gl(), 1, error);
        INFO(error);
        REQUIRE(attached);
        CHECK(r.renderer->Attached());
        CHECK_FALSE(r.renderer->BackHalfLost());
        CHECK_FALSE(r.renderer->GpuVdp1());
        CHECK(r.renderer->RequestedVdp1Mode() == Vdp1Mode::Software);
        CHECK(r.renderer->InternalScale() == 1);
        REQUIRE(r.renderer->Backend() != nullptr);
        CHECK(r.renderer->Backend()->Ok());
        CHECK(r.renderer->Backend()->Scale() == 1);
        CHECK(r.renderer->CompositeBuffer() != 0);
        CHECK(r.renderer->CompositeBuffer() == r.renderer->Backend()->CompositeBuffer());
        CHECK(r.renderer->Backend()->CompositeWidth() == 0); // nothing recorded yet
        CHECK(r.renderer->Backend()->CompositeHeight() == 0);
        CHECK_FALSE(r.renderer->HasPendingFrame());
        CHECK(r.LinesWith("VDP1 on the GPU unavailable") == 0); // never asked for

        r.renderer->DetachContext(false);
        CHECK_FALSE(r.renderer->Attached());
        CHECK(r.renderer->CompositeBuffer() == 0);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL renderer: an internal resolution above 1x stays at 1x", "[gl]") {
    auto context = OpenGlContext();
    {
        Renderer r;
        std::string error;
        REQUIRE(r.renderer->AttachContext(context->Gl(), 1, error));
        CHECK_FALSE(r.renderer->SetInternalScale(2));
        CHECK(r.renderer->InternalScale() == 1);
        CHECK(r.renderer->RequestedInternalScale() == 2);
        CHECK(r.renderer->Attached());
        CHECK_FALSE(r.renderer->BackHalfLost());
        CHECK(r.renderer->Backend()->Scale() == 1);
        CHECK(r.LinesWith("2x") == 1); // the refusal is logged
        CHECK(r.renderer->SetInternalScale(1));
        CHECK(r.renderer->InternalScale() == 1);

        // A request made while detached is kept for the attach, which makes 1x and says so.
        r.renderer->DetachContext(false);
        CHECK(r.renderer->SetInternalScale(3));
        REQUIRE(r.renderer->AttachContext(context->Gl(), 1, error));
        CHECK(r.renderer->InternalScale() == 1);
        CHECK(r.LinesWith("requested 3x, using 1x") == 1);
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL renderer: the layer textures are integer textures with NEAREST filters", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Renderer r;
        std::string error;
        REQUIRE(r.renderer->AttachContext(gl, 1, error));
        const auto textures = r.renderer->Backend()->TexturesForTest();
        CHECK(textures.size() == 5);
        for (const auto &texture : textures) {
            INFO(texture.name);
            REQUIRE(texture.texture != 0);
            gl.glBindTexture(texture.target, texture.texture);
            GLint minFilter = 0, magFilter = 0, maxLevel = -1, immutable = 0;
            gl.glGetTexParameteriv(texture.target, GL_TEXTURE_MIN_FILTER, &minFilter);
            gl.glGetTexParameteriv(texture.target, GL_TEXTURE_MAG_FILTER, &magFilter);
            gl.glGetTexParameteriv(texture.target, GL_TEXTURE_MAX_LEVEL, &maxLevel);
            gl.glGetTexParameteriv(texture.target, GL_TEXTURE_IMMUTABLE_FORMAT, &immutable);
            gl.glBindTexture(texture.target, 0);
            CHECK(minFilter == GL_NEAREST);
            CHECK(magFilter == GL_NEAREST);
            CHECK(maxLevel == 0);
            CHECK(immutable == GL_TRUE);
        }
        r.renderer->DetachContext(false);
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL renderer: destroyed with no context current, it makes no GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions counting = CountingTable(context->Gl());
    {
        Renderer r;
        std::string error;
        g_glCalls = 0;
        REQUIRE(r.renderer->AttachContext(counting, 1, error));
        REQUIRE(g_glCalls > 0); // the back half calls GL through the table it was given

        context->ReleaseCurrent();
        REQUIRE_FALSE(GlContextCurrent());
        g_glCalls = 0;
        r.renderer.reset();
        CHECK(g_glCalls == 0);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
        CHECK(r.LinesWith("without a current GL context") == 1);
    }
    // The objects were left to the context, which frees them now.
    REQUIRE(context->MakeCurrent());
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL renderer: abandoning the context makes no GL call and detaches", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions counting = CountingTable(context->Gl());
    {
        Renderer r;
        std::string error;
        REQUIRE(r.renderer->AttachContext(counting, 1, error));

        g_glCalls = 0;
        r.renderer->AbandonContext();
        CHECK(g_glCalls == 0);
        CHECK_FALSE(r.renderer->Attached());
        CHECK(r.renderer->Backend() == nullptr);
        CHECK(r.renderer->CompositeBuffer() == 0);
        r.renderer.reset();
        CHECK(g_glCalls == 0);
        CHECK(r.LinesWith("without a current GL context") == 0); // nothing was left to forget
    }
    CloseAndCheckGlErrors(context);
}
