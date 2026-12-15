// The OpenGL VDP renderer (gpu/gl/gl_vdp_renderer.hpp) and its VDP2 back half (gpu/gl/vdp2_gl_backend.hpp) on a
// headless context ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): the attach at 1x with
// VDP1 in software, the texture filters, no GL call from a back half destroyed without a current context, with another
// context current or abandoned (counted through a table of counting wrappers around the context's functions), the
// out-of-memory paths (faults injected through that table), and frames recorded by the back half against the software
// renderer's (the scene writer of vdp2_scene.hpp driving both renderers), also with GL state left behind by a frontend,
// with a composite clear inside a frame and back to back.
#include "catch_amalgamated.hpp"

#include "gl_test_context.hpp"
#include "vdp2_scene.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_vdp_renderer.hpp>
#include <gpu/gl/vdp2_gl_backend.hpp>

#include <ymir/hw/vdp/renderer/vdp_renderer_sw.hpp>
#include <ymir/hw/vdp/vdp_configs.hpp>
#include <ymir/hw/vdp/vdp_state.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using brimir::gpu::Vdp1Mode;
using brimir::gpu::gl::GlContextCurrent;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlVDPRenderer;
using brimir::gpu::gl::HeadlessGlContext;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::OpenGlContext;
using brimir::test::ReadGlComposite;
using brimir::test::Vdp2Scene;
using brimir::test::Vdp2SceneWriter;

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

// What a faulting table (FaultingTable) injects, as a driver would raise it, and the names it saw created. The calls
// themselves go to the context.
struct Faults {
    // An error flag glGetError answers before the context's (one a caller left set, or a fault below)
    GLenum error = GL_NO_ERROR;
    // GL_OUT_OF_MEMORY after every glTexStorage2D (the colour calculation window's allocation)
    bool texStorage2DOutOfMemory = false;
    // GL_OUT_OF_MEMORY after every glBufferData with GL_STREAM_DRAW (the arena's)
    bool arenaOutOfMemory = false;
    std::vector<GLuint> buffers, textures, programs;
};
Faults g_faults;

GLenum BRIMIR_GL_APIENTRY FaultingGetError() {
    ++g_glCalls;
    const GLenum fault = std::exchange(g_faults.error, GLenum{GL_NO_ERROR});
    return fault != GL_NO_ERROR ? fault : Counted<PFNGLGETERRORPROC, glGetErrorTag>::real();
}

void BRIMIR_GL_APIENTRY FaultingTexStorage2D(GLenum target, GLsizei levels, GLenum format, GLsizei width,
                                             GLsizei height) {
    Counted<PFNGLTEXSTORAGE2DPROC, glTexStorage2DTag>::Call(target, levels, format, width, height);
    if (g_faults.texStorage2DOutOfMemory) {
        g_faults.error = GL_OUT_OF_MEMORY;
    }
}

void BRIMIR_GL_APIENTRY FaultingBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage) {
    Counted<PFNGLBUFFERDATAPROC, glBufferDataTag>::Call(target, size, data, usage);
    if (g_faults.arenaOutOfMemory && usage == GL_STREAM_DRAW) {
        g_faults.error = GL_OUT_OF_MEMORY;
    }
}

void BRIMIR_GL_APIENTRY FaultingGenBuffers(GLsizei n, GLuint *buffers) {
    Counted<PFNGLGENBUFFERSPROC, glGenBuffersTag>::Call(n, buffers);
    g_faults.buffers.insert(g_faults.buffers.end(), buffers, buffers + n);
}

void BRIMIR_GL_APIENTRY FaultingGenTextures(GLsizei n, GLuint *textures) {
    Counted<PFNGLGENTEXTURESPROC, glGenTexturesTag>::Call(n, textures);
    g_faults.textures.insert(g_faults.textures.end(), textures, textures + n);
}

GLuint BRIMIR_GL_APIENTRY FaultingCreateProgram() {
    const GLuint program = Counted<PFNGLCREATEPROGRAMPROC, glCreateProgramTag>::Call();
    g_faults.programs.push_back(program);
    return program;
}

// CountingTable(real) with g_faults' faults (none yet: reset here).
GlFunctions FaultingTable(const GlFunctions &real) {
    g_faults = {};
    GlFunctions faulting = CountingTable(real);
    faulting.glGetError = FaultingGetError;
    faulting.glTexStorage2D = FaultingTexStorage2D;
    faulting.glBufferData = FaultingBufferData;
    faulting.glGenBuffers = FaultingGenBuffers;
    faulting.glGenTextures = FaultingGenTextures;
    faulting.glCreateProgram = FaultingCreateProgram;
    return faulting;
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

// VDP2 registers and the VRAM places of the scenes below (test_gpu_vdp2_scenes.cpp has the full set)
constexpr uint32_t TVMD = 0x000, RAMCTL = 0x00E, CYCA0L = 0x010, CYCA0U = 0x012, CYCA1L = 0x014, CYCA1U = 0x016,
                   CYCB0L = 0x018, CYCB0U = 0x01A, CYCB1L = 0x01C, CYCB1U = 0x01E, BGON = 0x020, CHCTLA = 0x028,
                   BKTAU = 0x0AC, BKTAL = 0x0AE, PRINA = 0x0F8;
constexpr uint16_t kDisp = 0x8000, kBDCLMD = 0x0100;
constexpr uint32_t kBackAddress = 0x7FFF0;

void BackColor(Vdp2SceneWriter &w, uint16_t color) {
    w.VRAM16(kBackAddress, color);
    w.Reg(BKTAU, static_cast<uint16_t>((kBackAddress >> 17) & 7));
    w.Reg(BKTAL, static_cast<uint16_t>((kBackAddress >> 1) & 0xFFFF));
}

// NBG0 alone: a 512x256 bitmap of 256 colours (random bytes at VRAM 0, bank A, read in every slot of that bank) over a
// back screen of one colour, with random CRAM (mode 0), 320x224.
Vdp2Scene BitmapNBGScene(uint16_t tvmd = kDisp) {
    Vdp2Scene scene;
    scene.setup = [tvmd](Vdp2SceneWriter &w) {
        std::mt19937 rng{7};
        w.Reg(TVMD, tvmd);
        w.Reg(RAMCTL, 0);
        BackColor(w, 0x1234);
        for (uint32_t a = 0; a < 0x1000; a += 2) {
            w.CRAM16(a, static_cast<uint16_t>(rng()));
        }
        for (uint32_t reg : {CYCA0L, CYCA0U, CYCA1L, CYCA1U}) {
            w.Reg(reg, 0x4444);
        }
        for (uint32_t reg : {CYCB0L, CYCB1L}) {
            w.Reg(reg, 0x0FFF);
        }
        for (uint32_t reg : {CYCB0U, CYCB1U}) {
            w.Reg(reg, 0xFFFF);
        }
        for (uint32_t a = 0; a < 512 * 256; a += 2) {
            w.VRAM16(a, static_cast<uint16_t>(rng()));
        }
        w.Reg(CHCTLA, (1u << 4) | (1u << 1)); // 256 colours, bitmap, 512x256
        w.Reg(PRINA, 4);
        w.Reg(BGON, 0x0001);
    };
    return scene;
}

struct Frame {
    std::vector<uint32_t> pixels; // packed XBGR, width x height
    uint32_t width = 0, height = 0;
};

// Runs `scene` through the software renderer and the GL renderer (attached at 1x on `context`) with the same writes,
// records each GL frame (RecordPendingFrame; `beforeRecord(frame)` first, `afterRecord(frame, renderer)` after) and
// checks every frame equal to software's in RGB; with `backToBack`, only the last frame is read back and compared, so
// the frames are recorded with no wait between them (one glFinish, at the end). Returns the software frames.
std::vector<Frame> CompareWithSoftware(HeadlessGlContext &context, const Vdp2Scene &scene,
                                       const std::function<void(uint32_t frame)> &beforeRecord = {},
                                       const std::function<void(uint32_t frame, GlVDPRenderer &)> &afterRecord = {},
                                       bool backToBack = false) {
    const GlFunctions &gl = context.Gl();
    std::vector<Frame> frames;

    auto swState = std::make_unique<ymir::vdp::VDPState>();
    ymir::vdp::config::VDP2DebugRender swDebug{};
    ymir::vdp::config::VDP2AccessPatternsConfig access{};
    auto software = std::make_unique<ymir::vdp::SoftwareVDPRenderer>(*swState, swDebug, access);
    Frame capture;
    software->SwCallbacks.FrameComplete.Rebind(&capture, [](uint32 *fb, uint32 w, uint32 h, void *ctx) {
        auto &out = *static_cast<Frame *>(ctx);
        out.pixels.assign(fb, fb + static_cast<size_t>(w) * h);
        out.width = w;
        out.height = h;
    });

    Renderer r;
    uint32_t gpuWidth = 0, gpuHeight = 0;
    r.renderer->FrameReady = [&](uint32_t w, uint32_t h) {
        gpuWidth = w;
        gpuHeight = h;
    };
    std::string error;
    const bool attached = r.renderer->AttachContext(gl, 1, error);
    INFO(error);
    REQUIRE(attached);

    Vdp2SceneWriter writer{scene.enhancements};
    writer.Attach(*swState, *software);
    writer.Attach(*r.state, *r.renderer);
    if (scene.setup) {
        scene.setup(writer);
    }
    for (uint32_t frame = 0; frame < scene.frames; ++frame) {
        CAPTURE(frame);
        writer.RunFrame(scene.onLine, 0, UINT32_MAX, scene.blanking);
        REQUIRE(r.renderer->HasPendingFrame());
        if (beforeRecord) {
            beforeRecord(frame);
        }
        // The context number is ignored (one arena): any value will do.
        REQUIRE(r.renderer->RecordPendingFrame(frame));
        if (afterRecord) {
            afterRecord(frame, *r.renderer);
        }
        REQUIRE(capture.width != 0);
        REQUIRE(gpuWidth == capture.width);
        REQUIRE(gpuHeight == capture.height);
        CHECK(r.renderer->Backend()->CompositeWidth() == capture.width);
        CHECK(r.renderer->Backend()->CompositeHeight() == capture.height);
        if (backToBack && frame + 1 < scene.frames) {
            frames.push_back(capture);
            continue;
        }

        const std::vector<uint32_t> gpu =
            ReadGlComposite(gl, r.renderer->CompositeBuffer(), capture.width * capture.height);
        REQUIRE(gpu.size() == capture.pixels.size());
        uint32_t diffs = 0;
        std::ostringstream first;
        for (size_t i = 0; i < gpu.size(); ++i) {
            if ((gpu[i] & 0xFFFFFF) != (capture.pixels[i] & 0xFFFFFF) && diffs++ == 0) {
                first << "first at (" << i % capture.width << ", " << i / capture.width << "): software 0x" << std::hex
                      << std::setw(6) << std::setfill('0') << (capture.pixels[i] & 0xFFFFFF) << ", GL 0x"
                      << std::setw(6) << (gpu[i] & 0xFFFFFF);
            }
        }
        INFO(diffs << " pixels differ; " << first.str());
        CHECK(diffs == 0);
        frames.push_back(capture);
    }
    CHECK(r.LinesWith("OpenGL VDP2 uploads: buffer orphaning") == 1); // the first Record's, once
    r.renderer->DetachContext(false);
    for (const std::string &line : r.log) {
        UNSCOPED_INFO(line);
    }
    return frames;
}

// Distinct RGB colours of a frame's rows [y0, y1), up to 64.
size_t DistinctColors(const Frame &frame, uint32_t y0, uint32_t y1) {
    std::vector<uint32_t> colors;
    for (uint32_t y = y0; y < y1 && y < frame.height; ++y) {
        for (uint32_t x = 0; x < frame.width && colors.size() < 64; ++x) {
            const uint32_t c = frame.pixels[size_t{y} * frame.width + x] & 0xFFFFFF;
            if (std::find(colors.begin(), colors.end(), c) == colors.end()) {
                colors.push_back(c);
            }
        }
    }
    return colors.size();
}

// Runs one frame on `writer` (with `r`'s renderer attached to it, and attached to a context) and records it: false when
// recording failed.
bool RecordFrame(Renderer &r, Vdp2SceneWriter &writer,
                 const std::function<void(Vdp2SceneWriter &, uint32_t)> &onLine = {}) {
    writer.RunFrame(onLine);
    REQUIRE(r.renderer->HasPendingFrame());
    return r.renderer->RecordPendingFrame(0);
}

// What the composite holds after the last recorded frame.
Frame CompositeFrame(const GlFunctions &gl, GlVDPRenderer &renderer) {
    Frame frame;
    frame.width = renderer.Backend()->CompositeWidth();
    frame.height = renderer.Backend()->CompositeHeight();
    frame.pixels = ReadGlComposite(gl, renderer.CompositeBuffer(), frame.width * frame.height);
    return frame;
}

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

// Review Minor 2: a back half deletes its objects only on the context it was created on. Destroyed while another
// context is current (a re-attach on a new context without AbandonContext first), its names would be another context's.
TEST_CASE("GL renderer: destroyed with another context current, it makes no GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions counting = CountingTable(context->Gl());
    {
        Renderer r;
        std::string error;
        REQUIRE(r.renderer->AttachContext(counting, 1, error));

        // Current from its creation on
        std::string reason;
        auto other = HeadlessGlContext::Create(reason);
        INFO(reason);
        REQUIRE(other != nullptr);
        REQUIRE(GlContextCurrent());
        g_glCalls = 0;
        r.renderer.reset();
        CHECK(g_glCalls == 0);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
        CHECK(r.LinesWith("while another GL context is current") == 1);
        other.reset();
    }
    // The objects were left to the first context, which frees them now.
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
        SECTION("then destroyed") {
            r.renderer.reset();
            CHECK(g_glCalls == 0);
            CHECK(r.LinesWith("without a current GL context") == 0); // nothing was left to forget
        }
        // A context lost and replaced (the context here stands for the new one): the renderer attaches again, and a
        // frame renders.
        SECTION("then attached again") {
            REQUIRE(r.renderer->AttachContext(counting, 1, error));
            Vdp2SceneWriter writer;
            writer.Attach(*r.state, *r.renderer);
            BitmapNBGScene().setup(writer);
            CHECK(RecordFrame(r, writer));
            CHECK(DistinctColors(CompositeFrame(context->Gl(), *r.renderer), 0, 224) >= 16);
            r.renderer->DetachContext(false);
        }
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Review T2: the attach checks GL_OUT_OF_MEMORY after its own allocations only. A flag the caller left set is taken
// first (logged) and fails nothing.
TEST_CASE("GL renderer: an error flag the caller left set does not fail the attach", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        Renderer r;
        std::string error;
        g_faults.error = GL_OUT_OF_MEMORY;
        const bool attached = r.renderer->AttachContext(faulting, 1, error);
        INFO(error);
        CHECK(attached);
        CHECK(r.LinesWith("left set") == 1);
        CHECK(r.LinesWith("0x0505") == 1);
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Review T2: the creation failure path (2c's fallback to software depends on it). The colour calculation window's
// allocation raises GL_OUT_OF_MEMORY: the attach fails with it, the renderer is not attached, none of the buffers,
// textures and programs the back half created is left in the context, and destroying the renderer makes no GL call.
TEST_CASE("GL renderer: a creation that runs out of memory leaves nothing behind", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    // Not in the loader's list (the renderer never asks)
    const auto isBuffer = reinterpret_cast<PFNGLISBUFFERPROC>(context->ProcAddress()("glIsBuffer"));
    const auto isTexture = reinterpret_cast<PFNGLISTEXTUREPROC>(context->ProcAddress()("glIsTexture"));
    const auto isProgram = reinterpret_cast<PFNGLISPROGRAMPROC>(context->ProcAddress()("glIsProgram"));
    REQUIRE(isBuffer != nullptr);
    REQUIRE(isTexture != nullptr);
    REQUIRE(isProgram != nullptr);
    {
        Renderer r;
        std::string error;
        g_faults.texStorage2DOutOfMemory = true;
        CHECK_FALSE(r.renderer->AttachContext(faulting, 1, error));
        g_faults.texStorage2DOutOfMemory = false;
        CAPTURE(error);
        CHECK(error.find("GL_OUT_OF_MEMORY") != std::string::npos);
        CHECK_FALSE(r.renderer->Attached());
        CHECK(r.renderer->Backend() == nullptr);
        CHECK(r.renderer->CompositeBuffer() == 0);

        // The failure came after every allocation: everything was created, and is gone.
        CHECK(g_faults.buffers.size() == 10);
        CHECK(g_faults.textures.size() == 5);
        CHECK(g_faults.programs.size() == 4);
        for (const GLuint buffer : g_faults.buffers) {
            CHECK_FALSE(isBuffer(buffer));
        }
        for (const GLuint texture : g_faults.textures) {
            CHECK_FALSE(isTexture(texture));
        }
        for (const GLuint program : g_faults.programs) {
            CHECK_FALSE(isProgram(program));
        }

        g_glCalls = 0;
        r.renderer.reset();
        CHECK(g_glCalls == 0);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// The upload path line is information, not a failure: with an info log set it goes there (the libretro core logs it at
// INFO), not to the log (WARN). Set after an attach it reaches that back half; a new back half logs the line again
// with its first Record.
TEST_CASE("GL renderer: the upload path line goes to the info log", "[gl]") {
    auto context = OpenGlContext();
    {
        Renderer r;
        std::vector<std::string> info;
        const std::string line = "OpenGL VDP2 uploads: buffer orphaning";
        const auto infoLines = [&] { return std::count(info.begin(), info.end(), line); };
        std::string error;
        REQUIRE(r.renderer->AttachContext(context->Gl(), 1, error));
        r.renderer->SetInfoLog([&info](const std::string &text) { info.push_back(text); });
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        CHECK(RecordFrame(r, writer));
        CHECK(RecordFrame(r, writer));
        CHECK(infoLines() == 1);

        r.renderer->DetachContext(false);
        REQUIRE(r.renderer->AttachContext(context->Gl(), 1, error));
        CHECK(RecordFrame(r, writer));
        CHECK(infoLines() == 2);
        CHECK(r.LinesWith("buffer orphaning") == 0);
        r.renderer->DetachContext(false);
        for (const std::string &text : r.log) {
            UNSCOPED_INFO(text);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Review Minor 4: an arena that cannot grow fails the frame (the next one uploads everything again), logged once until
// a growth succeeds. Three frames fail, one records (the arena grows to all of VRAM), one with more uploads than that
// (each line writes 32 words of the bitmap below it: a batch per line) fails, logged again, and the next records.
TEST_CASE("GL renderer: an arena that cannot grow is logged once until it grows", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        Renderer r;
        std::string error;
        REQUIRE(r.renderer->AttachContext(faulting, 1, error));
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        const auto lineWrites = [rng = std::mt19937{17}](Vdp2SceneWriter &w, uint32_t y) mutable {
            for (uint32_t k = 0; k < 32; ++k) {
                const uint32_t row = (y + 1 + k / 2) % 256;
                w.VRAM16(row * 512 + (k % 2) * 256 + (y % 128) * 2, static_cast<uint16_t>(rng()));
            }
        };
        const std::string failure = "upload arena";

        g_faults.arenaOutOfMemory = true;
        for (int i = 0; i < 3; ++i) {
            CHECK_FALSE(RecordFrame(r, writer));
        }
        CHECK(r.LinesWith(failure) == 1);
        g_faults.arenaOutOfMemory = false;
        CHECK(RecordFrame(r, writer));
        CHECK(r.renderer->Backend()->ArenaSizeForTest() > 512 * 1024); // all of VRAM again

        g_faults.arenaOutOfMemory = true;
        CHECK_FALSE(RecordFrame(r, writer, lineWrites));
        CHECK(r.LinesWith(failure) == 2);
        g_faults.arenaOutOfMemory = false;
        CHECK(RecordFrame(r, writer));
        CHECK(r.renderer->Backend()->ArenaSizeForTest() > 512 * 1024);
        CHECK(DistinctColors(CompositeFrame(context->Gl(), *r.renderer), 0, 224) >= 16);
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL renderer: a frame of one NBG equals the software frame", "[gl]") {
    auto context = OpenGlContext();
    {
        const std::vector<Frame> frames = CompareWithSoftware(*context, BitmapNBGScene());
        REQUIRE(frames.size() == 2);
        CHECK(DistinctColors(frames.back(), 0, frames.back().height) >= 16); // not a blank frame
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 1: GL state a frontend leaves behind on the shared context. Before each frame is recorded, a sampler
// object with LINEAR filters is bound to texture units 0-7 (it would override the textures' NEAREST filters and leave
// the integer textures incomplete), stray textures (2D and 2D array) to those units and a stray image to image units
// 0-7, with unit 5 left active, a stray program is in use and a stray buffer is bound to storage buffer bindings 0-7.
TEST_CASE("GL renderer: a frame survives a dirty context", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    // Not in the loader's list (the renderer creates no sampler object)
    const auto genSamplers = reinterpret_cast<PFNGLGENSAMPLERSPROC>(context->ProcAddress()("glGenSamplers"));
    const auto deleteSamplers = reinterpret_cast<PFNGLDELETESAMPLERSPROC>(context->ProcAddress()("glDeleteSamplers"));
    const auto samplerParameteri =
        reinterpret_cast<PFNGLSAMPLERPARAMETERIPROC>(context->ProcAddress()("glSamplerParameteri"));
    REQUIRE(genSamplers != nullptr);
    REQUIRE(deleteSamplers != nullptr);
    REQUIRE(samplerParameteri != nullptr);
    GLuint sampler = 0;
    genSamplers(1, &sampler);
    samplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    samplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    const GLuint shader = gl.glCreateShader(GL_COMPUTE_SHADER);
    const char *source = "#version 430 core\nlayout(local_size_x = 1) in;\nvoid main() {}\n";
    gl.glShaderSource(shader, 1, &source, nullptr);
    gl.glCompileShader(shader);
    const GLuint program = gl.glCreateProgram();
    gl.glAttachShader(program, shader);
    gl.glLinkProgram(program);
    gl.glDeleteShader(shader);
    GLint linked = GL_FALSE;
    gl.glGetProgramiv(program, GL_LINK_STATUS, &linked);
    REQUIRE(linked == GL_TRUE);

    GLuint stray = 0;
    gl.glGenBuffers(1, &stray);
    gl.glBindBuffer(GL_COPY_WRITE_BUFFER, stray);
    gl.glBufferData(GL_COPY_WRITE_BUFFER, 256, nullptr, GL_STATIC_DRAW);
    gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);

    // Integer formats, as the back half's: a stray binding a pass leaves in place shows as a wrong picture
    GLuint strayTextures[2] = {};
    gl.glGenTextures(2, strayTextures);
    gl.glBindTexture(GL_TEXTURE_2D, strayTextures[0]);
    gl.glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 4, 4);
    gl.glBindTexture(GL_TEXTURE_2D, 0);
    gl.glBindTexture(GL_TEXTURE_2D_ARRAY, strayTextures[1]);
    gl.glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8UI, 4, 4, 2);
    gl.glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    {
        const std::vector<Frame> frames = CompareWithSoftware(*context, BitmapNBGScene(), [&](uint32_t) {
            for (GLuint unit = 0; unit < 8; ++unit) {
                gl.glBindSampler(unit, sampler);
                gl.glBindBufferBase(GL_SHADER_STORAGE_BUFFER, unit, stray);
                gl.glActiveTexture(GL_TEXTURE0 + unit);
                gl.glBindTexture(GL_TEXTURE_2D, strayTextures[0]);
                gl.glBindTexture(GL_TEXTURE_2D_ARRAY, strayTextures[1]);
                gl.glBindImageTexture(unit, strayTextures[0], 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
            }
            gl.glActiveTexture(GL_TEXTURE5);
            gl.glUseProgram(program);
        });
        REQUIRE(frames.size() == 2);
        CHECK(DistinctColors(frames.back(), 0, frames.back().height) >= 16);
    }
    gl.glUseProgram(0);
    for (GLuint unit = 0; unit < 8; ++unit) {
        gl.glBindSampler(unit, 0);
        gl.glActiveTexture(GL_TEXTURE0 + unit);
        gl.glBindTexture(GL_TEXTURE_2D, 0);
        gl.glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        gl.glBindImageTexture(unit, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R32UI);
    }
    gl.glActiveTexture(GL_TEXTURE0);
    deleteSamplers(1, &sampler);
    gl.glDeleteProgram(program);
    gl.glDeleteBuffers(1, &stray);
    gl.glDeleteTextures(2, strayTextures);
    CloseAndCheckGlErrors(context);
}

// The last of three frames changes the resolution at line 100 (to the one it has), which clears the composite inside
// the frame (Vdp2FrameRecord::clears) after the rows above it were composed, to the back colour (BDCLMD) that changes
// between frames. The first frame starts with the attach's clear (Vdp2FrameRecord::clearComposite).
TEST_CASE("GL renderer: a composite clear in the frame", "[gl]") {
    auto context = OpenGlContext();
    {
        Vdp2Scene scene = BitmapNBGScene(kDisp | kBDCLMD);
        scene.frames = 3;
        scene.blanking = [frame = 0u](Vdp2SceneWriter &w) mutable {
            w.VRAM16(kBackAddress, static_cast<uint16_t>(0x1234 + 0x0421 * ++frame));
        };
        scene.onLine = [frame = 0u](Vdp2SceneWriter &w, uint32_t y) mutable {
            if (y == 0) {
                ++frame;
            }
            if (frame == 3 && y == 100) {
                w.SetResolution(320, 224, false);
            }
        };
        const std::vector<Frame> frames = CompareWithSoftware(*context, scene);
        REQUIRE(frames.size() == 3);
        // Software's rows above the clear hold its colour alone; the rows below show the NBG
        CHECK(DistinctColors(frames.back(), 0, 100) == 1);
        CHECK(DistinctColors(frames.back(), 100, frames.back().height) >= 16);
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 3: a frame that uploads more than the arena holds so far. Frame 0 uploads all of VRAM and CRAM and sizes
// the arena, frame 1 uploads nothing; frame 2 writes one word into each of 32 VRAM chunks (256 bytes each) of the
// bitmap rows just below every line, so each line is a batch with its own parameter snapshots and 8 KiB of VRAM
// snapshots (several times frame 0's upload): the arena grows, and every frame equals software's.
TEST_CASE("GL renderer: the arena grows for a frame that uploads more than the frames before", "[gl]") {
    auto context = OpenGlContext();
    {
        Vdp2Scene scene = BitmapNBGScene();
        scene.frames = 3;
        scene.onLine = [frame = 0u, rng = std::mt19937{11}](Vdp2SceneWriter &w, uint32_t y) mutable {
            if (y == 0) {
                ++frame;
            }
            if (frame != 3) {
                return;
            }
            for (uint32_t k = 0; k < 32; ++k) {
                // 512 bytes per bitmap row: two chunks per row, rows y + 1 to y + 16
                const uint32_t row = (y + 1 + k / 2) % 256;
                w.VRAM16(row * 512 + (k % 2) * 256 + (y % 128) * 2, static_cast<uint16_t>(rng()));
            }
        };
        std::vector<GLsizeiptr> arenaSizes;
        const std::vector<Frame> frames =
            CompareWithSoftware(*context, scene, {}, [&](uint32_t, GlVDPRenderer &renderer) {
                arenaSizes.push_back(renderer.Backend()->ArenaSizeForTest());
            });
        REQUIRE(frames.size() == 3);
        REQUIRE(arenaSizes.size() == 3);
        CAPTURE(arenaSizes[0], arenaSizes[1], arenaSizes[2]);
        CHECK(arenaSizes[0] > 512 * 1024); // all of VRAM
        CHECK(arenaSizes[1] == arenaSizes[0]);
        CHECK(arenaSizes[2] > 2 * arenaSizes[1]);
        CHECK(DistinctColors(frames.back(), 0, frames.back().height) >= 16);
    }
    CloseAndCheckGlErrors(context);
}

// Review Minor 7: frames recorded back to back, with no wait between them (only the last is read back: one glFinish).
// Each of five frames writes a word of the bitmap row below every eighth line (VRAM snapshots between batches, from
// an arena orphaned while earlier frames may still run) and clears the composite inside the frame at line 100 (a
// resolution change to the one it has), and between frames rewrites a band of 32 bitmap rows and the back colour
// (BDCLMD). The last frame shows the VRAM writes of every frame before it: it equals software's.
TEST_CASE("GL renderer: frames recorded back to back", "[gl]") {
    auto context = OpenGlContext();
    {
        Vdp2Scene scene = BitmapNBGScene(kDisp | kBDCLMD);
        scene.frames = 5;
        scene.blanking = [frame = 0u, rng = std::mt19937{5}](Vdp2SceneWriter &w) mutable {
            ++frame;
            w.VRAM16(kBackAddress, static_cast<uint16_t>(0x1234 + 0x0421 * frame));
            const uint32_t first = (frame * 32) % 256 * 512; // 512 bytes per bitmap row
            for (uint32_t a = first; a < first + 32 * 512; a += 2) {
                w.VRAM16(a, static_cast<uint16_t>(rng()));
            }
        };
        scene.onLine = [rng = std::mt19937{13}](Vdp2SceneWriter &w, uint32_t y) mutable {
            if (y == 100) {
                w.SetResolution(320, 224, false);
            }
            if (y % 8 == 0) {
                w.VRAM16((y + 1) % 256 * 512 + (y % 128) * 2, static_cast<uint16_t>(rng()));
            }
        };
        const std::vector<Frame> frames = CompareWithSoftware(*context, scene, {}, {}, true);
        REQUIRE(frames.size() == 5);
        // Software's rows above the clear hold its colour alone; the rows below show the NBG
        CHECK(DistinctColors(frames.back(), 0, 100) == 1);
        CHECK(DistinctColors(frames.back(), 100, frames.back().height) >= 16);
    }
    CloseAndCheckGlErrors(context);
}
