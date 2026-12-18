// The OpenGL VDP1 back half's resources (gpu/gl/vdp1_gl_backend.hpp) on a headless context ([gl]: SKIP without one,
// FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): the programs and the zeroed buffers at the sizes of the Vulkan
// back half, the storage block size check (a context below 32 MiB through a faulting table), the out-of-memory path,
// no GL call from a back half destroyed without a current context, with another context current or abandoned (counted
// through gl_counting_table.hpp), nor from either back half with a thread-only context identity destroyed on another
// thread, and the VDP2 back half's sprite framebuffer as an external buffer (VDP1's FBRAM).
// Then the record side: the front half's op lists of the hand-made scenes and random tables replayed one op per Record
// against the CPU reference (FBRAM read back through the context's readback buffer after every op), the readback
// buffer reused round after round, malformed ops, and an upload arena that cannot grow.
#include "catch_amalgamated.hpp"

#include "gl_counting_table.hpp"
#include "gl_test_context.hpp"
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
    {"batch state", 64},            // 16 x 4 B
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
        CHECK(g_faults.programs.size() == 10);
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
