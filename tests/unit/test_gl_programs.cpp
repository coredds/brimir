// The generated OpenGL programs (src/gpu/shaders/generated_gl, gpu/gl/gl_program.hpp): every one compiles and links on
// a real context ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1), compile and link errors are reported, and
// GlProgram binds a sampled integer texture and a buffer range as small programs read them; their binding tables
// against the Vulkan ones, the push arrays against the reflected push blocks, and the limit minimums against the
// programs' needs ([gl-loader], no GL needed).
#include "catch_amalgamated.hpp"

#include "gl_test_context.hpp"

#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_program.hpp>
#include <gpu/gl/gl_program_list.hpp>
#include <gpu/gl/gl_version.hpp>
#include <gpu/vdp1/vdp1_bindings.hpp>
#include <gpu/vdp2/vdp2_bindings.hpp>

#include <gpu/shaders/generated/cs_frame_output.layout.h>
#include <gpu/shaders/generated/vdp1_bucket_sums_nx.layout.h>
#include <gpu/shaders/generated/vdp1_bucket_sums_nx_add.layout.h>
#include <gpu/shaders/generated/vdp1_cover_erase.layout.h>
#include <gpu/shaders/generated/vdp1_cover_fb_write.layout.h>
#include <gpu/shaders/generated/vdp1_crack_fill.layout.h>
#include <gpu/shaders/generated/vdp1_raster_nx_cover.layout.h>
#include <gpu/shaders/generated/vdp1_raster_nx_hybrid_cover.layout.h>
#include <gpu/shaders/generated/vdp1_raster_nx_overwrite_cover.layout.h>
#include <gpu/shaders/generated/vdp1_erase.layout.h>
#include <gpu/shaders/generated/vdp1_erase_nx.layout.h>
#include <gpu/shaders/generated/vdp1_fb_write.layout.h>
#include <gpu/shaders/generated/vdp1_fb_write_clear.layout.h>
#include <gpu/shaders/generated/vdp1_fb_write_mark.layout.h>
#include <gpu/shaders/generated/vdp1_fb_write_nx.layout.h>
#include <gpu/shaders/generated/vdp1_filter_nx.layout.h>
#include <gpu/shaders/generated/vdp1_layout_probe.layout.h>
#include <gpu/shaders/generated/vdp1_nx_layout_probe.layout.h>
#include <gpu/shaders/generated/vdp1_raster.layout.h>
#include <gpu/shaders/generated/vdp1_raster_nx.layout.h>
#include <gpu/shaders/generated/vdp1_raster_nx_hybrid.layout.h>
#include <gpu/shaders/generated/vdp1_raster_nx_overwrite.layout.h>
#include <gpu/shaders/generated/vdp1_rebuild_nx.layout.h>
#include <gpu/shaders/generated/vdp1_resolve.layout.h>
#include <gpu/shaders/generated/vdp1_resolve_fast_nx.layout.h>
#include <gpu/shaders/generated/vdp1_resolve_large.layout.h>
#include <gpu/shaders/generated/vdp1_resolve_large_nx.layout.h>
#include <gpu/shaders/generated/vdp1_resolve_nx.layout.h>
#include <gpu/shaders/generated/vdp1_scatter.layout.h>
#include <gpu/shaders/generated/vdp2_compose.layout.h>
#include <gpu/shaders/generated/vdp2_compose_mesh.layout.h>
#include <gpu/shaders/generated/vdp2_nbg_fetch.layout.h>
#include <gpu/shaders/generated/vdp2_render_nbgs.layout.h>
#include <gpu/shaders/generated/vdp2_render_nbgs_bitmap.layout.h>
#include <gpu/shaders/generated/vdp2_render_nbgs_nx.layout.h>
#include <gpu/shaders/generated/vdp2_render_nbgs_nx_bitmap.layout.h>
#include <gpu/shaders/generated/vdp2_render_nbgs_fx.layout.h>
#include <gpu/shaders/generated/vdp2_render_rbgs.layout.h>
#include <gpu/shaders/generated/vdp2_render_rbgs_bitmap.layout.h>
#include <gpu/shaders/generated/vdp2_render_sprite.layout.h>
#include <gpu/shaders/generated/vdp2_render_sprite_mixed.layout.h>
#include <gpu/shaders/generated/vdp2_render_sprite_nx.layout.h>
#include <gpu/shaders/generated/vdp2_render_sprite_nx_mixed.layout.h>
#include <gpu/shaders/generated/vdp2_rescale.layout.h>

#include <gpu/shaders/generated_gl/cs_fill_test.glsl.h>
#include <gpu/shaders/generated_gl/cs_frame_output.glsl.h>
#include <gpu/shaders/generated_gl/test_int64_emu.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_batch_range.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_bucket.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_bucket_sums.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_bucket_sums_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_bucket_sums_nx_add.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_erase.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_erase_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_fb_write.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_fb_write_clear.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_fb_write_mark.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_fb_write_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_filter_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_layout_probe.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_nx_layout_probe.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_raster.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_raster_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_raster_nx_hybrid.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_raster_nx_overwrite.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_rebuild_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_resolve.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_resolve_fast_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_resolve_large.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_resolve_large_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_resolve_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_scatter.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_compose.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_compose_mesh.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_nbg_fetch.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_nbgs.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_nbgs_bitmap.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_nbgs_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_nbgs_nx_bitmap.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_nbgs_fx.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_rbgs.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_rbgs_bitmap.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_sprite.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_sprite_mixed.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_sprite_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_render_sprite_nx_mixed.glsl.h>
#include <gpu/shaders/generated_gl/vdp2_rescale.glsl.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlProgram;
using brimir::gpu::gl::GlProgramUsage;
using brimir::gpu::gl::kRendererGlPrograms;
using brimir::gpu::gl::kRequiredGlLimits;
using brimir::gpu::gl::UnmetGlRequirement;
using brimir::gpu::gl::UsageOf;
using brimir::gpu::shaders::GlBinding;
using brimir::gpu::shaders::GlProgramSource;
using brimir::gpu::shaders::GlResourceKind;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::OpenGlContext;

namespace shaders = brimir::gpu::shaders;
namespace vdp2 = brimir::gpu::vdp2;

namespace {

// Every generated program (one per src/gpu/shaders/**/*.hlsl), with the push-constant struct its .layout.h names and
// that struct's reflected size (none: no push-constant block).
struct Program {
    const GlProgramSource *source;
    const char *pushStruct;
    uint32_t pushSize;
};

const Program kPrograms[] = {
    {&shaders::kCsFillTestGl, nullptr, 0},
    {&shaders::kCsFrameOutputGl, "Params", shaders::kCsFrameOutput_Params_size},
    {&shaders::kTestInt64EmuGl, nullptr, 0},
    {&shaders::kVdp1BatchRangeGl, nullptr, 0},
    {&shaders::kVdp1BucketGl, nullptr, 0},
    {&shaders::kVdp1BucketSumsGl, nullptr, 0},
    {&shaders::kVdp1BucketSumsNxGl, "BatchParams", shaders::kVdp1BucketSumsNx_BatchParams_size},
    {&shaders::kVdp1BucketSumsNxAddGl, "BatchParams", shaders::kVdp1BucketSumsNxAdd_BatchParams_size},
    {&shaders::kVdp1CoverEraseGl, "EraseNxParams", shaders::kVdp1CoverErase_EraseNxParams_size},
    {&shaders::kVdp1CoverFbWriteGl, "CoverFbWriteParams", shaders::kVdp1CoverFbWrite_CoverFbWriteParams_size},
    {&shaders::kVdp1CrackFillGl, "CrackFillParams", shaders::kVdp1CrackFill_CrackFillParams_size},
    {&shaders::kVdp1EraseGl, "EraseParams", shaders::kVdp1Erase_EraseParams_size},
    {&shaders::kVdp1EraseNxGl, "EraseNxParams", shaders::kVdp1EraseNx_EraseNxParams_size},
    {&shaders::kVdp1FbWriteGl, "FbWriteParams", shaders::kVdp1FbWrite_FbWriteParams_size},
    {&shaders::kVdp1FbWriteClearGl, "FbWriteParams", shaders::kVdp1FbWriteClear_FbWriteParams_size},
    {&shaders::kVdp1FbWriteMarkGl, "FbWriteParams", shaders::kVdp1FbWriteMark_FbWriteParams_size},
    {&shaders::kVdp1FbWriteNxGl, "FbWriteNxParams", shaders::kVdp1FbWriteNx_FbWriteNxParams_size},
    {&shaders::kVdp1FilterNxGl, "BatchParams", shaders::kVdp1FilterNx_BatchParams_size},
    {&shaders::kVdp1LayoutProbeGl, "ProbePush", shaders::kVdp1LayoutProbe_ProbePush_size},
    {&shaders::kVdp1NxLayoutProbeGl, "NxProbePush", shaders::kVdp1NxLayoutProbe_NxProbePush_size},
    {&shaders::kVdp1RasterGl, "BatchParams", shaders::kVdp1Raster_BatchParams_size},
    {&shaders::kVdp1RasterNxGl, "BatchParams", shaders::kVdp1RasterNx_BatchParams_size},
    {&shaders::kVdp1RasterNxCoverGl, "CoverRasterParams", shaders::kVdp1RasterNxCover_CoverRasterParams_size},
    {&shaders::kVdp1RasterNxHybridGl, "BatchParams", shaders::kVdp1RasterNxHybrid_BatchParams_size},
    {&shaders::kVdp1RasterNxHybridCoverGl, "CoverRasterParams",
     shaders::kVdp1RasterNxHybridCover_CoverRasterParams_size},
    {&shaders::kVdp1RasterNxOverwriteGl, "BatchParams", shaders::kVdp1RasterNxOverwrite_BatchParams_size},
    {&shaders::kVdp1RasterNxOverwriteCoverGl, "CoverRasterParams",
     shaders::kVdp1RasterNxOverwriteCover_CoverRasterParams_size},
    {&shaders::kVdp1RebuildNxGl, "RebuildNxParams", shaders::kVdp1RebuildNx_RebuildNxParams_size},
    {&shaders::kVdp1ResolveGl, "BatchParams", shaders::kVdp1Resolve_BatchParams_size},
    {&shaders::kVdp1ResolveFastNxGl, "BatchParams", shaders::kVdp1ResolveFastNx_BatchParams_size},
    {&shaders::kVdp1ResolveLargeGl, "BatchParams", shaders::kVdp1ResolveLarge_BatchParams_size},
    {&shaders::kVdp1ResolveLargeNxGl, "BatchParams", shaders::kVdp1ResolveLargeNx_BatchParams_size},
    {&shaders::kVdp1ResolveNxGl, "BatchParams", shaders::kVdp1ResolveNx_BatchParams_size},
    {&shaders::kVdp1ScatterGl, "BatchParams", shaders::kVdp1Scatter_BatchParams_size},
    {&shaders::kVdp2ComposeGl, "CommonRenderParams", shaders::kVdp2Compose_CommonRenderParams_size},
    {&shaders::kVdp2ComposeMeshGl, "CommonRenderParams", shaders::kVdp2ComposeMesh_CommonRenderParams_size},
    {&shaders::kVdp2NbgFetchGl, "NBGFetchPushConstants", shaders::kVdp2NbgFetch_NBGFetchPushConstants_size},
    {&shaders::kVdp2RenderNbgsGl, "CommonRenderParams", shaders::kVdp2RenderNbgs_CommonRenderParams_size},
    {&shaders::kVdp2RenderNbgsBitmapGl, "CommonRenderParams", shaders::kVdp2RenderNbgsBitmap_CommonRenderParams_size},
    {&shaders::kVdp2RenderNbgsFxGl, "CommonRenderParams", shaders::kVdp2RenderNbgsFx_CommonRenderParams_size},
    {&shaders::kVdp2RenderNbgsNxGl, "CommonRenderParams", shaders::kVdp2RenderNbgsNx_CommonRenderParams_size},
    {&shaders::kVdp2RenderNbgsNxBitmapGl, "CommonRenderParams",
     shaders::kVdp2RenderNbgsNxBitmap_CommonRenderParams_size},
    {&shaders::kVdp2RenderRbgsGl, "CommonRenderParams", shaders::kVdp2RenderRbgs_CommonRenderParams_size},
    {&shaders::kVdp2RenderRbgsBitmapGl, "CommonRenderParams", shaders::kVdp2RenderRbgsBitmap_CommonRenderParams_size},
    {&shaders::kVdp2RenderSpriteGl, "CommonRenderParams", shaders::kVdp2RenderSprite_CommonRenderParams_size},
    {&shaders::kVdp2RenderSpriteMixedGl, "CommonRenderParams", shaders::kVdp2RenderSpriteMixed_CommonRenderParams_size},
    {&shaders::kVdp2RenderSpriteNxGl, "CommonRenderParams", shaders::kVdp2RenderSpriteNx_CommonRenderParams_size},
    {&shaders::kVdp2RenderSpriteNxMixedGl, "CommonRenderParams", shaders::kVdp2RenderSpriteNxMixed_CommonRenderParams_size},
    {&shaders::kVdp2RescaleGl, "RescaleParams", shaders::kVdp2Rescale_RescaleParams_size},
};

// Test-only shaders (Vulkan tests' probes and checks): not in kRendererGlPrograms, so not in the derived limits.
// vdp1_layout_probe declares 12 storage buffers, above GL 4.3's guaranteed 8.
constexpr std::string_view kTestOnly[] = {"cs_fill_test", "test_int64_emu", "vdp1_layout_probe",
                                          "vdp1_nx_layout_probe"};

bool IsTestOnly(const GlProgramSource &source) {
    return std::find(std::begin(kTestOnly), std::end(kTestOnly), source.name) != std::end(kTestOnly);
}

GLint64 Limit(GLenum pname) {
    for (const auto &limit : kRequiredGlLimits) {
        if (limit.pname == pname) {
            return limit.minimum;
        }
    }
    FAIL("no required limit " << pname);
    return 0;
}

// The first limit of the current context the program's resources exceed, as "<GL_NAME> <value> < <need>"; empty when
// none.
std::string ExceededLimit(const GlFunctions &gl, const GlProgramUsage &usage) {
    const struct {
        const char *name;
        GLenum pname;
        uint32_t need;
    } needs[] = {
        {"GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS", GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, usage.storageBuffers},
        {"GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS", GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, usage.storageBuffers},
        {"GL_MAX_COMPUTE_IMAGE_UNIFORMS", GL_MAX_COMPUTE_IMAGE_UNIFORMS, usage.images},
        {"GL_MAX_IMAGE_UNITS", GL_MAX_IMAGE_UNITS, usage.images},
        {"GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS", GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS, usage.textures},
        {"GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES", GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES, usage.outputResources},
        {"GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS", GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, usage.invocations},
    };
    for (const auto &need : needs) {
        GLint value = 0;
        gl.glGetIntegerv(need.pname, &value);
        if (value < 0 || static_cast<uint32_t>(value) < need.need) {
            return std::string(need.name) + " " + std::to_string(value) + " < " + std::to_string(need.need);
        }
    }
    return {};
}

std::string Joined(const GlProgramSource &source) {
    std::string text;
    for (uint32_t i = 0; i < source.chunkCount; ++i) {
        text += source.chunks[i];
    }
    return text;
}

// Bytes of the GLSL's `shared` declarations (spirv-cross writes `shared uint name;` or `shared uint name[n];`, one per
// line); -1 for a declaration of another form.
int64_t SharedBytes(const GlProgramSource &source) {
    const std::string text = Joined(source);
    int64_t bytes = 0;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t end = std::min(text.find('\n', pos), text.size());
        const std::string_view line(text.data() + pos, end - pos);
        pos = end + 1;
        if (!line.starts_with("shared ")) {
            continue;
        }
        if (!line.starts_with("shared uint ") || !line.ends_with(";")) {
            UNSCOPED_INFO(source.name << ": " << line);
            return -1;
        }
        int64_t count = 1;
        const size_t open = line.find('[');
        if (open != std::string_view::npos) {
            count = std::stoll(std::string(line.substr(open + 1)));
        }
        bytes += 4 * count;
    }
    return bytes;
}

GlResourceKind GlKindOf(vdp2::DescriptorKind kind) {
    switch (kind) {
    case vdp2::DescriptorKind::StorageBuffer:
    case vdp2::DescriptorKind::StorageBufferDynamic: return GlResourceKind::StorageBuffer;
    case vdp2::DescriptorKind::StorageImage: return GlResourceKind::Image;
    case vdp2::DescriptorKind::SampledImage: return GlResourceKind::Texture;
    }
    return GlResourceKind::StorageBuffer;
}

} // namespace

TEST_CASE("GL programs: every generated program compiles and links", "[gl]") {
    // tests/CMakeLists.txt counts src/gpu/shaders/generated_gl/*.glsl.h
    STATIC_REQUIRE(std::size(kPrograms) == BRIMIR_GL_PROGRAM_COUNT);
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    REQUIRE(UnmetGlRequirement(gl).empty());
    std::printf("GL limits (%s), the context's value / the minimum:\n",
                reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
    for (const auto &limit : kRequiredGlLimits) {
        GLint64 value = 0;
        gl.glGetInteger64v(limit.pname, &value);
        std::printf("  %-40s %12lld / %lld\n", limit.name, static_cast<long long>(value),
                    static_cast<long long>(limit.minimum));
    }
    std::printf("GL program compile times:\n");

    double total = 0.0;
    double rendererTotal = 0.0;
    uint32_t compiled = 0;
    for (const Program &program : kPrograms) {
        const GlProgramSource &source = *program.source;
        const std::string exceeded = ExceededLimit(gl, UsageOf(source));
        if (!exceeded.empty()) {
            // Only a test-only program may need more than the renderer's minimums.
            CHECK(IsTestOnly(source));
            UNSCOPED_INFO(source.name << ": skipped, its resources exceed this context's " << exceeded);
            std::printf("  %-26s skipped: %s\n", source.name, exceeded.c_str());
            continue;
        }
        std::string error;
        const std::unique_ptr<GlProgram> glProgram = GlProgram::Create(gl, source, error);
        CHECK(glProgram != nullptr);
        if (!glProgram) {
            UNSCOPED_INFO(error);
            continue;
        }
        CHECK(glProgram->Handle() != 0);
        ++compiled;
        total += glProgram->CompileSeconds();
        rendererTotal += IsTestOnly(source) ? 0.0 : glProgram->CompileSeconds();
        UNSCOPED_INFO(source.name << ": " << glProgram->CompileSeconds() * 1000.0 << " ms");
        std::printf("  %-26s %9.1f ms\n", source.name, glProgram->CompileSeconds() * 1000.0);
        if (!glProgram->Log().empty()) {
            UNSCOPED_INFO(source.name << " log: " << glProgram->Log());
        }
    }
    std::printf("  total (%u programs)      %9.1f ms\n", compiled, total * 1000.0);
    std::printf("  the renderer's programs   %9.1f ms\n", rendererTotal * 1000.0);
    INFO("total compile time of " << compiled << " programs: " << total << " s");
    CHECK(compiled >= std::size(kPrograms) - std::size(kTestOnly));
    CHECK(total > 0.0);
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL programs: a compile error is reported with the log", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();

    static constexpr const char *kChunks[] = {
        "#version 430\nlayout(local_size_x = 1) in;\n",
        "void main() { brimirUndeclared = 1u; }\n",
    };
    const GlProgramSource broken{
        .name = "broken_program",
        .chunks = kChunks,
        .chunkCount = 2,
        .bindings = nullptr,
        .bindingCount = 0,
        .pushName = nullptr,
        .pushVec4Count = 0,
        .localSize = {1, 1, 1},
    };
    std::string error;
    CHECK(GlProgram::Create(gl, broken, error) == nullptr);
    INFO(error);
    const std::string prefix = "broken_program: compile failed: ";
    REQUIRE(error.starts_with(prefix));
    CHECK(error.find_first_not_of(" \t\r\n", prefix.size()) != std::string::npos);

    // The driver may report the failed compile through debug output as well (Mesa does): expected here.
    CloseAndCheckGlErrors(context, true);
}

TEST_CASE("GL programs: a link error is reported with the log", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();

    // Compiles (a declared function may be defined in another shader of the program), fails to link.
    static constexpr const char *kChunks[] = {
        "#version 430\nlayout(local_size_x = 1) in;\n",
        "void brimirUndefined();\nvoid main() { brimirUndefined(); }\n",
    };
    const GlProgramSource unlinked{
        .name = "unlinked_program",
        .chunks = kChunks,
        .chunkCount = 2,
        .bindings = nullptr,
        .bindingCount = 0,
        .pushName = nullptr,
        .pushVec4Count = 0,
        .localSize = {1, 1, 1},
    };
    std::string error;
    CHECK(GlProgram::Create(gl, unlinked, error) == nullptr);
    INFO(error);
    const std::string prefix = "unlinked_program: link failed: ";
    REQUIRE(error.starts_with(prefix));
    CHECK(error.find_first_not_of(" \t\r\n", prefix.size()) != std::string::npos);

    // The driver may report the failed link through debug output as the compiler's error: expected here.
    CloseAndCheckGlErrors(context, true);
}

TEST_CASE("GL programs: BindTexture binds a sampled integer texture on its unit", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();

    // Vulkan binding 3: a sampled R32UI texture (texture unit 1); 16: the output buffer.
    static constexpr const char *kChunks[] = {
        "#version 430\nlayout(local_size_x = 1) in;\n"
        "layout(binding = 0) uniform usampler2D brimirUnused;\n"
        "layout(binding = 1) uniform usampler2D brimirSource;\n"
        "layout(binding = 0, std430) buffer Out { uint brimirValue[]; };\n",
        "void main() { brimirValue[0] = texelFetch(brimirSource, ivec2(1, 0), 0).r + 0u * texelFetch(brimirUnused, "
        "ivec2(0), 0).r; }\n",
    };
    static constexpr GlBinding kBindings[] = {
        {2, GlResourceKind::Texture, 0},
        {3, GlResourceKind::Texture, 1},
        {16, GlResourceKind::StorageBuffer, 0},
    };
    const GlProgramSource source{
        .name = "sampled_integer_texture",
        .chunks = kChunks,
        .chunkCount = 2,
        .bindings = kBindings,
        .bindingCount = 3,
        .pushName = nullptr,
        .pushVec4Count = 0,
        .localSize = {1, 1, 1},
    };
    std::string error;
    auto program = GlProgram::Create(gl, source, error);
    INFO(error);
    REQUIRE(program != nullptr);

    // NEAREST min and mag filters: an integer texture is complete only with those (the defaults make it incomplete).
    const uint32_t texels[2] = {0x11111111u, 0xCAFEF00Du};
    GLuint textures[2] = {};
    gl.glGenTextures(2, textures);
    for (const GLuint texture : textures) {
        gl.glBindTexture(GL_TEXTURE_2D, texture);
        gl.glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 2, 1);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    gl.glBindTexture(GL_TEXTURE_2D, textures[1]);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, texels);
    gl.glBindTexture(GL_TEXTURE_2D, 0);

    GLuint buffer = 0;
    gl.glGenBuffers(1, &buffer);
    gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    gl.glBufferData(GL_SHADER_STORAGE_BUFFER, 4, nullptr, GL_DYNAMIC_COPY);

    program->Use();
    gl.glActiveTexture(GL_TEXTURE5); // another unit active: BindTexture selects the binding's own
    program->BindTexture(2, textures[0], GL_TEXTURE_2D);
    program->BindTexture(3, textures[1], GL_TEXTURE_2D);
    program->BindStorageBuffer(16, buffer, 0, 0);
    gl.glDispatchCompute(1, 1, 1);
    gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);

    gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    const auto *mapped = static_cast<const uint32_t *>(gl.glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, 4,
                                                                           GL_MAP_READ_BIT));
    REQUIRE(mapped != nullptr);
    const uint32_t value = mapped[0];
    gl.glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
    CHECK(value == 0xCAFEF00Du);

    program.reset();
    gl.glDeleteBuffers(1, &buffer);
    gl.glDeleteTextures(2, textures);
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL programs: BindStorageBuffer binds a range at an aligned offset", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();

    // Adds 1 and the bound range's length in uints to its first word.
    static constexpr const char *kChunks[] = {
        "#version 430\nlayout(local_size_x = 1) in;\n"
        "layout(binding = 0, std430) buffer Range { uint brimirWords[]; };\n",
        "void main() { brimirWords[0] += 1u + uint(brimirWords.length()); }\n",
    };
    static constexpr GlBinding kBindings[] = {{17, GlResourceKind::StorageBuffer, 0}};
    const GlProgramSource source{
        .name = "ranged_storage_buffer",
        .chunks = kChunks,
        .chunkCount = 2,
        .bindings = kBindings,
        .bindingCount = 1,
        .pushName = nullptr,
        .pushVec4Count = 0,
        .localSize = {1, 1, 1},
    };
    std::string error;
    auto program = GlProgram::Create(gl, source, error);
    INFO(error);
    REQUIRE(program != nullptr);

    GLint alignment = 0;
    gl.glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &alignment);
    INFO("GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT " << alignment);
    REQUIRE(alignment > 0);
    REQUIRE(alignment % 4 == 0);
    // The back half's parameter offsets: multiples of 256 and of the alignment (the GL caps it at 256). A range of 16
    // words there, in a buffer of words 0, 1, 2 ... with 16 more after it.
    const uint32_t offset = (256 + static_cast<uint32_t>(alignment) - 1) / static_cast<uint32_t>(alignment) *
                            static_cast<uint32_t>(alignment);
    constexpr uint32_t kRangeWords = 16;
    std::vector<uint32_t> words(offset / 4 + 2 * kRangeWords);
    for (uint32_t i = 0; i < words.size(); ++i) {
        words[i] = i;
    }
    GLuint buffer = 0;
    gl.glGenBuffers(1, &buffer);
    gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    gl.glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(words.size() * 4), words.data(),
                    GL_DYNAMIC_COPY);

    program->Use();
    program->BindStorageBuffer(17, buffer, offset, kRangeWords * 4);
    gl.glDispatchCompute(1, 1, 1);
    gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);

    gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    const auto *mapped = static_cast<const uint32_t *>(gl.glMapBufferRange(
        GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(words.size() * 4), GL_MAP_READ_BIT));
    REQUIRE(mapped != nullptr);
    const std::vector<uint32_t> after(mapped, mapped + words.size());
    gl.glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);

    std::vector<uint32_t> expected = words;
    expected[offset / 4] += 1 + kRangeWords;
    CHECK(after == expected);

    program.reset();
    gl.glDeleteBuffers(1, &buffer);
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL programs: the binding tables cover the Vulkan bindings", "[gl-loader]") {
    const vdp2::Binding frameOutput[] = {
        {0, vdp2::DescriptorKind::StorageBuffer},
        {16, vdp2::DescriptorKind::StorageImage, vdp2::ImageFormat::R32ui},
    };
    const struct {
        const GlProgramSource *source;
        std::span<const vdp2::Binding> vulkan;
    } cases[] = {
        {&shaders::kVdp2RenderSpriteGl, vdp2::kRenderSpriteBindings},
        {&shaders::kVdp2RenderSpriteMixedGl, vdp2::kRenderSpriteBindings},
        {&shaders::kVdp2RenderSpriteNxGl, vdp2::kRenderSpriteNxBindings},
        {&shaders::kVdp2RenderSpriteNxMixedGl, vdp2::kRenderSpriteNxBindings},
        {&shaders::kVdp2RenderNbgsGl, vdp2::kRenderNbgsBindings},
        {&shaders::kVdp2RenderNbgsBitmapGl, vdp2::kRenderNbgLayersBindings},
        {&shaders::kVdp2RenderNbgsNxGl, vdp2::kRenderNbgLayersBindings},
        {&shaders::kVdp2RenderNbgsNxBitmapGl, vdp2::kRenderNbgLayersBindings},
        {&shaders::kVdp2RenderNbgsFxGl, vdp2::kRenderNbgsFxBindings},
        {&shaders::kVdp2RenderRbgsGl, vdp2::kRenderRbgsBindings},
        {&shaders::kVdp2RenderRbgsBitmapGl, vdp2::kRenderRbgsBindings},
        {&shaders::kVdp2ComposeGl, vdp2::kComposeBindings},
        {&shaders::kVdp2ComposeMeshGl, vdp2::kComposeBindings},
        {&shaders::kVdp2NbgFetchGl, vdp2::kNBGFetchBindings},
        {&shaders::kVdp2RescaleGl, vdp2::kRescaleBindings},
        {&shaders::kCsFrameOutputGl, frameOutput},
    };
    for (const auto &c : cases) {
        const GlProgramSource &source = *c.source;
        INFO(source.name);
        const std::span<const GlBinding> table(source.bindings, source.bindingCount);
        CHECK(table.size() == c.vulkan.size());
        // Every Vulkan binding exactly once, of its kind.
        for (const vdp2::Binding &binding : c.vulkan) {
            INFO("Vulkan binding " << binding.binding);
            const auto matches = std::count_if(table.begin(), table.end(), [&](const GlBinding &gl) {
                return gl.vulkanBinding == binding.binding;
            });
            CHECK(matches == 1);
            const auto it = std::find_if(table.begin(), table.end(), [&](const GlBinding &gl) {
                return gl.vulkanBinding == binding.binding;
            });
            if (it != table.end()) {
                CHECK(it->kind == GlKindOf(binding.kind));
            }
        }
        // Sorted by Vulkan binding; per kind the units are 0, 1, 2 ... in that order (no gap, no repeat).
        for (size_t i = 1; i < table.size(); ++i) {
            CHECK(table[i - 1].vulkanBinding < table[i].vulkanBinding);
        }
        for (const GlResourceKind kind :
             {GlResourceKind::StorageBuffer, GlResourceKind::Image, GlResourceKind::Texture}) {
            uint32_t next = 0;
            for (const GlBinding &gl : table) {
                if (gl.kind == kind) {
                    CHECK(gl.unit == next);
                    ++next;
                }
            }
        }
    }
}

TEST_CASE("GL programs: only the NBG effects shader reads the layer image back", "[gl-loader]") {
    // OpenGL ES has no read-write rgba8ui images: the other two stay within it.
    const auto declaration = [](const GlProgramSource &source) {
        std::string glsl;
        for (uint32_t i = 0; i < source.chunkCount; ++i) {
            glsl += source.chunks[i];
        }
        const size_t name = glsl.find("uimage2DArray g_layerOut;");
        REQUIRE(name != std::string::npos);
        const size_t line = glsl.rfind('\n', name) + 1;
        return glsl.substr(line, name - line);
    };
    CHECK(declaration(shaders::kVdp2RenderNbgsGl).find("writeonly") != std::string::npos);
    CHECK(declaration(shaders::kVdp2RenderRbgsGl).find("writeonly") != std::string::npos);
    CHECK(declaration(shaders::kVdp2RenderNbgsFxGl).find("writeonly") == std::string::npos);
}

TEST_CASE("GL programs: the push array holds the Vulkan push block", "[gl-loader]") {
    for (const Program &program : kPrograms) {
        const GlProgramSource &source = *program.source;
        INFO(source.name);
        if (program.pushStruct == nullptr) {
            CHECK(source.pushName == nullptr);
            CHECK(source.pushVec4Count == 0);
            continue;
        }
        REQUIRE(source.pushName != nullptr);
        CHECK(std::string(source.pushName) == std::string("type_PushConstant_") + program.pushStruct);
        CHECK(source.pushVec4Count == (program.pushSize + 15) / 16);
    }
}

TEST_CASE("GL programs: the limit minimums are the renderer programs' largest needs", "[gl-loader]") {
    // The renderer's programs are every generated one but the test-only ones and the VDP1 crack fill's (an option's,
    // within what every GL 4.3 context has).
    using brimir::gpu::gl::kCrackFillGlPrograms;
    std::vector<const GlProgramSource *> expected, crackFill;
    for (const Program &program : kPrograms) {
        if (std::find(kCrackFillGlPrograms.begin(), kCrackFillGlPrograms.end(), program.source) !=
            kCrackFillGlPrograms.end()) {
            crackFill.push_back(program.source);
            CHECK(UsageOf(*program.source).invocations <= 64);
        } else if (!IsTestOnly(*program.source)) {
            expected.push_back(program.source);
        }
    }
    CHECK(crackFill.size() == kCrackFillGlPrograms.size());
    CHECK(std::vector<const GlProgramSource *>(kRendererGlPrograms.begin(), kRendererGlPrograms.end()) == expected);

    GlProgramUsage most{};
    int64_t shared = 0;
    for (const GlProgramSource *source : expected) {
        const GlProgramUsage usage = UsageOf(*source);
        most.storageBuffers = std::max(most.storageBuffers, usage.storageBuffers);
        most.images = std::max(most.images, usage.images);
        most.textures = std::max(most.textures, usage.textures);
        most.outputResources = std::max(most.outputResources, usage.outputResources);
        most.invocations = std::max(most.invocations, usage.invocations);
        const int64_t bytes = SharedBytes(*source);
        CHECK(bytes >= 0);
        shared = std::max(shared, bytes);
    }
    // The research's values (2026-12-13-opengl-stage2-research.md §2.4).
    CHECK(most.storageBuffers == 7);
    CHECK(most.images == 2);
    CHECK(most.textures == 5);
    CHECK(most.outputResources == 7); // one below what every GL 4.3 context has
    CHECK(most.invocations == 128);
    CHECK(shared == 14208);
    CHECK(SharedBytes(shaders::kVdp2NbgFetchGl) == vdp2::kNBGFetchSharedMemorySize);
    CHECK(SharedBytes(shaders::kVdp1ResolveLargeGl) == brimir::gpu::vdp1::kMaxComputeSharedMemorySize);

    CHECK(Limit(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS) == GLint64{most.storageBuffers});
    CHECK(Limit(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS) == GLint64{most.storageBuffers});
    CHECK(Limit(GL_MAX_COMPUTE_IMAGE_UNIFORMS) == GLint64{most.images});
    CHECK(Limit(GL_MAX_IMAGE_UNITS) == GLint64{most.images});
    CHECK(Limit(GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS) == GLint64{most.textures});
    CHECK(Limit(GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES) == GLint64{most.outputResources});
    CHECK(Limit(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS) == GLint64{most.invocations});
    CHECK(Limit(GL_MAX_COMPUTE_SHARED_MEMORY_SIZE) == shared);
    // The largest range stage 2 binds: the NBG character table.
    CHECK(Limit(GL_MAX_SHADER_STORAGE_BLOCK_SIZE) == vdp2::kNBGCharBufferSize);
}
