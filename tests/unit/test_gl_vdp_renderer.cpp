// The OpenGL VDP renderer (gpu/gl/gl_vdp_renderer.hpp) and its VDP2 back half (gpu/gl/vdp2_gl_backend.hpp) on a
// headless context ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): the attach at 1x with
// VDP1 in software, the texture filters, no GL call from a back half destroyed without a current context or abandoned
// (counted through a table of counting wrappers around the context's functions), and frames recorded by the back half
// against the software renderer's (the scene writer of vdp2_scene.hpp driving both renderers), also with GL state left
// behind by a frontend and with a composite clear inside a frame.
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
#include <cstring>
#include <functional>
#include <iomanip>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using brimir::gpu::Vdp1Mode;
using brimir::gpu::gl::GlContextCurrent;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlVDPRenderer;
using brimir::gpu::gl::HeadlessGlContext;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::OpenGlContext;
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

// The composite's first `words` words, once the GL finished the frame.
std::vector<uint32_t> ReadComposite(const GlFunctions &gl, GLuint buffer, uint32_t words) {
    gl.glFinish();
    // The compose shader wrote the buffer; the map reads it.
    gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    gl.glBindBuffer(GL_COPY_READ_BUFFER, buffer);
    std::vector<uint32_t> words32(words);
    const void *mapped =
        gl.glMapBufferRange(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(words) * 4, GL_MAP_READ_BIT);
    if (mapped != nullptr) {
        std::memcpy(words32.data(), mapped, size_t{words} * 4);
        gl.glUnmapBuffer(GL_COPY_READ_BUFFER);
    } else {
        words32.clear();
    }
    gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
    return words32;
}

// Runs `scene` through the software renderer and the GL renderer (attached at 1x on `context`) with the same writes,
// records each GL frame (RecordPendingFrame; `beforeRecord(frame)` first, `afterRecord(frame, renderer)` after) and
// checks every frame equal to software's in RGB. Returns the software frames.
std::vector<Frame> CompareWithSoftware(HeadlessGlContext &context, const Vdp2Scene &scene,
                                       const std::function<void(uint32_t frame)> &beforeRecord = {},
                                       const std::function<void(uint32_t frame, GlVDPRenderer &)> &afterRecord = {}) {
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

        const std::vector<uint32_t> gpu =
            ReadComposite(gl, r.renderer->CompositeBuffer(), capture.width * capture.height);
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
// the integer textures incomplete), a stray program is in use and a stray buffer is bound to storage buffer bindings 0-7.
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
    {
        const std::vector<Frame> frames = CompareWithSoftware(*context, BitmapNBGScene(), [&](uint32_t) {
            for (GLuint unit = 0; unit < 8; ++unit) {
                gl.glBindSampler(unit, sampler);
                gl.glBindBufferBase(GL_SHADER_STORAGE_BUFFER, unit, stray);
            }
            gl.glUseProgram(program);
        });
        REQUIRE(frames.size() == 2);
        CHECK(DistinctColors(frames.back(), 0, frames.back().height) >= 16);
    }
    gl.glUseProgram(0);
    for (GLuint unit = 0; unit < 8; ++unit) {
        gl.glBindSampler(unit, 0);
    }
    deleteSamplers(1, &sampler);
    gl.glDeleteProgram(program);
    gl.glDeleteBuffers(1, &stray);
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
