// The libretro OpenGL frame output (src/libretro/libretro_gl.hpp: RequestGlContext, GlOutput) on a headless context
// with a fake frontend ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): an environment
// answering GET_PREFERRED_HW_RENDER and SET_HW_RENDER, which fills the core's retro_hw_render_callback with a
// get_current_framebuffer answering a test framebuffer and a get_proc_address handing out the context's functions (or
// a GL_VERSION of its choosing, GL 4.x functions that trap or are missing, or every function counted per context
// generation). The modes (Compute on the 4.3 core context, DrawOnly at GL 3.3 or without the GL 4.x functions, None at
// GL 2.1), the renderer's frame and software frames drawn into the framebuffer, hidden frames drawing nothing, a
// context reset with no destroy before it (no call through the lost context's functions), the neutral GL state after
// a frame (decision 5) and the error flags a frontend left set (decision 10).
#include "catch_amalgamated.hpp"

#include "frame_output_reference.hpp"
#include "frame_path_cases.hpp"
#include "gl_test_context.hpp"
#include "gl_test_framebuffer.hpp"
#include "gl_trap_table.hpp"
#include "vdp2_scene.hpp"

#include <libretro_gl.hpp>

#include <brimir/peripheral_input.hpp>
#include <gpu/common/output_policy.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_state.hpp>
#include <gpu/gl/gl_vdp_renderer.hpp>

#include <ymir/hw/vdp/vdp_configs.hpp>
#include <ymir/hw/vdp/vdp_state.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

using brimir::Crosshair;
using brimir::CrosshairStyle;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlVDPRenderer;
using brimir::gpu::gl::HeadlessGlContext;
using brimir::libretro::GlFrameSettings;
using brimir::libretro::GlOutput;
using brimir::libretro::GlOutputMode;
using brimir::libretro::GlRequest;
using brimir::libretro::RequestGlContext;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::CountMismatches;
using brimir::test::CpuFramePath;
using brimir::test::FramePathCase;
using brimir::test::MakePatternFrame;
using brimir::test::OpenGlContext;
using brimir::test::ReadGlComposite;
using brimir::test::TestFramebuffer;
using brimir::test::ToXrgb;
using brimir::test::Vdp2Scene;
using brimir::test::Vdp2SceneWriter;

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// The fake frontend

enum class Gl4x {
    Real,    // the context's
    Trapped, // brimir::test::TrappedGlAddress: a call is counted and does nothing
    Missing, // get_proc_address answers null
};

struct FakeFrontend {
    // GET_PREFERRED_HW_RENDER is answered (with `preferred`)
    bool answersPreferred = true;
    unsigned preferred = RETRO_HW_CONTEXT_OPENGL_CORE;
    // SET_HW_RENDER: accepted; what it was given, and the core's struct (the frontend keeps a pointer to it)
    bool acceptsHwRender = true;
    int hwRenderCalls = 0;
    retro_hw_render_callback requested{};
    // get_current_framebuffer's answer
    GLuint framebuffer = 0;
    // get_proc_address: the context's getter, with GL_VERSION answered by `version` when set, the GL 4.x functions as
    // `gl4x` says, and with countingGeneration 0 or 1 every function counted in g_generationCalls[countingGeneration]
    brimir::gpu::gl::GlGetProcAddress real = nullptr;
    const char *version = nullptr;
    Gl4x gl4x = Gl4x::Real;
    int countingGeneration = -1;
    // glCreateShader answers 0 for a compute shader (a compute program that cannot be built)
    bool failComputeShaders = false;
    // Every object the core creates is recorded in g_created
    bool recordObjects = false;
    std::vector<std::string> log;

    size_t LinesWith(const std::string &text) const {
        return static_cast<size_t>(std::count_if(log.begin(), log.end(), [&](const std::string &line) {
            return line.find(text) != std::string::npos;
        }));
    }
};
FakeFrontend g_frontend;

// GL calls through the functions handed out while countingGeneration was 0 or 1 (one generation per context).
std::array<std::atomic<uint64_t>, 2> g_generationCalls{};

template <typename Pfn, typename Tag, int Generation>
struct Counted;

template <typename R, typename... Args, typename Tag, int Generation>
struct Counted<R(BRIMIR_GL_APIENTRY *)(Args...), Tag, Generation> {
    static inline R(BRIMIR_GL_APIENTRY *real)(Args...) = nullptr;
    static R BRIMIR_GL_APIENTRY Call(Args... args) {
        ++g_generationCalls[Generation];
        return real(args...);
    }
};

#define BRIMIR_COUNTED_TAG(type, name, tier) struct name##Tag {};
BRIMIR_GL_FUNCTIONS(BRIMIR_COUNTED_TAG)
#undef BRIMIR_COUNTED_TAG

// The counting wrapper of generation G for the function `name` at `real` (`real` itself for a function the core does
// not use).
template <int G>
void *CountingAddress(const char *name, void *real) {
#define BRIMIR_COUNTED_ADDRESS(type, fn, tier)                                                                        \
    if (std::strcmp(name, #fn) == 0) {                                                                                \
        Counted<type, fn##Tag, G>::real = reinterpret_cast<type>(real);                                               \
        return reinterpret_cast<void *>(&Counted<type, fn##Tag, G>::Call);                                            \
    }
    BRIMIR_GL_FUNCTIONS(BRIMIR_COUNTED_ADDRESS)
#undef BRIMIR_COUNTED_ADDRESS
    return real;
}

PFNGLGETSTRINGPROC g_realGetString = nullptr;

const GLubyte *BRIMIR_GL_APIENTRY FakeGetString(GLenum name) {
    if (name == GL_VERSION && g_frontend.version != nullptr) {
        return reinterpret_cast<const GLubyte *>(g_frontend.version);
    }
    return g_realGetString(name);
}

PFNGLCREATESHADERPROC g_realCreateShader = nullptr;

GLuint BRIMIR_GL_APIENTRY FakeCreateShader(GLenum type) {
    return type == GL_COMPUTE_SHADER ? 0 : g_realCreateShader(type);
}

// The objects the core created and deleted through the frontend's functions (recordObjects), by kind.
enum ObjectKind : size_t { kPrograms, kTextures, kBuffers, kVertexArrays, kFramebuffers, kObjectKinds };
std::array<std::vector<GLuint>, kObjectKinds> g_created;
std::array<std::vector<GLuint>, kObjectKinds> g_deleted;

PFNGLCREATEPROGRAMPROC g_realCreateProgram = nullptr;
PFNGLDELETEPROGRAMPROC g_realDeleteProgram = nullptr;
// glGen* and glDelete* of each kind but programs (one signature each)
std::array<PFNGLGENTEXTURESPROC, kObjectKinds> g_realGen{};
std::array<PFNGLDELETETEXTURESPROC, kObjectKinds> g_realDelete{};

GLuint BRIMIR_GL_APIENTRY RecordCreateProgram() {
    const GLuint program = g_realCreateProgram();
    g_created[kPrograms].push_back(program);
    return program;
}

void BRIMIR_GL_APIENTRY RecordDeleteProgram(GLuint program) {
    g_deleted[kPrograms].push_back(program);
    g_realDeleteProgram(program);
}

template <ObjectKind Kind>
void BRIMIR_GL_APIENTRY RecordGen(GLsizei n, GLuint *names) {
    g_realGen[Kind](n, names);
    g_created[Kind].insert(g_created[Kind].end(), names, names + n);
}

template <ObjectKind Kind>
void BRIMIR_GL_APIENTRY RecordDelete(GLsizei n, const GLuint *names) {
    g_deleted[Kind].insert(g_deleted[Kind].end(), names, names + n);
    g_realDelete[Kind](n, names);
}

// The recording wrapper of `name` at `real` (`real` itself for a function that neither creates nor deletes).
void *RecordingAddress(const char *name, void *real) {
    if (std::strcmp(name, "glCreateProgram") == 0) {
        g_realCreateProgram = reinterpret_cast<PFNGLCREATEPROGRAMPROC>(real);
        return reinterpret_cast<void *>(&RecordCreateProgram);
    }
    if (std::strcmp(name, "glDeleteProgram") == 0) {
        g_realDeleteProgram = reinterpret_cast<PFNGLDELETEPROGRAMPROC>(real);
        return reinterpret_cast<void *>(&RecordDeleteProgram);
    }
    struct Entry {
        const char *gen;
        const char *del;
        ObjectKind kind;
        PFNGLGENTEXTURESPROC genWrapper;
        PFNGLDELETETEXTURESPROC deleteWrapper;
    };
    static constexpr std::array<Entry, 4> kEntries{{
        {"glGenTextures", "glDeleteTextures", kTextures, &RecordGen<kTextures>, &RecordDelete<kTextures>},
        {"glGenBuffers", "glDeleteBuffers", kBuffers, &RecordGen<kBuffers>, &RecordDelete<kBuffers>},
        {"glGenVertexArrays", "glDeleteVertexArrays", kVertexArrays, &RecordGen<kVertexArrays>,
         &RecordDelete<kVertexArrays>},
        {"glGenFramebuffers", "glDeleteFramebuffers", kFramebuffers, &RecordGen<kFramebuffers>,
         &RecordDelete<kFramebuffers>},
    }};
    for (const Entry &e : kEntries) {
        if (std::strcmp(name, e.gen) == 0) {
            g_realGen[e.kind] = reinterpret_cast<PFNGLGENTEXTURESPROC>(real);
            return reinterpret_cast<void *>(e.genWrapper);
        }
        if (std::strcmp(name, e.del) == 0) {
            g_realDelete[e.kind] = reinterpret_cast<PFNGLDELETETEXTURESPROC>(real);
            return reinterpret_cast<void *>(e.deleteWrapper);
        }
    }
    return real;
}

retro_proc_address_t RETRO_CALLCONV FakeGetProcAddress(const char *name) {
    void *address = g_frontend.real(name);
    if (g_frontend.failComputeShaders && std::strcmp(name, "glCreateShader") == 0) {
        g_realCreateShader = reinterpret_cast<PFNGLCREATESHADERPROC>(address);
        address = reinterpret_cast<void *>(&FakeCreateShader);
    } else if (g_frontend.recordObjects && address != nullptr) {
        address = RecordingAddress(name, address);
    } else if (g_frontend.version != nullptr && std::strcmp(name, "glGetString") == 0) {
        g_realGetString = reinterpret_cast<PFNGLGETSTRINGPROC>(address);
        address = reinterpret_cast<void *>(&FakeGetString);
    } else if (void *trap = brimir::test::TrappedGlAddress(name); trap != nullptr && g_frontend.gl4x != Gl4x::Real) {
        address = g_frontend.gl4x == Gl4x::Trapped ? trap : nullptr;
    } else if (address != nullptr && g_frontend.countingGeneration == 0) {
        address = CountingAddress<0>(name, address);
    } else if (address != nullptr && g_frontend.countingGeneration == 1) {
        address = CountingAddress<1>(name, address);
    }
    return reinterpret_cast<retro_proc_address_t>(address);
}

uintptr_t RETRO_CALLCONV FakeCurrentFramebuffer() {
    return g_frontend.framebuffer;
}

bool RETRO_CALLCONV FakeEnvironment(unsigned cmd, void *data) {
    switch (cmd) {
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
        if (!g_frontend.answersPreferred) {
            return false;
        }
        *static_cast<unsigned *>(data) = g_frontend.preferred;
        return true;
    case RETRO_ENVIRONMENT_SET_HW_RENDER: {
        ++g_frontend.hwRenderCalls;
        auto *callback = static_cast<retro_hw_render_callback *>(data);
        g_frontend.requested = *callback;
        if (!g_frontend.acceptsHwRender) {
            return false;
        }
        callback->get_current_framebuffer = FakeCurrentFramebuffer;
        callback->get_proc_address = FakeGetProcAddress;
        return true;
    }
    default: return false;
    }
}

void RETRO_CALLCONV FakeLog(enum retro_log_level level, const char *format, ...) {
    (void)level;
    char text[4096];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    g_frontend.log.emplace_back(text);
}

void RETRO_CALLCONV NoContextCallback() {}

// A new frontend on `context` handing out `framebuffer`, with the request accepted.
void ConnectFrontend(const HeadlessGlContext &context, GLuint framebuffer) {
    g_frontend = {};
    g_frontend.real = context.ProcAddress();
    g_frontend.framebuffer = framebuffer;
    std::string reason;
    REQUIRE(RequestGlContext(FakeEnvironment, NoContextCallback, NoContextCallback, FakeLog, reason) ==
            GlRequest::Accepted);
}

void PrintLog() {
    for (const std::string &line : g_frontend.log) {
        UNSCOPED_INFO(line);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The renderer and its frames

// A renderer over its own VDP state, with the size of the frame it ended last.
struct Renderer {
    std::unique_ptr<ymir::vdp::VDPState> state = std::make_unique<ymir::vdp::VDPState>();
    ymir::vdp::config::VDP2DebugRender debug{};
    ymir::vdp::config::VDP2AccessPatternsConfig access{};
    std::unique_ptr<GlVDPRenderer> renderer = std::make_unique<GlVDPRenderer>(*state, debug, access);
    uint32_t width = 0, height = 0;
    Vdp2SceneWriter writer;

    Renderer() {
        renderer->FrameReady = [this](uint32_t w, uint32_t h) {
            width = w;
            height = h;
        };
        writer.Attach(*state, *renderer);
    }
};

// VDP2 registers and the VRAM places of the scene below (test_gl_vdp_renderer.cpp's BitmapNBGScene)
constexpr uint32_t TVMD = 0x000, RAMCTL = 0x00E, CYCA0L = 0x010, CYCA0U = 0x012, CYCA1L = 0x014, CYCA1U = 0x016,
                   CYCB0L = 0x018, CYCB0U = 0x01A, CYCB1L = 0x01C, CYCB1U = 0x01E, BGON = 0x020, CHCTLA = 0x028,
                   BKTAU = 0x0AC, BKTAL = 0x0AE, PRINA = 0x0F8;
constexpr uint16_t kDisp = 0x8000;
constexpr uint32_t kBackAddress = 0x7FFF0;

// NBG0 alone: a 512x256 bitmap of 256 colours (random bytes at VRAM 0) over a back screen of one colour, with random
// CRAM, 320x224.
void SetUpBitmapScene(Vdp2SceneWriter &w) {
    std::mt19937 rng{7};
    w.Reg(TVMD, kDisp);
    w.Reg(RAMCTL, 0);
    w.VRAM16(kBackAddress, 0x1234);
    w.Reg(BKTAU, static_cast<uint16_t>((kBackAddress >> 17) & 7));
    w.Reg(BKTAL, static_cast<uint16_t>((kBackAddress >> 1) & 0xFFFF));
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
}

// Changes the scene between frames (a different picture each time): a band of the bitmap rewritten.
void ChangeScene(Vdp2SceneWriter &w, uint32_t seed) {
    std::mt19937 rng{seed};
    const uint32_t first = (seed * 32) % 256 * 512;
    for (uint32_t a = first; a < first + 32 * 512; a += 2) {
        w.VRAM16(a, static_cast<uint16_t>(rng()));
    }
}

// The renderer's composite (its last recorded frame) as XRGB, `w` x `h`.
std::vector<uint32_t> CompositeXrgb(const GlFunctions &gl, GlVDPRenderer &renderer, uint32_t w, uint32_t h) {
    return ToXrgb(ReadGlComposite(gl, renderer.CompositeBuffer(), w * h));
}

// The framebuffer shows `expected` (XRGB, w x h), opaque.
void CheckShown(const TestFramebuffer &target, const std::vector<uint32_t> &expected, uint32_t w, uint32_t h) {
    bool opaque = false;
    REQUIRE(expected.size() == size_t{w} * h);
    CHECK(CountMismatches(target.ReadShown(w, h, opaque), expected, w) == 0);
    CHECK(opaque);
}

// Distinct colours of a frame, up to 64.
size_t DistinctColors(const std::vector<uint32_t> &pixels) {
    std::vector<uint32_t> colors;
    for (size_t i = 0; i < pixels.size() && colors.size() < 64; ++i) {
        if (std::find(colors.begin(), colors.end(), pixels[i] & 0xFFFFFF) == colors.end()) {
            colors.push_back(pixels[i] & 0xFFFFFF);
        }
    }
    return colors.size();
}

// ---------------------------------------------------------------------------------------------------------------------
// GL state

// A GL function the core's table does not hold (state a frontend may set), from the context's getter.
template <typename Pfn>
Pfn Extra(const HeadlessGlContext &context, const char *name) {
    return reinterpret_cast<Pfn>(context.ProcAddress()(name));
}

// The framebuffer filled with one colour (a sentinel the core must not draw over).
void Fill(const HeadlessGlContext &context, const TestFramebuffer &target, float r, float g, float b) {
    const GLfloat color[4] = {r, g, b, 1.0f};
    target.gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer);
    Extra<PFNGLCLEARBUFFERFVPROC>(context, "glClearBufferfv")(GL_COLOR, 0, color);
    target.gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
}

// What a frontend may leave bound or enabled when it calls retro_run, everything the core's work touches, on every
// unit (with `compute`, the image units and storage buffer bindings too), and another framebuffer bound.
struct DirtyState {
    DirtyState(const HeadlessGlContext &context, bool compute) : context(context), gl(context.Gl()) {
        Extra<PFNGLGENSAMPLERSPROC>(context, "glGenSamplers")(1, &sampler);
        Extra<PFNGLSAMPLERPARAMETERIPROC>(context, "glSamplerParameteri")(sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl.glGenTextures(1, &texture);
        gl.glBindTexture(GL_TEXTURE_2D, texture);
        gl.glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 4, 4);
        gl.glGenTextures(1, &arrayTexture);
        gl.glBindTexture(GL_TEXTURE_2D_ARRAY, arrayTexture);
        gl.glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8UI, 4, 4, 2);
        gl.glGenBuffers(1, &buffer);
        gl.glBindBuffer(GL_COPY_WRITE_BUFFER, buffer);
        gl.glBufferData(GL_COPY_WRITE_BUFFER, 256, nullptr, GL_DYNAMIC_COPY);
        gl.glGenVertexArrays(1, &vertexArray);
        other = std::make_unique<TestFramebuffer>(gl, 16, 16);
        Apply(compute);
    }
    ~DirtyState() {
        Extra<PFNGLDELETESAMPLERSPROC>(context, "glDeleteSamplers")(1, &sampler);
        gl.glDeleteTextures(1, &texture);
        gl.glDeleteTextures(1, &arrayTexture);
        gl.glDeleteBuffers(1, &buffer);
        gl.glDeleteVertexArrays(1, &vertexArray);
    }

    void Apply(bool compute) {
        for (GLuint unit = 0; unit < brimir::gpu::gl::kNeutralUnits; ++unit) {
            gl.glActiveTexture(GL_TEXTURE0 + unit);
            gl.glBindTexture(GL_TEXTURE_2D, texture);
            gl.glBindTexture(GL_TEXTURE_2D_ARRAY, arrayTexture);
            gl.glBindSampler(unit, sampler);
            if (compute) {
                gl.glBindImageTexture(unit, texture, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
                gl.glBindBufferBase(GL_SHADER_STORAGE_BUFFER, unit, buffer);
            }
        }
        gl.glActiveTexture(GL_TEXTURE5);
        for (const GLenum target : {GL_ARRAY_BUFFER, GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, GL_PIXEL_PACK_BUFFER,
                                    GL_PIXEL_UNPACK_BUFFER, GL_UNIFORM_BUFFER}) {
            gl.glBindBuffer(target, buffer);
        }
        if (compute) {
            gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
            gl.glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, buffer);
        }
        gl.glBindVertexArray(vertexArray);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, other->framebuffer);
        gl.glViewport(3, 5, 7, 9);
        for (const GLenum cap : {GL_SCISSOR_TEST, GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_DITHER, GL_FRAMEBUFFER_SRGB,
                                 GL_RASTERIZER_DISCARD, GL_STENCIL_TEST}) {
            gl.glEnable(cap);
        }
        gl.glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
    }

    const HeadlessGlContext &context;
    const GlFunctions &gl;
    GLuint sampler = 0, texture = 0, arrayTexture = 0, buffer = 0, vertexArray = 0;
    std::unique_ptr<TestFramebuffer> other;
};

// The neutral state of decision 5 after a frame drawn into `framebuffer` at w x h (`compute`: the image units and
// storage buffer bindings too).
void CheckNeutral(const GlFunctions &gl, GLuint framebuffer, uint32_t w, uint32_t h, bool compute) {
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
    CHECK(get(GL_DRAW_FRAMEBUFFER_BINDING) == static_cast<GLint>(framebuffer));
    CHECK(get(GL_READ_FRAMEBUFFER_BINDING) == static_cast<GLint>(framebuffer));
    for (const GLenum cap : {GL_SCISSOR_TEST, GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_DITHER, GL_FRAMEBUFFER_SRGB,
                             GL_RASTERIZER_DISCARD, GL_STENCIL_TEST}) {
        INFO("capability 0x" << std::hex << cap);
        CHECK(get(cap) == GL_FALSE);
    }
    std::array<GLint, 4> mask{};
    gl.glGetIntegerv(GL_COLOR_WRITEMASK, mask.data());
    CHECK(mask == std::array<GLint, 4>{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE});
    std::array<GLint, 4> viewport{};
    gl.glGetIntegerv(GL_VIEWPORT, viewport.data());
    CHECK(viewport == std::array<GLint, 4>{0, 0, static_cast<GLint>(w), static_cast<GLint>(h)});
    for (const GLenum binding : {GL_ARRAY_BUFFER_BINDING, GL_COPY_READ_BUFFER_BINDING, GL_COPY_WRITE_BUFFER_BINDING,
                                 GL_PIXEL_PACK_BUFFER_BINDING, GL_PIXEL_UNPACK_BUFFER_BINDING,
                                 GL_UNIFORM_BUFFER_BINDING}) {
        INFO("binding 0x" << std::hex << binding);
        CHECK(get(binding) == 0);
    }
    if (compute) {
        CHECK(get(GL_SHADER_STORAGE_BUFFER_BINDING) == 0);
        CHECK(get(GL_DISPATCH_INDIRECT_BUFFER_BINDING) == 0);
    }
    for (GLuint unit = 0; unit < brimir::gpu::gl::kNeutralUnits; ++unit) {
        INFO("unit " << unit);
        CHECK(getIndexed(GL_SAMPLER_BINDING, unit) == 0);
        if (compute) {
            CHECK(getIndexed(GL_IMAGE_BINDING_NAME, unit) == 0);
            CHECK(getIndexed(GL_SHADER_STORAGE_BUFFER_BINDING, unit) == 0);
        }
    }
    CHECK(get(GL_ACTIVE_TEXTURE) == GL_TEXTURE0);
    for (GLuint unit = 0; unit < brimir::gpu::gl::kNeutralUnits; ++unit) {
        INFO("unit " << unit);
        gl.glActiveTexture(GL_TEXTURE0 + unit);
        CHECK(get(GL_TEXTURE_BINDING_2D) == 0);
        CHECK(get(GL_TEXTURE_BINDING_2D_ARRAY) == 0);
    }
    gl.glActiveTexture(GL_TEXTURE0);
}

// An error flag set as a frontend's stray call would: with debug output off, so it is not one of the core's errors.
void LeaveErrorFlag(const GlFunctions &gl) {
    gl.glDisable(GL_DEBUG_OUTPUT);
    gl.glEnable(0x7FFF); // GL_INVALID_ENUM
    gl.glEnable(GL_DEBUG_OUTPUT);
}

// The bridge's frame for a frame path case (CpuFramePath: XRGB, crop and rotation applied) in rows `pitch` bytes apart,
// the padding filled with garbage.
std::vector<uint32_t> Pitched(const std::vector<uint32_t> &frame, uint32_t w, uint32_t h, uint32_t pitchPixels) {
    std::vector<uint32_t> out(size_t{pitchPixels} * h, 0xDEADBEEFu);
    for (uint32_t y = 0; y < h; ++y) {
        std::copy_n(frame.begin() + static_cast<ptrdiff_t>(size_t{y} * w), w,
                    out.begin() + static_cast<ptrdiff_t>(size_t{y} * pitchPixels));
    }
    return out;
}

// The names recorded in g_created of `kind`, each once (a name may be used again after a delete).
std::vector<GLuint> CreatedNames(size_t kind) {
    std::vector<GLuint> names = g_created[kind];
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

// How many of the names recorded in g_created were created more often than deleted, by kind: the objects not deleted.
std::array<size_t, kObjectKinds> UndeletedObjects() {
    std::array<size_t, kObjectKinds> undeleted{};
    for (size_t kind = 0; kind < kObjectKinds; ++kind) {
        for (const GLuint name : CreatedNames(kind)) {
            const auto created = std::count(g_created[kind].begin(), g_created[kind].end(), name);
            const auto deleted = std::count(g_deleted[kind].begin(), g_deleted[kind].end(), name);
            undeleted[kind] += name != 0 && created > deleted ? 1 : 0;
        }
    }
    return undeleted;
}

// How many of the objects recorded in g_created still exist on the context, by kind. (llvmpipe answers glIsProgram
// true for the blit's program after its glDeleteProgram with no program in use: programs are checked by
// UndeletedObjects alone.)
std::array<size_t, kObjectKinds> LiveObjects(const HeadlessGlContext &context) {
    static constexpr std::array<const char *, kObjectKinds> kIs{"glIsProgram", "glIsTexture", "glIsBuffer",
                                                                "glIsVertexArray", "glIsFramebuffer"};
    std::array<size_t, kObjectKinds> live{};
    for (size_t kind = 0; kind < kObjectKinds; ++kind) {
        const auto is = Extra<PFNGLISPROGRAMPROC>(context, kIs[kind]); // one signature for all five
        for (const GLuint name : CreatedNames(kind)) {
            live[kind] += name != 0 && is(name) == GL_TRUE ? 1 : 0;
        }
    }
    return live;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------

TEST_CASE("OpenGL request: a 4.3 core context only from an OpenGL driver", "[gl]") {
    std::string reason;
    g_frontend = {};
    SECTION("the frontend's driver is OpenGL (core or not), or it cannot say") {
        for (const int preferred : {int{RETRO_HW_CONTEXT_OPENGL_CORE}, int{RETRO_HW_CONTEXT_OPENGL}, -1}) {
            CAPTURE(preferred);
            g_frontend = {};
            g_frontend.answersPreferred = preferred >= 0;
            g_frontend.preferred = static_cast<unsigned>(preferred);
            CHECK(RequestGlContext(FakeEnvironment, NoContextCallback, NoContextCallback, FakeLog, reason) ==
                  GlRequest::Accepted);
            CHECK(g_frontend.hwRenderCalls == 1);
            const retro_hw_render_callback &r = g_frontend.requested;
            CHECK(r.context_type == RETRO_HW_CONTEXT_OPENGL_CORE);
            CHECK(r.version_major == 4);
            CHECK(r.version_minor == 3);
            CHECK_FALSE(r.depth);
            CHECK_FALSE(r.stencil);
            CHECK(r.bottom_left_origin);
            CHECK_FALSE(r.cache_context);
            CHECK(r.context_reset == NoContextCallback);
            CHECK(r.context_destroy == NoContextCallback);
        }
    }
    SECTION("another driver: SET_HW_RENDER is not tried") {
        for (const unsigned preferred : {unsigned{RETRO_HW_CONTEXT_VULKAN}, unsigned{RETRO_HW_CONTEXT_D3D11},
                                         unsigned{RETRO_HW_CONTEXT_OPENGLES3}, unsigned{RETRO_HW_CONTEXT_NONE}}) {
            CAPTURE(preferred);
            g_frontend = {};
            g_frontend.preferred = preferred;
            CHECK(RequestGlContext(FakeEnvironment, NoContextCallback, NoContextCallback, FakeLog, reason) ==
                  GlRequest::NotGlDriver);
            CHECK(g_frontend.hwRenderCalls == 0);
            CHECK(reason.find("not OpenGL") != std::string::npos);
        }
    }
    SECTION("refused") {
        g_frontend.acceptsHwRender = false;
        CHECK(RequestGlContext(FakeEnvironment, NoContextCallback, NoContextCallback, FakeLog, reason) ==
              GlRequest::Refused);
        CHECK(g_frontend.hwRenderCalls == 1);
        CHECK(reason.find("glcore") != std::string::npos);
        CHECK(RequestGlContext(nullptr, NoContextCallback, NoContextCallback, FakeLog, reason) == GlRequest::Refused);
    }
}

TEST_CASE("GlOutput: a 4.3 core context is Compute; the renderer's frames reach the framebuffer", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 704, 704);
        REQUIRE(target.complete);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        CHECK_FALSE(output.Live());
        CHECK(output.Mode() == GlOutputMode::None);
        std::string reason = "stale";
        REQUIRE(output.ContextReset(reason));
        INFO(reason);
        CHECK(reason.empty());
        CHECK(output.Live());
        CHECK(output.Mode() == GlOutputMode::Compute);
        CHECK(output.Context().version == reinterpret_cast<const char *>(gl.glGetString(GL_VERSION)));
        CHECK(output.Context().renderer == reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
        CHECK(output.Context().computeIssue.empty());
        CHECK(output.PresentedScale() == 1);
        CHECK(g_frontend.LinesWith("OpenGL programs compiled in") == 0); // with the renderer's, at its attach

        Renderer r;
        std::string error;
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        CHECK(output.RendererAttached());
        CHECK(r.renderer->Attached());
        CHECK(g_frontend.LinesWith("OpenGL programs compiled in") == 1);
        output.BeginRun();
        REQUIRE(output.AttachRenderer(*r.renderer, error)); // attached already: nothing changes
        CHECK(g_frontend.LinesWith("OpenGL programs compiled in") == 1);

        // Nothing recorded yet: nothing to show, and no error
        unsigned w = 0, h = 0;
        CHECK_FALSE(output.PresentRenderer(320, 224, {}, w, h, error));
        CHECK(error.empty());

        SetUpBitmapScene(r.writer);
        const Crosshair crosshair{CrosshairStyle::Cross, 0x1000, -0x2000, brimir::kCrosshairColors[1]};
        for (uint32_t frame = 0; frame < 3; ++frame) {
            CAPTURE(frame);
            output.BeginRun();
            ChangeScene(r.writer, frame);
            r.writer.RunFrame();
            REQUIRE(r.renderer->HasPendingFrame());
            // Frame 1 with a crosshair, written into the frame's texture
            output.SetCrosshairs(frame == 1 ? std::span(&crosshair, 1) : std::span<const Crosshair>());
            REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
            CHECK(error.empty());
            CHECK_FALSE(r.renderer->HasPendingFrame());
            CHECK(w == r.width);
            CHECK(h == r.height);
            std::vector<uint32_t> expected = CompositeXrgb(gl, *r.renderer, w, h);
            CHECK(DistinctColors(expected) >= 16);
            if (frame == 1) {
                brimir::DrawCrosshair(crosshair, expected.data(), w, h, w);
            }
            CheckShown(target, expected, w, h);
        }
        // No VDP2 frame ended in this run: the composite again
        Fill(*context, target, 0.0f, 0.0f, 1.0f);
        output.BeginRun();
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        CheckShown(target, CompositeXrgb(gl, *r.renderer, w, h), w, h);
        // With the output transforms: rotated and cropped as the bridge would
        output.BeginRun();
        r.writer.RunFrame();
        const GlFrameSettings rotated{16, 8, 90};
        REQUIRE(output.PresentRenderer(r.width, r.height, rotated, w, h, error));
        const brimir::gpu::OutputSize shown = brimir::gpu::ComputeOutputSize(r.width, r.height, {16, 8, 90});
        CHECK(w == shown.width);
        CHECK(h == shown.height);
        CHECK(w < h);

        // A software renderer's raw frame, through the same pass: the bridge's frame for every transform
        for (const FramePathCase &c : {FramePathCase{352, 240, 16, 8, 90, false},
                                       FramePathCase{320, 224, 0, 0, 0, false},
                                       FramePathCase{704, 512, 32, 16, 180, false}}) {
            CAPTURE(c.w, c.h, c.cropH, c.cropV, c.rotation);
            uint32_t bw = 0, bh = 0;
            const std::vector<uint32_t> bridge = CpuFramePath(c, &bw, &bh);
            const std::vector<uint32_t> raw = MakePatternFrame(c.w, c.h);
            REQUIRE(output.Present(raw.data(), c.w, c.h, {c.cropH, c.cropV, c.rotation}, w, h, error));
            CHECK(w == bw);
            CHECK(h == bh);
            CheckShown(target, bridge, bw, bh);
        }
        std::vector<uint32_t> big = MakePatternFrame(705, 512);
        CHECK_FALSE(output.Present(big.data(), 705, 512, {}, w, h, error));
        CHECK_FALSE(error.empty());
        CHECK_FALSE(output.Present(nullptr, 320, 224, {}, w, h, error));

        output.DetachRenderer();
        CHECK_FALSE(output.RendererAttached());
        CHECK_FALSE(r.renderer->Attached());
        CHECK_FALSE(output.PresentRenderer(320, 224, {}, w, h, error));
        CHECK_FALSE(error.empty());
        output.ContextDestroy();
        CHECK_FALSE(output.Live());
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 3: frames the frontend will not show. The renderer's frame is recorded (its composite stays current),
// nothing is drawn and no framebuffer is bound.
TEST_CASE("GlOutput: a hidden frame records the renderer's frame and draws nothing", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        CHECK(output.SubmitHidden(error)); // no renderer: nothing to record
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        CHECK(output.SubmitHidden(error)); // no frame: nothing to record
        SetUpBitmapScene(r.writer);

        Fill(*context, target, 0.25f, 0.5f, 0.75f);
        const std::vector<uint32_t> sentinel = target.ReadRows(352, 240);
        TestFramebuffer elsewhere(gl, 4, 4);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, elsewhere.framebuffer);
        for (uint32_t frame = 0; frame < 2; ++frame) {
            output.BeginRun();
            ChangeScene(r.writer, frame);
            r.writer.RunFrame();
            REQUIRE(r.renderer->HasPendingFrame());
            REQUIRE(output.SubmitHidden(error));
            CHECK_FALSE(r.renderer->HasPendingFrame());
            // The framebuffer the frontend had bound stays bound
            GLint drawBinding = -1;
            gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawBinding);
            CHECK(drawBinding == static_cast<GLint>(elsewhere.framebuffer));
            GLint program = -1;
            gl.glGetIntegerv(GL_CURRENT_PROGRAM, &program);
            CHECK(program == 0); // the passes' bindings are reset all the same
        }
        CHECK(target.ReadRows(352, 240) == sentinel);
        const std::vector<uint32_t> composite = CompositeXrgb(gl, *r.renderer, r.width, r.height);
        CHECK(DistinctColors(composite) >= 16);

        // The next shown run with no new frame shows the hidden frame's composite
        unsigned w = 0, h = 0;
        output.BeginRun();
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        CheckShown(target, composite, w, h);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 1: a frontend that gives a context older than 4.3, or one without the GL 4.x functions. Frames still
// reach the framebuffer (the bridge's converted frame, uploaded and drawn), and no GL 4.x function is called.
TEST_CASE("GlOutput: GL 3.3, or no GL 4.x functions, is DrawOnly", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 704, 704);
        ConnectFrontend(*context, target.framebuffer);
        std::string expectedIssue;
        SECTION("GL_VERSION 3.3") {
            g_frontend.version = "3.3.0 Fake";
            g_frontend.gl4x = Gl4x::Trapped; // a driver that has them all the same must not see them called
            expectedIssue = "OpenGL 3.3 < 4.3";
        }
        SECTION("no GL 4.x function") {
            g_frontend.gl4x = Gl4x::Missing;
            expectedIssue = "glDispatchCompute";
        }
        brimir::test::TrappedGlCalls() = 0;
        GlOutput output;
        std::string reason;
        REQUIRE(output.ContextReset(reason));
        INFO(reason);
        CHECK(reason.find(expectedIssue) != std::string::npos);
        CHECK(output.Live());
        CHECK(output.Mode() == GlOutputMode::DrawOnly);
        CHECK(output.Context().computeIssue == reason);
        CHECK(g_frontend.LinesWith("OpenGL programs compiled in") == 1);

        Renderer r;
        std::string error;
        CHECK_FALSE(output.AttachRenderer(*r.renderer, error));
        CHECK_FALSE(error.empty());
        CHECK_FALSE(r.renderer->Attached());
        unsigned w = 0, h = 0;
        const std::vector<uint32_t> raw = MakePatternFrame(320, 224);
        CHECK_FALSE(output.Present(raw.data(), 320, 224, {}, w, h, error));
        CHECK_FALSE(error.empty());
        CHECK(output.SubmitHidden(error)); // nothing to record

        // The bridge's frames (crop and rotation applied on the CPU path), rows a pitch apart; a crosshair on the last
        const Crosshair crosshair{CrosshairStyle::Dot, -0x4000, 0x3000, brimir::kCrosshairColors[0]};
        const std::array<FramePathCase, 3> cases{{{352, 240, 16, 8, 90, false},
                                                  {320, 224, 0, 0, 0, false},
                                                  {704, 512, 32, 16, 270, false}}};
        for (size_t i = 0; i < cases.size(); ++i) {
            const FramePathCase &c = cases[i];
            CAPTURE(c.w, c.h, c.cropH, c.cropV, c.rotation);
            uint32_t bw = 0, bh = 0;
            std::vector<uint32_t> bridge = CpuFramePath(c, &bw, &bh);
            const std::vector<uint32_t> pitched = Pitched(bridge, bw, bh, bw + 16);
            output.SetCrosshairs(i == 2 ? std::span(&crosshair, 1) : std::span<const Crosshair>());
            DirtyState dirty(*context, false);
            REQUIRE(output.PresentCopy(pitched.data(), bw, bh, size_t{bw + 16} * 4, error));
            CheckNeutral(gl, target.framebuffer, bw, bh, false);
            if (i == 2) {
                brimir::DrawCrosshair(crosshair, bridge.data(), bw, bh, bw);
            }
            CheckShown(target, bridge, bw, bh);
        }
        CHECK_FALSE(output.PresentCopy(raw.data(), 320, 224, 319 * 4, error)); // a pitch shorter than a row
        CHECK_FALSE(output.PresentCopy(nullptr, 320, 224, 320 * 4, error));
        // A pitch that is not a multiple of 4: the rows are read as 32-bit words
        const std::vector<uint32_t> roomy(size_t{321} * 224);
        error.clear();
        CHECK_FALSE(output.PresentCopy(roomy.data(), 320, 224, 320 * 4 + 2, error));
        CHECK_FALSE(error.empty());
        INFO("last trapped call: " << (brimir::test::LastTrappedGlCall().load() != nullptr
                                           ? brimir::test::LastTrappedGlCall().load()
                                           : "none"));
        CHECK(brimir::test::TrappedGlCalls() == 0);
        output.ContextDestroy();
        CHECK(brimir::test::TrappedGlCalls() == 0);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GlOutput: GL 2.1 is None", "[gl]") {
    auto context = OpenGlContext();
    {
        TestFramebuffer target(context->Gl(), 64, 64);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.version = "2.1 Mesa";
        GlOutput output;
        std::string reason;
        CHECK_FALSE(output.ContextReset(reason));
        INFO(reason);
        CHECK(reason.find("2.1") != std::string::npos);
        CHECK_FALSE(output.Live());
        CHECK(output.Mode() == GlOutputMode::None);
        CHECK(output.Context().version == "2.1 Mesa");
        std::string error;
        unsigned w = 0, h = 0;
        const std::vector<uint32_t> frame = MakePatternFrame(64, 64);
        CHECK_FALSE(output.Present(frame.data(), 64, 64, {}, w, h, error));
        CHECK_FALSE(output.PresentCopy(frame.data(), 64, 64, 256, error));
        CHECK_FALSE(output.PresentRenderer(64, 64, {}, w, h, error));
        CHECK(output.SubmitHidden(error));
        output.ContextDestroy();
        output.Abandon();

        // A frontend that gives no get_proc_address
        g_frontend.version = nullptr;
        std::string request;
        g_frontend.acceptsHwRender = false;
        REQUIRE(RequestGlContext(FakeEnvironment, NoContextCallback, NoContextCallback, FakeLog, request) ==
                GlRequest::Refused);
        CHECK_FALSE(output.ContextReset(reason));
        CHECK(reason.find("get_proc_address") != std::string::npos);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 2 and decision 6: context_reset with no context_destroy before it. The old context is gone (libretro.h:
// "the libretro implementation must not try to free any OpenGL resources"), and the new one may even have its handle
// (the same context stands for both here, which is that case): every function handed out for the old context is
// counted apart from the new one's, and none is called after the reset. The renderer attaches again and frames go on.
TEST_CASE("GlOutput: a context reset without destroy forgets the old context's objects", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.countingGeneration = 0;
        g_generationCalls[0] = 0;
        g_generationCalls[1] = 0;
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        output.BeginRun();
        r.writer.RunFrame();
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        CHECK(g_generationCalls[0] > 0); // the output and the renderer call GL through the frontend's functions
        // The old context's last frame, pending (ended, not recorded) at the loss
        ChangeScene(r.writer, 1);
        r.writer.RunFrame();
        REQUIRE(r.renderer->HasPendingFrame());

        // Lost and replaced
        g_frontend.countingGeneration = 1;
        g_generationCalls[0] = 0;
        REQUIRE(output.ContextReset(reason));
        CHECK(output.Mode() == GlOutputMode::Compute);
        CHECK_FALSE(output.RendererAttached());
        CHECK_FALSE(r.renderer->Attached());
        CHECK(g_frontend.LinesWith("without context_destroy") == 1);
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        for (uint32_t frame = 2; frame < 4; ++frame) {
            output.BeginRun();
            ChangeScene(r.writer, frame);
            r.writer.RunFrame();
            REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
            CheckShown(target, CompositeXrgb(gl, *r.renderer, w, h), w, h);
        }
        CHECK(g_generationCalls[1] > 0);
        output.ContextDestroy();
        r.renderer.reset();
        CHECK(g_generationCalls[0] == 0);
        PrintLog();
    }
    // The forgotten objects go with the context.
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GlOutput: context destroy, then reset: the renderer attaches again", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        r.writer.RunFrame();
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));

        output.ContextDestroy();
        CHECK_FALSE(output.Live());
        CHECK_FALSE(r.renderer->Attached());
        CHECK_FALSE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        output.ContextDestroy(); // twice: nothing

        REQUIRE(output.ContextReset(reason));
        CHECK(g_frontend.LinesWith("without context_destroy") == 0);
        CHECK(g_frontend.LinesWith("OpenGL programs compiled in") == 1); // the second waits for its attach
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        CHECK(g_frontend.LinesWith("OpenGL programs compiled in") == 2);
        ChangeScene(r.writer, 5);
        r.writer.RunFrame();
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        CheckShown(target, CompositeXrgb(gl, *r.renderer, w, h), w, h);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// context_destroy: the context is still alive, so the core deletes what it made on it (the frame output's, the blit's
// and the renderer's back half's objects); a context loss (Abandon) only forgets them, left to the context.
TEST_CASE("GlOutput: context destroy deletes the context's objects; abandon forgets them", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.recordObjects = true;
        for (const bool destroy : {true, false}) {
            CAPTURE(destroy);
            g_created = {};
            g_deleted = {};
            GlOutput output;
            std::string reason, error;
            REQUIRE(output.ContextReset(reason));
            Renderer r;
            REQUIRE(output.AttachRenderer(*r.renderer, error));
            SetUpBitmapScene(r.writer);
            unsigned w = 0, h = 0;
            r.writer.RunFrame();
            REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
            const std::vector<uint32_t> raw = MakePatternFrame(64, 32);
            REQUIRE(output.Present(raw.data(), 64, 32, {}, w, h, error)); // the software frames' source buffer too
            gl.glFinish();
            const std::array<size_t, kObjectKinds> undeleted = UndeletedObjects();
            const std::array<size_t, kObjectKinds> live = LiveObjects(*context);
            CHECK(undeleted[kPrograms] > 0);
            for (const ObjectKind kind : {kTextures, kBuffers, kVertexArrays}) {
                CAPTURE(kind);
                CHECK(undeleted[kind] > 0);
                CHECK(live[kind] == undeleted[kind]);
            }
            if (destroy) {
                output.ContextDestroy();
                CHECK(UndeletedObjects() == std::array<size_t, kObjectKinds>{});
                for (const ObjectKind kind : {kTextures, kBuffers, kVertexArrays, kFramebuffers}) {
                    CAPTURE(kind);
                    CHECK(LiveObjects(*context)[kind] == 0);
                }
            } else {
                output.Abandon();
                CHECK(UndeletedObjects() == undeleted);
                CHECK(LiveObjects(*context) == live);
            }
            CHECK_FALSE(output.Live());
            CHECK_FALSE(r.renderer->Attached());
        }
        PrintLog();
    }
    // The forgotten objects go with the context.
    CloseAndCheckGlErrors(context);
}

// A compute frame output that cannot be built (its program fails) falls back to DrawOnly: the bridge's frames still
// reach the framebuffer, and the renderer does not attach.
TEST_CASE("GlOutput: a compute frame output that fails to build is DrawOnly", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 320, 224);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.failComputeShaders = true;
        GlOutput output;
        std::string reason;
        REQUIRE(output.ContextReset(reason));
        INFO(reason);
        CHECK(output.Live());
        CHECK(output.Mode() == GlOutputMode::DrawOnly);
        CHECK(reason.find("creating the compute frame output failed") != std::string::npos);
        CHECK(output.Context().computeIssue == reason);
        Renderer r;
        std::string error;
        CHECK_FALSE(output.AttachRenderer(*r.renderer, error));
        CHECK_FALSE(r.renderer->Attached());
        const std::vector<uint32_t> frame = ToXrgb(MakePatternFrame(320, 224));
        REQUIRE(output.PresentCopy(frame.data(), 320, 224, 320 * 4, error));
        CheckNeutral(gl, target.framebuffer, 320, 224, false);
        CheckShown(target, frame, 320, 224);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// The renderer's attach creates its textures on unit 0 (one the neutral state covers), not on the frontend's active
// unit: a frontend's textures on a unit past those stay bound.
TEST_CASE("GlOutput: the renderer's attach leaves the frontend's textures on a unit past 7", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        std::array<GLuint, 2> textures{};
        gl.glGenTextures(2, textures.data());
        constexpr GLuint kUnit = brimir::gpu::gl::kNeutralUnits + 1;
        gl.glActiveTexture(GL_TEXTURE0 + kUnit);
        gl.glBindTexture(GL_TEXTURE_2D, textures[0]);
        gl.glBindTexture(GL_TEXTURE_2D_ARRAY, textures[1]);

        Renderer r;
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        GLint active = -1;
        gl.glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        CHECK(active == GL_TEXTURE0);
        gl.glActiveTexture(GL_TEXTURE0 + kUnit);
        GLint bound2D = -1, boundArray = -1;
        gl.glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound2D);
        gl.glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &boundArray);
        CHECK(bound2D == static_cast<GLint>(textures[0]));
        CHECK(boundArray == static_cast<GLint>(textures[1]));
        gl.glActiveTexture(GL_TEXTURE0);
        output.ContextDestroy();
        gl.glDeleteTextures(2, textures.data());
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 4 and decision 5: whatever the frontend left, a frame leaves it the neutral state.
TEST_CASE("GlOutput: the neutral GL state after a frame", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 704, 704);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        const Crosshair crosshair{CrosshairStyle::Cross, 0, 0, brimir::kCrosshairColors[0]};
        output.SetCrosshairs(std::span(&crosshair, 1));
        {
            INFO("PresentRenderer");
            r.writer.RunFrame();
            DirtyState dirty(*context, true);
            REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
            CheckNeutral(gl, target.framebuffer, w, h, true);
            std::vector<uint32_t> expected = CompositeXrgb(gl, *r.renderer, w, h);
            brimir::DrawCrosshair(crosshair, expected.data(), w, h, w);
            CheckShown(target, expected, w, h);
        }
        {
            INFO("PresentRenderer, the composite again");
            DirtyState dirty(*context, true);
            REQUIRE(output.PresentRenderer(r.width, r.height, {16, 16, 270}, w, h, error));
            CheckNeutral(gl, target.framebuffer, w, h, true);
        }
        {
            INFO("SubmitHidden");
            r.writer.RunFrame();
            DirtyState dirty(*context, true);
            REQUIRE(output.SubmitHidden(error));
            // Bindings only: the frontend's framebuffer and capabilities are not touched
            GLint program = -1, vertexArray = -1, active = -1, image = -1, storage = -1;
            gl.glGetIntegerv(GL_CURRENT_PROGRAM, &program);
            gl.glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertexArray);
            gl.glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
            gl.glGetIntegeri_v(GL_IMAGE_BINDING_NAME, 0, &image);
            gl.glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 0, &storage);
            CHECK(program == 0);
            CHECK(vertexArray == 0);
            CHECK(active == GL_TEXTURE0);
            CHECK(image == 0);
            CHECK(storage == 0);
            GLint drawBinding = -1;
            gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawBinding);
            CHECK(drawBinding == static_cast<GLint>(dirty.other->framebuffer));
        }
        output.DetachRenderer();
        {
            INFO("Present (a software frame)");
            const std::vector<uint32_t> raw = MakePatternFrame(352, 240);
            DirtyState dirty(*context, true);
            REQUIRE(output.Present(raw.data(), 352, 240, {16, 8, 90}, w, h, error));
            CheckNeutral(gl, target.framebuffer, w, h, true);
        }
        {
            INFO("PresentCopy");
            const std::vector<uint32_t> frame = ToXrgb(MakePatternFrame(320, 224));
            DirtyState dirty(*context, true);
            REQUIRE(output.PresentCopy(frame.data(), 320, 224, 320 * 4, error));
            CheckNeutral(gl, target.framebuffer, 320, 224, true);
            std::vector<uint32_t> expected = frame;
            brimir::DrawCrosshair(crosshair, expected.data(), 320, 224, 320);
            CheckShown(target, expected, 320, 224);
        }
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Decision 10: an error flag the frontend left set is taken before the core's frame work (so the frame output's and the
// back half's out-of-memory checks see only theirs), and logged once.
TEST_CASE("GlOutput: an error flag the frontend left set is taken and logged once", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        for (uint32_t frame = 0; frame < 3; ++frame) {
            CAPTURE(frame);
            ChangeScene(r.writer, frame);
            r.writer.RunFrame();
            LeaveErrorFlag(gl);
            if (frame == 1) {
                REQUIRE(output.SubmitHidden(error));
            } else {
                REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
                CheckShown(target, CompositeXrgb(gl, *r.renderer, w, h), w, h);
            }
            CHECK(gl.glGetError() == GL_NO_ERROR);
        }
        const std::vector<uint32_t> raw = MakePatternFrame(64, 32);
        LeaveErrorFlag(gl);
        REQUIRE(output.Present(raw.data(), 64, 32, {}, w, h, error));
        LeaveErrorFlag(gl);
        REQUIRE(output.PresentCopy(raw.data(), 64, 32, 64 * 4, error));
        CHECK(gl.glGetError() == GL_NO_ERROR);
        CHECK(g_frontend.LinesWith("left set") == 1);
        CHECK(g_frontend.LinesWith("0x0500") == 1);
        // None reached the frame output's own check (it would log what it took)
        CHECK(g_frontend.LinesWith("other than GL_OUT_OF_MEMORY") == 0);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}
