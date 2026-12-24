// The libretro OpenGL frame output (src/libretro/libretro_gl.hpp: RequestGlContext, GlOutput) on a headless context
// with a fake frontend ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): an environment
// answering GET_PREFERRED_HW_RENDER and SET_HW_RENDER, which fills the core's retro_hw_render_callback with a
// get_current_framebuffer answering a test framebuffer and a get_proc_address handing out the context's functions (or
// a GL_VERSION of its choosing, GL 4.x functions that trap or are missing, or every function counted per context
// generation). The modes (Compute on the 4.3 core context, DrawOnly at GL 3.3 or without the GL 4.x functions, None at
// GL 2.1), the renderer's frame and software frames drawn into the framebuffer, hidden frames drawing nothing, a
// context reset with no destroy before it (no call through the lost context's functions), the neutral GL state after
// a frame (decision 5) and the error flags a frontend left set (decision 10). Plan 4a: the internal resolution's live
// changes (the texture first, one glFinish, fallbacks, the backoff and the restore, the storage block cap), with the
// fake frontend's allocation faults.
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
#include <gpu/common/vdp1_sync_summary.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_state.hpp>
#include <gpu/gl/gl_vdp_renderer.hpp>

#include <ymir/hw/vdp/renderer/vdp_renderer_sw.hpp>
#include <ymir/hw/vdp/vdp_configs.hpp>
#include <ymir/hw/vdp/vdp_state.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using brimir::Crosshair;
using brimir::CrosshairStyle;
using brimir::gpu::Vdp1Mode;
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
    // glClientWaitSync is handed out as FakeClientWaitSync (counted in g_generationCalls[0] while countingGeneration
    // is 0), which answers GL_TIMEOUT_EXPIRED after blocking for the call's timeout while g_clientWaitTimeout is set (a
    // fence that never signals: one wait of the renderer is one call)
    bool faultClientWait = false;
    // With none of the modes above (and the GL 4.x functions real), the allocations and the error flags as a driver
    // short of memory would answer them: glGetInteger64v answers `storageBlockSize` for
    // GL_MAX_SHADER_STORAGE_BLOCK_SIZE when not 0; a glBufferData, glTexStorage2D, glTexStorage3D or glTexImage2D of
    // more bytes than `failAllocAbove` (when not 0; 4 a texel: every format the core allocates), or a glTexImage2D
    // wider than `failTextureWiderThan` (when not 0), is not made and the next glGetError answers GL_OUT_OF_MEMORY;
    // `lateOutOfMemory` makes the next glGetError answer GL_OUT_OF_MEMORY once (a driver that reports an allocation
    // late); glFinish calls are counted in `finishCalls`
    GLint64 storageBlockSize = 0;
    int64_t failAllocAbove = 0;
    GLsizei failTextureWiderThan = 0;
    bool lateOutOfMemory = false;
    uint32_t finishCalls = 0;
    // ... and the glGetQueryiv and glQueryCounter calls (every use of GPU timestamps starts with one)
    uint32_t timestampCalls = 0;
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

std::atomic<bool> g_clientWaitTimeout{false};
PFNGLCLIENTWAITSYNCPROC g_realClientWaitSync = nullptr;

GLenum BRIMIR_GL_APIENTRY FakeClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    if (g_frontend.countingGeneration == 0) {
        ++g_generationCalls[0];
    }
    if (g_clientWaitTimeout) {
        std::this_thread::sleep_for(std::chrono::nanoseconds(static_cast<std::chrono::nanoseconds::rep>(timeout)));
        return GL_TIMEOUT_EXPIRED;
    }
    return g_realClientWaitSync(sync, flags, timeout);
}

// The functions the fake frontend's faults wrap (FakeFrontend: storageBlockSize ... finishCalls), and an allocation
// it refused (the next glGetError answers GL_OUT_OF_MEMORY).
PFNGLGETINTEGER64VPROC g_realGetInteger64v = nullptr;
PFNGLBUFFERDATAPROC g_realBufferData = nullptr;
PFNGLTEXSTORAGE2DPROC g_realTexStorage2D = nullptr;
PFNGLTEXSTORAGE3DPROC g_realTexStorage3D = nullptr;
PFNGLTEXIMAGE2DPROC g_realTexImage2D = nullptr;
PFNGLGETERRORPROC g_realGetError = nullptr;
PFNGLFINISHPROC g_realFinish = nullptr;
PFNGLGETQUERYIVPROC g_realGetQueryiv = nullptr;
PFNGLQUERYCOUNTERPROC g_realQueryCounter = nullptr;
bool g_allocationRefused = false;

// An allocation of `bytes` (`width` wide) the fake frontend refuses: not made, GL_OUT_OF_MEMORY raised.
bool RefusedAllocation(int64_t bytes, GLsizei width = 0) {
    const bool refused = (g_frontend.failAllocAbove != 0 && bytes > g_frontend.failAllocAbove) ||
                         (g_frontend.failTextureWiderThan != 0 && width > g_frontend.failTextureWiderThan);
    g_allocationRefused = g_allocationRefused || refused;
    return refused;
}

void BRIMIR_GL_APIENTRY FaultGetInteger64v(GLenum pname, GLint64 *data) {
    g_realGetInteger64v(pname, data);
    if (g_frontend.storageBlockSize != 0 && pname == GL_MAX_SHADER_STORAGE_BLOCK_SIZE) {
        *data = g_frontend.storageBlockSize;
    }
}

void BRIMIR_GL_APIENTRY FaultBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage) {
    if (!RefusedAllocation(size)) {
        g_realBufferData(target, size, data, usage);
    }
}

void BRIMIR_GL_APIENTRY FaultTexStorage2D(GLenum target, GLsizei levels, GLenum format, GLsizei width,
                                          GLsizei height) {
    if (!RefusedAllocation(int64_t{width} * height * 4)) {
        g_realTexStorage2D(target, levels, format, width, height);
    }
}

void BRIMIR_GL_APIENTRY FaultTexStorage3D(GLenum target, GLsizei levels, GLenum format, GLsizei width, GLsizei height,
                                          GLsizei depth) {
    if (!RefusedAllocation(int64_t{width} * height * depth * 4)) {
        g_realTexStorage3D(target, levels, format, width, height, depth);
    }
}

void BRIMIR_GL_APIENTRY FaultTexImage2D(GLenum target, GLint level, GLint internalFormat, GLsizei width,
                                        GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels) {
    // A width the GL itself refuses (GL_INVALID_VALUE) goes to it as it is
    if (!RefusedAllocation(width > 0 && height > 0 ? int64_t{width} * height * 4 : 0, width)) {
        g_realTexImage2D(target, level, internalFormat, width, height, border, format, type, pixels);
    }
}

GLenum BRIMIR_GL_APIENTRY FaultGetError() {
    if (std::exchange(g_allocationRefused, false) || std::exchange(g_frontend.lateOutOfMemory, false)) {
        return GL_OUT_OF_MEMORY;
    }
    return g_realGetError();
}

void BRIMIR_GL_APIENTRY FaultFinish() {
    ++g_frontend.finishCalls;
    g_realFinish();
}

void BRIMIR_GL_APIENTRY CountGetQueryiv(GLenum target, GLenum pname, GLint *params) {
    ++g_frontend.timestampCalls;
    g_realGetQueryiv(target, pname, params);
}

void BRIMIR_GL_APIENTRY CountQueryCounter(GLuint id, GLenum target) {
    ++g_frontend.timestampCalls;
    g_realQueryCounter(id, target);
}

// The fault wrapper of `name` at `real` (`real` itself for a function the faults leave alone).
void *FaultAddress(const char *name, void *real) {
    const auto wrap = [&](const char *fn, auto &realPointer, auto wrapper) -> void * {
        if (std::strcmp(name, fn) != 0) {
            return nullptr;
        }
        realPointer = reinterpret_cast<std::remove_reference_t<decltype(realPointer)>>(real);
        return reinterpret_cast<void *>(wrapper);
    };
    for (void *wrapped : {wrap("glGetInteger64v", g_realGetInteger64v, &FaultGetInteger64v),
                          wrap("glBufferData", g_realBufferData, &FaultBufferData),
                          wrap("glTexStorage2D", g_realTexStorage2D, &FaultTexStorage2D),
                          wrap("glTexStorage3D", g_realTexStorage3D, &FaultTexStorage3D),
                          wrap("glTexImage2D", g_realTexImage2D, &FaultTexImage2D),
                          wrap("glGetError", g_realGetError, &FaultGetError),
                          wrap("glFinish", g_realFinish, &FaultFinish),
                          wrap("glGetQueryiv", g_realGetQueryiv, &CountGetQueryiv),
                          wrap("glQueryCounter", g_realQueryCounter, &CountQueryCounter)}) {
        if (wrapped != nullptr) {
            return wrapped;
        }
    }
    return real;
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
    if (g_frontend.faultClientWait && std::strcmp(name, "glClientWaitSync") == 0) {
        g_realClientWaitSync = reinterpret_cast<PFNGLCLIENTWAITSYNCPROC>(address);
        address = reinterpret_cast<void *>(&FakeClientWaitSync);
    } else if (g_frontend.failComputeShaders && std::strcmp(name, "glCreateShader") == 0) {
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
    } else if (address != nullptr && g_frontend.countingGeneration < 0 && g_frontend.gl4x == Gl4x::Real) {
        address = FaultAddress(name, address);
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
    g_allocationRefused = false;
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

// VDP1 command table at VRAM 0 (system clipping, local coordinates 0,0, `count` random RGB polygons, end), drawn into
// the draw framebuffer (no swap), as test_gl_vdp_renderer.cpp's.
void DrawSprites(Vdp2SceneWriter &w, std::mt19937 &rng, uint32_t count) {
    uint32_t a = 0;
    const auto cmd = [&](std::array<uint16_t, 16> words) {
        for (uint32_t i = 0; i < 16; ++i) {
            w.VDP1VRAM16(a + i * 2, words[i]);
        }
        a += 0x20;
    };
    cmd({0x0009, 0, 0, 0, 0, 0, 0, 0, 0, 0, 319, 223, 0, 0, 0, 0});
    cmd({0x000A, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    for (uint32_t i = 0; i < count; ++i) {
        const auto x = static_cast<uint16_t>(rng() % 280), y = static_cast<uint16_t>(rng() % 190);
        const auto x1 = static_cast<uint16_t>(x + 8 + rng() % 40), y1 = static_cast<uint16_t>(y + 8 + rng() % 30);
        const auto color = static_cast<uint16_t>(0x8000 | (rng() & 0x7FFF));
        cmd({0x0004, 0, 0, color, 0, 0, x, y, x1, y, x1, y1, x, y1, 0, 0});
    }
    cmd({0x8000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    w.VDP1Reg(0x00, 0); // TVMR: 16 bpp
    w.VDP1Reg(0x02, 0); // FBCR
    w.DrawVDP1();
}

// `r`'s renderer, in Gpu VDP1 mode with the bitmap scene's VDP2 state, attached to `output` (live in Compute mode),
// and GPU work allowed (as inside retro_run).
void AttachGpu(GlOutput &output, Renderer &r) {
    SetUpBitmapScene(r.writer);
    r.renderer->SetVdp1Mode(Vdp1Mode::Gpu);
    std::string error;
    const bool attached = output.AttachRenderer(*r.renderer, error);
    INFO(error);
    REQUIRE(attached);
    REQUIRE(r.renderer->GpuVdp1());
    output.SetGpuWorkAllowed(true);
}

// One retro_run with VDP1 on the GPU: sprites, a VDP2 frame, the frame presented, more sprites (VDP1 work left after
// the frame), the end of the run. Returns PresentRenderer's answer.
bool RunWithSprites(GlOutput &output, Renderer &r, std::mt19937 &rng) {
    output.BeginRun();
    DrawSprites(r.writer, rng, 8);
    r.writer.RunFrame();
    unsigned w = 0, h = 0;
    std::string error;
    const bool presented = output.PresentRenderer(r.width, r.height, {}, w, h, error);
    DrawSprites(r.writer, rng, 8);
    (void)output.FinishRun(error);
    return presented;
}

// What a record call of the renderer binds is unbound: no program, storage buffer bindings 0-7 (indexed and
// generic), the dispatch indirect binding and the copy bindings empty.
void CheckCoreBindingsNeutral(const GlFunctions &gl) {
    auto get = [&](GLenum name) {
        GLint value = -1;
        gl.glGetIntegerv(name, &value);
        return value;
    };
    CHECK(get(GL_CURRENT_PROGRAM) == 0);
    CHECK(get(GL_SHADER_STORAGE_BUFFER_BINDING) == 0);
    CHECK(get(GL_DISPATCH_INDIRECT_BUFFER_BINDING) == 0);
    CHECK(get(GL_COPY_READ_BUFFER_BINDING) == 0);
    CHECK(get(GL_COPY_WRITE_BUFFER_BINDING) == 0);
    for (GLuint unit = 0; unit < brimir::gpu::gl::kNeutralUnits; ++unit) {
        INFO("unit " << unit);
        GLint value = -1;
        gl.glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, unit, &value);
        CHECK(value == 0);
    }
}

// The log lines (as the fake frontend got them: "[Brimir] <text>\n") equal to "[Brimir] " + text + "\n".
size_t LinesEqual(const std::string &text) {
    const std::string line = "[Brimir] " + text + "\n";
    return static_cast<size_t>(std::count(g_frontend.log.begin(), g_frontend.log.end(), line));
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

// ---------------------------------------------------------------------------------------------------------------------
// VDP1 on the GPU (plan 3b): the renderer set to Gpu VDP1 mode before the attach, as the core will.

// Decision 2 of plan 3b: three frame contexts, and every record call takes the next one, so the ops-only record at the
// end of a run does not reuse (and wait for) the context of the same run's frame record.
TEST_CASE("GL output: three frame contexts; the ops-only record takes a context of its own", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        AttachGpu(output, r);
        CHECK(r.renderer->Vdp1Backend()->Contexts() == GlOutput::kFrameContexts + 1); // and the sync context

        std::mt19937 rng{61};
        unsigned w = 0, h = 0;
        output.BeginRun();
        DrawSprites(r.writer, rng, 8);
        r.writer.RunFrame();
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        const GLsync frameFence = r.renderer->FenceForTest(0);
        CHECK(frameFence != nullptr);
        CHECK(r.renderer->FenceForTest(1) == nullptr);
        DrawSprites(r.writer, rng, 8); // left after the frame record
        REQUIRE(r.renderer->HasPendingVdp1Work());
        REQUIRE(output.FinishRun(error));
        CHECK(error.empty());
        CHECK_FALSE(r.renderer->HasPendingVdp1Work());
        CHECK(r.renderer->FenceForTest(0) == frameFence); // the frame's context was not reused
        CHECK(r.renderer->FenceForTest(1) != nullptr);
        CHECK(r.renderer->FenceForTest(2) == nullptr);
        CHECK(r.renderer->Vdp1Sync().reuseWaits == 0);

        output.DetachRenderer();
        CHECK(g_frontend.LinesWith("VDP1 on the GPU: 1 ops-only submits,") == 1);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// The core's duty at the start of each run: the readbacks whose work has completed are merged then (no wait).
TEST_CASE("GL output: BeginRun polls the VDP1 readbacks", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        AttachGpu(output, r);
        std::mt19937 rng{67};
        REQUIRE(RunWithSprites(output, r, rng));
        CHECK(r.renderer->Vdp1Sync().readbackSlices > 0);
        gl.glFinish();
        const uint64_t merged = r.renderer->Vdp1Sync().mergedSlices;
        output.BeginRun();
        CHECK(r.renderer->Vdp1Sync().mergedSlices > merged);
        // A context destroy with sprites newer on the GPU: the detach reads them back with a sync submit, which the
        // gate allows (context_destroy allows GPU work): the gate is cleared only after the detach
        DrawSprites(r.writer, rng, 8);
        output.ContextDestroy();
        CHECK(g_frontend.LinesWith("detaches 1,") == 1);
        CHECK(g_frontend.LinesWith("refused 0 (output 0)") == 1);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Decision 4 of plan 3b: the renderer's sync submits are allowed only while GPU work is (SetGpuWorkAllowed: inside
// retro_run and the context callbacks); a CPU read of newer sprites outside is refused, and counted as the output's.
TEST_CASE("GL output: sync submits outside retro_run are refused and counted", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        AttachGpu(output, r);
        std::mt19937 rng{71};
        output.SetGpuWorkAllowed(false);
        DrawSprites(r.writer, rng, 8);
        (void)r.writer.ReadFB16(0);
        CHECK(r.renderer->Vdp1SyncSubmits() == 0);
        CHECK(r.renderer->Vdp1Sync().refusedSyncs == 1);

        // Inside a run the work goes; the run's end left nothing newer on the GPU, so the detach only waits
        output.SetGpuWorkAllowed(true);
        REQUIRE(RunWithSprites(output, r, rng));
        output.DetachRenderer();
        CHECK(g_frontend.LinesWith("refused 1 (output 1)") == 1);
        CHECK(g_frontend.LinesWith("detaches 0,") == 1);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Inherited risk 4 of plan 3a: a CPU read inside the run makes a sync submit that records the pending VDP2 frame with
// the ops; the frame record then finds no frame, and the composite (which holds that frame) is presented all the same.
TEST_CASE("GL output: a frame a sync submit recorded is presented", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        AttachGpu(output, r);
        std::mt19937 rng{73};
        output.BeginRun();
        r.writer.RunFrame();
        REQUIRE(r.renderer->HasPendingFrame());
        DrawSprites(r.writer, rng, 8);
        (void)r.writer.ReadFB16(0);
        REQUIRE(r.renderer->Vdp1SyncSubmits() == 1);
        REQUIRE_FALSE(r.renderer->HasPendingFrame()); // the sync submit recorded it

        Fill(*context, target, 0.0f, 0.0f, 1.0f);
        unsigned w = 0, h = 0;
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        CHECK(error.empty());
        const std::vector<uint32_t> composite = CompositeXrgb(gl, *r.renderer, w, h);
        CHECK(DistinctColors(composite) >= 16);
        CheckShown(target, composite, w, h);
        CHECK(output.FinishRun(error));
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Decision 3 of plan 3b and inherited risk 6 of plan 3a: the end of a run records the VDP1 work no frame record took
// (the ops-only record), and after it, or after a sync submit made since the present, leaves the bindings neutral
// (VDP1's last program and storage buffers unbound); a run with nothing to do makes no GL call.
TEST_CASE("GL output: FinishRun records the ops left and leaves the neutral bindings", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.countingGeneration = 0;
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        AttachGpu(output, r);
        std::mt19937 rng{79};
        unsigned w = 0, h = 0;
        {
            INFO("the ops-only record");
            output.BeginRun();
            r.writer.RunFrame();
            REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
            DrawSprites(r.writer, rng, 8);
            REQUIRE(r.renderer->HasPendingVdp1Work());
            REQUIRE(output.FinishRun(error));
            CHECK_FALSE(r.renderer->HasPendingVdp1Work());
            CheckCoreBindingsNeutral(gl);
        }
        {
            INFO("a sync submit after the present");
            output.BeginRun();
            r.writer.RunFrame();
            REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
            DrawSprites(r.writer, rng, 8);
            const uint64_t syncs = r.renderer->Vdp1SyncSubmits();
            (void)r.writer.ReadFB16(0);
            REQUIRE(r.renderer->Vdp1SyncSubmits() == syncs + 1);
            REQUIRE_FALSE(r.renderer->HasPendingVdp1Work());
            REQUIRE(output.FinishRun(error));
            CheckCoreBindingsNeutral(gl);
        }
        {
            INFO("nothing left after the present");
            output.BeginRun();
            r.writer.RunFrame();
            REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
            REQUIRE_FALSE(r.renderer->HasPendingVdp1Work());
            g_generationCalls[0] = 0;
            REQUIRE(output.FinishRun(error));
            CHECK(g_generationCalls[0] == 0);
        }
        {
            INFO("a run with nothing to do");
            gl.glFinish();
            output.BeginRun(); // the poll merges what completed
            g_generationCalls[0] = 0;
            output.BeginRun();
            REQUIRE(output.FinishRun(error));
            CHECK(g_generationCalls[0] == 0);
        }
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Decision 7 of plan 3b: at every detach of a renderer that had VDP1 on the GPU, the two lines of gpu-common's
// formatter (byte for byte the Vulkan output's), with the output's ops-only records and refusals since the attach;
// none for a renderer with VDP1 in software, none at an abandon.
TEST_CASE("GL output: the detach logs the VDP1 statistics lines", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        AttachGpu(output, r);
        std::mt19937 rng{83};
        REQUIRE(RunWithSprites(output, r, rng));
        output.SetGpuWorkAllowed(false);
        DrawSprites(r.writer, rng, 8);
        (void)r.writer.ReadFB16(0); // refused
        output.SetGpuWorkAllowed(true);
        output.BeginRun();
        (void)r.writer.ReadFB16(0); // a sync submit
        r.writer.RunFrame();
        unsigned w = 0, h = 0;
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        DrawSprites(r.writer, rng, 8);
        REQUIRE(output.FinishRun(error));

        output.DetachRenderer();
        const brimir::gpu::Vdp1SyncStats &stats = r.renderer->Vdp1Sync();
        CHECK(stats.refusedSyncs == 1);
        CHECK(stats.syncSubmits[static_cast<uint32_t>(brimir::gpu::Vdp1SyncKind::Read)] == 1);
        // The run's end left every slice Pending: the detach waits, no sync submit
        CHECK(stats.syncSubmits[static_cast<uint32_t>(brimir::gpu::Vdp1SyncKind::Detach)] == 0);
        CHECK(LinesEqual(brimir::gpu::FormatVdp1SyncSummary(2, 1, r.renderer->Vdp1SyncSubmits(), stats)) == 1);
        CHECK(LinesEqual(brimir::gpu::FormatVdp1StateLoads(stats)) == 1);
        CHECK(g_frontend.LinesWith("VDP1 on the GPU:") == 1);
        CHECK(g_frontend.LinesWith("VDP1 state loads") == 1);

        // A new attach counts the output's figures again
        AttachGpu(output, r);
        output.DetachRenderer(true);
        CHECK(g_frontend.LinesWith("VDP1 on the GPU: 0 ops-only submits,") == 1);
        CHECK(g_frontend.LinesWith("(output 0)") == 1);
        CHECK(g_frontend.LinesWith("VDP1 state loads") == 2);
        // VDP1 in software, or an abandon: no line
        r.renderer->SetVdp1Mode(Vdp1Mode::Software);
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        output.DetachRenderer();
        AttachGpu(output, r);
        output.AbandonRenderer();
        CHECK(g_frontend.LinesWith("VDP1 on the GPU:") == 2);
        CHECK(g_frontend.LinesWith("VDP1 state loads") == 2);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Decision 6 of plan 3b and Review Focus 4: a GPU hang, played by a glClientWaitSync that never answers signaled and
// a 50 ms fence timeout (10 s in use). The first run that waits (the ops-only record reusing the first run's frame
// context) stalls once; the renderer is then dropped as for a lost context (AbandonContext, logged once), and the
// next runs make no GL call through it at all. ContextReset clears RendererLost(), and the renderer attaches again.
// A sync submit's wait that fails inside a run (a CPU read) is the only stall too: the present after it drops the
// renderer before its record could wait for a context.
TEST_CASE("GL output: a fence wait that times out drops the renderer once", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.faultClientWait = true;
        g_frontend.countingGeneration = 0;
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        r.renderer->SetFenceTimeoutForTest(std::chrono::milliseconds(50));
        AttachGpu(output, r);
        std::mt19937 rng{89};
        const std::string dropped = "OpenGL: a GPU fence wait failed or timed out; the OpenGL VDP renderer is dropped "
                                    "and the software renderer continues (the context is treated as lost)";

        g_clientWaitTimeout = true;
        CHECK(RunWithSprites(output, r, rng)); // contexts 0 and 1: no fence to wait for yet
        CHECK_FALSE(output.RendererLost());
        CHECK(output.RendererAttached());
        const auto start = std::chrono::steady_clock::now();
        (void)RunWithSprites(output, r, rng); // contexts 2 and 0: the reuse waits, in vain
        const auto waited = std::chrono::steady_clock::now() - start;
        CHECK(waited >= std::chrono::milliseconds(50));
        CHECK(waited < std::chrono::seconds(5));
        CHECK(output.RendererLost());
        CHECK_FALSE(output.RendererAttached());
        CHECK_FALSE(r.renderer->Attached());
        CHECK(g_frontend.LinesWith(dropped) == 1);
        CHECK(g_frontend.LinesWith("VDP1 on the GPU:") == 0); // an abandon, not a detach

        g_generationCalls[0] = 0;
        for (int run = 0; run < 3; ++run) {
            output.BeginRun();
            DrawSprites(r.writer, rng, 8);
            r.writer.RunFrame();
            unsigned w = 0, h = 0;
            CHECK_FALSE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
            CHECK(output.SubmitHidden(error)); // no renderer: nothing to record
            (void)r.writer.ReadFB16(0);
            CHECK(output.FinishRun(error));
        }
        CHECK(g_generationCalls[0] == 0);
        CHECK(g_frontend.LinesWith(dropped) == 1);
        CHECK(output.RendererLost());
        // Not attached again on this context (the GPU may still be hung)
        CHECK_FALSE(output.AttachRenderer(*r.renderer, error));
        CHECK(error.find("until the next context reset") != std::string::npos);
        CHECK_FALSE(r.renderer->Attached());
        CHECK(g_generationCalls[0] == 0);

        g_clientWaitTimeout = false;
        output.ContextDestroy();
        REQUIRE(output.ContextReset(reason));
        CHECK_FALSE(output.RendererLost());
        AttachGpu(output, r);
        CHECK(RunWithSprites(output, r, rng));
        CHECK_FALSE(output.RendererLost());

        // A CPU read's sync submit whose wait fails inside a run: the present after it records nothing (no second
        // wait, though every frame context holds a fence the polls cannot see signaled)
        output.ContextDestroy();
        REQUIRE(output.ContextReset(reason));
        AttachGpu(output, r);
        g_clientWaitTimeout = true;
        CHECK(RunWithSprites(output, r, rng)); // contexts 0 and 1
        output.BeginRun();
        r.writer.RunFrame();
        CHECK(output.SubmitHidden(error)); // context 2
        CHECK(output.FinishRun(error));
        CHECK_FALSE(output.RendererLost());
        output.BeginRun();
        DrawSprites(r.writer, rng, 8);
        const uint64_t incomplete = r.renderer->Vdp1Sync().incompleteSyncs;
        const uint64_t reuseWaits = r.renderer->Vdp1Sync().reuseWaits;
        (void)r.writer.ReadFB16(0);
        CHECK(r.renderer->Vdp1Sync().incompleteSyncs == incomplete + 1);
        r.writer.RunFrame();
        unsigned w = 0, h = 0;
        CHECK_FALSE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        CHECK(output.RendererLost());
        CHECK(r.renderer->Vdp1Sync().reuseWaits == reuseWaits); // context 0's fence was not waited for
        CheckCoreBindingsNeutral(gl); // what the sync submit bound is not left to the frontend
        CHECK(g_frontend.LinesWith(dropped) == 2);
        CHECK(output.FinishRun(error));
        g_clientWaitTimeout = false;
        output.ContextDestroy();
        PrintLog();
    }
    g_clientWaitTimeout = false;
    CloseAndCheckGlErrors(context);
}

// Important 1 of plan 3b's final review: once a fence wait has failed, the renderer waits no more (a hang costs one
// stall). A save between runs with two slices Pending on two frame contexts (the frame record's and the ops-only
// record's, neither fence signaling) waits for the first in vain (the 50 ms limit; 10 s in use) and not for the
// second: one faulted glClientWaitSync, the save's only GL call, in less than two limits. The next run drops the
// renderer.
TEST_CASE("GL output: after a failed fence wait, a save waits no more", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.faultClientWait = true;
        g_frontend.countingGeneration = 0;
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        constexpr auto kTimeout = std::chrono::milliseconds(50);
        r.renderer->SetFenceTimeoutForTest(kTimeout);
        AttachGpu(output, r);
        std::mt19937 rng{107};
        g_clientWaitTimeout = true;

        // Sprites in one draw framebuffer with the frame (context 0), then in the other after a swap (the ops-only
        // record, context 1): both main slices Pending
        output.BeginRun();
        DrawSprites(r.writer, rng, 8);
        r.writer.RunFrame();
        unsigned w = 0, h = 0;
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        r.writer.SwapFramebuffers();
        DrawSprites(r.writer, rng, 8);
        REQUIRE(output.FinishRun(error));
        REQUIRE(r.renderer->FenceForTest(0) != nullptr);
        REQUIRE(r.renderer->FenceForTest(1) != nullptr);
        REQUIRE_FALSE(r.renderer->FenceWaitFailed());

        // The save, between the runs (retro_serialize)
        output.SetGpuWorkAllowed(false);
        constexpr auto kSave = static_cast<uint32_t>(brimir::gpu::Vdp1SyncKind::Save);
        g_generationCalls[0] = 0;
        const auto start = std::chrono::steady_clock::now();
        r.renderer->PreSaveStateSync();
        const auto took = std::chrono::steady_clock::now() - start;
        CHECK(r.renderer->SaveSyncFailed());
        CHECK(r.renderer->Vdp1Sync().fenceWaits[kSave] >= 2); // one wait asked for per Pending slice
        CHECK(g_generationCalls[0] == 1);                     // the first one's glClientWaitSync, and no other call
        CHECK(took >= kTimeout);
        CHECK(took < 2 * kTimeout);
        CHECK(r.renderer->FenceWaitFailed());
        output.SetGpuWorkAllowed(true);

        output.BeginRun();
        CHECK(output.RendererLost());
        CHECK(g_frontend.LinesWith("OpenGL: a GPU fence wait failed or timed out") == 1);
        CHECK(output.FinishRun(error));
        g_clientWaitTimeout = false;
        output.ContextDestroy();
        PrintLog();
    }
    g_clientWaitTimeout = false;
    CloseAndCheckGlErrors(context);
}

// Important 1 of plan 3b's final review, inside a run: after a CPU read's fence wait failed, the CPU reads before the
// run's next check point wait no more: a read of the same Pending slice makes no glClientWaitSync, and a read of newer
// sprites makes no sync submit (NotIssued, `record` not called: no GL call at all; the ops stay queued). The present
// then drops the renderer.
TEST_CASE("GL output: after a failed fence wait, CPU reads in the same run wait no more", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.faultClientWait = true;
        g_frontend.countingGeneration = 0;
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        constexpr auto kTimeout = std::chrono::milliseconds(50);
        r.renderer->SetFenceTimeoutForTest(kTimeout);
        AttachGpu(output, r);
        std::vector<brimir::gpu::SyncSubmitOutcome> outcomes;
        r.renderer->SetSyncSubmitObserverForTest(
            [&](const brimir::gpu::SyncSubmitOutcome &outcome) { outcomes.push_back(outcome); });
        std::mt19937 rng{109};
        g_clientWaitTimeout = true;
        REQUIRE(RunWithSprites(output, r, rng)); // the ops-only record leaves the draw slice Pending on context 1
        REQUIRE(r.renderer->FenceForTest(1) != nullptr);

        constexpr auto kRead = static_cast<uint32_t>(brimir::gpu::Vdp1SyncKind::Read);
        output.BeginRun(); // its polls see nothing signaled, and do not count as waits
        REQUIRE_FALSE(r.renderer->FenceWaitFailed());
        (void)r.writer.ReadFB16(0); // the wait for context 1, in vain
        REQUIRE(r.renderer->FenceWaitFailed());
        CHECK(r.renderer->Vdp1Sync().fenceWaits[kRead] == 1);
        CHECK_FALSE(output.RendererLost()); // not before the run's next check point

        {
            INFO("the same Pending slice read again");
            g_generationCalls[0] = 0;
            const auto start = std::chrono::steady_clock::now();
            (void)r.writer.ReadFB16(0);
            CHECK(std::chrono::steady_clock::now() - start < kTimeout);
            CHECK(r.renderer->Vdp1Sync().fenceWaits[kRead] == 2); // asked for, and failed at once
            CHECK(g_generationCalls[0] == 0);
        }
        {
            INFO("newer sprites read");
            DrawSprites(r.writer, rng, 8);
            const uint64_t records = r.renderer->SyncRecordCalls();
            const uint64_t refused = r.renderer->Vdp1Sync().refusedSyncs;
            g_generationCalls[0] = 0;
            const auto start = std::chrono::steady_clock::now();
            (void)r.writer.ReadFB16(0);
            CHECK(std::chrono::steady_clock::now() - start < kTimeout);
            REQUIRE(outcomes.size() == 1);
            CHECK(outcomes[0].result == brimir::gpu::SyncSubmitResult::NotIssued);
            CHECK(r.renderer->SyncRecordCalls() == records); // `record` not called
            CHECK(r.renderer->Vdp1Sync().refusedSyncs == refused + 1);
            CHECK(r.renderer->Vdp1Sync().incompleteSyncs == 0);
            CHECK(r.renderer->HasPendingVdp1Work()); // the ops stay queued
            CHECK(g_generationCalls[0] == 0);
        }

        r.writer.RunFrame();
        unsigned w = 0, h = 0;
        CHECK_FALSE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        CHECK(output.RendererLost());
        CHECK(g_frontend.LinesWith("OpenGL: a GPU fence wait failed or timed out") == 1);
        CheckCoreBindingsNeutral(gl);
        CHECK(output.FinishRun(error));
        g_clientWaitTimeout = false;
        output.ContextDestroy();
        PrintLog();
    }
    g_clientWaitTimeout = false;
    CloseAndCheckGlErrors(context);
}

// Minor 2 of plan 3b's final review: the third drop point "on entry". A run with no frame record whose only GPU work is
// a CPU read's sync submit, whose wait fails: FinishRun drops the renderer first (RendererLost), resets the bindings
// the sync submit left, and records nothing more through it (the sprites drawn after the read get no ops-only
// record); later runs make no GL call through it.
TEST_CASE("GL output: FinishRun drops the renderer on entry after a CPU read's failed sync wait", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.faultClientWait = true;
        g_frontend.countingGeneration = 0;
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        r.renderer->SetFenceTimeoutForTest(std::chrono::milliseconds(50));
        AttachGpu(output, r);
        std::mt19937 rng{113};
        g_clientWaitTimeout = true;

        output.BeginRun();
        DrawSprites(r.writer, rng, 8);
        (void)r.writer.ReadFB16(0); // the sync submit: recorded and issued, its wait fails
        REQUIRE(r.renderer->Vdp1Sync().incompleteSyncs == 1);
        REQUIRE(r.renderer->FenceWaitFailed());
        DrawSprites(r.writer, rng, 8); // left for FinishRun's ops-only record
        REQUIRE(r.renderer->HasPendingVdp1Work());
        REQUIRE_FALSE(r.renderer->HasPendingFrame());
        const uint64_t readbacks = r.renderer->Vdp1Sync().readbackSlices;
        CHECK(output.FinishRun(error));
        CHECK(error.empty());
        CHECK(output.RendererLost());
        CHECK_FALSE(output.RendererAttached());
        CHECK(g_frontend.LinesWith("OpenGL: a GPU fence wait failed or timed out") == 1);
        CHECK(r.renderer->Vdp1Sync().readbackSlices == readbacks); // no ops-only record before the drop
        CheckCoreBindingsNeutral(gl);

        g_generationCalls[0] = 0;
        output.BeginRun();
        DrawSprites(r.writer, rng, 8);
        (void)r.writer.ReadFB16(0);
        r.writer.RunFrame();
        CHECK(output.SubmitHidden(error));
        CHECK(output.FinishRun(error));
        CHECK(g_generationCalls[0] == 0);
        g_clientWaitTimeout = false;
        output.ContextDestroy();
        PrintLog();
    }
    g_clientWaitTimeout = false;
    CloseAndCheckGlErrors(context);
}

// A detach with VDP1 on the GPU inside retro_run (sync_gl_vdp_renderer may make one) with sprites newer on the GPU: its
// sync submit binds VDP1's programs and storage buffers and the detach deletes them, so the output resets the bindings
// after it (a deleted program left current stays alive until another is used).
TEST_CASE("GL output: a detach with VDP1 on the GPU leaves the neutral bindings", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        AttachGpu(output, r);
        std::mt19937 rng{103};
        REQUIRE(RunWithSprites(output, r, rng));
        output.BeginRun();
        DrawSprites(r.writer, rng, 8); // GpuNewer: the detach reads it back with a sync submit
        output.DetachRenderer();
        CHECK(g_frontend.LinesWith("detaches 1,") == 1);
        CheckCoreBindingsNeutral(gl);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Decision 8 of plan 3b: with VDP1 on the GPU the compile line names the VDP1 renderer's share; without, it is the
// line of stage 2.
TEST_CASE("GL output: the compile line counts VDP1's programs", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        SECTION("Gpu VDP1 mode") {
            AttachGpu(output, r);
            CHECK(r.renderer->Vdp1CompileSeconds() > 0.0);
            CHECK(g_frontend.LinesWith("OpenGL programs compiled in") == 1);
            CHECK(g_frontend.LinesWith(" ms (frame output and blit ") == 1);
            CHECK(g_frontend.LinesWith(" ms, VDP2 renderer ") == 1);
            CHECK(g_frontend.LinesWith(" ms, VDP1 renderer ") == 1);
            CHECK(g_frontend.LinesWith(" ms)\n") == 1);
        }
        SECTION("Software VDP1 mode") {
            REQUIRE(output.AttachRenderer(*r.renderer, error));
            CHECK(r.renderer->Vdp1CompileSeconds() == 0.0);
            CHECK(g_frontend.LinesWith("OpenGL programs compiled in") == 1);
            CHECK(g_frontend.LinesWith(" ms, VDP2 renderer ") == 1);
            CHECK(g_frontend.LinesWith(" ms)\n") == 1);
            CHECK(g_frontend.LinesWith("VDP1 renderer") == 0);
        }
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Extra of plan 3b (for libretro.cpp's unload without context_destroy): the renderer forgotten with no GL call, its
// fences and back halves left to the context; the output keeps its own objects and presents software frames.
TEST_CASE("GL output: AbandonRenderer forgets the renderer without a GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.countingGeneration = 0;
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        AttachGpu(output, r);
        std::mt19937 rng{97};
        REQUIRE(RunWithSprites(output, r, rng));
        DrawSprites(r.writer, rng, 8); // pending
        REQUIRE(r.renderer->LiveFencesForTest() > 0);

        g_generationCalls[0] = 0;
        output.AbandonRenderer();
        CHECK(g_generationCalls[0] == 0);
        CHECK_FALSE(output.RendererAttached());
        CHECK_FALSE(r.renderer->Attached());
        CHECK(r.renderer->LiveFencesForTest() == 0);
        CHECK(output.Live());
        CHECK_FALSE(output.RendererLost());
        output.BeginRun();
        (void)r.writer.ReadFB16(0); // VDP1 in software now: no sync submit
        CHECK(output.FinishRun(error));
        r.renderer.reset();
        CHECK(g_generationCalls[0] == 0);
        CHECK(g_frontend.LinesWith("VDP1 on the GPU:") == 0);

        const std::vector<uint32_t> raw = MakePatternFrame(64, 32);
        unsigned w = 0, h = 0;
        REQUIRE(output.Present(raw.data(), 64, 32, {}, w, h, error));
        output.ContextDestroy();
        PrintLog();
    }
    // The forgotten objects go with the context.
    CloseAndCheckGlErrors(context);
}

// The 2c T3 extras (decision 12 of plan 3b).

// retro_deinit with a live output (Abandon) while VDP1 work is outstanding (fences not signaled, ops pending): no GL
// call, then or at the renderer's destruction.
TEST_CASE("GL output: abandoned with VDP1 work outstanding, it makes no GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.countingGeneration = 0;
        GlOutput output;
        std::string reason;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        AttachGpu(output, r);
        std::mt19937 rng{101};
        REQUIRE(RunWithSprites(output, r, rng));
        DrawSprites(r.writer, rng, 8);
        REQUIRE(r.renderer->HasPendingVdp1Work());
        REQUIRE(r.renderer->LiveFencesForTest() > 0);

        g_generationCalls[0] = 0;
        output.Abandon();
        CHECK(g_generationCalls[0] == 0);
        CHECK_FALSE(output.Live());
        CHECK_FALSE(r.renderer->Attached());
        r.renderer.reset();
        output.ContextDestroy(); // nothing left
        CHECK(g_generationCalls[0] == 0);
        CHECK(g_frontend.LinesWith("VDP1 on the GPU:") == 0);
        PrintLog();
    }
    // The forgotten objects go with the context.
    CloseAndCheckGlErrors(context);
}

// get_current_framebuffer is asked every frame: a frontend that hands out another framebuffer (a resize, a fullscreen
// toggle) gets the next frame there, and the old one is not drawn into again.
TEST_CASE("GL output: a framebuffer changed between frames is followed", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer first(gl, 352, 240), second(gl, 352, 240);
        ConnectFrontend(*context, first.framebuffer);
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
        CheckShown(first, CompositeXrgb(gl, *r.renderer, w, h), w, h);

        Fill(*context, first, 0.25f, 0.5f, 0.75f);
        const std::vector<uint32_t> sentinel = first.ReadRows(352, 240);
        g_frontend.framebuffer = second.framebuffer;
        output.BeginRun();
        ChangeScene(r.writer, 3);
        r.writer.RunFrame();
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        CheckNeutral(gl, second.framebuffer, w, h, true);
        CheckShown(second, CompositeXrgb(gl, *r.renderer, w, h), w, h);
        CHECK(first.ReadRows(352, 240) == sentinel);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// A GL_VERSION the core cannot parse: no compute mode (nor any other: presenting needs the version too), and the
// reason names the string.
TEST_CASE("GL output: an unparsable GL_VERSION gives no compute mode", "[gl]") {
    auto context = OpenGlContext();
    {
        TestFramebuffer target(context->Gl(), 64, 64);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.version = "Fake GL";
        GlOutput output;
        std::string reason;
        CHECK_FALSE(output.ContextReset(reason));
        INFO(reason);
        CHECK(reason.find("\"Fake GL\" not understood") != std::string::npos);
        CHECK(output.Mode() != GlOutputMode::Compute);
        CHECK(output.Mode() == GlOutputMode::None);
        CHECK(output.Context().computeIssue.find("not understood") != std::string::npos);
        Renderer r;
        std::string error;
        CHECK_FALSE(output.AttachRenderer(*r.renderer, error));
        CHECK_FALSE(r.renderer->Attached());
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// ---------------------------------------------------------------------------------------------------------------------
// Internal resolution (plan 4a, Task 5): GlOutput's live changes, as VulkanOutput's (D3-D5).

namespace {

// One shown run of the bitmap scene: BeginRun, a VDP2 frame when `newFrame` (else the composite is presented again),
// PresentRenderer with `settings`. Its answer; the size it reported in w x h.
bool ShowRun(GlOutput &output, Renderer &r, std::string &error, unsigned &w, unsigned &h, bool newFrame = true,
             const GlFrameSettings &settings = {}) {
    output.BeginRun();
    if (newFrame) {
        r.writer.RunFrame();
    }
    return output.PresentRenderer(r.width, r.height, settings, w, h, error);
}

// The renderer's log lines into the fake frontend's log (as libretro.cpp routes them to the frontend's).
void LogRendererToFrontend(Renderer &r) {
    r.renderer->SetLog([](const std::string &text) { g_frontend.log.push_back(text); });
}

// The log lines ending with `text` (a trailing newline aside).
size_t LinesEndingWith(const std::string &text) {
    return static_cast<size_t>(std::count_if(g_frontend.log.begin(), g_frontend.log.end(), [&](std::string line) {
        if (!line.empty() && line.back() == '\n') {
            line.pop_back();
        }
        return line.size() >= text.size() && line.compare(line.size() - text.size(), text.size(), text) == 0;
    }));
}

} // namespace

// Review Focus 1: a change waits for a shown frame with a VDP2 frame; hidden frames record at the old scale and never
// wait; the shown frame applies it with one glFinish (D5) and presents N x frames.
TEST_CASE("GL output: a scale change waits for a shown frame and applies it with one glFinish", "[gl]") {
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
        CHECK(output.InternalScale() == 1);
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        REQUIRE(ShowRun(output, r, error, w, h));
        REQUIRE(r.width == 320);
        REQUIRE(r.height == 224);
        CHECK(output.PresentedScale() == 1);

        output.SetInternalScale(2);
        const uint32_t finishes = g_frontend.finishCalls;
        for (uint32_t run = 0; run < 2; ++run) {
            output.BeginRun();
            r.writer.RunFrame();
            REQUIRE(output.SubmitHidden(error));
            CHECK(output.InternalScale() == 1);
        }
        CHECK(g_frontend.finishCalls == finishes);
        const std::vector<uint32_t> native = CompositeXrgb(gl, *r.renderer, 320, 224);
        CHECK(DistinctColors(native) >= 16);

        output.BeginRun();
        r.writer.RunFrame();
        REQUIRE(output.PresentRenderer(320, 224, {}, w, h, error));
        CHECK(w == 640);
        CHECK(h == 448);
        CHECK(output.InternalScale() == 2);
        CHECK(output.PresentedScale() == 2);
        CHECK(g_frontend.finishCalls == finishes + 1);
        bool opaque = false;
        const std::vector<uint32_t> shown = target.ReadShown(640, 448, opaque);
        CHECK(opaque);
        for (uint32_t i = 0; i < 16; ++i) {
            const uint32_t x = (i * 83 + 5) % 320, y = (i * 59 + 3) % 224;
            CAPTURE(x, y);
            CHECK(shown[size_t{2 * y} * 640 + 2 * x] == native[size_t{y} * 320 + x]);
        }
        output.ContextDestroy();
        CHECK(g_frontend.LinesWith("waits for option changes 1, fallbacks 0") == 1);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// D2: VDP1 upscaling changes alone at 1x touch no N x resources (no wait); at 2x (plan 4b) it applies with the scale,
// in the change's one wait: the N x sprite surface logged once, nothing turned off.
TEST_CASE("GL output: an upscaling change at 1x does not wait; at 2x it applies with the scale", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 704, 704);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        LogRendererToFrontend(r);
        output.SetVdp1Upscaling(true);
        AttachGpu(output, r);
        CHECK(r.renderer->Vdp1UpscalingRequested());
        std::mt19937 rng{109};
        REQUIRE(RunWithSprites(output, r, rng));

        const uint32_t finishes = g_frontend.finishCalls;
        output.SetVdp1Upscaling(false);
        REQUIRE(RunWithSprites(output, r, rng));
        CHECK(g_frontend.finishCalls == finishes);
        CHECK_FALSE(r.renderer->Vdp1UpscalingRequested());
        CHECK(output.InternalScale() == 1);
        CHECK(g_frontend.LinesWith("VDP1 upscaling off") == 0);

        output.SetVdp1Upscaling(true);
        output.SetInternalScale(2);
        REQUIRE(RunWithSprites(output, r, rng));
        CHECK(output.InternalScale() == 2);
        CHECK(output.PresentedScale() == 2);
        CHECK(r.renderer->Vdp1UpscalingRequested());
        CHECK(r.renderer->Vdp1UpscaleScale() == 2);
        CHECK(r.renderer->Vdp2NxSprites());
        CHECK(g_frontend.finishCalls == finishes + 1);
        CHECK(LinesEndingWith("VDP1 upscaling: sprite surface at 2x (20 MiB)") == 1);
        CHECK(g_frontend.LinesWith("VDP1 upscaling off") == 0);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// D3: a context whose storage blocks cannot hold the composite of the requested scale attaches at the largest that
// fits; the line naming the cap is logged once per GlOutput.
TEST_CASE("GL output: the attach takes the storage block cap, logged once", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        g_frontend.storageBlockSize = 16 << 20;
        GlOutput output;
        output.SetInternalScale(4);
        Renderer r;
        SetUpBitmapScene(r.writer);
        std::string reason, error;
        for (uint32_t cycle = 0; cycle < 2; ++cycle) {
            CAPTURE(cycle);
            REQUIRE(output.ContextReset(reason));
            REQUIRE(output.AttachRenderer(*r.renderer, error));
            CHECK(output.InternalScale() == 3);
            CHECK(r.renderer->InternalScale() == 3);
            CHECK(r.renderer->RequestedInternalScale() == 4);
            unsigned w = 0, h = 0;
            REQUIRE(ShowRun(output, r, error, w, h));
            CHECK(w == 960);
            CHECK(h == 672);
            CHECK(output.PresentedScale() == 3);
            output.ContextDestroy();
        }
        CHECK(g_frontend.LinesWith("internal resolution at most 3x") == 1);
        CHECK(LinesEqual("OpenGL: internal resolution at most 3x on this context (GL_MAX_SHADER_STORAGE_BLOCK_SIZE "
                         "16777216 < 23068672 for 4x)") == 1);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// D4: the output texture of the new scale is made before the renderer changes scale; when it cannot be, the renderer
// stays where it is.
TEST_CASE("GL output: the texture is fitted before the renderer changes scale; one that cannot be made keeps the scale",
          "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        LogRendererToFrontend(r);
        output.SetInternalScale(2);
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(w == 640);
        CHECK(output.InternalScale() == 2);

        g_frontend.failTextureWiderThan = 1056;
        output.SetInternalScale(4);
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(output.InternalScale() == 2);
        CHECK(w == 640);
        CHECK(h == 448);
        CHECK(LinesEqual("Internal resolution 4x: creating the 1280x896 output texture failed: GL_OUT_OF_MEMORY; "
                         "staying at 2x") == 1);

        output.SetInternalScale(3);
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(output.InternalScale() == 3);
        CHECK(w == 960);
        CHECK(h == 672);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// A frame size whose texture cannot be made at the renderer's scale: a lower scale (FallBackOutput: one glFinish), and
// the request tried again on the restore schedule, applied with the next VDP2 frame.
TEST_CASE("GL output: a texture the new frame size cannot get falls back to a lower scale, then the request is "
          "restored",
          "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        output.SetInternalScale(4);
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        CHECK(output.InternalScale() == 4);
        SetUpBitmapScene(r.writer);

        g_frontend.failTextureWiderThan = 1056;
        const GlFrameSettings cropped{32, 32, 0};
        unsigned w = 0, h = 0;
        REQUIRE(ShowRun(output, r, error, w, h, true, cropped));
        CHECK(output.InternalScale() == 3);
        CHECK(output.PresentedScale() == 3);
        CHECK(w == 864);
        CHECK(h == 576);
        CHECK(LinesEqual("Internal resolution 4x: creating the 1152x768 output texture failed: GL_OUT_OF_MEMORY; "
                         "using 3x") == 1);

        // The limit lifted: the first attempt after the schedule's delay, applied with the next VDP2 frame only
        g_frontend.failTextureWiderThan = 0;
        for (uint32_t run = 0; run <= brimir::gpu::ScaleRestoreSchedule::kFirstDelay; ++run) {
            REQUIRE(ShowRun(output, r, error, w, h, false, cropped));
        }
        CHECK(LinesEqual("Internal resolution: trying 4x again (attempt 1 of 3)") == 1);
        CHECK(output.InternalScale() == 3);
        REQUIRE(ShowRun(output, r, error, w, h, true, cropped));
        CHECK(output.InternalScale() == 4);
        CHECK(w == 1152);
        CHECK(h == 768);
        CHECK(LinesEqual("Internal resolution: restored 4x") == 1);
        output.ContextDestroy();
        CHECK(g_frontend.LinesWith("internal resolution restores tried 1, succeeded 1") == 1);
        CHECK(g_frontend.LinesWith("fallbacks 1") == 1);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// A change that loses the back half (not even the previous scale's layers again): nothing is presented, the renderer
// counts as detached, and libretro.cpp's re-attach brings it back.
TEST_CASE("GL output: a back half lost at a scale change leaves the renderer detached for a re-attach", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        output.SetInternalScale(2);
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(output.InternalScale() == 2);

        // 4x's layers, then 2x's again (6 layers of 1408 x 1024), are above the limit
        g_frontend.failAllocAbove = 30 << 20;
        output.SetInternalScale(4);
        CHECK_FALSE(ShowRun(output, r, error, w, h));
        CHECK(error == "the OpenGL VDP2 renderer lost its resources at an internal resolution change");
        CHECK_FALSE(output.RendererAttached());
        CHECK(output.InternalScale() == 1);

        REQUIRE(output.AttachRenderer(*r.renderer, error));
        CHECK(output.RendererAttached());
        CHECK(output.InternalScale() == 1);
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(w == 320);
        CHECK(h == 224);
        CHECK(output.PresentedScale() == 1);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 2: a change made before a context reset (a fullscreen toggle right after the Quick Menu change) is
// taken by the attach, with no wait.
TEST_CASE("GL output: a scale change before a context reset applies at the attach, without a wait", "[gl]") {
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
        REQUIRE(ShowRun(output, r, error, w, h));

        output.SetInternalScale(2);
        output.ContextDestroy();
        REQUIRE(output.ContextReset(reason));
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        CHECK(output.InternalScale() == 2);
        const uint32_t finishes = g_frontend.finishCalls;
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(w == 640);
        CHECK(h == 448);
        CHECK(g_frontend.finishCalls == finishes);
        output.ContextDestroy();
        CHECK(g_frontend.LinesWith("waits for option changes 0") == 2);
        CHECK(g_frontend.LinesWith("waits for option changes 1") == 0);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 5: a GL_OUT_OF_MEMORY a driver reports after the change, not at the allocation, is taken before the next
// frame's work (logged once) and fails nothing: neither the frames nor a change applied in the same frame.
TEST_CASE("GL output: an out-of-memory flag raised after a live change is taken and logged once", "[gl]") {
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
        REQUIRE(ShowRun(output, r, error, w, h));
        output.SetInternalScale(2);
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(output.InternalScale() == 2);

        g_frontend.lateOutOfMemory = true;
        for (uint32_t frame = 0; frame < 2; ++frame) {
            CAPTURE(frame);
            REQUIRE(ShowRun(output, r, error, w, h));
            CHECK(output.InternalScale() == 2);
            CHECK(w == 640);
        }
        CHECK(g_frontend.LinesWith("OpenGL: error flags the frontend left set (0x0505)") == 1);

        // A late flag before the frame that applies a change: taken before the change's allocations
        g_frontend.lateOutOfMemory = true;
        output.SetInternalScale(3);
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(output.InternalScale() == 3);
        CHECK(w == 960);
        CHECK(g_frontend.LinesWith("left set") == 1);
        CHECK(g_frontend.LinesWith("staying at") == 0);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// A GL_OUT_OF_MEMORY left set before the attach (the frontend's, or a driver's late one) is taken before its texture
// fits: the attach is at the scale requested, not below it.
TEST_CASE("GL output: an out-of-memory flag left set before the attach does not lower its scale", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 704, 704);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        output.SetInternalScale(2);
        g_frontend.lateOutOfMemory = true;
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        CHECK(output.InternalScale() == 2);
        CHECK(g_frontend.LinesWith("at most") == 0);
        CHECK(g_frontend.LinesWith("OpenGL: error flags the frontend left set (0x0505)") == 1);
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(w == 640);
        CHECK(h == 448);
        output.ContextDestroy();
        CHECK(g_frontend.LinesWith("output textures created 1, failed 0,") == 1);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// The attach's texture cannot be made at the scale requested: the highest below it that can be is used (logged, with
// the failure's backoff line), and the renderer is attached at it.
TEST_CASE("GL output: an attach whose texture cannot be made at the scale requested attaches lower, logged", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        g_frontend.failTextureWiderThan = 1056;
        output.SetInternalScale(4);
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        CHECK(output.InternalScale() == 3);
        CHECK(r.renderer->InternalScale() == 3);
        CHECK(LinesEqual("Internal resolution 4x: creating the 1280x896 output texture failed: GL_OUT_OF_MEMORY; at "
                         "most 3x") == 1);
        CHECK(LinesEqual("OpenGL frame output: creating the 1280x896 output texture failed: GL_OUT_OF_MEMORY at 4x; "
                         "the same request is retried after a backoff") == 1);
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(output.InternalScale() == 3);
        CHECK(output.PresentedScale() == 3);
        CHECK(w == 960);
        CHECK(h == 672);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// An attach that fails above 1x (the renderer's resources cannot be made, at any scale) leaves the texture at 1x: the
// software renderer's frames are native.
TEST_CASE("GL output: an attach that fails above 1x fits the texture to 1x again", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        // The 2x texture (640 x 448) can be made; the renderer's layers, even at 1x, cannot
        g_frontend.failAllocAbove = 1200000;
        output.SetInternalScale(2);
        CHECK_FALSE(output.AttachRenderer(*r.renderer, error));
        CHECK_FALSE(output.RendererAttached());
        CHECK(g_frontend.LinesWith("at most") == 0);
        output.ContextDestroy();
        // The 2x texture, then the 1x one
        CHECK(g_frontend.LinesWith("output textures created 2, failed 0,") == 1);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// The texture of the new scale can be made but the renderer's resources at it cannot: the renderer keeps its scale
// (logged) and the texture follows it back.
TEST_CASE("GL output: a scale the renderer cannot allocate keeps the previous one, logged", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        output.SetInternalScale(2);
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(output.InternalScale() == 2);

        // 2x's layers (6 of 1408 x 1024) and the 4x texture can be made, 4x's layers (6 of 2816 x 2048) cannot
        g_frontend.failAllocAbove = 64 << 20;
        output.SetInternalScale(4);
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(output.RendererAttached());
        CHECK(output.InternalScale() == 2);
        CHECK(output.PresentedScale() == 2);
        CHECK(w == 640);
        CHECK(h == 448);
        CHECK(LinesEqual("Internal resolution 4x could not be allocated; staying at 2x") == 1);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Plan 4a's M3: a fallback whose lower scale loses the back half (not even the old scale's layers again) answers the
// loss, as a change that loses it does, and tries no scale below it.
TEST_CASE("GL output: a fallback that loses the back half reports the loss and stops", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        LogRendererToFrontend(r);
        output.SetInternalScale(4);
        output.SetVdp1Upscaling(false);
        REQUIRE(output.AttachRenderer(*r.renderer, error));
        CHECK(output.InternalScale() == 4);
        SetUpBitmapScene(r.writer);
        unsigned w = 0, h = 0;
        REQUIRE(ShowRun(output, r, error, w, h));
        CHECK(w == 1280);

        // The cropped frame's 1152-wide texture cannot be made; at 3x, its layers (6 of 2112 x 1536, 74.25 MiB) cannot
        // be either, nor 4x's again (6 of 2816 x 2048, 132 MiB)
        g_frontend.failTextureWiderThan = 1056;
        g_frontend.failAllocAbove = 70 << 20;
        const GlFrameSettings cropped{32, 32, 0};
        CHECK_FALSE(ShowRun(output, r, error, w, h, true, cropped));
        CHECK(error == "the OpenGL VDP2 renderer lost its resources at an internal resolution change");
        CHECK_FALSE(output.RendererAttached());
        CHECK(LinesEndingWith("; using 2x") == 0);
        CHECK(LinesEndingWith("; using 1x") == 0);
        output.ContextDestroy();
        // 4x's texture, then 3x's (the last tried): none of 2x or 1x
        CHECK(g_frontend.LinesWith("output textures created 2, failed 1,") == 1);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// ---------------------------------------------------------------------------------------------------------------------
// VDP1 upscaling (plan 4b, Task 7): GlOutput's suspension, and changes during hidden frames.

// Review Focus 3: VDP1 ops that cannot be recorded for upload space (a GPU short of memory) with VDP1 upscaling on: the
// next shown frame turns it off before anything is recorded (one glFinish, a fallback, logged), the scale kept.
TEST_CASE("GL output: VDP1 ops that cannot be recorded with upscaling on turn it off before the next frame", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 704, 704);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        LogRendererToFrontend(r);
        output.SetInternalScale(2);
        output.SetVdp1Upscaling(true);
        AttachGpu(output, r);
        std::mt19937 rng{127};
        // Every frame context with its readback buffer: the fault below refuses the arena's growth alone
        for (uint32_t run = 0; run < 2; ++run) {
            REQUIRE(RunWithSprites(output, r, rng));
        }
        REQUIRE(r.renderer->Vdp1UpscaleScale() == 2);

        // More VDP1 commands than any frame before (about 4.6 MiB to upload, above the attach's 2 MiB FBRAM upload):
        // the VDP1 upload arena grows, and cannot
        g_frontend.failAllocAbove = 1;
        output.BeginRun();
        DrawSprites(r.writer, rng, 2048);
        r.writer.RunFrame();
        unsigned w = 0, h = 0;
        (void)output.PresentRenderer(r.width, r.height, {}, w, h, error);
        (void)output.FinishRun(error);
        CHECK(g_frontend.LinesWith("VDP1: recording the VDP1 ops failed") >= 1);
        CHECK(r.renderer->Vdp1UpscaleScale() == 2);

        g_frontend.failAllocAbove = 0;
        const uint32_t finishes = g_frontend.finishCalls;
        REQUIRE(RunWithSprites(output, r, rng));
        CHECK(r.renderer->Vdp1UpscaleScale() == 0);
        CHECK(output.InternalScale() == 2);
        CHECK(LinesEndingWith("VDP1 upscaling off at 2x: the GPU is short of memory") == 1);
        CHECK(g_frontend.finishCalls == finishes + 1);
        output.ContextDestroy();
        CHECK(g_frontend.LinesWith("fallbacks 1") == 1);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 4: an upscaling change waits for a shown frame; hidden frames (run-ahead) record with the N x surface as
// it is and never wait; the shown frame applies it with one glFinish.
TEST_CASE("GL output: an upscaling change waits for a shown frame; hidden frames keep the N x surface", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 704, 704);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        LogRendererToFrontend(r);
        output.SetInternalScale(2);
        output.SetVdp1Upscaling(true);
        AttachGpu(output, r);
        std::mt19937 rng{131};
        REQUIRE(RunWithSprites(output, r, rng));
        REQUIRE(r.renderer->Vdp1UpscaleScale() == 2);

        output.SetVdp1Upscaling(false);
        const uint32_t finishes = g_frontend.finishCalls;
        for (uint32_t run = 0; run < 2; ++run) {
            CAPTURE(run);
            output.BeginRun();
            DrawSprites(r.writer, rng, 8);
            r.writer.RunFrame();
            REQUIRE(output.SubmitHidden(error));
            DrawSprites(r.writer, rng, 8);
            CHECK(output.FinishRun(error));
            CHECK(r.renderer->Vdp1UpscaleScale() == 2);
        }
        CHECK(g_frontend.finishCalls == finishes);

        REQUIRE(RunWithSprites(output, r, rng));
        CHECK(r.renderer->Vdp1UpscaleScale() == 0);
        CHECK_FALSE(r.renderer->Vdp1UpscalingRequested());
        CHECK(output.InternalScale() == 2);
        CHECK(g_frontend.finishCalls == finishes + 1);
        output.ContextDestroy();
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// D13 (plan 4b, Task 8): the detach logs gpu-common's N x line (Vulkan's text) after the two VDP1 lines, with the N x
// work of the record calls since the attach: a shown frame's after PresentRenderer's record, a hidden one's after
// SubmitHidden's, and FinishRun's ops-only records as hidden (they decode no sprite surface: no N x sprite frame).
TEST_CASE("GL output: the N x statistics line counts shown and hidden frames", "[gl]") {
    const bool upscaling = GENERATE(true, false);
    CAPTURE(upscaling);
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 704, 704);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        output.SetInternalScale(2);
        output.SetVdp1Upscaling(upscaling);
        AttachGpu(output, r);
        std::mt19937 rng{137};
        for (uint32_t run = 0; run < 2; ++run) {
            REQUIRE(RunWithSprites(output, r, rng));
        }
        for (uint32_t run = 0; run < 2; ++run) {
            output.BeginRun();
            DrawSprites(r.writer, rng, 8);
            r.writer.RunFrame();
            REQUIRE(output.SubmitHidden(error));
            DrawSprites(r.writer, rng, 8);
            REQUIRE(output.FinishRun(error));
        }
        REQUIRE(r.renderer->Vdp1UpscaleScale() == (upscaling ? 2u : 0u));
        output.ContextDestroy();

        CHECK(g_frontend.LinesWith("N x sprite frames") == 1);
        // After the two VDP1 lines
        const auto at = [](const std::string &text) {
            return std::find_if(g_frontend.log.begin(), g_frontend.log.end(),
                                [&](const std::string &line) { return line.find(text) != std::string::npos; });
        };
        CHECK(at("VDP1 state loads") < at("N x sprite frames"));
        if (upscaling) {
            const std::string prefix =
                "[Brimir] VDP1 upscaling: N x sprite frames shown 2, hidden 2; N x VDP1 passes shown ";
            const auto line = at(prefix);
            REQUIRE(line != g_frontend.log.end());
            REQUIRE(line->rfind(prefix, 0) == 0);
            unsigned long long shown = 0, hidden = 0;
            CHECK(std::sscanf(line->c_str() + prefix.size(), "%llu, hidden %llu", &shown, &hidden) == 2);
            // The surface's rebuild and each run's sprites, in the shown and the hidden runs
            CHECK(shown >= 2);
            CHECK(hidden >= 2);
        } else {
            CHECK(LinesEqual(brimir::gpu::FormatNxRecordCounts({}, {})) == 1);
            CHECK(g_frontend.LinesWith("N x sprite frames shown 0, hidden 0; N x VDP1 passes shown 0, hidden 0") == 1);
        }
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// D13's counting point in FinishRun: shown runs alone, each with sprites after its frame. Only FinishRun's ops-only
// records can count as hidden: no hidden N x sprite frame, and their VDP1 N x passes (one record per run at least).
TEST_CASE("GL output: FinishRun's ops-only records count as hidden VDP1 N x passes", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 704, 704);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        output.SetInternalScale(2);
        output.SetVdp1Upscaling(true);
        AttachGpu(output, r);
        std::mt19937 rng{149};
        for (uint32_t run = 0; run < 2; ++run) {
            REQUIRE(RunWithSprites(output, r, rng));
        }
        REQUIRE(r.renderer->Vdp1UpscaleScale() == 2);
        output.ContextDestroy();

        CHECK(g_frontend.LinesWith("VDP1 on the GPU: 2 ops-only submits,") == 1);
        const std::string prefix =
            "[Brimir] VDP1 upscaling: N x sprite frames shown 2, hidden 0; N x VDP1 passes shown ";
        const auto line = std::find_if(g_frontend.log.begin(), g_frontend.log.end(),
                                       [&](const std::string &text) { return text.rfind(prefix, 0) == 0; });
        REQUIRE(line != g_frontend.log.end());
        unsigned long long shown = 0, hidden = 0;
        CHECK(std::sscanf(line->c_str() + prefix.size(), "%llu, hidden %llu", &shown, &hidden) == 2);
        CHECK(shown >= 2);
        CHECK(hidden >= 2);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// D9 (plan 4b decision 8): with the frame probe on, PresentRenderer stamps a span from before its record to after the
// draw, and each span collected (by the next frame, or by the context's destruction) is logged as "OpenGL probe:
// frame_gpu_us N" (DEBUG). Off: no line and no timestamp call (the renderer's FrameProbe is not set here, so its VDP1
// spans stay off too). A context without timestamps (llvmpipe may have none) says so once and logs no time.
TEST_CASE("GL output: with the frame probe, one frame_gpu_us line per collected frame", "[gl]") {
    const bool probe = GENERATE(true, false);
    CAPTURE(probe);
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        GLint bits = 0;
        gl.glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
        CAPTURE(bits);
        TestFramebuffer target(gl, 704, 704);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason;
        REQUIRE(output.ContextReset(reason));
        output.SetFrameProbe(probe);
        Renderer r;
        AttachGpu(output, r);
        std::mt19937 rng{151};
        for (uint32_t run = 0; run < 4; ++run) {
            REQUIRE(RunWithSprites(output, r, rng));
            gl.glFinish();
        }
        const std::string prefix = "[Brimir] OpenGL probe: frame_gpu_us ";
        const size_t whileRunning = g_frontend.LinesWith(prefix);
        output.ContextDestroy();
        if (probe && bits != 0) {
            // Frames 1-3 collected by frames 2-4, frame 4 by the destruction (after its glFinish)
            CHECK(whileRunning >= 3);
            CHECK(g_frontend.LinesWith(prefix) == 4);
            for (const std::string &line : g_frontend.log) {
                if (line.rfind(prefix, 0) == 0) {
                    double us = 0;
                    CHECK(std::sscanf(line.c_str() + prefix.size(), "%lf", &us) == 1);
                    CHECK(us > 0.0);
                }
            }
            CHECK(g_frontend.LinesWith("OpenGL probe: no GPU timestamps") == 0);
        } else if (probe) {
            CHECK(g_frontend.LinesWith(prefix) == 0);
            CHECK(g_frontend.LinesWith("OpenGL probe: no GPU timestamps") == 1);
        } else {
            CHECK(g_frontend.LinesWith("OpenGL probe") == 0);
            CHECK(g_frontend.timestampCalls == 0);
        }
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}

// ---------------------------------------------------------------------------------------------------------------------
// A frame that cannot be presented (plan 4b, Task 8b)

namespace {

// The software renderer over its own VDP state, its last frame captured (packed XBGR; test_gl_vdp_renderer.cpp's).
struct Software {
    std::unique_ptr<ymir::vdp::VDPState> state = std::make_unique<ymir::vdp::VDPState>();
    ymir::vdp::config::VDP2DebugRender debug{};
    ymir::vdp::config::VDP2AccessPatternsConfig access{};
    std::unique_ptr<ymir::vdp::SoftwareVDPRenderer> renderer =
        std::make_unique<ymir::vdp::SoftwareVDPRenderer>(*state, debug, access);
    std::vector<uint32_t> frame;
    uint32_t width = 0, height = 0;

    Software() {
        renderer->SwCallbacks.FrameComplete.Rebind(this, [](uint32 *fb, uint32 w, uint32 h, void *ctx) {
            auto &out = *static_cast<Software *>(ctx);
            out.frame.assign(fb, fb + static_cast<size_t>(w) * h);
            out.width = w;
            out.height = h;
        });
    }
};

} // namespace

// PresentRenderer returns before its record when the frame's texture cannot be made (a new size at 1x: no lower
// scale), so the frame stays pending with the run's VDP1 ops after it (none before). FinishRun records it with them,
// as VulkanOutput's hidden submit at the end of the run does: no failure, nothing left for the next run, the frame in
// the composite (a fresh one: the run before recorded VDP1 work alone), which the next run presents again (no VDP2
// frame ended in it), equal to software's; the run after shows those sprites, equal to software's too.
TEST_CASE("GL output: FinishRun records a frame that could not be presented with the VDP1 ops after it", "[gl]") {
    constexpr uint32_t SPCTL = 0x0E0, PRISA = 0x0F0, PRISD = 0x0F6;
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        TestFramebuffer target(gl, 352, 240);
        ConnectFrontend(*context, target.framebuffer);
        GlOutput output;
        std::string reason, error;
        REQUIRE(output.ContextReset(reason));
        Renderer r;
        Software sw;
        r.writer.Attach(*sw.state, *sw.renderer);
        AttachGpu(output, r);
        r.writer.Reg(SPCTL, 0x0020); // sprite type 0, palette and RGB words
        for (uint32_t reg = PRISA; reg <= PRISD; reg += 2) {
            r.writer.Reg(reg, 0x0707);
        }
        std::mt19937 rng{151};
        unsigned w = 0, h = 0;
        // The attach's FBRAM upload alone: the ops-only record, the composite still fresh
        output.BeginRun();
        REQUIRE(r.renderer->HasPendingVdp1Work());
        REQUIRE(output.FinishRun(error));
        REQUIRE_FALSE(r.renderer->HasPendingVdp1Work());

        g_frontend.failTextureWiderThan = 64;
        output.BeginRun();
        r.writer.RunFrame();
        DrawSprites(r.writer, rng, 8);
        CHECK_FALSE(output.PresentRenderer(r.width, r.height, {32, 32, 0}, w, h, error));
        CHECK_FALSE(error.empty());
        REQUIRE(r.renderer->HasPendingFrame());
        std::string finishError;
        CHECK(output.FinishRun(finishError));
        CHECK(finishError == "");
        CHECK_FALSE(r.renderer->HasPendingFrame());
        CHECK_FALSE(r.renderer->HasPendingVdp1Work());
        const std::vector<uint32_t> before = sw.frame;

        g_frontend.failTextureWiderThan = 0;
        REQUIRE(ShowRun(output, r, error, w, h, false));
        REQUIRE(sw.width == w);
        REQUIRE(sw.height == h);
        CheckShown(target, ToXrgb(before), w, h);
        REQUIRE(output.FinishRun(error));

        // The sprites displayed (the swap) in the next frame
        output.BeginRun();
        r.writer.SwapFramebuffers();
        r.writer.RunFrame();
        REQUIRE(output.PresentRenderer(r.width, r.height, {}, w, h, error));
        CheckShown(target, ToXrgb(sw.frame), w, h);
        CHECK(CountMismatches(sw.frame, before, w) > 1000);
        REQUIRE(output.FinishRun(error));
        output.ContextDestroy();
        // A frame record, not an ops-only one: the first run's alone
        CHECK(g_frontend.LinesWith("VDP1 on the GPU: 1 ops-only submits,") == 1);
        PrintLog();
    }
    CloseAndCheckGlErrors(context);
}
