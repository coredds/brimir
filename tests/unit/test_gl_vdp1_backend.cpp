// The OpenGL VDP1 back half's resources (gpu/gl/vdp1_gl_backend.hpp) on a headless context ([gl]: SKIP without one,
// FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): the programs and the zeroed buffers at the sizes of the Vulkan
// back half, the storage block size check (a context below 32 MiB through a faulting table), the out-of-memory path,
// no GL call from a back half destroyed without a current context, with another context current or abandoned (counted
// through gl_counting_table.hpp), and the VDP2 back half's sprite framebuffer as an external buffer (VDP1's FBRAM).
#include "catch_amalgamated.hpp"

#include "gl_counting_table.hpp"
#include "gl_test_context.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/vdp1_gl_backend.hpp>
#include <gpu/gl/vdp2_gl_backend.hpp>
#include <gpu/vdp2/vdp2_bindings.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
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
