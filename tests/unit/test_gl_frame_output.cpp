// The frame output pass on OpenGL: cs_frame_output's generated GLSL (gpu::gl::GlProgram) with MakeFrameOutputParams'
// push block, from a storage buffer into an r32ui texture, against the same references as the Vulkan pass
// (frame_output_reference.hpp): the software bridge for every frame path case, the N x reference at 3x. [gl]: SKIP
// without a GL 4.3 context, FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails.
#include "catch_amalgamated.hpp"

#include "frame_output_reference.hpp"
#include "frame_path_cases.hpp"
#include "gl_test_context.hpp"

#include <gpu/common/output_policy.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_program.hpp>
#include <gpu/shaders/generated_gl/cs_frame_output.glsl.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using namespace brimir::gpu;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlProgram;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::CountMismatches;
using brimir::test::CpuFramePath;
using brimir::test::Describe;
using brimir::test::FramePathCase;
using brimir::test::MakePatternFrame;
using brimir::test::MakeScaledPattern;
using brimir::test::OpenGlContext;
using brimir::test::ScaledCases;
using brimir::test::ScaledFramePath;
using brimir::test::SettingsOf;

namespace {

constexpr uint32_t kSourceBinding = 0;  // t0 gSource
constexpr uint32_t kOutputBinding = 16; // u0 gOutput

// Runs the pass on `frame` (the w x h native frame at settings.scale) into a texture of exactly the output size and
// reads it back as XRGB; `opaque` is false when a pixel's alpha byte is not 0xFF.
std::vector<uint32_t> Convert(const GlFunctions &gl, const GlProgram &program, GLuint source,
                              const std::vector<uint32_t> &frame, uint32_t w, uint32_t h,
                              const OutputSettings &settings, bool &opaque) {
    const OutputSize size = ComputeOutputSize(w, h, settings);
    gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, source);
    gl.glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(frame.size() * sizeof(uint32_t)), frame.data(),
                    GL_STREAM_DRAW);
    GLuint texture = 0;
    gl.glGenTextures(1, &texture);
    gl.glBindTexture(GL_TEXTURE_2D, texture);
    gl.glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, static_cast<GLsizei>(size.width), static_cast<GLsizei>(size.height));

    program.Use();
    program.BindStorageBuffer(kSourceBinding, source, 0, 0);
    program.BindImage(kOutputBinding, texture, 0, GL_FALSE, GL_WRITE_ONLY, GL_R32UI);
    const FrameOutputParams params = MakeFrameOutputParams(w, h, settings);
    program.SetPush(&params, sizeof(params));
    const uint32_t groupW = shaders::kCsFrameOutputGl.localSize[0];
    const uint32_t groupH = shaders::kCsFrameOutputGl.localSize[1];
    gl.glDispatchCompute((size.width + groupW - 1) / groupW, (size.height + groupH - 1) / groupH, 1);
    gl.glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);

    std::vector<uint32_t> pixels(static_cast<size_t>(size.width) * size.height);
    gl.glPixelStorei(GL_PACK_ALIGNMENT, 4);
    gl.glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, pixels.data());
    gl.glBindTexture(GL_TEXTURE_2D, 0);
    gl.glDeleteTextures(1, &texture);

    // The texture holds the presented RGBA8 bytes (R lowest): XBGR with alpha 0xFF.
    opaque = true;
    for (uint32_t &px : pixels) {
        opaque = opaque && (px >> 24) == 0xFFu;
        px = ((px & 0xFFu) << 16) | (px & 0xFF00u) | ((px >> 16) & 0xFFu);
    }
    return pixels;
}

} // namespace

TEST_CASE("GL frame output: convert, crop and rotate against the software bridge", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        std::string error;
        const std::unique_ptr<GlProgram> program = GlProgram::Create(gl, shaders::kCsFrameOutputGl, error);
        REQUIRE(program != nullptr);
        GLuint source = 0;
        gl.glGenBuffers(1, &source);

        size_t failures = 0;
        // Every frame path case (sizes, overscan crops, the four rotations, the guard's rejections) at 1x: the bridge.
        for (const FramePathCase &c : brimir::test::AllFramePathCases()) {
            INFO(Describe(c));
            uint32_t w = 0;
            uint32_t h = 0;
            const std::vector<uint32_t> expected = CpuFramePath(c, &w, &h);
            REQUIRE(ComputeOutputSize(c.w, c.h, SettingsOf(c)) == OutputSize{w, h});
            bool opaque = false;
            const std::vector<uint32_t> output =
                Convert(gl, *program, source, MakePatternFrame(c.w, c.h), c.w, c.h, SettingsOf(c), opaque);
            const size_t mismatches = CountMismatches(output, expected, w);
            CHECK(mismatches == 0);
            CHECK(opaque);
            failures += mismatches != 0 || !opaque;
        }
        // At internal resolution 3: the N x reference.
        constexpr uint32_t n = 3;
        for (const FramePathCase &c : ScaledCases()) {
            INFO(Describe(c) << " at " << n << "x");
            const std::vector<uint32_t> frame = MakeScaledPattern(c.w, c.h, n);
            OutputSettings settings = SettingsOf(c);
            settings.scale = n;
            OutputSize size;
            const std::vector<uint32_t> expected = ScaledFramePath(frame, c, n, size);
            REQUIRE(ComputeOutputSize(c.w, c.h, settings) == size);
            bool opaque = false;
            const std::vector<uint32_t> output = Convert(gl, *program, source, frame, c.w, c.h, settings, opaque);
            const size_t mismatches = CountMismatches(output, expected, size.width);
            CHECK(mismatches == 0);
            CHECK(opaque);
            failures += mismatches != 0 || !opaque;
        }
        CHECK(failures == 0);
        gl.glDeleteBuffers(1, &source);
    }
    CloseAndCheckGlErrors(context);
}
