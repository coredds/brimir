#pragma once

// Every generated GL program the renderer runs (src/gpu/shaders/generated_gl), the set kRequiredGlLimits' minimums are
// derived from (gl_version.cpp). Not listed: the shaders only tests run (cs_fill_test, test_int64_emu,
// vdp1_layout_probe, vdp1_nx_layout_probe). Includes every program's GLSL (several MB of literals): include it only
// where the whole list is needed.

#include "gl_program.hpp"

#include "gpu/shaders/generated_gl/cs_frame_output.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_batch_range.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_bucket.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_bucket_sums.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_bucket_sums_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_bucket_sums_nx_add.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_cover_erase.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_cover_fb_write.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_crack_fill.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_erase.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_erase_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write_clear.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write_mark.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_filter_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx_hybrid.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx_overwrite.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx_cover.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx_hybrid_cover.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx_overwrite_cover.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_rebuild_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve_fast_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve_large.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve_large_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_scatter.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_compose.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_compose_mesh.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_nbg_fetch.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_nbgs.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_nbgs_bitmap.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_nbgs_fx.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_nbgs_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_nbgs_nx_bitmap.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_rbgs.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_rbgs_bitmap.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_sprite.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_sprite_mixed.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_sprite_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_sprite_nx_mixed.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_rescale.glsl.h"

#include <array>

namespace brimir::gpu::gl {

// In generated-name order.
inline constexpr std::array<const shaders::GlProgramSource *, 39> kRendererGlPrograms{
    &shaders::kCsFrameOutputGl,
    &shaders::kVdp1BatchRangeGl,
    &shaders::kVdp1BucketGl,
    &shaders::kVdp1BucketSumsGl,
    &shaders::kVdp1BucketSumsNxGl,
    &shaders::kVdp1BucketSumsNxAddGl,
    &shaders::kVdp1EraseGl,
    &shaders::kVdp1EraseNxGl,
    &shaders::kVdp1FbWriteGl,
    &shaders::kVdp1FbWriteClearGl,
    &shaders::kVdp1FbWriteMarkGl,
    &shaders::kVdp1FbWriteNxGl,
    &shaders::kVdp1FilterNxGl,
    &shaders::kVdp1RasterGl,
    &shaders::kVdp1RasterNxGl,
    &shaders::kVdp1RasterNxHybridGl,
    &shaders::kVdp1RasterNxOverwriteGl,
    &shaders::kVdp1RebuildNxGl,
    &shaders::kVdp1ResolveGl,
    &shaders::kVdp1ResolveFastNxGl,
    &shaders::kVdp1ResolveLargeGl,
    &shaders::kVdp1ResolveLargeNxGl,
    &shaders::kVdp1ResolveNxGl,
    &shaders::kVdp1ScatterGl,
    &shaders::kVdp2ComposeGl,
    &shaders::kVdp2ComposeMeshGl,
    &shaders::kVdp2NbgFetchGl,
    &shaders::kVdp2RenderNbgsGl,
    &shaders::kVdp2RenderNbgsBitmapGl,
    &shaders::kVdp2RenderNbgsFxGl,
    &shaders::kVdp2RenderNbgsNxGl,
    &shaders::kVdp2RenderNbgsNxBitmapGl,
    &shaders::kVdp2RenderRbgsGl,
    &shaders::kVdp2RenderRbgsBitmapGl,
    &shaders::kVdp2RenderSpriteGl,
    &shaders::kVdp2RenderSpriteMixedGl,
    &shaders::kVdp2RenderSpriteNxGl,
    &shaders::kVdp2RenderSpriteNxMixedGl,
    &shaders::kVdp2RescaleGl,
};

// The renderer programs' largest needs.
inline constexpr GlProgramUsage kRendererGlUsage = MaxUsage(kRendererGlPrograms);

// The VDP1 crack fill's programs, compiled only with that option on (in generated-name order). Not in the list above:
// two of them use 8 storage buffers, the least any GL 4.3 context has; the derived limits stay as without the option.
inline constexpr std::array<const shaders::GlProgramSource *, 6> kCrackFillGlPrograms{
    &shaders::kVdp1CoverEraseGl,
    &shaders::kVdp1CoverFbWriteGl,
    &shaders::kVdp1CrackFillGl,
    &shaders::kVdp1RasterNxCoverGl,
    &shaders::kVdp1RasterNxHybridCoverGl,
    &shaders::kVdp1RasterNxOverwriteCoverGl,
};
inline constexpr GlProgramUsage kCrackFillGlUsage = MaxUsage(kCrackFillGlPrograms);
static_assert(kCrackFillGlUsage.storageBuffers == 8 && kCrackFillGlUsage.outputResources == 8 &&
              kCrackFillGlUsage.images == 0 && kCrackFillGlUsage.textures == 0);

} // namespace brimir::gpu::gl
