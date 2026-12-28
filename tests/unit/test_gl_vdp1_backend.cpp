// The OpenGL VDP1 back half's resources (gpu/gl/vdp1_gl_backend.hpp) on a headless context ([gl]: SKIP without one,
// FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): the programs and the zeroed buffers at the sizes of the Vulkan
// back half, the storage block size check (a context below 32 MiB through a faulting table), the out-of-memory path,
// no GL call from a back half destroyed without a current context, with another context current or abandoned (counted
// through gl_counting_table.hpp), nor from either back half with a thread-only context identity destroyed on another
// thread, and the VDP2 back half's sprite framebuffer as an external buffer (VDP1's FBRAM).
// Then the record side: the front half's op lists of the hand-made scenes and random tables replayed one op per Record
// against the CPU reference (FBRAM read back through the context's readback buffer after every op), the readback
// buffer reused round after round, malformed ops, and an upload arena that cannot grow.
// Then N x (stage 4b): the lazy programs and the N x buffers, the rebuild of a new surface and after an upload, draws,
// erases and CPU write runs at N x against the CPU N x reference (vdp1_nx_reference.hpp), the failures that leave the
// N x path off, and no GL call from an abandoned back half with an N x surface.
#include "catch_amalgamated.hpp"

#include "gl_counting_table.hpp"
#include "gl_test_context.hpp"
#include "vdp1_nx_reference.hpp"
#include "vdp1_pass_checks.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/vdp1_gl_backend.hpp>
#include <gpu/gl/vdp2_gl_backend.hpp>
#include <gpu/vdp2/vdp2_bindings.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using brimir::gpu::gl::GlContextCurrent;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::HeadlessGlContext;
using brimir::gpu::gl::Vdp1GlBackend;
using brimir::gpu::gl::Vdp2GlBackend;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::CountingTable;
using brimir::test::FaultingTable;
using brimir::test::g_faults;
using brimir::test::g_glCalls;
using brimir::test::NullGlContextHandle;
using brimir::test::OpenGlContext;
using brimir::test::ReadGlComposite;

namespace {

// A log to check lines in.
struct Log {
    std::vector<std::string> lines;

    std::function<void(const std::string &)> Sink() {
        return [this](const std::string &line) { lines.push_back(line); };
    }
    size_t LinesWith(const std::string &text) const {
        return static_cast<size_t>(std::count_if(lines.begin(), lines.end(), [&](const std::string &line) {
            return line.find(text) != std::string::npos;
        }));
    }
    void Show() const {
        for (const std::string &line : lines) {
            UNSCOPED_INFO(line);
        }
    }
};

// The owned buffers and their sizes, as research §2.1 lists them (the Vulkan back half's), in the back half's order.
struct ExpectedBuffer {
    const char *name;
    GLint64 size;
};
constexpr std::array<ExpectedBuffer, Vdp1GlBackend::kBufferCount> kExpectedBuffers{{
    {"commands", 1310720},          // 16 Ki x 80 B
    {"spans", 8388608},             // 256 Ki x 32 B
    {"VDP1 VRAM", 524288},          // 512 KiB
    {"CPU write records", 4194304}, // 256 Ki x 16 B
    {"fragments", 33554432},        // 4 Mi x 8 B
    {"unit counts", 1048576},       // 256 Ki x 4 B
    {"bucket", 16777216},           // 4 Mi x 4 B
    {"scan sums", 16384},           // 4096 x 4 B
    {"unit offsets", 1048576},      // 256 Ki x 4 B
    {"batch state", 508464},        // (16 + 127100) x 4 B
    {"CPU write winners", 4194304}, // 4 MiB
}};

// The 32-bit word at byte `offset` of `buffer` (mapped for reading, once the GL finished its work).
uint32_t ReadWord(const GlFunctions &gl, GLuint buffer, GLintptr offset) {
    uint32_t word = 0xDEADBEEFu;
    gl.glBindBuffer(GL_COPY_READ_BUFFER, buffer);
    const void *mapped = gl.glMapBufferRange(GL_COPY_READ_BUFFER, offset, 4, GL_MAP_READ_BIT);
    if (mapped != nullptr) {
        std::memcpy(&word, mapped, 4);
        gl.glUnmapBuffer(GL_COPY_READ_BUFFER);
    }
    gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
    return word;
}

// The clears a table wrapped by ClearRecordingTable saw: the buffer on GL_COPY_WRITE_BUFFER, the range and the value.
struct Clear {
    GLuint buffer;
    GLintptr offset;
    GLsizeiptr size;
    uint32_t value;
};
std::vector<Clear> g_clears;
PFNGLCLEARBUFFERSUBDATAPROC g_realClear = nullptr;
PFNGLGETINTEGERVPROC g_realGetIntegerv = nullptr;

void BRIMIR_GL_APIENTRY RecordingClearBufferSubData(GLenum target, GLenum internalformat, GLintptr offset,
                                                    GLsizeiptr size, GLenum format, GLenum type, const void *data) {
    GLint bound = 0;
    if (target == GL_COPY_WRITE_BUFFER) {
        g_realGetIntegerv(GL_COPY_WRITE_BUFFER_BINDING, &bound);
    }
    uint32_t value = 0xDEADBEEFu;
    if (internalformat == GL_R32UI && format == GL_RED_INTEGER && type == GL_UNSIGNED_INT && data != nullptr) {
        std::memcpy(&value, data, 4);
    }
    g_clears.push_back({static_cast<GLuint>(bound), offset, size, value});
    g_realClear(target, internalformat, offset, size, format, type, data);
}

// `real` with its glClearBufferSubData recorded into g_clears (emptied here).
GlFunctions ClearRecordingTable(const GlFunctions &real) {
    g_clears.clear();
    g_realClear = real.glClearBufferSubData;
    g_realGetIntegerv = real.glGetIntegerv;
    GlFunctions recording = real;
    recording.glClearBufferSubData = RecordingClearBufferSubData;
    return recording;
}

// glUnmapBuffer calls through a table from UnmapCountingTable since the last reset.
uint32_t g_unmaps = 0;

GLboolean BRIMIR_GL_APIENTRY CountingUnmapBuffer(GLenum target) {
    ++g_unmaps;
    return brimir::test::Counted<PFNGLUNMAPBUFFERPROC, brimir::test::glUnmapBufferTag>::Call(target);
}

// CountingTable(real) with its glUnmapBuffer calls also counted in g_unmaps (reset here).
GlFunctions UnmapCountingTable(const GlFunctions &real) {
    g_unmaps = 0;
    GlFunctions counting = CountingTable(real);
    counting.glUnmapBuffer = CountingUnmapBuffer;
    return counting;
}

namespace vs = brimir::test::vdp1scene;
namespace v1 = brimir::gpu::vdp1;

// A zeroed buffer of `size` bytes (GL_DYNAMIC_COPY): an FBRAM of the VDP1 back half's own (the VDP2 back half's sprite
// framebuffer in the renderer), or a frontend's leftover buffer.
GLuint CreateZeroedBuffer(const GlFunctions &gl, GLsizeiptr size) {
    GLuint buffer = 0;
    gl.glGenBuffers(1, &buffer);
    gl.glBindBuffer(GL_COPY_WRITE_BUFFER, buffer);
    gl.glBufferData(GL_COPY_WRITE_BUFFER, size, nullptr, GL_DYNAMIC_COPY);
    const GLuint zero = 0;
    gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, 0, size, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
    gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    return buffer;
}

// The copy and indirect bindings a record call leaves unbound, named when one is not: empty when none is.
std::string BoundLeft(const GlFunctions &gl) {
    std::string left;
    const std::array<std::pair<GLenum, const char *>, 3> bindings{{
        {GL_COPY_READ_BUFFER_BINDING, "GL_COPY_READ_BUFFER"},
        {GL_COPY_WRITE_BUFFER_BINDING, "GL_COPY_WRITE_BUFFER"},
        {GL_DISPATCH_INDIRECT_BUFFER_BINDING, "GL_DISPATCH_INDIRECT_BUFFER"},
    }};
    for (const auto &[pname, name] : bindings) {
        GLint bound = -1;
        gl.glGetIntegerv(pname, &bound);
        if (bound != 0) {
            left += (left.empty() ? "" : ", ") + std::string(name);
        }
    }
    return left;
}

// What a frontend may leave behind (Review Focus 2): `junk` on the storage buffer units the passes use, on the indirect
// and copy bindings, and no program.
void LeaveFrontendState(const GlFunctions &gl, GLuint junk) {
    for (GLuint unit = 0; unit < 8; ++unit) {
        gl.glBindBufferBase(GL_SHADER_STORAGE_BUFFER, unit, junk);
    }
    gl.glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, junk);
    gl.glBindBuffer(GL_COPY_READ_BUFFER, junk);
    gl.glBindBuffer(GL_COPY_WRITE_BUFFER, junk);
    gl.glUseProgram(0);
}

// The eight slices of `context`'s readback buffer in slice order; empty when ReadbackData answers null.
std::vector<uint8_t> ReadbackBytes(const Vdp1GlBackend &vdp1, uint32_t context) {
    std::vector<uint8_t> bytes(v1::kFbramBufferSize);
    for (uint32_t slice = 0; slice < v1::kFbramSliceCount; ++slice) {
        const uint8_t *data = vdp1.ReadbackData(context, slice);
        if (data == nullptr) {
            return {};
        }
        std::memcpy(bytes.data() + size_t{slice} * v1::kFbramSliceSize, data, v1::kFbramSliceSize);
    }
    return bytes;
}

// Replays a scenario's op lists one op per Record, each in a record call of its own (round robin over the back half's
// contexts: BeginContext, a frontend's leftover state, Record, RecordReadback of all eight slices), and on the
// reference; after each op (glFinish) the readback equals the reference's FBRAM.
struct OpByOp {
    const GlFunctions &gl;
    Vdp1GlBackend &vdp1;
    GLuint junk;
    uint32_t context = 0;
    uint64_t ops = 0, batches = 0, erases = 0, fbWriteRuns = 0;

    // The first difference; empty when every op's FBRAM equals the reference's.
    std::string Run(const vs::Scenario &s) {
        // The reference's VRAM starts zeroed (only the front half's uploads fill it): so does the back half's
        const Vdp1GlBackend::TestBuffer vram = vdp1.BufferForTest(2);
        REQUIRE(std::string(vram.name) == "VDP1 VRAM");
        const GLuint zero = 0;
        gl.glBindBuffer(GL_COPY_WRITE_BUFFER, vram.buffer);
        gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, 0, vram.size, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
        gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);

        const auto initial = vs::InitialFbram(s);
        std::vector<uint8_t> expected(v1::kFbramBufferSize);
        vs::FbramToBytes(*initial, expected);
        if (!vdp1.BeginContext(context) || !vdp1.RecordFbramUpload(expected, 0xFF, context)) {
            return "the initial FBRAM upload failed";
        }
        auto fb = std::make_unique<vs::ref::Fbram>(*initial);
        vs::ref::ReferenceVDP1 reference{*fb};
        const std::vector<v1::Vdp1OpList> lists = vs::CaptureOpLists(s);
        for (size_t l = 0; l < lists.size(); ++l) {
            for (size_t i = 0; i < lists[l].ops.size(); ++i) {
                static constexpr const char *kKinds[] = {"draw", "erase", "CPU writes"};
                const std::string where = "list " + std::to_string(l) + " op " + std::to_string(i) + " (" +
                                          kKinds[static_cast<uint32_t>(lists[l].ops[i].kind)] + ")";
                const v1::Vdp1OpList op = vs::SingleOp(lists[l], i);
                context = (context + 1) % vdp1.Contexts();
                LeaveFrontendState(gl, junk);
                if (!vdp1.BeginContext(context)) {
                    return where + ": BeginContext failed";
                }
                if (!vdp1.Record(op, context)) {
                    return where + ": Record failed";
                }
                const Vdp1GlBackend::RecordStats &stats = vdp1.StatsForTest();
                if (stats.malformed != 0) {
                    return where + ": " + std::to_string(stats.malformed) + " malformed";
                }
                batches += stats.batches;
                erases += stats.erases;
                fbWriteRuns += stats.fbWriteRuns;
                if (const std::string left = BoundLeft(gl); !left.empty()) {
                    return where + ": Record left " + left + " bound";
                }
                if (!vdp1.RecordReadback(context, 0xFF)) {
                    return where + ": RecordReadback failed";
                }
                gl.glFinish();
                reference.Replay(op);
                ++ops;
                vs::FbramToBytes(*fb, expected);
                const std::vector<uint8_t> got = ReadbackBytes(vdp1, context);
                if (got.empty()) {
                    return where + ": no readback data";
                }
                if (const std::string left = BoundLeft(gl); !left.empty()) {
                    return where + ": RecordReadback or ReadbackData left " + left + " bound";
                }
                if (got != expected) {
                    auto gotFb = std::make_unique<vs::ref::Fbram>();
                    vs::FbramFromBytes(got, *gotFb);
                    return where + ": " + vs::CompareFbram(*fb, *gotFb, "reference", "GL");
                }
            }
        }
        return {};
    }
};

namespace nx = brimir::test::vdp1nx;

// The four N x buffers' bytes at scale n: unit counts, offsets, scan sums and the surface.
uint64_t NxBytes(uint32_t n) {
    return uint64_t{v1::Vdp1NxUnitCountsBufferSize(n)} + v1::Vdp1NxUnitOffsetsBufferSize(n) +
           v1::Vdp1NxScanSumsBufferSize(n) + v1::Vdp1NxFbramBufferSize(n);
}

// The N x surface's bytes (big-endian words, vdp1_hw_params.hpp) as the reference's surface; null for another size.
std::unique_ptr<nx::NxFbram> SurfaceFromBytes(std::span<const uint8_t> bytes, uint32_t n) {
    if (bytes.size() != v1::Vdp1NxFbramBufferSize(n)) {
        return nullptr;
    }
    auto surface = std::make_unique<nx::NxFbram>(n);
    for (uint32_t slice = 0; slice < v1::kFbramSliceCount; ++slice) {
        const uint8_t *g = bytes.data() + v1::Vdp1NxFbramByteAddress(slice, 0, n);
        std::vector<uint16_t> &words = surface->slices[slice];
        for (size_t k = 0; k < words.size(); ++k) {
            words[k] = static_cast<uint16_t>((g[2 * k] << 8) | g[2 * k + 1]);
        }
    }
    return surface;
}

// The back half's N x surface against `want`: the first difference, empty when equal (after glFinish).
std::string CompareNxSurface(const GlFunctions &gl, const Vdp1GlBackend &vdp1, const nx::NxFbram &want) {
    gl.glFinish();
    const std::vector<uint8_t> bytes = vdp1.ReadNxSurfaceForTest();
    const auto got = SurfaceFromBytes(bytes, want.scale);
    if (!got) {
        return "the N x surface read back has " + std::to_string(bytes.size()) + " bytes";
    }
    return nx::CompareNx(want, *got);
}

// The N x blocks of `surface`'s slices in `sliceMask` whose words are not all equal (detail below the native
// resolution).
uint64_t DetailBlocks(const nx::NxFbram &surface, uint32_t sliceMask = 0xFF) {
    uint64_t blocks = 0;
    const uint32_t sub = surface.Sub();
    for (uint32_t slice = 0; slice < v1::kFbramSliceCount; ++slice) {
        if (((sliceMask >> slice) & 1u) == 0) {
            continue;
        }
        const std::vector<uint16_t> &words = surface.slices[slice];
        for (size_t w = 0; w < words.size(); w += sub) {
            blocks += std::any_of(words.begin() + static_cast<std::ptrdiff_t>(w) + 1,
                                  words.begin() + static_cast<std::ptrdiff_t>(w + sub),
                                  [&](uint16_t word) { return word != words[w]; })
                          ? 1
                          : 0;
        }
    }
    return blocks;
}

uint64_t PathTotal(const v1::Vdp1NxPathTotals &t) {
    // overwriteOddBytes and hybridPixel8 are of the overwrite and hybrid ones
    return t.overwrite + t.hybrid + t.ordered;
}

// Op lists the front half made (vdp1_scenario.hpp) and the FBRAM they start from: the N x inputs. (HandSpanLists'
// hand-made commands have no vertices, so at N x their rect commands' spans are not their rows: malformed.)
struct NxInput {
    std::string name;
    uint64_t seed = 0; // a random table's (0: a hand-made scene)
    std::vector<v1::Vdp1OpList> lists;
    std::unique_ptr<vs::ref::Fbram> initial;
};

NxInput CaptureNxInput(std::string name, const vs::Scenario &s, uint64_t seed = 0) {
    return {std::move(name), seed, vs::CaptureOpLists(s), vs::InitialFbram(s)};
}

// The pass suite's hand-made scenes (every third apex stack and every seventh erase scene: strides across their
// variants' nested loops; the CPU writes) and random tables `seeds`.
std::vector<NxInput> NxInputs(std::initializer_list<uint64_t> seeds) {
    std::vector<NxInput> inputs;
    const std::vector<vs::HandScene> apex = vs::HandScenes(vs::HandSceneGroup::ApexStacks);
    for (size_t i = 0; i < apex.size(); i += 3) {
        inputs.push_back(CaptureNxInput(apex[i].name, apex[i].scenario));
    }
    const std::vector<vs::HandScene> erases = vs::HandScenes(vs::HandSceneGroup::Erases);
    for (size_t i = 0; i < erases.size(); i += 7) {
        inputs.push_back(CaptureNxInput(erases[i].name, erases[i].scenario));
    }
    for (const vs::HandScene &h : vs::HandScenes(vs::HandSceneGroup::CpuWrites)) {
        inputs.push_back(CaptureNxInput(h.name, h.scenario));
    }
    vs::Coverage coverage;
    for (const uint64_t seed : seeds) {
        inputs.push_back(CaptureNxInput("random " + std::to_string(seed), vs::RandomScenario(seed, coverage), seed));
    }
    return inputs;
}

// Random FBRAM bytes (kFbramBufferSize).
std::vector<uint8_t> RandomFbram(uint32_t seed) {
    std::mt19937 rng{seed};
    std::vector<uint8_t> bytes(v1::kFbramBufferSize);
    for (uint8_t &byte : bytes) {
        byte = static_cast<uint8_t>(rng());
    }
    return bytes;
}

} // namespace

TEST_CASE("GL VDP1 back half: creation makes the programs and zeroed buffers", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    // Not in the loader's list (the back halves never ask)
    const auto isBuffer = reinterpret_cast<PFNGLISBUFFERPROC>(context->ProcAddress()("glIsBuffer"));
    const auto bufferSize =
        reinterpret_cast<PFNGLGETBUFFERPARAMETERI64VPROC>(context->ProcAddress()("glGetBufferParameteri64v"));
    REQUIRE(isBuffer != nullptr);
    REQUIRE(bufferSize != nullptr);
    {
        Log log;
        Vdp2GlBackend vdp2(gl, log.Sink());
        REQUIRE(vdp2.Ok());
        REQUIRE(vdp2.SpriteFBBuffer() != 0);
        const GlFunctions recording = ClearRecordingTable(gl);
        Vdp1GlBackend vdp1(recording, 3, vdp2.SpriteFBBuffer(), log.Sink());
        INFO(vdp1.Error());
        REQUIRE(vdp1.Ok());
        CHECK_FALSE(vdp1.OutOfMemory());
        CHECK(vdp1.Contexts() == 3);
        CHECK(vdp1.Fbram() == vdp2.SpriteFBBuffer());
        CHECK(vdp1.CompileSeconds() > 0.0);

        std::vector<GLuint> names;
        for (uint32_t b = 0; b < Vdp1GlBackend::kBufferCount; ++b) {
            const Vdp1GlBackend::TestBuffer buffer = vdp1.BufferForTest(b);
            const ExpectedBuffer &expected = kExpectedBuffers[b];
            INFO(expected.name);
            CHECK(std::string(buffer.name) == expected.name);
            REQUIRE(buffer.buffer != 0);
            CHECK(isBuffer(buffer.buffer));
            CHECK(buffer.buffer != vdp2.SpriteFBBuffer()); // FBRAM is not owned
            names.push_back(buffer.buffer);
            CHECK(buffer.size == expected.size);
            GLint64 size = 0;
            gl.glBindBuffer(GL_COPY_READ_BUFFER, buffer.buffer);
            bufferSize(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &size);
            gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
            CHECK(size == expected.size);
            // Zeroed whole at creation (a fresh buffer's contents are undefined; a driver may hand out zeros anyway)
            const auto cleared = std::count_if(g_clears.begin(), g_clears.end(), [&](const auto &clear) {
                return clear.buffer == buffer.buffer && clear.offset == 0 && clear.size == expected.size &&
                       clear.value == 0;
            });
            CHECK(cleared == 1);
            CHECK(ReadWord(gl, buffer.buffer, 0) == 0);
            CHECK(ReadWord(gl, buffer.buffer, static_cast<GLintptr>(expected.size) - 4) == 0);
        }
        std::sort(names.begin(), names.end());
        CHECK(std::unique(names.begin(), names.end()) == names.end());
        CHECK(g_clears.size() == Vdp1GlBackend::kBufferCount);
        log.Show();
        CHECK(log.lines.empty());
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 5: a driver below the 32 MiB block size the fragment buffer needs (GL 4.3 guarantees 16 MiB) is refused
// with the sentence the renderer logs; the real context (AMD, llvmpipe) has it.
TEST_CASE("GL VDP1 back half: a context below the 32 MiB block size is refused", "[gl]") {
    auto context = OpenGlContext();
    {
        const GlFunctions &gl = context->Gl();
        GLint64 real = 0;
        gl.glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &real);
        CAPTURE(real);
        CHECK(Vdp1GlBackend::CheckLimits(gl).empty());

        const GlFunctions faulting = FaultingTable(gl);
        g_faults.storageBlockSize = 16777216;
        CHECK(Vdp1GlBackend::CheckLimits(faulting) ==
              "VDP1 on the GPU needs GL_MAX_SHADER_STORAGE_BLOCK_SIZE of 33554432 bytes; this context has 16777216: "
              "VDP1 stays in software");
        g_faults.storageBlockSize = Vdp1GlBackend::kRequiredStorageBlockSize - 1;
        CHECK(Vdp1GlBackend::CheckLimits(faulting).find("this context has 33554431:") != std::string::npos);
        g_faults.storageBlockSize = Vdp1GlBackend::kRequiredStorageBlockSize;
        CHECK(Vdp1GlBackend::CheckLimits(faulting).empty());
        g_faults.storageBlockSize = 0;
    }
    CloseAndCheckGlErrors(context);
}

// The creation checks GL_OUT_OF_MEMORY after its own allocations only: a flag the caller left set is taken first
// (logged) and fails nothing.
TEST_CASE("GL VDP1 back half: an error flag the caller left set does not fail the creation", "[gl]") {
    auto context = OpenGlContext();
    {
        Log log;
        Vdp2GlBackend vdp2(context->Gl(), log.Sink());
        REQUIRE(vdp2.Ok());
        const GlFunctions faulting = FaultingTable(context->Gl());
        g_faults.error = GL_OUT_OF_MEMORY;
        Vdp1GlBackend vdp1(faulting, 1, vdp2.SpriteFBBuffer(), log.Sink());
        INFO(vdp1.Error());
        CHECK(vdp1.Ok());
        CHECK_FALSE(vdp1.OutOfMemory());
        CHECK(log.LinesWith("left set") == 1);
        CHECK(log.LinesWith("0x0505") == 1);
        log.Show();
    }
    CloseAndCheckGlErrors(context);
}

// The buffers' allocation raises GL_OUT_OF_MEMORY (the renderer then keeps VDP1 in software): the creation fails with
// it, none of the buffers and programs it created is left in the context, and destroying it makes no GL call.
TEST_CASE("GL VDP1 back half: running out of memory at creation leaves nothing behind", "[gl]") {
    auto context = OpenGlContext();
    // Not in the loader's list (the back halves never ask)
    const auto isBuffer = reinterpret_cast<PFNGLISBUFFERPROC>(context->ProcAddress()("glIsBuffer"));
    const auto isProgram = reinterpret_cast<PFNGLISPROGRAMPROC>(context->ProcAddress()("glIsProgram"));
    REQUIRE(isBuffer != nullptr);
    REQUIRE(isProgram != nullptr);
    {
        Log log;
        Vdp2GlBackend vdp2(context->Gl(), log.Sink());
        REQUIRE(vdp2.Ok());
        const GlFunctions faulting = FaultingTable(context->Gl());
        g_faults.dynamicCopyOutOfMemory = true;
        auto vdp1 = std::make_unique<Vdp1GlBackend>(faulting, 3, vdp2.SpriteFBBuffer(), log.Sink());
        g_faults.dynamicCopyOutOfMemory = false;
        CAPTURE(vdp1->Error());
        CHECK_FALSE(vdp1->Ok());
        CHECK(vdp1->OutOfMemory());
        CHECK(vdp1->Error().find("GL_OUT_OF_MEMORY") != std::string::npos);
        CHECK(log.LinesWith("OpenGL VDP1 back half: ") == 1);

        // The failure came after every allocation: everything was created, and is gone.
        CHECK(g_faults.buffers.size() == Vdp1GlBackend::kBufferCount);
        CHECK(g_faults.programs.size() == 11);
        for (const GLuint buffer : g_faults.buffers) {
            CHECK_FALSE(isBuffer(buffer));
        }
        for (const GLuint program : g_faults.programs) {
            CHECK_FALSE(isProgram(program));
        }
        CHECK(isBuffer(vdp2.SpriteFBBuffer())); // not the VDP1 back half's to delete

        g_glCalls = 0;
        vdp1.reset();
        CHECK(g_glCalls == 0);
        log.Show();
    }
    CloseAndCheckGlErrors(context);
}

// A back half deletes its objects only on the context it was created on: with no context current (a destructor after
// a context loss, outside retro_run) or another one (a re-attach on a new context without abandoning first) it forgets
// them, logged once.
TEST_CASE("GL VDP1 back half: destroyed with no context or another context current, it makes no GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions counting = CountingTable(context->Gl());
    {
        Log log;
        auto vdp2 = std::make_unique<Vdp2GlBackend>(context->Gl(), log.Sink());
        REQUIRE(vdp2->Ok());
        g_glCalls = 0;
        auto vdp1 = std::make_unique<Vdp1GlBackend>(counting, 3, vdp2->SpriteFBBuffer(), log.Sink());
        INFO(vdp1->Error());
        REQUIRE(vdp1->Ok());
        REQUIRE(g_glCalls > 0); // the back half calls GL through the table it was given

        SECTION("no context") {
            context->ReleaseCurrent();
            REQUIRE_FALSE(GlContextCurrent());
            g_glCalls = 0;
            vdp1.reset();
            CHECK(g_glCalls == 0);
            CHECK(log.LinesWith("OpenGL VDP1 back half destroyed without a current GL context") == 1);
            CHECK(log.LinesWith("destroyed") == 1);
        }
        SECTION("another context") {
            // Current from its creation on
            std::string reason;
            auto other = HeadlessGlContext::Create(reason);
            INFO(reason);
            REQUIRE(other != nullptr);
            REQUIRE(GlContextCurrent());
            g_glCalls = 0;
            vdp1.reset();
            CHECK(g_glCalls == 0);
            CHECK(log.LinesWith("OpenGL VDP1 back half destroyed while another GL context is current") == 1);
            CHECK(log.LinesWith("destroyed") == 1);
            other.reset();
        }
        log.Show();
        // The objects were left to the first context, which frees them at its destruction.
        REQUIRE(context->MakeCurrent());
        vdp2.reset();
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL VDP1 back half: abandoned, it makes no GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions counting = CountingTable(context->Gl());
    {
        Log log;
        Vdp2GlBackend vdp2(context->Gl(), log.Sink());
        REQUIRE(vdp2.Ok());
        auto vdp1 = std::make_unique<Vdp1GlBackend>(counting, 3, vdp2.SpriteFBBuffer(), log.Sink());
        INFO(vdp1->Error());
        REQUIRE(vdp1->Ok());

        g_glCalls = 0;
        vdp1->Abandon();
        CHECK(g_glCalls == 0);
        CHECK_FALSE(vdp1->Ok());
        vdp1.reset();
        CHECK(g_glCalls == 0);
        CHECK(log.LinesWith("destroyed") == 0); // nothing was left to forget
        log.Show();
    }
    CloseAndCheckGlErrors(context);
}

// Decision 22 of stage 3: created where the probe finds no handle (the handle seam), both back halves identify their
// context by the creating thread. Destroyed on another thread they make no GL call and forget their objects (logged
// once each); destroyed on the creating thread they delete them.
TEST_CASE("GL back halves: with a thread-only identity, destroyed on another thread, they make no GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions counting = CountingTable(context->Gl());
    {
        Log log;
        const NullGlContextHandle nullHandle;
        auto vdp2 = std::make_unique<Vdp2GlBackend>(counting, log.Sink());
        INFO(vdp2->Error());
        REQUIRE(vdp2->Ok());
        auto vdp1 = std::make_unique<Vdp1GlBackend>(counting, 3, vdp2->SpriteFBBuffer(), log.Sink());
        INFO(vdp1->Error());
        REQUIRE(vdp1->Ok());

        SECTION("on another thread") {
            g_glCalls = 0;
            std::thread([&] {
                vdp1.reset();
                vdp2.reset();
            }).join();
            CHECK(g_glCalls == 0);
            CHECK(log.LinesWith("OpenGL VDP1 back half destroyed without a current GL context") == 1);
            CHECK(log.LinesWith("OpenGL VDP2 back half destroyed without a current GL context") == 1);
            CHECK(log.LinesWith("destroyed") == 2);
        }
        SECTION("on the creating thread") {
            g_glCalls = 0;
            vdp1.reset();
            vdp2.reset();
            CHECK(g_glCalls > 0);
            CHECK(log.LinesWith("destroyed") == 0);
        }
        log.Show();
    }
    // The objects left on the other thread are freed with the context.
    CloseAndCheckGlErrors(context);
}

// Research §2.5's order trap: in GPU VDP1 mode the first record replays the FBRAM upload before the VDP2 frame, so the
// VDP2 back half's pending zero fill of a new back half must not run on an external sprite framebuffer. Words written
// into it before the first Record are kept when it is external; they are zeroed when it is not, and when it is made
// external and then not external again (the sprite framebuffer is the VDP2 back half's once more).
TEST_CASE("GL VDP2 back half: an external sprite framebuffer is not zeroed by the first record", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        constexpr uint32_t kWords = brimir::gpu::vdp2::kSpriteFBBufferSize / 4;
        std::vector<uint32_t> pattern(kWords);
        for (uint32_t i = 0; i < kWords; ++i) {
            pattern[i] = (i * 2654435761u) | 1u; // no zero word
        }
        auto frame = std::make_unique<brimir::gpu::vdp2::Vdp2FrameRecord>(); // no batch, no sprite slice
        frame->spriteSliceOffset.fill(UINT32_MAX);
        frame->hres = 320;
        frame->vres = 224;
        frame->fieldLines = 224;

        Log log;
        Vdp2GlBackend vdp2(gl, log.Sink());
        REQUIRE(vdp2.Ok());
        REQUIRE(vdp2.SpriteFBBuffer() != 0);
        bool kept = false;
        SECTION("external") {
            vdp2.SetSpriteFBExternal(true);
            kept = true;
        }
        SECTION("not external") {}
        SECTION("external, then not external again") {
            vdp2.SetSpriteFBExternal(true);
            vdp2.SetSpriteFBExternal(false);
        }
        gl.glBindBuffer(GL_COPY_WRITE_BUFFER, vdp2.SpriteFBBuffer());
        gl.glBufferSubData(GL_COPY_WRITE_BUFFER, 0, brimir::gpu::vdp2::kSpriteFBBufferSize, pattern.data());
        gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        REQUIRE(vdp2.Record(*frame));

        const std::vector<uint32_t> words = ReadGlComposite(gl, vdp2.SpriteFBBuffer(), kWords);
        REQUIRE(words.size() == kWords);
        size_t equal = 0, zero = 0;
        for (uint32_t i = 0; i < kWords; ++i) {
            equal += words[i] == pattern[i] ? 1 : 0;
            zero += words[i] == 0 ? 1 : 0;
        }
        CAPTURE(kept, equal, zero);
        if (kept) {
            CHECK(equal == kWords);
        } else {
            CHECK(zero == kWords);
        }
        log.Show();
    }
    CloseAndCheckGlErrors(context);
}

// The record side against the CPU reference: the front half's op lists of the pass suite's hand-made scenes (apex
// stacks, erases, CPU writes) and of 10 random tables, one op per Record (so every op goes through the arena, the
// copies, the passes and their barriers on its own), each after a frontend's leftover state (Review Focus 2), each read
// back through its context's readback buffer and equal to the reference's FBRAM.
TEST_CASE("GL VDP1 back half: the hand-made and random op lists equal the reference op by op", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    INFO("GL_RENDERER " << reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
    {
        Log log;
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        const GLuint junk = CreateZeroedBuffer(gl, 256);
        {
            Vdp1GlBackend vdp1(gl, 3, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            OpByOp run{gl, vdp1, junk};
            const auto start = std::chrono::steady_clock::now();
            uint32_t scenes = 0;
            for (const vs::HandSceneGroup group :
                 {vs::HandSceneGroup::ApexStacks, vs::HandSceneGroup::Erases, vs::HandSceneGroup::CpuWrites}) {
                for (const vs::HandScene &h : vs::HandScenes(group)) {
                    CAPTURE(h.name);
                    CHECK(run.Run(h.scenario) == "");
                    ++scenes;
                }
            }
            vs::Coverage coverage;
            for (uint64_t seed = 1; seed <= 10; ++seed) {
                CAPTURE(seed);
                CHECK(run.Run(vs::RandomScenario(seed, coverage)) == "");
                ++scenes;
            }
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            UNSCOPED_INFO(scenes << " scenes, " << run.ops << " ops (" << run.batches << " batches, " << run.erases
                                 << " erases, " << run.fbWriteRuns << " CPU write runs) in " << seconds << " s");
            CHECK(run.batches > 0);
            CHECK(run.erases > 0);
            CHECK(run.fbWriteRuns > 0);
            CHECK(vdp1.MalformedTotal() == 0);

            // The record calls that have nothing to do leave the bindings unbound too
            LeaveFrontendState(gl, junk);
            CHECK(vdp1.Record(v1::Vdp1OpList{}, 0));
            CHECK(BoundLeft(gl) == "");
            LeaveFrontendState(gl, junk);
            const std::vector<uint8_t> slices(v1::kFbramBufferSize, 0);
            CHECK(vdp1.RecordFbramUpload(slices, 0, 0));
            CHECK(BoundLeft(gl) == "");
            LeaveFrontendState(gl, junk);
            CHECK(vdp1.RecordReadback(0, 0));
            CHECK(BoundLeft(gl) == "");
        }
        gl.glDeleteBuffers(1, &junk);
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
        CHECK(log.lines.empty());
    }
    CloseAndCheckGlErrors(context);
}

// Decision 3: one readback buffer per context, mapped by ReadbackData and unmapped by BeginContext (and by
// RecordReadback itself) before the next copy into it, which would be GL_INVALID_OPERATION on a mapped buffer (research
// §3.4). Rounds of new FBRAM content on one context, the last two without BeginContext, one with a partial mask.
TEST_CASE("GL VDP1 back half: a context's readback buffer is reused with new data", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Log log;
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        {
            Vdp1GlBackend vdp1(gl, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            CHECK(vdp1.ReadbackData(0, 0) == nullptr); // before the context's first readback

            std::mt19937 rng{2026};
            std::vector<uint8_t> current(v1::kFbramBufferSize, 0); // what FBRAM holds
            for (uint32_t round = 0; round < 6; ++round) {
                CAPTURE(round);
                const bool beginContext = round < 4;
                const uint32_t mask = round == 3 ? 0xA5u : 0xFFu;
                CAPTURE(beginContext, mask);
                std::vector<uint32_t> words(v1::kFbramBufferSize / 4);
                for (uint32_t &word : words) {
                    word = rng();
                }
                const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t *>(words.data()),
                                                     v1::kFbramBufferSize);
                if (beginContext) {
                    REQUIRE(vdp1.BeginContext(0));
                }
                REQUIRE(vdp1.RecordFbramUpload(bytes, mask, 0));
                CHECK(BoundLeft(gl) == "");
                REQUIRE(vdp1.RecordReadback(0, mask));
                CHECK(BoundLeft(gl) == "");
                gl.glFinish();
                for (uint32_t slice = 0; slice < v1::kFbramSliceCount; ++slice) {
                    if ((mask >> slice) & 1u) {
                        const size_t offset = size_t{slice} * v1::kFbramSliceSize;
                        std::memcpy(current.data() + offset, bytes.data() + offset, v1::kFbramSliceSize);
                    }
                }
                // The slices outside the mask hold the last round's readback: FBRAM's content there too
                CHECK(ReadbackBytes(vdp1, 0) == current);
                CHECK(BoundLeft(gl) == "");
                // Mapped once per readback: the same pointer again
                CHECK(vdp1.ReadbackData(0, 1) == vdp1.ReadbackData(0, 0) + v1::kFbramSliceSize);
            }
            CHECK(vdp1.StatsForTest().uploads == 3); // rounds 3-5, since the last BeginContext
            CHECK(vdp1.ReadbackData(0, v1::kFbramSliceCount) == nullptr);
            CHECK(vdp1.ReadbackData(1, 0) == nullptr);
            CHECK_FALSE(vdp1.BeginContext(1));
            CHECK_FALSE(vdp1.RecordReadback(1, 0xFF));
            CHECK(vdp1.RecordReadback(0, 0)); // nothing to copy
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
        CHECK(log.lines.empty());
    }
    CloseAndCheckGlErrors(context);
}

// The Vulkan case's list (gpu/vdp1 test_gpu_vdp1_scenes.cpp): a batch whose commands are not in the list, a batch index
// out of range, an erase and a CPU write run that do not exist; then a batch with a VRAM copy outside the arena (the
// batch runs without it). Each skipped, counted in the stats and the total, the first logged.
TEST_CASE("GL VDP1 back half: malformed ops are skipped, counted and logged once", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Log log;
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        {
            Vdp1GlBackend vdp1(gl, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            v1::Vdp1OpList ops;
            ops.batches.resize(1);
            ops.batches[0].cmdCount = 1; // no commands in the list
            ops.ops = {{v1::Vdp1OpKind::Draw, 0},
                       {v1::Vdp1OpKind::Draw, 7},
                       {v1::Vdp1OpKind::Erase, 0},
                       {v1::Vdp1OpKind::FbWrites, 0}};
            for (int round = 0; round < 2; ++round) {
                REQUIRE(vdp1.BeginContext(0));
                CHECK(vdp1.Record(ops, 0));
                CHECK(vdp1.StatsForTest().malformed == 4);
                CHECK(vdp1.StatsForTest().batches == 0);
            }
            CHECK(vdp1.MalformedTotal() == 8);
            REQUIRE(log.lines.size() == 1);
            CHECK(log.lines[0] ==
                  "VDP1: skipped a malformed op (draw batch 0: data out of range); later ones are only counted");

            v1::Vdp1OpList copy;
            copy.batches.resize(1);
            copy.batches[0].copyCount = 1;
            copy.vramCopies = {{0, 0, 256}}; // the arena is empty
            copy.ops = {{v1::Vdp1OpKind::Draw, 0}};
            REQUIRE(vdp1.BeginContext(0));
            CHECK(vdp1.Record(copy, 0));
            CHECK(vdp1.StatsForTest().malformed == 1);
            CHECK(vdp1.StatsForTest().batches == 1);
            CHECK(vdp1.MalformedTotal() == 9);
            CHECK(log.lines.size() == 1);
            CHECK(BoundLeft(gl) == "");
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
    }
    CloseAndCheckGlErrors(context);
}

// GL_OUT_OF_MEMORY after the upload arena's glBufferData (the faulting table): Record and RecordFbramUpload answer
// false and issue nothing (FBRAM untouched), logged once until a later Record succeeds; the arena is specified again by
// the next call, and a later failure to grow is logged again.
TEST_CASE("GL VDP1 back half: an arena that cannot grow records nothing", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Log log;
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        {
            const GlFunctions faulting = FaultingTable(gl);
            Vdp1GlBackend vdp1(faulting, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            const v1::Vdp1OpList draws = vs::HandSpanLists();
            v1::Vdp1OpList small;
            small.fbWrites.push_back({v1::Vdp1MakeFbWriteAddress(0, 0, false), 0x1234, 0xFFFF, 0});
            small.fbWriteRuns.push_back({0, 1});
            small.ops.push_back({v1::Vdp1OpKind::FbWrites, 0});
            const std::vector<uint8_t> slices(v1::kFbramBufferSize, 0x5A);
            const auto fbramZero = [&] {
                gl.glFinish();
                const std::vector<uint32_t> words = ReadGlComposite(gl, fbram, v1::kFbramBufferSize / 4);
                return words.size() == v1::kFbramBufferSize / 4 &&
                       std::all_of(words.begin(), words.end(), [](uint32_t word) { return word == 0; });
            };

            REQUIRE(vdp1.BeginContext(0));
            g_faults.arenaOutOfMemory = true;
            for (int attempt = 0; attempt < 2; ++attempt) {
                CAPTURE(attempt);
                CHECK_FALSE(vdp1.Record(draws, 0));
                CHECK(vdp1.StatsForTest().batches == 0);
                CHECK_FALSE(vdp1.RecordFbramUpload(slices, 0xFF, 0));
                CHECK(vdp1.StatsForTest().uploads == 0);
                CHECK(vdp1.StatsForTest().uploadBytes == 0);
                CHECK(BoundLeft(gl) == "");
            }
            g_faults.arenaOutOfMemory = false;
            CHECK(fbramZero());
            CHECK(log.LinesWith("upload arena") == 1);
            CHECK(log.LinesWith("GL_OUT_OF_MEMORY") == 1);

            // A later Record succeeds: the arena is specified again
            CHECK(vdp1.Record(small, 0));
            CHECK(vdp1.StatsForTest().fbWriteRuns == 1);
            CHECK(log.LinesWith("upload arena") == 1);

            // ... so a later failure to grow is logged again (and leaves a frontend's bindings unbound)
            const GLuint junk = CreateZeroedBuffer(gl, 256);
            LeaveFrontendState(gl, junk);
            g_faults.arenaOutOfMemory = true;
            CHECK_FALSE(vdp1.Record(draws, 0));
            g_faults.arenaOutOfMemory = false;
            CHECK(BoundLeft(gl) == "");
            gl.glDeleteBuffers(1, &junk);
            CHECK(vdp1.StatsForTest().batches == 0);
            CHECK(log.LinesWith("upload arena") == 2);

            CHECK(vdp1.Record(draws, 0));
            CHECK(vdp1.StatsForTest().batches == 2);
            CHECK(vdp1.RecordFbramUpload(slices, 0xFF, 0));
            CHECK(vdp1.StatsForTest().uploads == 1);
            CHECK(log.LinesWith("upload arena") == 2);
            CHECK(BoundLeft(gl) == "");
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
    }
    CloseAndCheckGlErrors(context);
}

// The pass suite's CPU write case (vdp1_pass_checks.hpp, OverlappingFbWriteRuns: the same records and FBRAM) through
// the back half: each list in one Record over its initial FBRAM, read back and equal to the reference. Records collide
// inside a run, across 64-record chunks and across the two runs, so the winners fb_write_mark sets must be cleared by
// fb_write_clear before the next run.
TEST_CASE("GL VDP1 back half: CPU framebuffer write runs of overlapping records equal the reference", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    INFO("GL_RENDERER " << reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
    {
        Log log;
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        {
            Vdp1GlBackend vdp1(gl, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            vs::TestRng rng{vs::kOverlappingFbWriteSeed};
            for (const uint32_t count : vs::kOverlappingFbWriteCounts) {
                CAPTURE(count);
                const vs::FbWriteRunCase c = vs::OverlappingFbWriteRuns(rng, count);
                std::vector<uint8_t> bytes(v1::kFbramBufferSize);
                vs::FbramToBytes(*c.initial, bytes);
                REQUIRE(vdp1.BeginContext(0));
                REQUIRE(vdp1.RecordFbramUpload(bytes, 0xFF, 0));
                REQUIRE(vdp1.Record(c.ops, 0));
                CHECK(vdp1.StatsForTest().fbWriteRuns == c.ops.fbWriteRuns.size());
                CHECK(vdp1.StatsForTest().malformed == 0);
                REQUIRE(vdp1.RecordReadback(0, 0xFF));
                gl.glFinish();

                auto expected = std::make_unique<vs::ref::Fbram>(*c.initial);
                vs::ref::ReferenceVDP1 reference{*expected};
                for (size_t i = 0; i < c.ops.ops.size(); ++i) {
                    reference.Replay(vs::SingleOp(c.ops, i));
                }
                const std::vector<uint8_t> got = ReadbackBytes(vdp1, 0);
                REQUIRE(got.size() == v1::kFbramBufferSize);
                auto gotFb = std::make_unique<vs::ref::Fbram>();
                vs::FbramFromBytes(got, *gotFb);
                CHECK(vs::CompareFbram(*expected, *gotFb, "reference", "GL") == "");
            }
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
        CHECK(log.lines.empty());
    }
    CloseAndCheckGlErrors(context);
}

// BeginContext's own unmap (decision 3), apart from RecordReadback's: after ReadbackData mapped the context's buffer,
// BeginContext unmaps it (one glUnmapBuffer); with nothing mapped it makes no GL call; the next ReadbackData maps the
// same data again; the destructor unmaps a mapped buffer before deleting it.
TEST_CASE("GL VDP1 back half: BeginContext unmaps the context's readback buffer", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Log log;
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        {
            const GlFunctions counting = UnmapCountingTable(gl);
            auto vdp1 = std::make_unique<Vdp1GlBackend>(counting, 2, fbram, log.Sink());
            INFO(vdp1->Error());
            REQUIRE(vdp1->Ok());
            std::vector<uint8_t> bytes(v1::kFbramBufferSize);
            for (size_t i = 0; i < bytes.size(); ++i) {
                bytes[i] = static_cast<uint8_t>(i * 7 + (i >> 18));
            }
            REQUIRE(vdp1->BeginContext(1));
            REQUIRE(vdp1->RecordFbramUpload(bytes, 0xFF, 1));
            REQUIRE(vdp1->RecordReadback(1, 0xFF));
            gl.glFinish();
            CHECK(ReadbackBytes(*vdp1, 1) == bytes); // mapped
            CHECK(g_unmaps == 0);

            REQUIRE(vdp1->BeginContext(1));
            CHECK(g_unmaps == 1);
            // Another context's, and the same context with nothing mapped: no GL call
            g_glCalls = 0;
            REQUIRE(vdp1->BeginContext(0));
            REQUIRE(vdp1->BeginContext(1));
            CHECK(g_glCalls == 0);
            CHECK(g_unmaps == 1);

            // The buffer keeps the readback: mapped again
            CHECK(ReadbackBytes(*vdp1, 1) == bytes);
            REQUIRE(vdp1->BeginContext(1));
            CHECK(g_unmaps == 2);

            // Destroyed while mapped: unmapped first
            CHECK(ReadbackBytes(*vdp1, 1) == bytes);
            vdp1.reset();
            CHECK(g_unmaps == 3);
            CHECK(BoundLeft(gl) == "");
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
        CHECK(log.lines.empty());
    }
    CloseAndCheckGlErrors(context);
}

// With every object the record side adds (the upload arena, a readback buffer mapped by ReadbackData): abandoned, or
// destroyed with no context or another context current, the back half makes no GL call (a lost context's mapping is
// never unmapped); abandoned, its record calls answer false and ReadbackData null, also without a GL call.
TEST_CASE("GL VDP1 back half: with a mapped readback and an arena, abandon and a foreign destruction make no GL call",
          "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    const GlFunctions counting = CountingTable(gl);
    {
        Log log;
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        auto vdp1 = std::make_unique<Vdp1GlBackend>(counting, 2, fbram, log.Sink());
        INFO(vdp1->Error());
        REQUIRE(vdp1->Ok());
        const std::vector<uint8_t> bytes(v1::kFbramBufferSize, 0x3C);
        REQUIRE(vdp1->BeginContext(0));
        REQUIRE(vdp1->RecordFbramUpload(bytes, 0xFF, 0)); // creates the arena
        REQUIRE(vdp1->RecordReadback(0, 0xFF));
        gl.glFinish();
        REQUIRE(vdp1->ReadbackData(0, 0) != nullptr); // mapped
        CHECK(vdp1->ReadbackData(0, 0)[0] == 0x3C);

        SECTION("abandoned") {
            g_glCalls = 0;
            vdp1->Abandon();
            CHECK_FALSE(vdp1->Ok());
            CHECK_FALSE(vdp1->BeginContext(0));
            CHECK_FALSE(vdp1->Record(vs::HandSpanLists(), 0));
            CHECK_FALSE(vdp1->RecordFbramUpload(bytes, 0xFF, 0));
            CHECK_FALSE(vdp1->RecordReadback(0, 0xFF));
            CHECK(vdp1->ReadbackData(0, 0) == nullptr);
            vdp1.reset();
            CHECK(g_glCalls == 0);
            CHECK(log.LinesWith("destroyed") == 0);
        }
        SECTION("no context") {
            context->ReleaseCurrent();
            REQUIRE_FALSE(GlContextCurrent());
            g_glCalls = 0;
            vdp1.reset();
            CHECK(g_glCalls == 0);
            CHECK(log.LinesWith("OpenGL VDP1 back half destroyed without a current GL context") == 1);
            REQUIRE(context->MakeCurrent());
        }
        SECTION("another context") {
            std::string reason;
            auto other = HeadlessGlContext::Create(reason); // current from its creation on
            INFO(reason);
            REQUIRE(other != nullptr);
            g_glCalls = 0;
            vdp1.reset();
            CHECK(g_glCalls == 0);
            CHECK(log.LinesWith("OpenGL VDP1 back half destroyed while another GL context is current") == 1);
            other.reset();
            REQUIRE(context->MakeCurrent());
        }
        CHECK(log.LinesWith("destroyed") <= 1);
        log.Show();
        // The forgotten objects (the readback buffer still mapped) are freed with the context.
        gl.glDeleteBuffers(1, &fbram);
    }
    CloseAndCheckGlErrors(context);
}

// Decisions 3 and 4 of plan 4b: the 12 N x programs compile once, at the first N above 1 (logged once), and the four
// N x buffers follow the scale: the counts, offsets and scan sums zeroed whole at the allocation, the surface's rebuild
// pending; a new scale frees the old buffers first; 0 frees them; N above kMaxNxScale is refused.
TEST_CASE("GL VDP1 back half: the N x programs compile once, at the first N above 1, and the N x buffers follow "
          "SetNxScale",
          "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    // Not in the loader's list (the back halves never ask)
    const auto isBuffer = reinterpret_cast<PFNGLISBUFFERPROC>(context->ProcAddress()("glIsBuffer"));
    const auto bufferSize =
        reinterpret_cast<PFNGLGETBUFFERPARAMETERI64VPROC>(context->ProcAddress()("glGetBufferParameteri64v"));
    REQUIRE(isBuffer != nullptr);
    REQUIRE(bufferSize != nullptr);
    {
        Log log, info;
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        {
            const GlFunctions recording = ClearRecordingTable(FaultingTable(gl));
            Vdp1GlBackend vdp1(recording, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            vdp1.SetInfoLog(info.Sink());
            CHECK(g_faults.programs.size() == 11);
            const double nativeSeconds = vdp1.CompileSeconds();
            CHECK(vdp1.NxScale() == 0);
            CHECK(vdp1.NxMemoryBytes() == 0);
            CHECK(vdp1.NxSurfaceBuffer() == 0);
            CHECK(vdp1.NxCompileSeconds() == 0.0);
            CHECK_FALSE(vdp1.HasPendingWork());

            CHECK(vdp1.SetNxScale(1));
            CHECK(vdp1.NxScale() == 0);
            CHECK(vdp1.NxMemoryBytes() == 0);
            CHECK(g_faults.programs.size() == 11);
            CHECK(info.lines.empty());

            g_clears.clear();
            const size_t mark2 = g_faults.buffers.size();
            CHECK(vdp1.SetNxScale(2));
            CHECK(vdp1.NxScale() == 2);
            CHECK(g_faults.programs.size() == 23);
            CHECK(vdp1.NxMemoryBytes() == NxBytes(2));
            CHECK(vdp1.HasPendingWork());
            CHECK(info.LinesWith("VDP1 upscaling programs compiled in") == 1);
            CHECK(info.LinesWith("OpenGL VDP1: the 12 VDP1 upscaling programs compiled in ") == 1);
            CHECK(vdp1.NxCompileSeconds() > 0.0);
            CHECK(vdp1.CompileSeconds() == Catch::Approx(nativeSeconds + vdp1.NxCompileSeconds()));
            // One name per buffer, in NxBuffer order: the counts, offsets and sums zeroed whole, not the surface
            REQUIRE(g_faults.buffers.size() == mark2 + 4);
            const std::array<GLuint, 4> names2{g_faults.buffers[mark2], g_faults.buffers[mark2 + 1],
                                               g_faults.buffers[mark2 + 2], g_faults.buffers[mark2 + 3]};
            const std::array<GLint64, 4> sizes2{v1::Vdp1NxUnitCountsBufferSize(2), v1::Vdp1NxUnitOffsetsBufferSize(2),
                                                v1::Vdp1NxScanSumsBufferSize(2), v1::Vdp1NxFbramBufferSize(2)};
            CHECK(vdp1.NxSurfaceBuffer() == names2[3]);
            for (uint32_t b = 0; b < 4; ++b) {
                CAPTURE(b);
                CHECK(isBuffer(names2[b]));
                GLint64 size = 0;
                gl.glBindBuffer(GL_COPY_READ_BUFFER, names2[b]);
                bufferSize(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &size);
                gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
                CHECK(size == sizes2[b]);
                const auto cleared = std::count_if(g_clears.begin(), g_clears.end(), [&](const Clear &clear) {
                    return clear.buffer == names2[b] && clear.offset == 0 && clear.size == sizes2[b] &&
                           clear.value == 0;
                });
                CHECK(cleared == (b < 3 ? 1 : 0));
            }
            CHECK(g_clears.size() == 3);

            // The same scale keeps the surface
            CHECK(vdp1.SetNxScale(2));
            CHECK(vdp1.NxSurfaceBuffer() == names2[3]);
            CHECK(g_faults.buffers.size() == mark2 + 4);

            const size_t mark4 = g_faults.buffers.size();
            CHECK(vdp1.SetNxScale(4));
            CHECK(vdp1.NxScale() == 4);
            CHECK(g_faults.programs.size() == 23);
            CHECK(vdp1.NxMemoryBytes() == NxBytes(4));
            CHECK(info.LinesWith("VDP1 upscaling programs compiled in") == 1);
            CHECK(vdp1.HasPendingWork());
            REQUIRE(g_faults.buffers.size() == mark4 + 4);
            const std::vector<GLuint> names4(g_faults.buffers.begin() + static_cast<std::ptrdiff_t>(mark4),
                                             g_faults.buffers.end());
            CHECK(vdp1.NxSurfaceBuffer() == names4[3]);
            // The 2x buffers were deleted (their names may come back for the 4x ones: freed first)
            for (const GLuint name : names2) {
                CHECK((!isBuffer(name) || std::find(names4.begin(), names4.end(), name) != names4.end()));
            }
            GLint64 surfaceSize = 0;
            gl.glBindBuffer(GL_COPY_READ_BUFFER, names4[3]);
            bufferSize(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &surfaceSize);
            gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
            CHECK(surfaceSize == v1::Vdp1NxFbramBufferSize(4));

            CHECK(vdp1.SetNxScale(0));
            CHECK(vdp1.NxScale() == 0);
            CHECK(vdp1.NxMemoryBytes() == 0);
            CHECK(vdp1.NxSurfaceBuffer() == 0);
            CHECK_FALSE(vdp1.HasPendingWork());
            for (const GLuint name : names4) {
                CHECK_FALSE(isBuffer(name));
            }

            CHECK_FALSE(vdp1.SetNxScale(5));
            CHECK(vdp1.NxScale() == 0);
            CHECK(vdp1.NxMemoryBytes() == 0);
            CHECK(g_faults.programs.size() == 23);
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
        info.Show();
        CHECK(log.lines.empty());
    }
    CloseAndCheckGlErrors(context);
}

// Decision 3: a new surface is pending work, rebuilt whole from the GPU FBRAM (as the work before left it) by the next
// record call: here RecordPendingWork, which then has nothing left to do.
TEST_CASE("GL VDP1 back half: a new N x surface is rebuilt whole from the GPU FBRAM before any later work", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Log log, info; // the N x programs' compile line in info
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        const GLuint junk = CreateZeroedBuffer(gl, 256);
        {
            Vdp1GlBackend vdp1(gl, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            vdp1.SetInfoLog(info.Sink());
            const std::vector<uint8_t> bytes = RandomFbram(2027);
            REQUIRE(vdp1.BeginContext(0));
            REQUIRE(vdp1.RecordFbramUpload(bytes, 0xFF, 0));
            CHECK_FALSE(vdp1.HasPendingWork());
            CHECK_FALSE(vdp1.RecordPendingWork(0));

            REQUIRE(vdp1.SetNxScale(3));
            CHECK(vdp1.HasPendingWork());
            CHECK_FALSE(vdp1.RecordPendingWork(1)); // a context out of range
            REQUIRE(vdp1.BeginContext(0));
            LeaveFrontendState(gl, junk);
            CHECK(vdp1.RecordPendingWork(0));
            CHECK(BoundLeft(gl) == "");
            CHECK_FALSE(vdp1.HasPendingWork());
            CHECK_FALSE(vdp1.RecordPendingWork(0));
            CHECK(vdp1.StatsForTest().nxRebuilds == 1);

            auto native = std::make_unique<vs::ref::Fbram>();
            vs::FbramFromBytes(bytes, *native);
            auto want = std::make_unique<nx::NxFbram>(3);
            want->ReplicateFrom(*native);
            CHECK(CompareNxSurface(gl, vdp1, *want) == "");
        }
        gl.glDeleteBuffers(1, &junk);
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
        CHECK(log.lines.empty());
    }
    CloseAndCheckGlErrors(context);
}

// RecordFbramUpload at N x: the uploaded slices' N x blocks become their new native words (rebuild_nx after the
// copies); the slices outside the mask keep their N x detail.
TEST_CASE("GL VDP1 back half: an FBRAM upload at N x rebuilds the uploaded slices and keeps the others", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Log log, info; // the N x programs' compile line in info
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        {
            Vdp1GlBackend vdp1(gl, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            vdp1.SetInfoLog(info.Sink());
            vs::Coverage coverage;
            const NxInput input = CaptureNxInput("random 3", vs::RandomScenario(3, coverage));
            std::vector<uint8_t> initial(v1::kFbramBufferSize);
            vs::FbramToBytes(*input.initial, initial);
            REQUIRE(vdp1.BeginContext(0));
            REQUIRE(vdp1.RecordFbramUpload(initial, 0xFF, 0));
            REQUIRE(vdp1.SetNxScale(3));
            for (const v1::Vdp1OpList &ops : input.lists) {
                REQUIRE(vdp1.Record(ops, 0));
            }
            gl.glFinish();
            const auto before = SurfaceFromBytes(vdp1.ReadNxSurfaceForTest(), 3);
            REQUIRE(before);
            // Detail in the uploaded slices (lost) and in the others (kept)
            const uint64_t detailUploaded = DetailBlocks(*before, 0x05), detailKept = DetailBlocks(*before, 0xFA);
            CAPTURE(detailUploaded, detailKept);
            REQUIRE(detailUploaded > 0);
            REQUIRE(detailKept > 0);

            const std::vector<uint8_t> bytes = RandomFbram(77);
            REQUIRE(vdp1.BeginContext(0));
            REQUIRE(vdp1.RecordFbramUpload(bytes, 0x05, 0));
            CHECK(vdp1.StatsForTest().nxRebuilds == 1);
            CHECK(BoundLeft(gl) == "");
            auto native = std::make_unique<vs::ref::Fbram>();
            vs::FbramFromBytes(bytes, *native);
            auto uploaded = std::make_unique<nx::NxFbram>(3);
            uploaded->ReplicateFrom(*native);
            auto want = std::make_unique<nx::NxFbram>(*before);
            want->slices[0] = uploaded->slices[0];
            want->slices[2] = uploaded->slices[2];
            CHECK(CompareNxSurface(gl, vdp1, *want) == "");
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
    }
    CloseAndCheckGlErrors(context);
}

// Record at N x (vdp1_vulkan_backend.cpp's path on GL): the generator's sub-batches through the raster variant of their
// path and the ordered or fast resolve, erase_nx and fb_write_nx, against the CPU N x reference's replay of the same
// lists, at 2x, 3x and 4x, with the overwrite-class path on and off (then every sub-batch is ordered and the surface
// the same). The inputs: the pass suite's hand-made scenes and a random table per scale through the front half. The
// native FBRAM equals the reference's too.
TEST_CASE("GL VDP1 back half: Record at N x draws the surface as the N x reference", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    INFO("GL_RENDERER " << reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
    {
        Log log, info; // the N x programs' compile line in info
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        {
            Vdp1GlBackend vdp1(gl, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            vdp1.SetInfoLog(info.Sink());
            const std::vector<NxInput> inputs = NxInputs({1, 2, 3});
            const auto start = std::chrono::steady_clock::now();
            Vdp1GlBackend::RecordStats total;
            uint64_t detail = 0;
            for (const uint32_t n : {2u, 3u, 4u}) {
                for (const bool overwritePath : {true, false}) {
                    for (const NxInput &input : inputs) {
                        // One random table per scale; with the path off, the apex stacks and the random table only
                        // (the inputs with overwrite-class and hybrid draws). llvmpipe's time.
                        if ((input.seed != 0 && input.seed != n - 1) ||
                            (!overwritePath && input.seed == 0 && input.name.rfind("apex", 0) != 0)) {
                            continue;
                        }
                        CAPTURE(n, overwritePath, input.name);
                        std::vector<uint8_t> initialBytes(v1::kFbramBufferSize);
                        vs::FbramToBytes(*input.initial, initialBytes);
                        // From the initial FBRAM each time: a new surface, rebuilt by the first Record
                        REQUIRE(vdp1.SetNxScale(0));
                        REQUIRE(vdp1.BeginContext(0));
                        REQUIRE(vdp1.RecordFbramUpload(initialBytes, 0xFF, 0));
                        REQUIRE(vdp1.SetNxScale(n));
                        vdp1.SetNxOverwritePath(overwritePath);
                        const v1::Vdp1NxPathTotals before = vdp1.NxPathTotalsForTest();
                        for (const v1::Vdp1OpList &ops : input.lists) {
                            REQUIRE(vdp1.Record(ops, 0));
                        }
                        CHECK(BoundLeft(gl) == "");
                        const Vdp1GlBackend::RecordStats stats = vdp1.StatsForTest();
                        const v1::Vdp1NxPathTotals &after = vdp1.NxPathTotalsForTest();
                        CAPTURE(stats.batches, stats.nxSubBatches, stats.nxSpans, stats.nxSlots,
                                stats.nxOverwriteSubBatches, stats.nxHybridSubBatches, stats.nxOffsetFills);
                        CHECK(stats.malformed == 0);
                        CHECK(stats.nxRebuilds == 1);
                        CHECK(stats.nxErases <= stats.erases); // an empty region has no erase pass
                        CHECK(stats.nxFbWriteRuns == stats.fbWriteRuns);
                        CHECK(PathTotal(after) - PathTotal(before) == stats.nxSubBatches);
                        if (!overwritePath) {
                            CHECK(after.ordered - before.ordered == stats.nxSubBatches);
                            CHECK(stats.nxOverwriteSubBatches + stats.nxHybridSubBatches == 0);
                        }
                        CHECK_FALSE(vdp1.HasPendingWork());
                        total.batches += stats.batches;
                        total.nxSubBatches += stats.nxSubBatches;
                        total.nxOverwriteSubBatches += stats.nxOverwriteSubBatches;
                        total.nxOverwriteOddBytes += stats.nxOverwriteOddBytes;
                        total.nxHybridSubBatches += stats.nxHybridSubBatches;
                        total.nxOffsetFills += stats.nxOffsetFills;
                        total.nxErases += stats.nxErases;
                        total.nxFbWriteRuns += stats.nxFbWriteRuns;

                        auto native = std::make_unique<vs::ref::Fbram>(*input.initial);
                        auto want = std::make_unique<nx::NxFbram>(n);
                        want->ReplicateFrom(*input.initial);
                        nx::Options options;
                        options.scale = n;
                        nx::ReferenceNx reference{*native, *want, options};
                        for (const v1::Vdp1OpList &ops : input.lists) {
                            reference.Replay(ops);
                        }
                        CHECK(CompareNxSurface(gl, vdp1, *want) == "");
                        detail += DetailBlocks(*want);

                        REQUIRE(vdp1.RecordReadback(0, 0xFF));
                        gl.glFinish();
                        const std::vector<uint8_t> got = ReadbackBytes(vdp1, 0);
                        REQUIRE(got.size() == v1::kFbramBufferSize);
                        auto gotFb = std::make_unique<vs::ref::Fbram>();
                        vs::FbramFromBytes(got, *gotFb);
                        CHECK(vs::CompareFbram(*native, *gotFb, "reference", "GL") == "");
                    }
                }
            }
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const v1::Vdp1NxPathTotals &paths = vdp1.NxPathTotalsForTest(); // summed over every input
            UNSCOPED_INFO(inputs.size() - 3
                          << " hand-made scenes and a random table x 3 scales, both paths, in " << seconds
                          << " s: " << total.batches << " batches, " << total.nxSubBatches << " N x sub-batches ("
                          << total.nxOverwriteSubBatches << " overwrite, " << total.nxOverwriteOddBytes
                          << " of them 8 bpp, " << total.nxHybridSubBatches << " hybrid, " << paths.hybridPixel8
                          << " of them 8 bpp), " << total.nxOffsetFills << " offset fills, " << total.nxErases
                          << " erases, " << total.nxFbWriteRuns << " CPU write runs, " << detail << " detail blocks");
            CHECK(total.nxOverwriteSubBatches > 0);
            CHECK(total.nxHybridSubBatches > 0);
            // Decision 5's offset fills and the odd-byte winners stay exercised
            CHECK(total.nxOffsetFills > 0);
            CHECK(total.nxOverwriteOddBytes > 0);
            CHECK(paths.overwriteOddBytes > 0);
            CHECK(paths.hybridPixel8 > 0);
            CHECK(total.nxErases > 0);
            CHECK(total.nxFbWriteRuns > 0);
            CHECK(detail > 0);
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
        CHECK(log.lines.empty());
    }
    CloseAndCheckGlErrors(context);
}

// An erase and a run of 1000 CPU write records (colliding: OverlappingFbWriteRuns' records in one run) at 2x: erase_nx
// after the native erase and fb_write_nx after the native run reach the surface as the N x reference's Erase and
// ApplyFbWrites on the replicated FBRAM.
TEST_CASE("GL VDP1 back half: erases and CPU write runs at N x reach the surface", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Log log, info; // the N x programs' compile line in info
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        {
            Vdp1GlBackend vdp1(gl, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            vdp1.SetInfoLog(info.Sink());
            vs::TestRng rng{vs::kOverlappingFbWriteSeed};
            const vs::FbWriteRunCase c = vs::OverlappingFbWriteRuns(rng, 1000);
            v1::Vdp1OpList ops;
            for (const v1::Vdp1FbWritePushConstants &run : c.ops.fbWriteRuns) {
                ops.fbWrites.insert(ops.fbWrites.end(), c.ops.fbWrites.begin() + run.offset,
                                    c.ops.fbWrites.begin() + run.offset + run.count);
            }
            REQUIRE(ops.fbWrites.size() == 1000);
            v1::Vdp1ErasePushConstants erase{};
            erase.x1 = 12;
            erase.x3 = 300;
            erase.y1 = 7;
            erase.y3 = 180;
            erase.value = 0x8421;
            erase.offsetShift = 9;
            erase.writeLimit = 40000; // stops inside the region
            erase.flags = v1::Vdp1MakeEraseFlags(1, true, true);
            ops.erases.push_back(erase);
            ops.fbWriteRuns.push_back({0, 1000});
            ops.ops = {{v1::Vdp1OpKind::Erase, 0}, {v1::Vdp1OpKind::FbWrites, 0}};
            vs::CloseList(ops);

            std::vector<uint8_t> initial(v1::kFbramBufferSize);
            vs::FbramToBytes(*c.initial, initial);
            REQUIRE(vdp1.BeginContext(0));
            REQUIRE(vdp1.RecordFbramUpload(initial, 0xFF, 0));
            REQUIRE(vdp1.SetNxScale(2));
            REQUIRE(vdp1.Record(ops, 0));
            CHECK(vdp1.StatsForTest().erases == 1);
            CHECK(vdp1.StatsForTest().fbWriteRuns == 1);
            CHECK(vdp1.StatsForTest().nxErases == 1);
            CHECK(vdp1.StatsForTest().nxFbWriteRuns == 1);
            CHECK(vdp1.StatsForTest().malformed == 0);

            auto want = std::make_unique<nx::NxFbram>(2);
            want->ReplicateFrom(*c.initial);
            CHECK(nx::Erase(erase, *want) == 40000);
            nx::ApplyFbWrites(ops.fbWrites, *want);
            CHECK(CompareNxSurface(gl, vdp1, *want) == "");
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
        CHECK(log.lines.empty());
    }
    CloseAndCheckGlErrors(context);
}

// SetNxScale's failures leave the N x path off and the native path working: buffers a GPU short of memory refuses
// (GL_OUT_OF_MEMORY, every N x buffer made deleted), the test limit (refused before any buffer), and an N x program
// the driver does not link (the N x programs made deleted; the next N > 1 compiles them again).
TEST_CASE("GL VDP1 back half: N x resources or programs that cannot be made leave the N x path off", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    // Not in the loader's list (the back halves never ask)
    const auto isBuffer = reinterpret_cast<PFNGLISBUFFERPROC>(context->ProcAddress()("glIsBuffer"));
    const auto isProgram = reinterpret_cast<PFNGLISPROGRAMPROC>(context->ProcAddress()("glIsProgram"));
    REQUIRE(isBuffer != nullptr);
    REQUIRE(isProgram != nullptr);
    {
        Log log, info;
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        {
            const GlFunctions faulting = FaultingTable(gl);
            Vdp1GlBackend vdp1(faulting, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            vdp1.SetInfoLog(info.Sink());

            g_faults.allocationLimit = 6 * 1024 * 1024; // the 8 MiB offsets and surface at 2x
            const size_t mark = g_faults.buffers.size();
            CHECK_FALSE(vdp1.SetNxScale(2));
            CHECK(vdp1.NxFailure() == "GL_OUT_OF_MEMORY");
            CHECK(vdp1.NxScale() == 0);
            CHECK(vdp1.NxMemoryBytes() == 0);
            CHECK(vdp1.NxSurfaceBuffer() == 0);
            CHECK_FALSE(vdp1.HasPendingWork());
            CHECK(g_faults.buffers.size() == mark + 4);
            for (size_t b = mark; b < g_faults.buffers.size(); ++b) {
                CHECK_FALSE(isBuffer(g_faults.buffers[b]));
            }
            REQUIRE(vdp1.BeginContext(0));
            CHECK(vdp1.Record(vs::HandSpanLists(), 0));
            CHECK(vdp1.StatsForTest().batches == 2);
            CHECK(vdp1.StatsForTest().nxSubBatches == 0);
            g_faults.allocationLimit = 0;

            vdp1.SetNxAllocationLimitForTest(20 * 1024 * 1024); // 2x needs 20 MiB and 64 KiB
            const size_t limitMark = g_faults.buffers.size();
            CHECK_FALSE(vdp1.SetNxScale(2));
            CHECK(vdp1.NxFailure() == "GL_OUT_OF_MEMORY");
            CHECK(vdp1.NxScale() == 0);
            CHECK(g_faults.buffers.size() == limitMark);
            vdp1.SetNxAllocationLimitForTest(0);
            CHECK(vdp1.SetNxScale(2));
            CHECK(vdp1.NxScale() == 2);
            CHECK(vdp1.NxMemoryBytes() == NxBytes(2));
            CHECK(info.LinesWith("VDP1 upscaling programs compiled in") == 1);
        }
        {
            const GlFunctions faulting = FaultingTable(gl);
            Vdp1GlBackend vdp1(faulting, 1, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            vdp1.SetInfoLog(info.Sink());
            REQUIRE(g_faults.programs.size() == 11);
            const size_t buffers = g_faults.buffers.size();

            // The test limit comes before the programs (Vulkan's order): a refusal compiles none
            vdp1.SetNxAllocationLimitForTest(20 * 1024 * 1024);
            CHECK_FALSE(vdp1.SetNxScale(2));
            CHECK(vdp1.NxFailure() == "GL_OUT_OF_MEMORY");
            CHECK(g_faults.programs.size() == 11);
            CHECK(info.LinesWith("VDP1 upscaling programs compiled in") == 1); // the first back half's
            vdp1.SetNxAllocationLimitForTest(0);

            g_faults.failLinkFrom = 13; // the second N x program
            CHECK_FALSE(vdp1.SetNxScale(2));
            CAPTURE(vdp1.NxFailure());
            CHECK(vdp1.NxFailure().find("link failed") != std::string::npos);
            CHECK(vdp1.NxScale() == 0);
            CHECK(vdp1.NxCompileSeconds() == 0.0);
            CHECK(g_faults.buffers.size() == buffers); // programs before buffers
            REQUIRE(g_faults.programs.size() == 13);
            for (size_t p = 0; p < g_faults.programs.size(); ++p) {
                CAPTURE(p);
                CHECK(isProgram(g_faults.programs[p]) == (p < 11));
            }
            CHECK(info.LinesWith("VDP1 upscaling programs compiled in") == 1); // the first back half's

            g_faults.failLinkFrom = 0;
            CHECK(vdp1.SetNxScale(2));
            CHECK(vdp1.NxScale() == 2);
            CHECK(g_faults.programs.size() == 25);
            CHECK(vdp1.NxCompileSeconds() > 0.0);
            CHECK(info.LinesWith("VDP1 upscaling programs compiled in") == 2);
            REQUIRE(vdp1.BeginContext(0));
            const vs::HandScene scene = vs::HandScenes(vs::HandSceneGroup::CpuWrites)[0];
            const NxInput input = CaptureNxInput(scene.name, scene.scenario);
            for (const v1::Vdp1OpList &ops : input.lists) {
                CHECK(vdp1.Record(ops, 0));
            }
            CHECK(vdp1.StatsForTest().nxSubBatches > 0);
            CHECK(vdp1.StatsForTest().malformed == 0);
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
        info.Show();
    }
    CloseAndCheckGlErrors(context);
}

// Review Focus 2 of plan 4b: with the N x programs and buffers live, Abandon and the destruction make no GL call.
TEST_CASE("GL VDP1 back half: abandoned with an N x surface, it makes no GL call", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    const GlFunctions counting = CountingTable(gl);
    {
        Log log, info; // the N x programs' compile line in info
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        auto vdp1 = std::make_unique<Vdp1GlBackend>(counting, 1, fbram, log.Sink());
        INFO(vdp1->Error());
        REQUIRE(vdp1->Ok());
        vdp1->SetInfoLog(info.Sink());
        REQUIRE(vdp1->SetNxScale(2));
        REQUIRE(vdp1->BeginContext(0));
        const vs::HandScene scene = vs::HandScenes(vs::HandSceneGroup::CpuWrites)[0];
        const NxInput input = CaptureNxInput(scene.name, scene.scenario);
        for (const v1::Vdp1OpList &ops : input.lists) {
            REQUIRE(vdp1->Record(ops, 0));
        }
        REQUIRE(vdp1->StatsForTest().nxSubBatches > 0);
        gl.glFinish();

        g_glCalls = 0;
        vdp1->Abandon();
        CHECK(g_glCalls == 0);
        CHECK_FALSE(vdp1->Ok());
        CHECK(vdp1->NxScale() == 0);
        CHECK(vdp1->NxSurfaceBuffer() == 0);
        CHECK_FALSE(vdp1->SetNxScale(2));
        CHECK_FALSE(vdp1->RecordPendingWork(0));
        CHECK(vdp1->ReadNxSurfaceForTest().empty());
        vdp1.reset();
        CHECK(g_glCalls == 0);
        CHECK(log.LinesWith("destroyed") == 0);
        log.Show();
        // The forgotten objects are freed with the context.
        gl.glDeleteBuffers(1, &fbram);
    }
    CloseAndCheckGlErrors(context);
}

// D9 (plan 4b decision 8; Vdp1VulkanBackend's spans): with timestamps on, every record call (an FBRAM upload, a Record,
// a readback, the pending work of a new N x surface) is a span; BeginContext collects the available ones and
// TakeGpuSeconds hands their sum out once. Never enabled (no --probe), the record calls make no timestamp call
// (Faults::timestampCalls: glGetQueryiv and glQueryCounter) and the time stays 0. A context without timestamps
// (llvmpipe may have none) answers EnableTimestamps false and measures nothing.
TEST_CASE("GL VDP1 back half: timestamps add up the record calls' GPU time", "[gl]") {
    const bool enable = GENERATE(true, false);
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        Log log, info; // the N x programs' compile line in info
        const GLuint fbram = CreateZeroedBuffer(gl, v1::kFbramBufferSize);
        const std::vector<uint8_t> slices(v1::kFbramBufferSize, 0x5A);
        const v1::Vdp1OpList draws = vs::HandSpanLists();
        GLint bits = 0;
        gl.glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
        CAPTURE(enable, bits);
        {
            const GlFunctions faulting = FaultingTable(gl);
            Vdp1GlBackend vdp1(faulting, 2, fbram, log.Sink());
            INFO(vdp1.Error());
            REQUIRE(vdp1.Ok());
            vdp1.SetInfoLog(info.Sink());
            const bool timed = enable && bits != 0;
            if (enable) {
                CHECK(vdp1.EnableTimestamps() == timed);
                CHECK(vdp1.EnableTimestamps() == timed); // on already, or the context has none
            }
            REQUIRE(vdp1.BeginContext(0));
            // The spans lie inside this wall time, so they cannot add up to more (a unit error is 1000x off)
            const auto start = std::chrono::steady_clock::now();
            REQUIRE(vdp1.RecordFbramUpload(slices, 0xFF, 0));
            REQUIRE(vdp1.Record(draws, 0));
            REQUIRE(vdp1.RecordReadback(0, 0xFF));
            REQUIRE(vdp1.SetNxScale(2));
            REQUIRE(vdp1.BeginContext(1));
            REQUIRE(vdp1.RecordPendingWork(1));
            gl.glFinish();
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            REQUIRE(vdp1.BeginContext(0));
            const double seconds = vdp1.TakeGpuSeconds();
            CAPTURE(wall);
            if (timed) {
                CHECK(seconds > 0.0);
                CHECK(seconds <= wall + 1e-3);
            } else {
                CHECK(seconds == 0.0);
            }
            CHECK(vdp1.TakeGpuSeconds() == 0.0);
            if (!enable) {
                CHECK(g_faults.timestampCalls == 0);
            }
        }
        gl.glDeleteBuffers(1, &fbram);
        log.Show();
        CHECK(log.lines.empty());
    }
    CloseAndCheckGlErrors(context);
}
