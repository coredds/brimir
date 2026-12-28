// The OpenGL VDP renderer (gpu/gl/gl_vdp_renderer.hpp) and its VDP2 back half (gpu/gl/vdp2_gl_backend.hpp) on a
// headless context ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): the attach at 1x with
// VDP1 in software, the texture filters, no GL call from a back half destroyed without a current context, with another
// context current or abandoned (counted through a table of counting wrappers around the context's functions), the
// out-of-memory paths (faults injected through that table), and frames recorded by the back half against the software
// renderer's (the scene writer of vdp2_scene.hpp driving both renderers), also with GL state left behind by a frontend,
// with a composite clear inside a frame and back to back. Internal resolution 2x-4x (stage 4a): the resources per N,
// the scales a creation and an attach try, a live change (rescaled or cleared) and its failures (faults by allocation
// size), and an abandon with a rescale pending. Then VDP1 on the GPU at the renderer level (stage 3a): the
// FBRAM uploaded at the attach survives the first records, every record call that begins a context reports a fence of
// its own, the hooks a save or a destructor can call make no GL call without our context, abandoning the context in
// Gpu mode makes none and forgets it, sync submits answer Completed, NotIssued and IssuedIncomplete (a fence wait that
// fails, through the faulting table) without replaying any op, a context below VDP1's storage block size keeps VDP1 in
// software, a context identified by its thread only (no handle) works on that thread and makes no GL call on another,
// and Software VDP1 mode is unchanged. Then VDP1 upscaling (stage 4b): VDP2's N x sprite layers per surface and scale,
// the N x surface and layers per N, the N x sprite pass and compose in a frame (on a replicated surface, equal to the
// native sprite layers'), a scale change with the rebuild pending, the refusals (memory, a program build), the order
// of the destruction, and an abandon with them live.
#include "catch_amalgamated.hpp"

#include "gl_counting_table.hpp"
#include "gl_test_context.hpp"
#include "vdp2_scene.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_vdp_renderer.hpp>
#include <gpu/gl/vdp2_gl_backend.hpp>
#include <gpu/vdp1/vdp1_hw_params.hpp>

#include <ymir/hw/vdp/renderer/vdp_renderer_sw.hpp>
#include <ymir/hw/vdp/vdp_configs.hpp>
#include <ymir/hw/vdp/vdp_state.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iomanip>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using brimir::gpu::GpuFence;
using brimir::gpu::SyncSubmitOutcome;
using brimir::gpu::SyncSubmitResult;
using brimir::gpu::Vdp1Mode;
using brimir::gpu::gl::GlContextCurrent;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlVDPRenderer;
using brimir::gpu::gl::HeadlessGlContext;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::CountingTable;
using brimir::test::FaultingTable;
using brimir::test::g_faults;
using brimir::test::g_glCalls;
using brimir::test::NullGlContextHandle;
using brimir::test::OpenGlContext;
using brimir::test::ReadGlComposite;
using brimir::test::Vdp2Scene;
using brimir::test::Vdp2SceneWriter;

namespace {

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

// The software renderer over its own VDP state, its last frame captured.
struct Software {
    std::unique_ptr<ymir::vdp::VDPState> state = std::make_unique<ymir::vdp::VDPState>();
    ymir::vdp::config::VDP2DebugRender debug{};
    ymir::vdp::config::VDP2AccessPatternsConfig access{};
    std::unique_ptr<ymir::vdp::SoftwareVDPRenderer> renderer =
        std::make_unique<ymir::vdp::SoftwareVDPRenderer>(*state, debug, access);
    Frame frame;

    Software() {
        renderer->SwCallbacks.FrameComplete.Rebind(&frame, [](uint32 *fb, uint32 w, uint32 h, void *ctx) {
            auto &out = *static_cast<Frame *>(ctx);
            out.pixels.assign(fb, fb + static_cast<size_t>(w) * h);
            out.width = w;
            out.height = h;
        });
    }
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

    Software sw;
    const Frame &capture = sw.frame;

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
    writer.Attach(*sw.state, *sw.renderer);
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

// The pixels of the composite at internal resolution n (pitch n * width, n * height rows) that differ in RGB from the
// software pixel their n x n block covers (all of them when the composite cannot be read).
uint32_t PixelsDifferingAt(const GlFunctions &gl, GlVDPRenderer &renderer, const Frame &software, uint32_t n) {
    const uint32_t pitch = software.width * n, rows = software.height * n;
    const std::vector<uint32_t> gpu = ReadGlComposite(gl, renderer.CompositeBuffer(), pitch * rows);
    if (gpu.size() != size_t{pitch} * rows) {
        return pitch * rows;
    }
    uint32_t diffs = 0;
    for (uint32_t y = 0; y < rows; ++y) {
        for (uint32_t x = 0; x < pitch; ++x) {
            const uint32_t expected = software.pixels[size_t{y / n} * software.width + x / n];
            diffs += (gpu[size_t{y} * pitch + x] & 0xFFFFFF) != (expected & 0xFFFFFF) ? 1 : 0;
        }
    }
    return diffs;
}

// What a GL buffer and a texture array's level 0 are: the buffer's size, the texture's width, height and layers.
struct GlObjectQueries {
    PFNGLGETBUFFERPARAMETERI64VPROC bufferParameter;
    PFNGLGETTEXLEVELPARAMETERIVPROC texLevelParameter;

    explicit GlObjectQueries(HeadlessGlContext &context)
        // Not in the loader's list (the renderer never asks)
        : bufferParameter(reinterpret_cast<PFNGLGETBUFFERPARAMETERI64VPROC>(
              context.ProcAddress()("glGetBufferParameteri64v"))),
          texLevelParameter(
              reinterpret_cast<PFNGLGETTEXLEVELPARAMETERIVPROC>(context.ProcAddress()("glGetTexLevelParameteriv"))) {
        REQUIRE(bufferParameter != nullptr);
        REQUIRE(texLevelParameter != nullptr);
    }
    GLint64 BufferSize(const GlFunctions &gl, GLuint buffer) const {
        GLint64 size = -1;
        gl.glBindBuffer(GL_COPY_READ_BUFFER, buffer);
        bufferParameter(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &size);
        gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
        return size;
    }
    std::array<GLint, 3> ArraySize(const GlFunctions &gl, GLuint texture) const {
        std::array<GLint, 3> size{-1, -1, -1};
        gl.glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
        texLevelParameter(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_WIDTH, &size[0]);
        texLevelParameter(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_HEIGHT, &size[1]);
        texLevelParameter(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_DEPTH, &size[2]);
        gl.glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        return size;
    }
};

// The background layer texture of a back half (TexturesForTest's last).
GLuint BGLayers(const brimir::gpu::gl::Vdp2GlBackend &backend) {
    return backend.TexturesForTest().back().texture;
}

constexpr uint32_t kSlice = brimir::gpu::vdp1::kFbramSliceSize;
constexpr uint32_t kFbram = brimir::gpu::vdp1::kFbramBufferSize;

// The fence a GLsync is as the core holds it, and back.
GpuFence ToFence(GLsync sync) {
    return static_cast<GpuFence>(reinterpret_cast<std::uintptr_t>(sync));
}
GLsync ToSync(GpuFence fence) {
    return reinterpret_cast<GLsync>(static_cast<std::uintptr_t>(fence));
}

bool Contains(const std::vector<GLsync> &syncs, GLsync sync, size_t from = 0) {
    return std::find(syncs.begin() + static_cast<std::ptrdiff_t>(from), syncs.end(), sync) != syncs.end();
}

// VDP1 command table at VRAM 0 (system clipping, local coordinates 0,0, `count` random RGB polygons, end), drawn into
// the draw framebuffer (no swap).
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

// A renderer attached in Gpu VDP1 mode on `gl` (its writer attached first, as VDP::InstallRenderer does before the
// frontend's context arrives), with `frameContexts` frame contexts and the one-NBG scene's VDP2 state; VDP1 upscaling
// requested before the attach when `upscaling`.
struct GpuRig {
    Renderer r;
    Vdp2SceneWriter writer;

    explicit GpuRig(const GlFunctions &gl, uint32_t frameContexts = 1, bool upscaling = false) {
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        r.renderer->SetVdp1Mode(Vdp1Mode::Gpu);
        r.renderer->SetVdp1Upscaling(upscaling);
        std::string error;
        const bool attached = r.renderer->AttachContext(gl, frameContexts, error);
        INFO(error);
        REQUIRE(attached);
        REQUIRE(r.renderer->GpuVdp1());
        REQUIRE(r.renderer->Vdp1Backend() != nullptr);
    }
    GlVDPRenderer &renderer() { return *r.renderer; }
    void ShowLog() const {
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
};

} // namespace

TEST_CASE("GL renderer: attach creates the VDP2 back half at 1x with VDP1 in software", "[gl]") {
    auto context = OpenGlContext();
    {
        Renderer r; // VDP1 mode Software until set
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

// -----------------------------------------------------------------------------
// Internal resolution 2x-4x (stage 4a). A GPU short of memory is the faulting table's allocation limit: 34 MiB takes
// the 2x background layers (1408 x 1024 x 6 x 4 bytes, 33 MiB exactly) and every composite, not the 3x or 4x layers;
// 16 MiB not even the 2x layers.

constexpr GLsizeiptr kMiB = 1 << 20;

// Mirrors Vulkan's "Vdp2VulkanBackend: scale resources per N ..." (test_gpu_vdp2_scenes.cpp): the bytes per N, a live
// SetScale to every N with the resources of that N, a creation at N, and the candidates a creation tries (N, then a
// fallback below it, then 1x), each failure but the last logged.
TEST_CASE("GL renderer: VDP2 scale resources per N, the candidates at creation, and SetScale", "[gl]") {
    using brimir::gpu::gl::Vdp2GlBackend;
    namespace vdp2 = brimir::gpu::vdp2;
    // Background layers (6 x 4 bytes) and the composite (4 bytes) per N x pixel of 704 x 512, as on Vulkan.
    for (uint32_t n = 1; n <= 4; ++n) {
        CAPTURE(n);
        CHECK(Vdp2GlBackend::ScaledResourceBytes(n) == uint64_t{704 * n} * (512 * n) * 28);
    }
    auto context = OpenGlContext();
    const GlObjectQueries queries(*context);
    const GlFunctions &gl = context->Gl();
    const GlFunctions faulting = FaultingTable(gl);
    {
        std::vector<std::string> logs;
        const auto sink = [&](const std::string &text) { logs.push_back(text); };
        const auto checkResources = [&](const Vdp2GlBackend &backend, uint32_t n) {
            CAPTURE(n);
            CHECK(queries.BufferSize(gl, backend.CompositeBuffer()) == vdp2::CompositeBufferSize(n));
            CHECK(queries.ArraySize(gl, BGLayers(backend)) ==
                  std::array<GLint, 3>{GLint(vdp2::ScaledResH(n)), GLint(vdp2::ScaledResV(n)), 6});
        };
        {
            Vdp2GlBackend backend(faulting, sink);
            REQUIRE(backend.Ok());
            CHECK(backend.Scale() == 1);
            checkResources(backend, 1);
            for (uint32_t n : {4u, 2u, 3u, 1u}) {
                CHECK(backend.SetScale(n));
                CHECK(backend.Scale() == n);
                checkResources(backend, n);
            }
            CHECK(backend.SetScale(1)); // the current one
            CHECK_FALSE(backend.SetScale(0));
            CHECK_FALSE(backend.SetScale(5));
            CHECK(backend.Scale() == 1);
            CHECK(backend.Ok());
        }
        CHECK(logs.empty());
        {
            // Created at N: N allocated directly
            Vdp2GlBackend at3(faulting, sink, 3);
            REQUIRE(at3.Ok());
            CHECK(at3.Scale() == 3);
            checkResources(at3, 3);
        }
        CHECK(logs.empty());

        g_faults.allocationLimit = 34 * kMiB;
        {
            // N does not fit: 1x
            Vdp2GlBackend tooBig(faulting, sink, 4);
            REQUIRE(tooBig.Ok());
            CHECK(tooBig.Scale() == 1);
            checkResources(tooBig, 1);
            REQUIRE(logs.size() == 1);
            CHECK(logs[0] == "VDP2 internal resolution 4x: allocating 154 MiB failed (GL_OUT_OF_MEMORY); trying 1x");
        }
        logs.clear();
        {
            // ... or a fallback below it that fits, allocated directly (one failure logged, never 1x first)
            Vdp2GlBackend fallback(faulting, sink, 4, 2);
            REQUIRE(fallback.Ok());
            CHECK(fallback.Scale() == 2);
            checkResources(fallback, 2);
            REQUIRE(logs.size() == 1);
            CHECK(logs[0].find("4x") != std::string::npos);
            CHECK(logs[0].find("trying 2x") != std::string::npos);
        }
        logs.clear();
        {
            // A fallback above the scale is ignored
            Vdp2GlBackend ignored(faulting, sink, 2, 3);
            REQUIRE(ignored.Ok());
            CHECK(ignored.Scale() == 2);
            CHECK(logs.empty());
        }
        g_faults.allocationLimit = 0;
        for (const std::string &line : logs) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Plan 4b (Vdp2VulkanBackend::SetSpriteSurfaceNx's semantics): the N x sprite layer and attribute images exist only
// for an N x surface at a scale above 1x, are kept for the same surface (no allocation), are freed by a scale change
// and by no surface, and an allocation that fails (the test hook, or a GPU short of memory) leaves none, logged.
TEST_CASE("GL VDP2 back half: the N x sprite layers follow the surface and the scale", "[gl]") {
    using brimir::gpu::gl::Vdp2GlBackend;
    namespace vdp2 = brimir::gpu::vdp2;
    // Sprite layers and attributes (2 layers of 4 bytes each) per N x pixel of 704 x 512, as on Vulkan.
    for (uint32_t n = 1; n <= 4; ++n) {
        CAPTURE(n);
        CHECK(Vdp2GlBackend::SpriteNxImageBytes(n) == uint64_t{704 * n} * (512 * n) * 16);
    }
    auto context = OpenGlContext();
    const GlObjectQueries queries(*context);
    const GlFunctions &gl = context->Gl();
    const GlFunctions faulting = FaultingTable(gl);
    {
        std::vector<std::string> logs;
        // A name standing for the VDP1 back half's N x surface (the back half only binds it, in Record)
        GLuint surface = 0;
        gl.glGenBuffers(1, &surface);
        const std::array<GLuint, 2> none{};
        {
            Vdp2GlBackend backend(faulting, [&](const std::string &text) { logs.push_back(text); });
            REQUIRE(backend.Ok());
            CHECK_FALSE(backend.SetSpriteSurfaceNx(surface)); // 1x
            CHECK(backend.SpriteSurfaceNx() == 0);
            CHECK(backend.SpriteNxTexturesForTest() == none);
            CHECK(backend.SetSpriteSurfaceNx(0));

            REQUIRE(backend.SetScale(2));
            CHECK(backend.SetSpriteSurfaceNx(surface));
            CHECK(backend.SpriteSurfaceNx() == surface);
            const std::array<GLuint, 2> textures = backend.SpriteNxTexturesForTest();
            CHECK(queries.ArraySize(gl, textures[0]) == std::array<GLint, 3>{1408, 1024, 2});
            CHECK(queries.ArraySize(gl, textures[1]) == std::array<GLint, 3>{1408, 1024, 2});
            const uint32_t gens = g_faults.genTexturesCalls;
            CHECK(backend.SetSpriteSurfaceNx(surface)); // the same surface: kept
            CHECK(g_faults.genTexturesCalls == gens);
            CHECK(backend.SpriteNxTexturesForTest() == textures);

            g_faults.deletions.clear();
            REQUIRE(backend.SetScale(3));
            CHECK(backend.SpriteSurfaceNx() == 0);
            CHECK(backend.SpriteNxTexturesForTest() == none);
            CHECK(std::count(g_faults.deletions.begin(), g_faults.deletions.end(), std::pair{'t', textures[0]}) == 1);
            CHECK(std::count(g_faults.deletions.begin(), g_faults.deletions.end(), std::pair{'t', textures[1]}) == 1);
            CHECK(logs.empty());

            backend.FailSpriteNxAllocationForTest(true);
            CHECK_FALSE(backend.SetSpriteSurfaceNx(surface));
            CHECK(backend.SpriteSurfaceNx() == 0);
            CHECK(backend.SpriteNxTexturesForTest() == none);
            REQUIRE(logs.size() == 1);
            CHECK(logs[0] == "VDP1 upscaling: the 3x sprite layers (49 MiB) could not be allocated (GL_OUT_OF_MEMORY)");
            backend.FailSpriteNxAllocationForTest(false);

            // A GPU short of memory: the 3x sprite layers (2112 x 1536 x 2 x 4 bytes) refused, nothing kept
            g_faults.allocationLimit = 20 * kMiB;
            CHECK_FALSE(backend.SetSpriteSurfaceNx(surface));
            CHECK(backend.SpriteSurfaceNx() == 0);
            CHECK(backend.SpriteNxTexturesForTest() == none);
            REQUIRE(logs.size() == 2);
            CHECK(logs[1] == logs[0]);
            g_faults.allocationLimit = 0;

            CHECK(backend.SetSpriteSurfaceNx(surface));
            CHECK(queries.ArraySize(gl, backend.SpriteNxTexturesForTest()[0]) == std::array<GLint, 3>{2112, 1536, 2});
            CHECK(backend.SetSpriteSurfaceNx(0)); // none: freed
            CHECK(backend.SpriteSurfaceNx() == 0);
            CHECK(backend.SpriteNxTexturesForTest() == none);
            CHECK(backend.Ok());
            CHECK(backend.Scale() == 3);
        }
        gl.glDeleteBuffers(1, &surface);
        for (const std::string &line : logs) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Mirrors Vulkan's renderer half of "Vdp2VulkanBackend: scale resources per N, and the renderer's requested N at
// attach": the request made while detached is the attach's; short of memory the attach falls back to the previous
// effective scale, else 1x, logged with the effective scale, and keeps the request; the caller's cap bounds it.
TEST_CASE("GL renderer: the requested internal resolution at attach, its fallbacks and the cap", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        Renderer r;
        std::string error;
        CHECK(r.renderer->SetInternalScale(4)); // detached: kept for the attach
        CHECK(r.renderer->InternalScale() == 4);
        CHECK(r.renderer->RequestedInternalScale() == 4);
        REQUIRE(r.renderer->AttachContext(faulting, 1, error));
        CHECK(r.renderer->Backend()->Scale() == 4);
        CHECK(r.renderer->InternalScale() == 4);
        CHECK(r.log.empty());
        r.renderer->DetachContext(false);
        CHECK(r.renderer->InternalScale() == 4);

        g_faults.allocationLimit = 34 * kMiB;
        REQUIRE(r.renderer->AttachContext(faulting, 1, error));
        CHECK(r.renderer->Backend()->Scale() == 1);
        CHECK(r.renderer->InternalScale() == 1);
        CHECK(r.renderer->RequestedInternalScale() == 4);
        REQUIRE(r.log.size() == 2); // the back half's allocation failure, the renderer's effective scale
        CHECK(r.log[0].find("trying 1x") != std::string::npos);
        CHECK(r.log[1].find("requested 4x, using 1x") != std::string::npos);
        // 2x fits: a live change to it works and is the request now; 4x does not, and 2x stays
        CHECK(r.renderer->SetInternalScale(2));
        CHECK(r.renderer->InternalScale() == 2);
        CHECK(r.renderer->RequestedInternalScale() == 2);
        CHECK_FALSE(r.renderer->SetInternalScale(4));
        CHECK(r.renderer->InternalScale() == 2);
        CHECK(r.renderer->RequestedInternalScale() == 4);
        CHECK(r.renderer->Backend()->Scale() == 2);
        CHECK_FALSE(r.renderer->BackHalfLost());

        // A re-attach (a context reset) under the limit falls back to the previous effective 2x, not 1x
        r.renderer->DetachContext(false);
        r.log.clear();
        REQUIRE(r.renderer->AttachContext(faulting, 1, error));
        CHECK(r.renderer->Backend()->Scale() == 2);
        CHECK(r.renderer->InternalScale() == 2);
        REQUIRE(r.log.size() == 2);
        CHECK(r.log[0].find("trying 2x") != std::string::npos);
        CHECK(r.log[1].find("requested 4x, using 2x") != std::string::npos);

        // A cap (what the output can present) below the request: attached at the cap, the request kept
        r.renderer->DetachContext(false);
        g_faults.allocationLimit = 0;
        REQUIRE(r.renderer->AttachContext(faulting, 1, error, 3));
        CHECK(r.renderer->Backend()->Scale() == 3);
        CHECK(r.renderer->InternalScale() == 3);
        CHECK(r.renderer->RequestedInternalScale() == 4);
        r.renderer->DetachContext(false);
        REQUIRE(r.renderer->AttachContext(faulting, 1, error));
        CHECK(r.renderer->Backend()->Scale() == 4);
        CHECK(r.renderer->InternalScale() == 4);
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Mirrors Vulkan's "A scale change that cannot restore the previous scale loses the back half; a re-attach recovers":
// the new scale does not fit and the previous scale's layers (deleted first) cannot be allocated again.
TEST_CASE("GL renderer: a scale change that cannot restore the previous scale loses the back half; a re-attach "
          "recovers",
          "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        Renderer r;
        std::string error;
        CHECK(r.renderer->SetInternalScale(2));
        REQUIRE(r.renderer->AttachContext(faulting, 1, error));
        REQUIRE(r.renderer->Backend()->Scale() == 2);
        CHECK_FALSE(r.renderer->BackHalfLost());

        // Only the new scale fails: the previous one is kept (not lost)
        g_faults.allocationLimit = 34 * kMiB;
        CHECK_FALSE(r.renderer->SetInternalScale(4));
        CHECK_FALSE(r.renderer->BackHalfLost());
        CHECK(r.renderer->Backend()->Ok());
        CHECK(r.renderer->Backend()->Scale() == 2);
        CHECK(r.LinesWith("VDP2 internal resolution 4x: allocating 154 MiB failed (GL_OUT_OF_MEMORY); staying at 2x") ==
              1);

        // ... and then the previous one too: lost
        r.log.clear();
        g_faults.allocationLimit = 16 * kMiB;
        CHECK_FALSE(r.renderer->SetInternalScale(3));
        CHECK(r.renderer->Attached());
        CHECK(r.renderer->BackHalfLost());
        CHECK_FALSE(r.renderer->Backend()->Ok());
        CHECK(r.renderer->InternalScale() == 2);
        CHECK(r.renderer->RequestedInternalScale() == 3);
        CHECK_FALSE(r.renderer->SetInternalScale(2)); // a lost back half changes nothing any more
        REQUIRE(r.log.size() == 3);
        CHECK(r.log[0].find("3x") != std::string::npos);
        CHECK(r.log[1] == "VDP2 internal resolution 2x: its layers could not be allocated again (GL_OUT_OF_MEMORY); "
                          "the back half is unusable");
        CHECK(r.log[2].find("VDP2 back half lost") != std::string::npos);

        // The re-attach: a new back half at the request
        r.renderer->DetachContext(false);
        CHECK_FALSE(r.renderer->BackHalfLost());
        g_faults.allocationLimit = 0;
        REQUIRE(r.renderer->AttachContext(faulting, 1, error));
        CHECK_FALSE(r.renderer->BackHalfLost());
        CHECK(r.renderer->Backend()->Scale() == 2);
        CHECK(r.renderer->SetInternalScale(3));
        CHECK(r.renderer->Backend()->Scale() == 3);
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// A live change keeps what the composite shows: the next Record first rescales the composite of the last frame into
// the new one (a woven field survives), before any clear; with nothing recorded yet (or a clear pending) the new
// composite is cleared instead. A frame without batches, recorded straight into the back half, shows the rescale
// alone; then a frame at the new scale.
TEST_CASE("GL renderer: a live scale change rescales the composite that holds a frame, else clears the new one",
          "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Renderer r;
        Software sw;
        std::string error;
        REQUIRE(r.renderer->AttachContext(gl, 1, error));
        Vdp2SceneWriter writer;
        writer.Attach(*sw.state, *sw.renderer);
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        brimir::gpu::gl::Vdp2GlBackend &backend = *r.renderer->Backend();
        using Stats = brimir::gpu::gl::Vdp2GlBackend::RecordStatsForTest;
        const auto statsAre = [&](Stats expected) {
            const Stats &stats = backend.LastRecordStatsForTest();
            CHECK(stats.scale == expected.scale);
            CHECK(stats.rescaled == expected.rescaled);
            CHECK(stats.pendingClear == expected.pendingClear);
        };

        // Nothing recorded: the new composite is cleared
        CHECK(r.renderer->SetInternalScale(3));
        CHECK(backend.Scale() == 3);
        CHECK(backend.CompositeClearPendingForTest());
        CHECK_FALSE(backend.RescalePendingForTest());
        REQUIRE(RecordFrame(r, writer));
        statsAre({3, false, true});
        REQUIRE(sw.frame.width == 320);
        REQUIRE(sw.frame.height == 224);
        CHECK(DistinctColors(sw.frame, 0, sw.frame.height) >= 16); // not a blank frame
        CHECK(PixelsDifferingAt(gl, *r.renderer, sw.frame, 3) == 0);

        // A frame recorded: rescaled into the new composite by the next Record
        CHECK(r.renderer->SetInternalScale(2));
        CHECK(backend.RescalePendingForTest());
        CHECK_FALSE(backend.CompositeClearPendingForTest());
        const auto empty = std::make_unique<brimir::gpu::vdp2::Vdp2FrameRecord>();
        REQUIRE(backend.Record(*empty));
        statsAre({2, true, false});
        CHECK_FALSE(backend.RescalePendingForTest());
        CHECK_FALSE(backend.CompositeClearPendingForTest());
        CHECK(backend.CompositeWidth() == 320);
        CHECK(backend.CompositeHeight() == 224);
        CHECK(PixelsDifferingAt(gl, *r.renderer, sw.frame, 2) == 0);
        REQUIRE(RecordFrame(r, writer));
        statsAre({2, false, false});
        CHECK(PixelsDifferingAt(gl, *r.renderer, sw.frame, 2) == 0);
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// The previous composite a pending rescale keeps is forgotten with the rest: no GL call at the abandon or after it.
TEST_CASE("GL renderer: abandoned with a rescale pending, it makes no GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions counting = CountingTable(context->Gl());
    {
        Renderer r;
        std::string error;
        REQUIRE(r.renderer->AttachContext(counting, 1, error));
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        REQUIRE(RecordFrame(r, writer));
        REQUIRE(r.renderer->SetInternalScale(2));
        REQUIRE(r.renderer->Backend()->RescalePendingForTest());

        g_glCalls = 0;
        r.renderer->AbandonContext();
        CHECK(g_glCalls == 0);
        CHECK_FALSE(r.renderer->Attached());
        r.renderer.reset();
        CHECK(g_glCalls == 0);
        CHECK(r.LinesWith("without a current GL context") == 0); // nothing was left to forget
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// A second change before the Record that rescales: the composite of the first change, never written, is deleted, and
// the rescale still reads the composite of the last Record (at its own scale). A frame with no batches shows the
// rescale alone.
TEST_CASE("GL renderer: a second scale change before a Record keeps rescaling from the last Record's composite",
          "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    // Not in the loader's list (the renderer never asks)
    const auto isBuffer = reinterpret_cast<PFNGLISBUFFERPROC>(context->ProcAddress()("glIsBuffer"));
    REQUIRE(isBuffer != nullptr);
    {
        Renderer r;
        Software sw;
        std::string error;
        REQUIRE(r.renderer->AttachContext(gl, 1, error));
        Vdp2SceneWriter writer;
        writer.Attach(*sw.state, *sw.renderer);
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        brimir::gpu::gl::Vdp2GlBackend &backend = *r.renderer->Backend();
        REQUIRE(RecordFrame(r, writer));
        CHECK(DistinctColors(sw.frame, 0, sw.frame.height) >= 16); // not a blank frame
        const GLuint recorded = backend.CompositeBuffer();

        REQUIRE(r.renderer->SetInternalScale(3));
        REQUIRE(backend.RescalePendingForTest());
        const GLuint unwritten = backend.CompositeBuffer();
        REQUIRE(r.renderer->SetInternalScale(2));
        CHECK(backend.RescalePendingForTest());
        CHECK_FALSE(backend.CompositeClearPendingForTest());
        CHECK_FALSE(isBuffer(unwritten));
        CHECK(isBuffer(recorded));

        const auto empty = std::make_unique<brimir::gpu::vdp2::Vdp2FrameRecord>();
        REQUIRE(backend.Record(*empty));
        const auto &stats = backend.LastRecordStatsForTest();
        CHECK(stats.scale == 2);
        CHECK(stats.rescaled);
        CHECK_FALSE(stats.pendingClear);
        CHECK_FALSE(isBuffer(recorded)); // deleted after the dispatch
        CHECK(PixelsDifferingAt(gl, *r.renderer, sw.frame, 2) == 0);
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// A change with a clear pending (here a frame's whose Record failed: its arena could not grow) clears the new composite
// to that clear's colour, not black, and rescales nothing.
TEST_CASE("GL renderer: a scale change with a coloured clear pending keeps its colour", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    const GlFunctions faulting = FaultingTable(gl);
    {
        Renderer r;
        std::string error;
        REQUIRE(r.renderer->AttachContext(faulting, 1, error));
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        REQUIRE(RecordFrame(r, writer));
        brimir::gpu::gl::Vdp2GlBackend &backend = *r.renderer->Backend();
        REQUIRE(backend.CompositeWidth() == 320); // the composite holds a frame

        constexpr uint32_t kColor = 0xFF563412u;
        const auto cleared = std::make_unique<brimir::gpu::vdp2::Vdp2FrameRecord>();
        cleared->clearComposite = true;
        cleared->clearColor = kColor;
        cleared->arena.resize(size_t{4} << 20); // above the arena's size so far: it grows
        g_faults.arenaOutOfMemory = true;
        CHECK_FALSE(backend.Record(*cleared));
        g_faults.arenaOutOfMemory = false;
        REQUIRE(backend.CompositeClearPendingForTest());

        REQUIRE(r.renderer->SetInternalScale(2));
        CHECK_FALSE(backend.RescalePendingForTest());
        CHECK(backend.CompositeClearPendingForTest());
        const auto empty = std::make_unique<brimir::gpu::vdp2::Vdp2FrameRecord>();
        REQUIRE(backend.Record(*empty));
        const auto &stats = backend.LastRecordStatsForTest();
        CHECK(stats.scale == 2);
        CHECK_FALSE(stats.rescaled);
        CHECK(stats.pendingClear);
        const auto words = static_cast<uint32_t>(brimir::gpu::vdp2::CompositeBufferSize(2) / 4);
        const std::vector<uint32_t> composite = ReadGlComposite(gl, backend.CompositeBuffer(), words);
        REQUIRE(composite.size() == words);
        CHECK(std::count(composite.begin(), composite.end(), kColor) == std::ssize(composite));
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// SetScale takes the error flags left set before it (logged), as the creation does: a stale GL_OUT_OF_MEMORY fails no
// valid change, and another flag is not swallowed by the allocation's check. A failure that is not out of memory (no
// buffer name) is logged with its own text.
TEST_CASE("GL renderer: a scale change takes the error flags left set before it; a failure names its cause", "[gl]") {
    using brimir::gpu::gl::Vdp2GlBackend;
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        std::vector<std::string> logs;
        Vdp2GlBackend backend(faulting, [&](const std::string &text) { logs.push_back(text); });
        REQUIRE(backend.Ok());
        g_faults.error = GL_OUT_OF_MEMORY;
        CHECK(backend.SetScale(2));
        CHECK(backend.Scale() == 2);
        g_faults.error = GL_INVALID_ENUM;
        CHECK(backend.SetScale(3));
        CHECK(backend.Scale() == 3);
        REQUIRE(logs.size() == 2);
        const std::string left = "OpenGL VDP2 back half: GL error flags left set before an internal resolution change";
        CHECK(logs[0] == left + " (0x0505), taken");
        CHECK(logs[1] == left + " (0x0500), taken");

        logs.clear();
        g_faults.genBuffersFail = true;
        CHECK_FALSE(backend.SetScale(2));
        g_faults.genBuffersFail = false;
        CHECK(backend.Ok());
        CHECK(backend.Scale() == 3);
        REQUIRE(logs.size() == 1);
        CHECK(logs[0] == "VDP2 internal resolution 2x: allocating " +
                             std::to_string(Vdp2GlBackend::ScaledResourceBytes(2) >> 20) +
                             " MiB failed (glGenBuffers failed); staying at 3x");
        for (const std::string &line : logs) {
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

        // The failure came after the native allocations, before the scaled ones (the composite, the background
        // layers): what was created is gone.
        CHECK(g_faults.buffers.size() == 9);
        CHECK(g_faults.textures.size() == 4);
        CHECK(g_faults.programs.size() == 15);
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

// The same when the native allocations fit and every scaled candidate does not: 6 MiB takes the native buffers and
// textures (the largest, the NBG character table, 5.5 MiB) and the 1x and 2x composites, not the background layers
// (8.25 MiB at 1x). Requested 2x: 2x, then 1x, both refused.
TEST_CASE("GL renderer: a creation whose scaled resources fit at no scale leaves nothing behind", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    const auto isBuffer = reinterpret_cast<PFNGLISBUFFERPROC>(context->ProcAddress()("glIsBuffer"));
    const auto isTexture = reinterpret_cast<PFNGLISTEXTUREPROC>(context->ProcAddress()("glIsTexture"));
    const auto isProgram = reinterpret_cast<PFNGLISPROGRAMPROC>(context->ProcAddress()("glIsProgram"));
    REQUIRE(isBuffer != nullptr);
    REQUIRE(isTexture != nullptr);
    REQUIRE(isProgram != nullptr);
    {
        Renderer r;
        std::string error;
        CHECK(r.renderer->SetInternalScale(2));
        g_faults.allocationLimit = 6 * kMiB;
        CHECK_FALSE(r.renderer->AttachContext(faulting, 1, error));
        g_faults.allocationLimit = 0;
        CHECK(error == "allocating the VDP2 buffers and textures failed (GL_OUT_OF_MEMORY)");
        CHECK_FALSE(r.renderer->Attached());
        CHECK(r.renderer->Backend() == nullptr);
        CHECK(r.LinesWith("VDP2 internal resolution 2x: allocating " +
                          std::to_string(brimir::gpu::gl::Vdp2GlBackend::ScaledResourceBytes(2) >> 20) +
                          " MiB failed (GL_OUT_OF_MEMORY); trying 1x") == 1);

        // The native 9 buffers and 4 textures, then a composite and a layer texture per candidate: none is left
        CHECK(g_faults.buffers.size() == 9 + 2);
        CHECK(g_faults.textures.size() == 4 + 2);
        CHECK(g_faults.programs.size() == 15);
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

// -----------------------------------------------------------------------------
// VDP1 on the GPU (stage 3a)

// Review Focus 1 of plan 3a: the attach queues an upload of all eight FBRAM slices, replayed by the first record call
// before its VDP2 frame. The VDP2 back half's pending zero fill of a new sprite framebuffer would wipe it in the same
// stream: the sprite framebuffer is the GPU FBRAM, external before any record. Both main framebuffers of the state hold
// random non-zero bytes; after the first frame record (or an ops-only record and then a frame record) the GPU FBRAM
// equals the upload, slice by slice.
TEST_CASE("GL renderer: attach in Gpu VDP1 mode keeps the uploaded FBRAM", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Renderer r;
        std::mt19937 rng{23};
        for (auto &fb : r.state->mem1.FBRAM) {
            for (auto &byte : fb) {
                byte = static_cast<uint8_t>(rng() | 1u);
            }
        }
        std::vector<uint8_t> uploaded;
        uint32_t uploads = 0;
        r.renderer->SetVdp1WorkObserverForTest([&](const GlVDPRenderer::Vdp1WorkEvent &event) {
            if (event.kind == GlVDPRenderer::Vdp1WorkEvent::Kind::Upload) {
                ++uploads;
                CHECK(event.sliceMask == 0xFFu);
                uploaded.assign(event.fbram.begin(), event.fbram.end());
            }
        });
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        r.renderer->SetVdp1Mode(Vdp1Mode::Gpu);
        std::string error;
        const bool attached = r.renderer->AttachContext(gl, 1, error);
        INFO(error);
        REQUIRE(attached);
        REQUIRE(r.renderer->GpuVdp1());
        REQUIRE(r.renderer->Vdp1Backend() != nullptr);
        CHECK(r.renderer->Vdp1Backend()->Fbram() == r.renderer->Backend()->SpriteFBBuffer());

        SECTION("a frame record") {
            writer.RunFrame();
            REQUIRE(r.renderer->HasPendingFrame());
            CHECK(r.renderer->RecordPendingFrame(0));
        }
        SECTION("an ops-only record, then a frame record") {
            CHECK(r.renderer->RecordPendingVdp1Work(0));
            writer.RunFrame();
            REQUIRE(r.renderer->HasPendingFrame());
            CHECK(r.renderer->RecordPendingFrame(0));
        }
        gl.glFinish();
        REQUIRE(uploads == 1);
        REQUIRE(uploaded.size() == kFbram);
        for (uint32_t fb = 0; fb < 2; ++fb) {
            CAPTURE(fb);
            CHECK(std::memcmp(uploaded.data() + size_t{brimir::gpu::vdp1::Vdp1MainSlice(fb)} * kSlice,
                              r.state->mem1.FBRAM[fb].data(), kSlice) == 0);
        }
        const std::vector<uint32_t> words = ReadGlComposite(gl, r.renderer->Backend()->SpriteFBBuffer(), kFbram / 4);
        REQUIRE(words.size() == kFbram / 4);
        for (uint32_t slice = 0; slice < 8; ++slice) {
            CAPTURE(slice);
            CHECK(std::memcmp(reinterpret_cast<const uint8_t *>(words.data()) + size_t{slice} * kSlice,
                              uploaded.data() + size_t{slice} * kSlice, kSlice) == 0);
        }
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Decision 4 of plan 3a: after every record call in which Vdp1BeginContext(context) ran, one new fence (glFenceSync),
// which the core holds (it polls exactly that fence before the context's next begin, so it was not GpuFence::None);
// the context's previous fence is deleted at that begin, and no other. An ops-only record with nothing pending begins
// no context: no fence. The detach deletes the fences left.
TEST_CASE("GL renderer: records in Gpu mode report a real fence", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        GpuRig rig(faulting, 2);
        GlVDPRenderer &renderer = rig.renderer();
        renderer.SetSyncSubmitGate([] { return true; });
        CHECK(renderer.LiveFencesForTest() == 0);
        CHECK(g_faults.syncs.empty());

        std::mt19937 rng{29};
        std::array<GLsync, 2> fences{}; // each frame context's last
        const auto record = [&](uint32_t c, bool frame) {
            CAPTURE(c, frame);
            const size_t created = g_faults.syncs.size(), deleted = g_faults.deletedSyncs.size(),
                         waited = g_faults.waitedSyncs.size();
            DrawSprites(rig.writer, rng, 4);
            if (frame) {
                rig.writer.RunFrame();
                CHECK(renderer.RecordPendingFrame(c));
            } else {
                CHECK(renderer.RecordPendingVdp1Work(c));
            }
            REQUIRE(g_faults.syncs.size() == created + 1);
            const GLsync fence = g_faults.syncs.back();
            CHECK(fence != nullptr);
            const std::vector<GLsync> deletedNow(g_faults.deletedSyncs.begin() + static_cast<std::ptrdiff_t>(deleted),
                                                 g_faults.deletedSyncs.end());
            if (fences[c] != nullptr) {
                CHECK(Contains(g_faults.waitedSyncs, fences[c], waited)); // the core's poll at the context's reuse
                CHECK(deletedNow == std::vector<GLsync>{fences[c]});
            } else {
                CHECK(deletedNow.empty());
            }
            fences[c] = fence;
        };
        record(0, true);
        CHECK(renderer.LiveFencesForTest() == 1);
        record(1, true);
        CHECK(renderer.LiveFencesForTest() == 2);
        record(0, false);
        record(1, true);
        record(0, true);
        CHECK(renderer.LiveFencesForTest() == 2);

        // Nothing pending: no context begun, no fence created or deleted
        const size_t created = g_faults.syncs.size(), deleted = g_faults.deletedSyncs.size();
        CHECK_FALSE(renderer.HasPendingVdp1Work());
        CHECK_FALSE(renderer.RecordPendingVdp1Work(1));
        CHECK(g_faults.syncs.size() == created);
        CHECK(g_faults.deletedSyncs.size() == deleted);
        CHECK(renderer.LiveFencesForTest() == 2);

        // The poll at the start of a run asks about the fences the core holds
        const size_t waited = g_faults.waitedSyncs.size();
        renderer.PollVdp1Readbacks();
        CHECK(Contains(g_faults.waitedSyncs, fences[0], waited));
        CHECK(Contains(g_faults.waitedSyncs, fences[1], waited));

        renderer.DetachContext(false);
        CHECK(Contains(g_faults.deletedSyncs, fences[0], deleted));
        CHECK(Contains(g_faults.deletedSyncs, fences[1], deleted));
        CHECK(renderer.LiveFencesForTest() == 0);
        CHECK(g_faults.deletedSyncs.size() == g_faults.syncs.size()); // every fence created is deleted
        rig.ShowLog();
    }
    CloseAndCheckGlErrors(context);
}

// Review of Task 6: a record call on a context the VDP1 back half does not have (out of range) begins nothing, so it
// issues nothing and reports no fence: none created, none kept (a fence kept for it would be written past the end).
TEST_CASE("GL renderer: a record call on a context out of range reports no fence", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        GpuRig rig(faulting); // one frame context and the sync context: contexts 0 and 1
        GlVDPRenderer &renderer = rig.renderer();
        std::mt19937 rng{43};
        DrawSprites(rig.writer, rng, 4);
        rig.writer.RunFrame();
        const uint32_t outOfRange = renderer.Vdp1Backend()->Contexts();
        CHECK_FALSE(renderer.RecordPendingFrame(outOfRange));
        CHECK_FALSE(renderer.RecordPendingVdp1Work(outOfRange + 3));
        CHECK(g_faults.syncs.empty());
        CHECK(renderer.LiveFencesForTest() == 0);
        CHECK(renderer.HasPendingVdp1Work()); // the work stays pending for a context that exists

        CHECK(renderer.RecordPendingFrame(0));
        CHECK(g_faults.syncs.size() == 1);
        CHECK(renderer.LiveFencesForTest() == 1);
        renderer.DetachContext(false);
        rig.ShowLog();
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 3 of plan 3a: a save outside retro_run or a destructor after the context went (no context current, or
// another one) with fences outstanding and newer data on the GPU. The hooks answer as the core's contract says
// (FenceSignaled and WaitFence false, Vdp1ReadbackData null, SubmitSync NotIssued without calling `record`), directly
// and through the core (the poll at the start of a run, a CPU read, a save, the merge after the owner's waits), and the
// destruction forgets the fences and both back halves: no GL call at all (counted).
TEST_CASE("GL renderer: late hooks make no GL call without our context", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    std::unique_ptr<HeadlessGlContext> other;
    {
        auto rig = std::make_unique<GpuRig>(faulting, 2);
        GlVDPRenderer &renderer = rig->renderer();
        renderer.SetSyncSubmitGate([] { return true; });
        std::vector<SyncSubmitOutcome> outcomes;
        renderer.SetSyncSubmitObserverForTest([&](const SyncSubmitOutcome &outcome) { outcomes.push_back(outcome); });

        // A frame on context 0 and an ops-only record on context 1, not waited for; then more sprites, pending
        std::mt19937 rng{31};
        DrawSprites(rig->writer, rng, 8);
        rig->writer.RunFrame();
        REQUIRE(renderer.RecordPendingFrame(0));
        DrawSprites(rig->writer, rng, 8);
        REQUIRE(renderer.RecordPendingVdp1Work(1));
        DrawSprites(rig->writer, rng, 8);
        REQUIRE(renderer.HasPendingVdp1Work());
        REQUIRE(renderer.LiveFencesForTest() == 2);
        REQUIRE(g_faults.syncs.size() == 2);
        const GpuFence fence0 = ToFence(g_faults.syncs[0]);
        const uint32_t drawSlice = brimir::gpu::vdp1::Vdp1MainSlice(rig->writer.DrawFramebuffer());

        SECTION("no context current") {
            context->ReleaseCurrent();
            REQUIRE_FALSE(GlContextCurrent());
        }
        SECTION("another context current") {
            std::string reason;
            other = HeadlessGlContext::Create(reason);
            INFO(reason);
            REQUIRE(other != nullptr);
            REQUIRE(GlContextCurrent());
        }

        g_glCalls = 0;
        CHECK_FALSE(renderer.FenceSignaledForTest(fence0));
        CHECK_FALSE(renderer.WaitFenceForTest(fence0));
        CHECK(renderer.Vdp1ReadbackDataForTest(0, drawSlice) == nullptr);
        bool called = false;
        const SyncSubmitOutcome direct = renderer.SubmitSyncForTest([&] {
            called = true;
            return true;
        });
        CHECK(direct.result == SyncSubmitResult::NotIssued);
        CHECK_FALSE(called);
        CHECK(g_glCalls == 0);

        renderer.PollVdp1Readbacks();
        (void)rig->writer.ReadFB16(0); // the GPU holds newer data: a sync submit, and the wait for a readback
        renderer.PreSaveStateSync();
        CHECK(renderer.SaveSyncFailed());
        renderer.OwnWorkCompleted(); // the merge reads the readback buffers
        CHECK(g_glCalls == 0);
        REQUIRE(outcomes.size() == 3); // the direct one, the read's and the save's
        for (const SyncSubmitOutcome &outcome : outcomes) {
            CHECK(outcome.result == SyncSubmitResult::NotIssued);
        }
        CHECK(renderer.Vdp1Sync().refusedSyncs == 2);
        CHECK(renderer.HasPendingVdp1Work()); // nothing recorded

        rig->r.renderer.reset();
        CHECK(g_glCalls == 0);
        CHECK(g_faults.deletedSyncs.empty());
        CHECK(rig->r.LinesWith("VDP1 back half destroyed") == 1);
        CHECK(rig->r.LinesWith("VDP2 back half destroyed") == 1);
        rig->ShowLog();
        rig.reset();
    }
    other.reset();
    // The objects and fences were left to the first context, which frees them now.
    REQUIRE(context->MakeCurrent());
    CloseAndCheckGlErrors(context);
}

// Minor 1 of plan 3a's final review: abandoning the context in Gpu VDP1 mode, with fences outstanding on two contexts
// and the sync context's readback mapped, makes no GL call and forgets our context, the fences and both back halves.
// The context stays current (a new context with the lost one's handle value): the hooks then answer without GL, the
// destruction deletes nothing, and a new attach in Gpu mode starts from the state's FBRAM.
TEST_CASE("GL renderer: abandoning the context in Gpu VDP1 mode makes no GL call and forgets everything", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    const GlFunctions faulting = FaultingTable(gl);
    {
        auto rig = std::make_unique<GpuRig>(faulting, 2);
        GlVDPRenderer &renderer = rig->renderer();
        renderer.SetSyncSubmitGate([] { return true; });
        std::vector<SyncSubmitOutcome> outcomes;
        renderer.SetSyncSubmitObserverForTest([&](const SyncSubmitOutcome &outcome) { outcomes.push_back(outcome); });

        // A frame on context 0 and an ops-only record on context 1, not waited for; then more sprites, which a CPU read
        // gets through a sync submit that completes (the merge maps the sync context's readback)
        std::mt19937 rng{47};
        DrawSprites(rig->writer, rng, 8);
        rig->writer.RunFrame();
        REQUIRE(renderer.RecordPendingFrame(0));
        DrawSprites(rig->writer, rng, 8);
        REQUIRE(renderer.RecordPendingVdp1Work(1));
        DrawSprites(rig->writer, rng, 8);
        (void)rig->writer.ReadFB16(0);
        REQUIRE(outcomes.size() == 1);
        REQUIRE(outcomes[0].result == SyncSubmitResult::Completed);
        REQUIRE(renderer.LiveFencesForTest() == 2);
        REQUIRE(g_faults.syncs.size() == 3);
        const GpuFence fence0 = ToFence(g_faults.syncs[0]);
        const uint32_t sync = renderer.Vdp1Backend()->Contexts() - 1;
        const uint32_t drawSlice = brimir::gpu::vdp1::Vdp1MainSlice(rig->writer.DrawFramebuffer());
        g_glCalls = 0;
        REQUIRE(renderer.Vdp1ReadbackDataForTest(sync, drawSlice) != nullptr);
        REQUIRE(g_glCalls == 0); // mapped already: no glMapBufferRange
        const size_t deleted = g_faults.deletedSyncs.size();

        renderer.AbandonContext();
        CHECK(g_glCalls == 0);
        CHECK_FALSE(renderer.Attached());
        CHECK_FALSE(renderer.GpuVdp1());
        CHECK(renderer.LiveFencesForTest() == 0);
        CHECK(renderer.Vdp1Backend() == nullptr);
        CHECK(renderer.Backend() == nullptr);
        // No context of ours: the hooks answer without GL (the fence would still signal on this context)
        CHECK_FALSE(renderer.FenceSignaledForTest(fence0));
        CHECK_FALSE(renderer.WaitFenceForTest(fence0));
        CHECK(renderer.Vdp1ReadbackDataForTest(sync, drawSlice) == nullptr);
        bool called = false;
        CHECK(renderer
                  .SubmitSyncForTest([&] {
                      called = true;
                      return true;
                  })
                  .result == SyncSubmitResult::NotIssued);
        CHECK_FALSE(called);
        CHECK(g_glCalls == 0);

        SECTION("destroyed") {
            rig->r.renderer.reset();
            CHECK(g_glCalls == 0);
            CHECK(g_faults.deletedSyncs.size() == deleted);
            CHECK(rig->r.LinesWith("without a current GL context") == 0); // nothing was left to forget
            CHECK(rig->r.LinesWith("while another GL context is current") == 0);
        }
        // A context lost and replaced (the context here stands for the new one, with the same handle): the attach in
        // Gpu mode uploads the state's FBRAM, and the GPU FBRAM equals the state's after a frame and a save's sync.
        SECTION("attached again") {
            std::string error;
            const bool attached = renderer.AttachContext(faulting, 2, error);
            INFO(error);
            REQUIRE(attached);
            CHECK(renderer.GpuVdp1());
            REQUIRE(renderer.Vdp1Backend() != nullptr);
            DrawSprites(rig->writer, rng, 8);
            rig->writer.RunFrame();
            CHECK(renderer.RecordPendingFrame(0));
            renderer.PreSaveStateSync();
            CHECK_FALSE(renderer.SaveSyncFailed());
            gl.glFinish();
            const std::vector<uint32_t> words = ReadGlComposite(gl, renderer.Backend()->SpriteFBBuffer(), kFbram / 4);
            REQUIRE(words.size() == kFbram / 4);
            for (uint32_t fb = 0; fb < 2; ++fb) {
                CAPTURE(fb);
                CHECK(std::memcmp(reinterpret_cast<const uint8_t *>(words.data()) +
                                      size_t{brimir::gpu::vdp1::Vdp1MainSlice(fb)} * kSlice,
                                  rig->r.state->mem1.FBRAM[fb].data(), kSlice) == 0);
            }
            renderer.DetachContext(false);
        }
        rig->ShowLog();
        rig.reset();
    }
    // The abandoned objects and fences were left to the context, which frees them now.
    CloseAndCheckGlErrors(context);
}

// Review Focus 4 of plan 3a: the sync submit's answers. Directly: refused without calling `record` (no gate, the gate
// says no), NotIssued when `record` issues nothing, Completed (the fence waited for and deleted), and IssuedIncomplete
// when the wait fails (glClientWaitSync answers GL_TIMEOUT_EXPIRED: the 50 ms limit) with its fence, kept until the
// detach. After that failure (Important 1 of plan 3b's final review: a hang costs one stall) the renderer waits no more
// and makes no sync submit (NotIssued, `record` not called) until the next attach; polls still ask. Through the core: a
// CPU read of a GpuNewer slice makes that sync submit; the next read does not wait for its fence (the older copy), a
// poll once it has signaled merges it (equal to software's), and newer sprites get no second submit; the draw batches
// the back half issued over the whole test equal one replay of the ops the core reports submitted.
TEST_CASE("GL renderer: sync submits answer Completed, NotIssued and IssuedIncomplete", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        const GlFunctions faulting = FaultingTable(gl);
        GpuRig rig(faulting);
        GlVDPRenderer &renderer = rig.renderer();
        bool called = false;
        bool issues = true;
        const auto record = [&] {
            called = true;
            return issues;
        };

        SyncSubmitOutcome outcome = renderer.SubmitSyncForTest(record);
        CHECK(outcome.result == SyncSubmitResult::NotIssued); // no gate
        CHECK_FALSE(called);
        renderer.SetSyncSubmitGate([] { return false; });
        outcome = renderer.SubmitSyncForTest(record);
        CHECK(outcome.result == SyncSubmitResult::NotIssued);
        CHECK_FALSE(called);
        CHECK(renderer.SyncRecordCalls() == 0); // refused: nothing recorded

        renderer.SetSyncSubmitGate([] { return true; });
        issues = false;
        outcome = renderer.SubmitSyncForTest(record);
        CHECK(outcome.result == SyncSubmitResult::NotIssued);
        CHECK(called);
        CHECK(g_faults.syncs.empty());
        // A recording that failed is counted too (it may have bound state), though the core counts it as neither a
        // sync submit nor an incomplete one
        CHECK(renderer.SyncRecordCalls() == 1);

        issues = true;
        outcome = renderer.SubmitSyncForTest(record);
        CHECK(outcome.result == SyncSubmitResult::Completed);
        CHECK(renderer.SyncRecordCalls() == 2);
        CHECK(outcome.fence == GpuFence::None);
        REQUIRE(g_faults.syncs.size() == 1);
        CHECK(g_faults.deletedSyncs == g_faults.syncs);
        CHECK(renderer.LiveFencesForTest() == 0);

        renderer.SetFenceTimeoutForTest(std::chrono::milliseconds(50));
        g_faults.clientWaitTimeout = true;
        const auto start = std::chrono::steady_clock::now();
        outcome = renderer.SubmitSyncForTest(record);
        const auto waited = std::chrono::steady_clock::now() - start;
        g_faults.clientWaitTimeout = false;
        CHECK(outcome.result == SyncSubmitResult::IssuedIncomplete);
        CHECK(renderer.SyncRecordCalls() == 3);
        REQUIRE(g_faults.syncs.size() == 2);
        CHECK(outcome.fence == ToFence(g_faults.syncs[1]));
        CHECK(waited >= std::chrono::milliseconds(50));
        CHECK(waited < std::chrono::seconds(5));
        CHECK(g_faults.deletedSyncs.size() == 1);
        CHECK(renderer.LiveFencesForTest() == 1); // kept

        // The wait failed: a poll still asks (and answers false while the fence does not signal), but a wait answers
        // false without a glClientWaitSync, even once the fence has signaled
        CHECK(renderer.FenceWaitFailed());
        g_faults.clientWaitTimeout = true;
        size_t asked = g_faults.waitedSyncs.size();
        CHECK_FALSE(renderer.FenceSignaledForTest(outcome.fence));
        CHECK(g_faults.waitedSyncs.size() == asked + 1);
        CHECK_FALSE(renderer.WaitFenceForTest(outcome.fence));
        CHECK(g_faults.waitedSyncs.size() == asked + 1);
        g_faults.clientWaitTimeout = false;
        gl.glFinish();
        CHECK(renderer.FenceSignaledForTest(outcome.fence));
        asked = g_faults.waitedSyncs.size();
        CHECK_FALSE(renderer.WaitFenceForTest(outcome.fence));
        // ... and a sync submit is NotIssued without calling `record` (no GL call: no fence given up or created)
        called = false;
        g_glCalls = 0;
        CHECK(renderer.SubmitSyncForTest(record).result == SyncSubmitResult::NotIssued);
        CHECK_FALSE(called);
        CHECK(g_glCalls == 0);
        CHECK(renderer.SyncRecordCalls() == 3);
        CHECK(g_faults.waitedSyncs.size() == asked);
        CHECK(g_faults.syncs.size() == 2);
        CHECK(renderer.LiveFencesForTest() == 1);

        // The detach deletes the kept fence; the next attach clears the failure, and a sync submit completes again
        const GLsync kept = ToSync(outcome.fence);
        renderer.DetachContext(false);
        CHECK(Contains(g_faults.deletedSyncs, kept));
        std::string error;
        REQUIRE(renderer.AttachContext(faulting, 1, error));
        CHECK_FALSE(renderer.FenceWaitFailed());
        outcome = renderer.SubmitSyncForTest(record);
        CHECK(outcome.result == SyncSubmitResult::Completed);
        CHECK(called);
        CHECK(renderer.SyncRecordCalls() == 4);
        CHECK(renderer.LiveFencesForTest() == 0);
        CHECK(g_faults.deletedSyncs.size() == g_faults.syncs.size());
        renderer.DetachContext(false);
        rig.ShowLog();
    }
    {
        const GlFunctions faulting = FaultingTable(gl);
        auto swState = std::make_unique<ymir::vdp::VDPState>();
        ymir::vdp::config::VDP2DebugRender swDebug{};
        ymir::vdp::config::VDP2AccessPatternsConfig access{};
        auto software = std::make_unique<ymir::vdp::SoftwareVDPRenderer>(*swState, swDebug, access);

        Renderer r;
        Vdp2SceneWriter writer;
        writer.Attach(*swState, *software);
        writer.Attach(*r.state, *r.renderer);
        r.renderer->SetVdp1Mode(Vdp1Mode::Gpu);
        std::string error;
        REQUIRE(r.renderer->AttachContext(faulting, 1, error));
        REQUIRE(r.renderer->GpuVdp1());
        GlVDPRenderer &renderer = *r.renderer;
        renderer.SetSyncSubmitGate([] { return true; });
        renderer.SetFenceTimeoutForTest(std::chrono::milliseconds(50));

        // The batches the back half issued in each sync submit that issued work, and those of the ops the core reports
        // submitted
        std::vector<SyncSubmitOutcome> outcomes;
        uint64_t issuedBatches = 0, submittedBatches = 0;
        renderer.SetSyncSubmitObserverForTest([&](const SyncSubmitOutcome &o) {
            outcomes.push_back(o);
            if (o.result != SyncSubmitResult::NotIssued) {
                issuedBatches += renderer.Vdp1Backend()->StatsForTest().batches;
            }
        });
        renderer.SetVdp1WorkObserverForTest([&](const GlVDPRenderer::Vdp1WorkEvent &event) {
            if (event.kind == GlVDPRenderer::Vdp1WorkEvent::Kind::Ops) {
                for (const auto &op : event.ops->ops) {
                    submittedBatches += op.kind == brimir::gpu::vdp1::Vdp1OpKind::Draw ? 1 : 0;
                }
            }
        });

        std::mt19937 rng{37};
        DrawSprites(writer, rng, 8);
        const uint32_t draw = writer.DrawFramebuffer();
        g_faults.clientWaitTimeout = true;
        (void)writer.ReadFB16(0); // the sync submit: issued, its wait fails
        g_faults.clientWaitTimeout = false;
        REQUIRE(outcomes.size() == 1);
        CHECK(outcomes[0].result == SyncSubmitResult::IssuedIncomplete);
        CHECK(outcomes[0].fence != GpuFence::None);
        CHECK(renderer.Vdp1Sync().incompleteSyncs == 1);
        CHECK(renderer.LiveFencesForTest() == 1);
        CHECK(issuedBatches > 0);
        CHECK(issuedBatches == submittedBatches);
        CHECK(swState->mem1.FBRAM[draw] != r.state->mem1.FBRAM[draw]); // the read got the older copy

        // The slice is Pending on the sync context. The failed wait was the hang's one stall: the read does not wait
        // for its fence (no glClientWaitSync) and gets the older copy; no second submit, nothing replayed
        REQUIRE(renderer.FenceWaitFailed());
        size_t asked = g_faults.waitedSyncs.size();
        std::vector<uint16_t> values = writer.ReadFB16(0);
        CHECK(g_faults.waitedSyncs.size() == asked);
        CHECK(outcomes.size() == 1);
        CHECK(swState->mem1.FBRAM[draw] != r.state->mem1.FBRAM[draw]);
        CHECK(issuedBatches == submittedBatches);
        CHECK(renderer.Vdp1Sync().incompleteSyncs == 1);

        // Once the fence has signaled, a poll still merges the readback (equal to software's)
        gl.glFinish();
        renderer.PollVdp1Readbacks();
        values = writer.ReadFB16(0);
        CHECK(values[1] == values[0]);
        CHECK(swState->mem1.FBRAM[draw] == r.state->mem1.FBRAM[draw]);

        // More sprites: no sync submit (NotIssued, `record` not called); the ops stay queued, and the read gets the
        // older copy. The detach then deletes the incomplete one's fence.
        const GLsync kept = ToSync(outcomes[0].fence);
        const uint64_t records = renderer.SyncRecordCalls();
        DrawSprites(writer, rng, 8);
        asked = g_faults.waitedSyncs.size();
        (void)writer.ReadFB16(0);
        REQUIRE(outcomes.size() == 2);
        CHECK(outcomes[1].result == SyncSubmitResult::NotIssued);
        CHECK(renderer.SyncRecordCalls() == records);
        CHECK(g_faults.waitedSyncs.size() == asked);
        CHECK(renderer.HasPendingVdp1Work());
        CHECK(swState->mem1.FBRAM[draw] != r.state->mem1.FBRAM[draw]);
        CHECK(issuedBatches == submittedBatches);
        CHECK(renderer.Vdp1Sync().incompleteSyncs == 1);
        CHECK(renderer.Vdp1Sync().refusedSyncs == 1);
        CHECK(renderer.LiveFencesForTest() == 1);
        renderer.DetachContext(false);
        CHECK(Contains(g_faults.deletedSyncs, kept));
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Concern 3 of Task 5: the VDP1 back half answers false, without logging, when a readback buffer cannot be created
// (GL_STREAM_READ out of memory). The renderer passes it on, as Vulkan's does: the core logs it, commits no readback
// and keeps the slice GpuNewer, so the next record call reads it back; a CPU read then waits for that readback's fence
// instead of making a sync submit.
TEST_CASE("GL renderer: a readback buffer that cannot be created leaves the slice to the next record", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        GpuRig rig(faulting);
        GlVDPRenderer &renderer = rig.renderer();
        renderer.SetSyncSubmitGate([] { return true; });
        const std::string failure = "the framebuffer readback buffer cannot be allocated";
        std::mt19937 rng{41};
        DrawSprites(rig.writer, rng, 8);
        g_faults.streamReadOutOfMemory = true;
        CHECK(renderer.RecordPendingVdp1Work(0)); // the ops are issued, their readback is not
        g_faults.streamReadOutOfMemory = false;
        CHECK(rig.r.LinesWith(failure) == 1);
        CHECK(renderer.HasPendingVdp1Work()); // the slice still needs its readback (rule 2)

        CHECK(renderer.RecordPendingVdp1Work(0)); // the readback alone
        CHECK_FALSE(renderer.HasPendingVdp1Work());
        CHECK(rig.r.LinesWith(failure) == 1);
        (void)rig.writer.ReadFB16(0);
        CHECK(renderer.Vdp1SyncSubmits() == 0);
        CHECK(renderer.Vdp1Sync().refusedSyncs == 0);
        CHECK(renderer.Vdp1Sync().fenceWaits[static_cast<uint32_t>(brimir::gpu::Vdp1SyncKind::Read)] == 1);
        renderer.DetachContext(false);
        rig.ShowLog();
    }
    CloseAndCheckGlErrors(context);
}

// Decision 8 of plan 3a: below the 32 MiB storage block size VDP1's fragment buffer needs, VDP1 stays in software
// (logged once per renderer, whatever the attaches), and VDP2 stays on the GPU.
TEST_CASE("GL renderer: a context below VDP1's storage block size keeps VDP1 in software", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        Renderer r;
        r.renderer->SetVdp1Mode(Vdp1Mode::Gpu);
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        g_faults.storageBlockSize = 16777216;
        for (int attach = 0; attach < 2; ++attach) {
            CAPTURE(attach);
            std::string error;
            REQUIRE(r.renderer->AttachContext(faulting, 1, error));
            CHECK(r.renderer->Attached());
            CHECK_FALSE(r.renderer->GpuVdp1());
            CHECK(r.renderer->Vdp1Backend() == nullptr);
            CHECK(r.renderer->RequestedVdp1Mode() == Vdp1Mode::Gpu); // kept for the next attach
            CHECK(RecordFrame(r, writer));
            CHECK(DistinctColors(CompositeFrame(context->Gl(), *r.renderer), 0, 224) >= 16);
            r.renderer->DetachContext(false);
        }
        CHECK(r.LinesWith("GL_MAX_SHADER_STORAGE_BLOCK_SIZE of 33554432 bytes; this context has 16777216") == 1);
        CHECK(r.LinesWith("VDP1 on the GPU unavailable") == 2);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Decision 22 of stage 3 (replaces plan 3a's refusal of Gpu VDP1 mode for a context without a handle): a frontend
// whose context the probe cannot identify (neither the platform's symbols nor its get_proc_address answer one; the
// handle seam plays it) gets an identity by thread, the one that ran the attach (context_reset's). VDP1 runs on the
// GPU, the identity logged once per renderer; on that thread the hooks work (a CPU read's sync submit completes, a
// fence wait succeeds); on another thread they answer false, false, null and NotIssued (`record` not called) with no
// GL call at all.
TEST_CASE("GL renderer: a context identified by its thread only works on that thread and makes no GL call on another",
          "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        const NullGlContextHandle nullHandle;
        Renderer r;
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        r.renderer->SetVdp1Mode(Vdp1Mode::Gpu);
        for (int attach = 0; attach < 2; ++attach) {
            CAPTURE(attach);
            std::string error;
            const bool attached = r.renderer->AttachContext(faulting, 2, error);
            INFO(error);
            REQUIRE(attached);
            REQUIRE(r.renderer->GpuVdp1());
            REQUIRE(r.renderer->Vdp1Backend() != nullptr);
            if (attach == 0) {
                r.renderer->DetachContext(false);
            }
        }
        CHECK(r.LinesWith("OpenGL: the current GL context could not be identified (no context function found); GL work "
                          "outside retro_run is limited to the thread that ran context_reset") == 1);
        CHECK(r.LinesWith("VDP1 on the GPU unavailable") == 0);

        GlVDPRenderer &renderer = *r.renderer;
        renderer.SetSyncSubmitGate([] { return true; });
        std::vector<SyncSubmitOutcome> outcomes;
        renderer.SetSyncSubmitObserverForTest([&](const SyncSubmitOutcome &outcome) { outcomes.push_back(outcome); });

        // This thread: a frame on context 0, then sprites a CPU read gets through a sync submit that completes; then an
        // ops-only record on context 1, not waited for, and more sprites, pending
        std::mt19937 rng{53};
        DrawSprites(writer, rng, 8);
        writer.RunFrame();
        REQUIRE(renderer.RecordPendingFrame(0));
        CHECK(DistinctColors(CompositeFrame(context->Gl(), renderer), 0, 224) >= 16); // VDP2 still renders
        DrawSprites(writer, rng, 8);
        (void)writer.ReadFB16(0);
        REQUIRE(outcomes.size() == 1);
        CHECK(outcomes[0].result == SyncSubmitResult::Completed);
        DrawSprites(writer, rng, 8);
        REQUIRE(renderer.RecordPendingVdp1Work(1));
        DrawSprites(writer, rng, 8);
        REQUIRE(renderer.FenceForTest(1) != nullptr);
        const GpuFence fence1 = ToFence(renderer.FenceForTest(1));
        const uint32_t sync = renderer.Vdp1Backend()->Contexts() - 1;
        const uint32_t drawSlice = brimir::gpu::vdp1::Vdp1MainSlice(writer.DrawFramebuffer());

        // Another thread (the probe finds no context on either)
        bool signaled = true, waited = true, called = false;
        const uint8_t *data = reinterpret_cast<const uint8_t *>(&signaled);
        SyncSubmitResult result = SyncSubmitResult::Completed;
        g_glCalls = 0;
        std::thread([&] {
            signaled = renderer.FenceSignaledForTest(fence1);
            waited = renderer.WaitFenceForTest(fence1);
            data = renderer.Vdp1ReadbackDataForTest(sync, drawSlice);
            result = renderer
                         .SubmitSyncForTest([&] {
                             called = true;
                             return true;
                         })
                         .result;
        }).join();
        CHECK_FALSE(signaled);
        CHECK_FALSE(waited);
        CHECK(data == nullptr);
        CHECK(result == SyncSubmitResult::NotIssued);
        CHECK_FALSE(called);
        CHECK(g_glCalls == 0);

        // Back on this thread the same fence is ours to wait for
        CHECK(renderer.WaitFenceForTest(fence1));
        CHECK(g_glCalls > 0);
        renderer.DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Decision 7 of plan 3a: the attach no longer sets the VDP1 mode; by default it is Software, as in stage 2: no VDP1
// back half, no fence, no ops-only record, and the frames equal software's.
TEST_CASE("GL renderer: Software VDP1 mode is unchanged", "[gl]") {
    auto context = OpenGlContext();
    {
        const std::vector<Frame> frames =
            CompareWithSoftware(*context, BitmapNBGScene(), {}, [](uint32_t, GlVDPRenderer &renderer) {
                CHECK(renderer.RequestedVdp1Mode() == Vdp1Mode::Software);
                CHECK_FALSE(renderer.GpuVdp1());
                CHECK(renderer.Vdp1Backend() == nullptr);
                CHECK(renderer.LiveFencesForTest() == 0);
                CHECK_FALSE(renderer.HasPendingVdp1Work());
                CHECK_FALSE(renderer.RecordPendingVdp1Work(0));
            });
        REQUIRE(frames.size() == 2);
        CHECK(DistinctColors(frames.back(), 0, frames.back().height) >= 16);
    }
    CloseAndCheckGlErrors(context);
}

// -----------------------------------------------------------------------------
// VDP1 upscaling (stage 4b): the renderer's N x hooks on the VDP1 back half's N x surface and the VDP2 back half's N x
// sprite layers (VulkanVDPRenderer's).

namespace {

constexpr uint32_t kMiBytes = 1024 * 1024;

// The N x surface of `renderer` is its GPU FBRAM replicated (every native word's N x N block holds that word): the
// first difference, empty when it is (after glFinish).
std::string SurfaceReplicatesFbram(const GlFunctions &gl, GlVDPRenderer &renderer, uint32_t n) {
    namespace v1 = brimir::gpu::vdp1;
    gl.glFinish();
    const std::vector<uint8_t> surface = renderer.Vdp1Backend()->ReadNxSurfaceForTest();
    if (surface.size() != v1::Vdp1NxFbramBufferSize(n)) {
        return "the N x surface read back has " + std::to_string(surface.size()) + " bytes";
    }
    const std::vector<uint32_t> words = ReadGlComposite(gl, renderer.Backend()->SpriteFBBuffer(), kFbram / 4);
    if (words.size() != kFbram / 4) {
        return "the GPU FBRAM could not be read";
    }
    const auto *fbram = reinterpret_cast<const uint8_t *>(words.data());
    for (uint32_t slice = 0; slice < v1::kFbramSliceCount; ++slice) {
        for (uint32_t w = 0; w < kSlice / 2; ++w) {
            const uint8_t *native = fbram + size_t{slice} * kSlice + size_t{w} * 2;
            for (uint32_t sub = 0; sub < n * n; ++sub) {
                const uint8_t *nx = surface.data() + v1::Vdp1NxFbramByteAddress(slice, w * n * n + sub, n);
                if (nx[0] != native[0] || nx[1] != native[1]) {
                    return "slice " + std::to_string(slice) + " word " + std::to_string(w) + " sub-texel " +
                           std::to_string(sub) + " differs";
                }
            }
        }
    }
    return {};
}

} // namespace

// Mirrors Vulkan's: VDP1 upscaling at every internal resolution above 1x allocates the N x surface (logged with its
// size) and VDP2's N x sprite layers on it, both at that N; turned off, both go. The N x programs' compile line is
// information (Task 3 review: the info log, not the failures').
TEST_CASE("GL renderer: VDP1 upscaling at 2x-4x: the surface and the N x sprite layers follow the scale", "[gl]") {
    namespace v1 = brimir::gpu::vdp1;
    namespace vdp2 = brimir::gpu::vdp2;
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    const GlObjectQueries queries(*context);
    {
        std::vector<std::string> info;
        Renderer r;
        r.renderer->SetInfoLog([&info](const std::string &text) { info.push_back(text); });
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        r.renderer->SetVdp1Mode(Vdp1Mode::Gpu);
        r.renderer->SetVdp1Upscaling(true);
        std::string error;
        REQUIRE(r.renderer->AttachContext(gl, 1, error));
        REQUIRE(r.renderer->GpuVdp1());
        CHECK(r.renderer->Vdp1UpscaleScale() == 0); // 1x: nothing to upscale
        CHECK_FALSE(r.renderer->Vdp2NxSprites());
        CHECK(RecordFrame(r, writer));

        for (const auto &[n, mib] : {std::pair{2u, 20u}, std::pair{3u, 45u}, std::pair{4u, 80u}}) {
            CAPTURE(n);
            REQUIRE(r.renderer->SetInternalScale(n));
            CHECK(r.renderer->Vdp1UpscaleScale() == n);
            CHECK(r.renderer->Vdp2NxSprites());
            const GLuint surface = r.renderer->Vdp1Backend()->NxSurfaceBuffer();
            CHECK(surface != 0);
            CHECK(r.renderer->Backend()->SpriteSurfaceNx() == surface);
            CHECK(queries.BufferSize(gl, surface) == v1::Vdp1NxFbramBufferSize(n));
            for (const GLuint texture : r.renderer->Backend()->SpriteNxTexturesForTest()) {
                CHECK(queries.ArraySize(gl, texture) ==
                      std::array<GLint, 3>{GLint(vdp2::ScaledResH(n)), GLint(vdp2::ScaledResV(n)), 2});
            }
            CHECK(r.renderer->Vdp1Backend()->NxMemoryBytes() / kMiBytes == mib);
            CHECK(r.LinesWith("VDP1 upscaling: sprite surface at " + std::to_string(n) + "x (" + std::to_string(mib) +
                              " MiB)") == 1);
            CHECK(RecordFrame(r, writer));
            CHECK(r.renderer->LastNxRecordStats().spritePasses == 1);
        }
        CHECK(std::count_if(info.begin(), info.end(), [](const std::string &line) {
                  return line.rfind("OpenGL VDP1: the 12 VDP1 upscaling programs compiled in ", 0) == 0;
              }) == 1);
        CHECK(r.LinesWith("VDP1 upscaling programs compiled") == 0);

        r.renderer->SetVdp1Upscaling(false);
        CHECK(r.renderer->Vdp1UpscaleScale() == 0);
        CHECK_FALSE(r.renderer->Vdp2NxSprites());
        CHECK(r.renderer->Backend()->SpriteSurfaceNx() == 0);
        CHECK(r.renderer->Backend()->SpriteNxTexturesForTest() == std::array<GLuint, 2>{});
        CHECK(r.renderer->Vdp1Backend()->NxMemoryBytes() == 0);
        CHECK(RecordFrame(r, writer));
        CHECK(r.renderer->LastNxRecordStats().spritePasses == 0);
        CHECK(r.renderer->InternalScale() == 4);
        CHECK(r.LinesWith("VDP1 upscaling off") == 0);
        CHECK(r.LinesWith("could not be allocated") == 0);
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// A frame recorded at 2x with VDP1 upscaling: the N x sprite pass after the native one and compose on the N x sprite
// layers, once per batch (the frame has one), and VDP1 passes at N x; with VDP2's N x sprites off (the native sprite
// layers), neither.
TEST_CASE("GL renderer: a frame at N x with upscaling runs the N x sprite pass and compose", "[gl]") {
    auto context = OpenGlContext();
    {
        GpuRig rig(context->Gl(), 1, true);
        GlVDPRenderer &renderer = rig.renderer();
        REQUIRE(renderer.SetInternalScale(2));
        REQUIRE(renderer.Vdp1UpscaleScale() == 2);
        std::mt19937 rng{53};
        DrawSprites(rig.writer, rng, 8);
        rig.writer.RunFrame();
        REQUIRE(renderer.RecordPendingFrame(0));
        CHECK(renderer.LastNxRecordStats().spritePasses == 1);
        CHECK(renderer.LastNxRecordStats().vdp1Passes > 0);
        CHECK(renderer.Backend()->LastRecordStatsForTest().nxSpritePasses == 1);
        CHECK(renderer.Backend()->LastRecordStatsForTest().nxComposes == 1);

        renderer.SetVdp2NxSpritesForTest(false);
        CHECK_FALSE(renderer.Vdp2NxSprites());
        CHECK(renderer.Vdp1UpscaleScale() == 2); // VDP1 still draws at N x
        DrawSprites(rig.writer, rng, 8);
        rig.writer.RunFrame();
        REQUIRE(renderer.RecordPendingFrame(0));
        CHECK(renderer.LastNxRecordStats().spritePasses == 0);
        CHECK(renderer.LastNxRecordStats().vdp1Passes > 0);
        CHECK(renderer.Backend()->LastRecordStatsForTest().nxSpritePasses == 0);
        CHECK(renderer.Backend()->LastRecordStatsForTest().nxComposes == 0);
        renderer.DetachContext(false);
        rig.ShowLog();
    }
    CloseAndCheckGlErrors(context);
}

// Decision 6 of plan 4b (the objects of the N x sprite pass and of compose, by binding): with the N x surface the GPU
// FBRAM replicated (random framebuffers uploaded by the attach, no VDP1 draw), the N x sprite layers hold the native
// sprite layers' pixels in every N x N block, so a frame on VDP2's N x sprites equals the same frame on the native
// sprite layers, at 2x and 4x. The sprites (every priority above NBG0's) cover most of the frame.
TEST_CASE("GL renderer: with the surface the replicated FBRAM, N x sprites equal the native sprite layers", "[gl]") {
    constexpr uint32_t SPCTL = 0x0E0, PRISA = 0x0F0, PRISD = 0x0F6;
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    for (const uint32_t n : {2u, 4u}) {
        CAPTURE(n);
        Renderer r;
        std::mt19937 rng{67 + n};
        for (auto &fb : r.state->mem1.FBRAM) {
            for (auto &byte : fb) {
                byte = static_cast<uint8_t>(rng());
            }
        }
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        writer.Reg(SPCTL, 0x0020); // sprite type 0, palette and RGB words
        for (uint32_t reg = PRISA; reg <= PRISD; reg += 2) {
            writer.Reg(reg, 0x0707);
        }
        r.renderer->SetVdp1Mode(Vdp1Mode::Gpu);
        r.renderer->SetVdp1Upscaling(true);
        REQUIRE(r.renderer->SetInternalScale(n)); // detached: the attach's
        std::string error;
        REQUIRE(r.renderer->AttachContext(gl, 1, error));
        REQUIRE(r.renderer->Vdp2NxSprites());
        const auto composite = [&] {
            Frame frame;
            frame.width = r.renderer->Backend()->CompositeWidth() * n;
            frame.height = r.renderer->Backend()->CompositeHeight() * n;
            frame.pixels = ReadGlComposite(gl, r.renderer->CompositeBuffer(), frame.width * frame.height);
            return frame;
        };
        REQUIRE(RecordFrame(r, writer));
        CHECK(r.renderer->Backend()->LastRecordStatsForTest().nxComposes == 1);
        const Frame nxSprites = composite();
        r.renderer->SetVdp2NxSpritesForTest(false);
        REQUIRE(RecordFrame(r, writer));
        CHECK(r.renderer->Backend()->LastRecordStatsForTest().nxComposes == 0);
        const Frame native = composite();
        REQUIRE(nxSprites.width == 320 * n);
        REQUIRE(native.pixels.size() == nxSprites.pixels.size());
        uint32_t diffs = 0;
        for (size_t i = 0; i < native.pixels.size(); ++i) {
            diffs += (native.pixels[i] & 0xFFFFFF) != (nxSprites.pixels[i] & 0xFFFFFF) ? 1 : 0;
        }
        CHECK(diffs == 0);
        // The sprites hidden (priority 0): NBG0 alone differs from most of the frame
        for (uint32_t reg = PRISA; reg <= PRISD; reg += 2) {
            writer.Reg(reg, 0);
        }
        REQUIRE(RecordFrame(r, writer));
        const Frame hidden = composite();
        REQUIRE(hidden.pixels.size() == native.pixels.size());
        size_t covered = 0;
        for (size_t i = 0; i < native.pixels.size(); ++i) {
            covered += (native.pixels[i] & 0xFFFFFF) != (hidden.pixels[i] & 0xFFFFFF) ? 1 : 0;
        }
        CHECK(covered > native.pixels.size() / 2);
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 1 of plan 4b: a scale change while the new surface's rebuild is pending (the attach's FBRAM upload still
// queued too, or after a frame at 2x) frees the 2x surface, allocates the 4x one and rebuilds it with the next record
// call: the surface is the GPU FBRAM replicated at 4x.
TEST_CASE("GL renderer: a scale change while the new surface's rebuild is pending rebuilds at the new scale", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        // Random non-zero main framebuffers, uploaded by the attach
        Renderer r;
        std::mt19937 rng{59};
        for (auto &fb : r.state->mem1.FBRAM) {
            for (auto &byte : fb) {
                byte = static_cast<uint8_t>(rng() | 1u);
            }
        }
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        GlVDPRenderer &renderer = *r.renderer;
        renderer.SetVdp1Mode(Vdp1Mode::Gpu);
        renderer.SetVdp1Upscaling(true);
        std::string error;
        REQUIRE(renderer.AttachContext(gl, 1, error));
        REQUIRE(renderer.SetInternalScale(2));
        REQUIRE(renderer.Vdp1UpscaleScale() == 2);
        REQUIRE(renderer.Vdp1Backend()->HasPendingWork());
        SECTION("the attach's upload pending") {}
        SECTION("after a frame at 2x") {
            writer.RunFrame();
            REQUIRE(renderer.RecordPendingFrame(0));
            CHECK_FALSE(renderer.Vdp1Backend()->HasPendingWork());
            CHECK(SurfaceReplicatesFbram(gl, renderer, 2) == "");
        }
        REQUIRE(renderer.SetInternalScale(4));
        CHECK(renderer.Vdp1UpscaleScale() == 4);
        CHECK(renderer.Vdp1Backend()->NxScale() == 4);
        CHECK(renderer.Vdp1Backend()->HasPendingWork());
        CHECK(renderer.HasPendingVdp1Work());
        CHECK(renderer.RecordPendingVdp1Work(0));
        CHECK_FALSE(renderer.Vdp1Backend()->HasPendingWork());
        CHECK(SurfaceReplicatesFbram(gl, renderer, 4) == "");
        renderer.DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Mirrors Vulkan's "GPU VDP1 N x: a surface that cannot be allocated turns VDP1 upscaling off at that scale": an N x
// program the driver does not link, or N x resources above the test limit (24 MiB: 2x's 20 MiB fits, 3x's 45 MiB does
// not; kept across back halves), keep VDP1 native on the GPU at that scale, logged with the cause; frames still record.
TEST_CASE("GL renderer: VDP1 upscaling refused for memory or a failed program build keeps VDP1 native", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        GpuRig rig(faulting, 1, true);
        GlVDPRenderer &renderer = rig.renderer();
        const std::string off = "; VDP1 upscaling off at this internal resolution";

        g_faults.failLinkFrom = static_cast<uint32_t>(g_faults.programs.size()) + 2; // the second N x program
        REQUIRE(renderer.SetInternalScale(2));
        CHECK(renderer.InternalScale() == 2);
        CHECK(renderer.Vdp1UpscaleScale() == 0);
        CHECK_FALSE(renderer.Vdp2NxSprites());
        CHECK(renderer.GpuVdp1());
        const std::string linkFailure = renderer.Vdp1Backend()->NxFailure();
        CAPTURE(linkFailure);
        CHECK(linkFailure.find("link failed") != std::string::npos);
        CHECK(rig.r.LinesWith("VDP1 upscaling: the 2x sprite surface could not be allocated (" + linkFailure + ")" +
                              off) == 1);
        CHECK(RecordFrame(rig.r, rig.writer));
        g_faults.failLinkFrom = 0;

        renderer.SetVdp1NxAllocationLimitForTest(24 * kMiBytes);
        renderer.SetVdp1Upscaling(true); // tried again
        CHECK(renderer.Vdp1UpscaleScale() == 2);
        CHECK(rig.r.LinesWith("VDP1 upscaling: sprite surface at 2x (20 MiB)") == 1);
        const std::string refused3x = "VDP1 upscaling: the 3x sprite surface could not be allocated (GL_OUT_OF_MEMORY)";
        REQUIRE(renderer.SetInternalScale(3));
        CHECK(renderer.InternalScale() == 3);
        CHECK(renderer.Vdp1UpscaleScale() == 0);
        CHECK_FALSE(renderer.Vdp2NxSprites());
        CHECK(renderer.GpuVdp1());
        CHECK(rig.r.LinesWith(refused3x + off) == 1);
        CHECK(RecordFrame(rig.r, rig.writer));

        // Kept across back halves: a new attach at 3x is refused again, 2x fits
        renderer.DetachContext(false);
        std::string error;
        REQUIRE(renderer.AttachContext(faulting, 1, error));
        CHECK(renderer.GpuVdp1());
        CHECK(renderer.InternalScale() == 3);
        CHECK(renderer.Vdp1UpscaleScale() == 0);
        CHECK(rig.r.LinesWith(refused3x + off) == 2);
        REQUIRE(renderer.SetInternalScale(2));
        CHECK(renderer.Vdp1UpscaleScale() == 2);
        CHECK(RecordFrame(rig.r, rig.writer));
        renderer.DetachContext(false);
        rig.ShowLog();
    }
    CloseAndCheckGlErrors(context);
}

// The core destroys the VDP1 back half first (Vdp1DestroyBackend): VDP2's N x sprite layers go before the N x surface
// they are made for (Vulkan's order), so VDP2 never holds layers of a deleted surface.
TEST_CASE("GL renderer: the VDP1 back half's destruction drops VDP2's N x sprite layers first", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions faulting = FaultingTable(context->Gl());
    {
        GpuRig rig(faulting, 1, true);
        GlVDPRenderer &renderer = rig.renderer();
        REQUIRE(renderer.SetInternalScale(2));
        REQUIRE(renderer.Vdp2NxSprites());
        CHECK(RecordFrame(rig.r, rig.writer));
        const std::array<GLuint, 2> textures = renderer.Backend()->SpriteNxTexturesForTest();
        const GLuint surface = renderer.Vdp1Backend()->NxSurfaceBuffer();
        g_faults.deletions.clear();
        renderer.DetachContext(false);
        const auto at = [](char kind, GLuint name) {
            return std::find(g_faults.deletions.begin(), g_faults.deletions.end(), std::pair{kind, name}) -
                   g_faults.deletions.begin();
        };
        const auto end = static_cast<std::ptrdiff_t>(g_faults.deletions.size());
        CHECK(at('t', textures[0]) < end);
        CHECK(at('t', textures[1]) < end);
        CHECK(at('b', surface) < end);
        CHECK(at('t', textures[0]) < at('b', surface));
        CHECK(at('t', textures[1]) < at('b', surface));
        rig.ShowLog();
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 2 of plan 4b: abandoned with the N x surface and VDP2's N x sprite layers live (a frame recorded at 2x),
// the renderer makes no GL call, at the abandon or at its destruction.
TEST_CASE("GL renderer: abandoned with VDP1 upscaling on, it makes no GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions counting = CountingTable(context->Gl());
    {
        GpuRig rig(counting, 1, true);
        GlVDPRenderer &renderer = rig.renderer();
        REQUIRE(renderer.SetInternalScale(2));
        REQUIRE(renderer.Vdp2NxSprites());
        std::mt19937 rng{61};
        DrawSprites(rig.writer, rng, 8);
        CHECK(RecordFrame(rig.r, rig.writer));

        g_glCalls = 0;
        renderer.AbandonContext();
        CHECK(g_glCalls == 0);
        CHECK_FALSE(renderer.Attached());
        CHECK(renderer.Vdp1UpscaleScale() == 0);
        rig.r.renderer.reset();
        CHECK(g_glCalls == 0);
        CHECK(rig.r.LinesWith("without a current GL context") == 0); // nothing was left to forget
        rig.ShowLog();
    }
    CloseAndCheckGlErrors(context);
}

// Task 4's review: with the N x surface the replicated FBRAM, a compose on the native sprite layers cannot be told from
// one on the N x layers. Here sub-texel (1, 1) of every 2x2 block of the surface is changed after its rebuild to a
// sprite word other than its block's native word (an RGB word with the native word's colour bits inverted): a frame on
// the N x sprites then differs from the frame on the native sprite layers at the (1, 1) composite pixels the sprites
// show, and equals it at every other pixel (sub-texels (0, 0), the sample points, included).
TEST_CASE("GL renderer: compose reads the N x sprite layers, not the native ones", "[gl]") {
    namespace v1 = brimir::gpu::vdp1;
    constexpr uint32_t SPCTL = 0x0E0, PRISA = 0x0F0, PRISD = 0x0F6;
    constexpr uint32_t n = 2;
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Renderer r;
        std::mt19937 rng{71};
        for (auto &fb : r.state->mem1.FBRAM) {
            for (auto &byte : fb) {
                byte = static_cast<uint8_t>(rng());
            }
        }
        Vdp2SceneWriter writer;
        writer.Attach(*r.state, *r.renderer);
        BitmapNBGScene().setup(writer);
        writer.Reg(SPCTL, 0x0020); // sprite type 0, palette and RGB words
        for (uint32_t reg = PRISA; reg <= PRISD; reg += 2) {
            writer.Reg(reg, 0x0707);
        }
        r.renderer->SetVdp1Mode(Vdp1Mode::Gpu);
        r.renderer->SetVdp1Upscaling(true);
        REQUIRE(r.renderer->SetInternalScale(n)); // detached: the attach's
        std::string error;
        REQUIRE(r.renderer->AttachContext(gl, 1, error));
        REQUIRE(r.renderer->Vdp2NxSprites());
        REQUIRE(RecordFrame(r, writer)); // the surface's rebuild: the GPU FBRAM replicated
        CHECK(SurfaceReplicatesFbram(gl, *r.renderer, n) == "");

        // Every block's sub-texel (1, 1) (N x word w * 4 + 3) changed
        std::vector<uint8_t> surface = r.renderer->Vdp1Backend()->ReadNxSurfaceForTest();
        REQUIRE(surface.size() == v1::Vdp1NxFbramBufferSize(n));
        for (uint32_t slice = 0; slice < v1::kFbramSliceCount; ++slice) {
            for (uint32_t w = 0; w < kSlice / 2; ++w) {
                uint8_t *block = surface.data() + v1::Vdp1NxFbramByteAddress(slice, w * n * n, n);
                const auto native = static_cast<uint16_t>((block[0] << 8) | block[1]);
                const auto changed = static_cast<uint16_t>(0x8000 | (~native & 0x7FFF));
                block[6] = static_cast<uint8_t>(changed >> 8);
                block[7] = static_cast<uint8_t>(changed);
            }
        }
        gl.glBindBuffer(GL_COPY_WRITE_BUFFER, r.renderer->Vdp1Backend()->NxSurfaceBuffer());
        gl.glBufferSubData(GL_COPY_WRITE_BUFFER, 0, static_cast<GLsizeiptr>(surface.size()), surface.data());
        gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);

        const uint32_t width = 320 * n, height = 224 * n;
        const auto composite = [&] {
            return ReadGlComposite(gl, r.renderer->CompositeBuffer(), width * height);
        };
        REQUIRE(RecordFrame(r, writer));
        CHECK(r.renderer->Backend()->LastRecordStatsForTest().nxComposes == 1);
        const std::vector<uint32_t> nxSprites = composite();
        r.renderer->SetVdp2NxSpritesForTest(false);
        REQUIRE(RecordFrame(r, writer));
        CHECK(r.renderer->Backend()->LastRecordStatsForTest().nxComposes == 0);
        const std::vector<uint32_t> native = composite();
        REQUIRE(nxSprites.size() == size_t{width} * height);
        REQUIRE(native.size() == nxSprites.size());
        uint32_t changedPixels = 0, otherDiffs = 0;
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const size_t i = size_t{y} * width + x;
                const bool differs = (nxSprites[i] & 0xFFFFFF) != (native[i] & 0xFFFFFF);
                if (x % n == 1 && y % n == 1) {
                    changedPixels += differs ? 1 : 0;
                } else {
                    otherDiffs += differs ? 1 : 0;
                }
            }
        }
        INFO(changedPixels << " of the " << (width / n) * (height / n) << " (1, 1) pixels differ");
        CHECK(otherDiffs == 0);
        CHECK(changedPixels > (width / n) * (height / n) / 2);
        r.renderer->DetachContext(false);
        for (const std::string &line : r.log) {
            UNSCOPED_INFO(line);
        }
    }
    CloseAndCheckGlErrors(context);
}

// Task 4's review: destroyed without a current GL context with VDP1 upscaling live, the VDP2 back half's N x sprite
// layers are forgotten with the rest of it, in its one line (no line of their own), and no GL call is made.
TEST_CASE("GL renderer: destroyed with no context current and VDP1 upscaling live, one line per back half", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions counting = CountingTable(context->Gl());
    {
        GpuRig rig(counting, 1, true);
        GlVDPRenderer &renderer = rig.renderer();
        REQUIRE(renderer.SetInternalScale(2));
        REQUIRE(renderer.Vdp2NxSprites());
        REQUIRE(renderer.Backend()->SpriteNxTexturesForTest()[0] != 0);
        std::mt19937 rng{73};
        DrawSprites(rig.writer, rng, 8);
        CHECK(RecordFrame(rig.r, rig.writer));

        context->ReleaseCurrent();
        REQUIRE_FALSE(GlContextCurrent());
        g_glCalls = 0;
        rig.r.renderer.reset();
        CHECK(g_glCalls == 0);
        rig.ShowLog();
        CHECK(rig.r.LinesWith("without a current GL context") == 2);
        CHECK(rig.r.LinesWith("OpenGL VDP2 back half destroyed without a current GL context") == 1);
        CHECK(rig.r.LinesWith("OpenGL VDP1 back half destroyed without a current GL context") == 1);
        CHECK(rig.r.LinesWith("N x sprite layers") == 0);
    }
    // The objects were left to the context, which frees them now.
    REQUIRE(context->MakeCurrent());
    CloseAndCheckGlErrors(context);
}
