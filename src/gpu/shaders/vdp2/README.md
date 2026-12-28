# VDP2 compute shaders (GPU stages 1B and 1C)

The compute shaders of the Vulkan VDP2 back half (`src/gpu/vdp2/vdp2_vulkan_backend.*`), replayed per batch of
lines from the front half's frame record (`src/gpu/vdp2/vdp2_front.*`):

| Shader | Does | Ymir source |
|---|---|---|
| `cs_vdp2_render_sprite.hlsl` | VDP1 framebuffer → sprite (and transparent mesh) layer + sprite attributes | `cs_vdp2_render_sprite.hlsl` |
| `cs_vdp2_render_nbgs.hlsl` | NBGs without effects → layer images; colour calculation window | `cs_vdp2_render_bgs.hlsl` |
| `cs_vdp2_render_nbgs_fx.hlsl` | NBGs with mosaic, vertical cell scroll or the character table → layer images | `cs_vdp2_render_bgs.hlsl` |
| `cs_vdp2_render_rbgs.hlsl` | RBG0-1 → layer images, RBG line colours | `cs_vdp2_render_bgs.hlsl` |
| `cs_vdp2_compose.hlsl` | layers + LNCL/BACK + sprite attributes → the composite (packed XBGR, as software's framebuffer) | `cs_vdp2_compose.hlsl` |
| `cs_vdp2_nbg_fetch.hlsl` | the NBG character table: per pixel, the character software's fetcher shows (character pattern delay, vertical cell scroll on 2x2 characters), windows included; runs between sprite and bgs for the batches that need it (stage 1C) | Brimir only |
| `cs_vdp2_rescale.hlsl` | one-shot nearest rescale of the previous composite into the new one after an internal resolution change (the sample points keep their values, so a woven field survives; stage 1C) | Brimir only |

The backgrounds shaders ("bgs" below) are one source, `include/vdp2_bgs.hlsli`, compiled for each kind of layer:
one shader for all of them was several times slower on mobile GPUs. NBGs without effects have one shader for one dot per
native pixel and one for N x N (`cs_vdp2_render_nbgs_nx.hlsl`), and bitmaps have their own
(`cs_vdp2_render_nbgs_bitmap.hlsl`, `cs_vdp2_render_nbgs_nx_bitmap.hlsl` and `cs_vdp2_render_rbgs_bitmap.hlsl`).
For the same reason `cs_vdp2_render_sprite_mixed.hlsl` and
`cs_vdp2_render_sprite_nx_mixed.hlsl` draw the sprite layer of framebuffers that mix palette and RGB data, and
`cs_vdp2_compose_mesh.hlsl` composes with transparent meshes: each is the shader it is named after, compiled with the
code the usual one leaves out, and is used only on the rows that need it (`src/gpu/vdp2/vdp2_mesh_rows.hpp` for the
meshes). `src/gpu/vdp2/vdp2_bgs_passes.hpp` picks each batch's layers (only those compose reads) and their shader.

## Provenance

Derived from Ymir's Direct3D 12 renderer shaders, `libs/ymir-core/res/shaders/src/vdp/` (and `include/util/`) at commit
**`8cdf0a53`** (reference clone: `D:\projects\Ymir`). Every file names its source file and the commit in
its header comment. Ymir is GPL-3.0, as Brimir.

| Brimir file | Source |
|---|---|
| `include/vdp2_defs.hlsli` | `vdp2_defs.hlsli`; Brimir additions at the end |
| `include/vdp2_common_params.hlsli`, `include/vdp2_compose_params.hlsli` | same names; layout changes marked |
| `include/vdp2_render_params_layer.hlsli`, `include/vdp2_render_params_rotation.hlsli`, `include/vdp2_window_params.hlsli` | same names, unchanged |
| `../include/util/bit_ops.hlsli`, `../include/util/data_ops.hlsli` (shared with VDP1) | `include/util/`, unchanged |
| `include/vdp2_bgs.hlsli` | `cs_vdp2_render_bgs.hlsl` |
| `include/vdp2_nbg_line.hlsli` | Brimir only (per-row NBG state from the front half) |
| `include/vdp2_nbg_chars.hlsli` | Brimir only (the NBG character table's layout and which NBGs use it) |
| `../include/int64_emu.hlsli` | Brimir only (32-bit emulation of Ymir's 64-bit rotation arithmetic) |

The parameter structs have host mirrors in `src/gpu/vdp2/vdp2_hw_params.hpp`; their offsets are checked against the
SPIR-V reflection (`src/gpu/shaders/generated/*.layout.h`, `tests/unit/test_gpu_vdp2_params.cpp`).

Build: `tools/shaders/build_shaders.cmake` compiles them with DXC (`-spirv`, Vulkan 1.2, register shifts t→0, u→16,
b→32) and validates them with `spirv-val`; the generated SPIR-V headers are committed in `src/gpu/shaders/generated/`,
so a normal build needs no Vulkan SDK (`-DBRIMIR_SHADERS_CHECK=ON` checks that the headers are current).

## Divergences from Ymir

Every intentional change is marked `// Brimir:` in the source with its reason (`rg "Brimir:" src/gpu/shaders/vdp2`).
There are two kinds.

### 1. Vulkan 1.2 baseline (no behaviour change)

Brimir's GPU baseline: Vulkan 1.2 core, no 64-bit integers in shaders, at most 128 invocations per workgroup (what Vulkan
guarantees; the sprite, bgs and compose passes use them all, 64 x 2), std430 layouts without `scalarBlockLayout`, storage images only `rgba8ui`/`r32ui`, no robustness features. Groupshared
memory: only the NBG fetch pass uses it, 14208 bytes (`kNBGFetchSharedMemorySize` in `src/gpu/vdp2/vdp2_bindings.hpp`,
a required limit in `src/gpu/gpu_version.hpp`; Vulkan guarantees 16384); `tests/unit/test_gpu_vdp2_pipelines.cpp`
checks every module's Workgroup variables against it.

- **Push constants** instead of the D3D12 `b0` root constants (`CommonRenderParams`, 64 bytes); **registers renumbered**
  per `src/gpu/vdp2/vdp2_bindings.hpp` (all three shaders; the NBG fetch pass adds its row count after the block).
- **No texel buffers:** CRAM colours (all three) and LNCL/BACK (compose) are `StructuredBuffer<uint>` of packed RGBA8
  instead of `Buffer<uint4>`; LNCL/BACK share one buffer, BACK at `kBackScreenOffset` (512) + line (`vdp2_defs.hlsli`).
- **Explicit storage image formats** (`rgba8ui`, `r32ui`) where DXC would infer `Rgba32ui` (sprite, bgs).
- **Compose output** is packed XBGR in a `RWStructuredBuffer<uint>` (pitch N * HRes; the software framebuffer's byte order)
  instead of a float4 UNORM image; `min()` keeps the UNORM clamp.
- **Workgroup size:** sprite, bgs and compose are `[numthreads(64, 2, 1)]` (Ymir: 32 x 1; an Adreno 740 runs 128 threads
  at once and stayed partly idle with 32). A dispatch's last groups can reach past its rows, so
  `CommonRenderParams::startY` holds the first row and the end (`FirstRow`, `EndRow`) and the shaders stop there. bgs is
  dispatched with one z per layer drawn instead of `[numthreads(32, 1, 7)]` (224 > 128 invocations);
  `CommonRenderParams::bgLayers` holds each z's layer.
- **No Int64:** the rotation arithmetic (`(int64 a0 * b0 + …) >> 10` and `((int64 k * scr) >> 16 + p) >> 10`) uses
  the 32-bit helpers of `int64_emu.hlsli` (bgs).
- **Bounds guards** replace D3D12's robust out-of-range accesses: nothing outside HRes x VRes (or beyond the mesh layer)
  is written; framebuffer reads beyond the buffer, LNCL/BACK and RBG line colour reads outside their image return 0, as
  D3D12 does; RBG line colours outside their image are dropped. The output size (`CommonRenderParams::outputSize`) is
  clamped to the images (all three).
- **Layout:** `vdp2_compose_params.hlsli` follows std430 (int3 aligns to 16; explicit tail padding) and carries the
  per-layer shadow enables in a former hole; `vdp2_common_params.hlsli` carries the latched TVMD.BDCLMD, the output
  size and the internal resolution.
- **Resources:** the VDP1 framebuffer buffer holds eight 256 KiB slices (display FB 0/1 of main, alt, mesh0, mesh1);
  rotation parameter bases use a 512-line stride per parameter (exclusive monitor modes; Ymir indexes 256); NBG/RBG page
  base addresses are read from the layer parameters (`nbg[index]`, `rbg[index]` with `rotSel`) instead of a
  `pbaResized[16]` copy.

### 1b. Internal resolution (stage 1C)

`CommonRenderParams::renderScale` (N = 1-4; 1 is exactly the stage 1B output):
- the layer image is split: NBG0-3 and RBG0-1 in a background layer image at N x the native size (bindings 10/16),
  the sprite and mesh layers in a native image of their own (bindings 14/22, sprite pass and compose);
- compose is dispatched over the output pixels (N * HRes x N * lines threads), bgs over the native ones, each thread
  drawing the N x N dots of its pixel (X, Y) = (N x + i, N row + j), which share the parameters, windows, line state and rotation coefficients;
  a background dot at the previous one's place of the background repeats it (one thread per dot took twice the time on
  an Adreno 740); an NBG without detail between the native pixels in the whole frame (`CommonRenderParams::nativeNBGs`,
  `NativeDetailNBGs` in `vdp2_bgs_passes.hpp`: no zoom, effects or scroll fraction that shows) is drawn and read once
  per native pixel, at the native size in its layer; bgs writes the background layer texel (X, N * row + j), compose
  writes the composite at `Y * (N * HRes) + X` and reads every native input (sprite layers and attributes, colour calculation window, RBG line colours, LNCL/BACK) at the native pixel, colour gradation
  taps at X - N and X - 2N; the colour calculation window and the RBG line colours are native; a vertical mosaic load reads the same sub-pixel of the earlier row;
- the sprite pass and the NBG fetch pass are native; `outputSize` stays the native size everywhere;
- bgs evaluates each sample as `native value + (sub-position * step) / span` (integer division; the native value at
  sub-position 0, so 1x and the sample points (N x, N y) are unchanged; stage1c-upscaling-research.md sections
  1.2-1.4):
  - NBGs (`NBGSubPosition`, `NBGScrollPos`): horizontal scroll plus i / N of the line's increment (zoom or line zoom),
    the vertical cell scroll column at that position, vertical scroll plus j / N of the vertical increment, or t / 2N
    with t = (composite row & 1) N + j in single-density interlace (both rows of a pair show one line);
  - RBGs (`RBGSubPosition`, `CalcRotationScreenCoords`): screen coordinates plus s / (S N) of the horizontal increment
    and Xst/Yst plus t / (R N) of the line's own deltaXst/deltaYst (no interpolation towards the next line); S = 2 in
    hi-res (s = (x & 1) N + i), R = 2 in interlaced modes outside exclusive monitor modes (t = (composite row & 1) N
    + j, deinterlaced or woven: both fields share the line's rotation bases, so the woven pair is monotone too); the
    RBG line colour is stored with the native screen coordinates;
  - RBG scale coefficients between lines (`CalcRotationScreenCoords`, stage3-research.md section 4; design Ruling 11):
    on a sub-line (t != 0) in a scale mode (not viewpoint X), with c0 the native coefficient at KA and c1 the entry at
    KA + dKAst (the line's own dKAst, not the next line's KA, which may be a reload), the value is
    `c0 + ((c1 - c0) * t) / (R N)` when c0 is opaque, c1 is fetchable and opaque, and the pair passes the guard
    (`CoefficientsInterpolable`: same sign and 2 |c1 - c0| <= max(|c0|, |c1|), which in Virtua Fighter 2's and Panzer
    Dragoon II Zwei's floor tables rejects only the clamped horizon entry); otherwise c0;
  - native: windows, NBG mosaic per axis (i = 0 when the mosaic is wider than one dot, the vertical position when it
    is taller than one line), RBG mosaic (the whole layer), coefficient addresses, transparency, line colour data,
    per-dot steps (dKAx) and viewpoint X, rotation parameter selection, NBGs using the character table (character
    pattern delay, vertical cell scroll on 2x2 characters).

### 1c. VDP1 upscaling (stage 3)

With VDP1 on the GPU at N > 1 and `brimir_vdp1_upscaling` on, the VDP1 back half also draws the N x surface
(`vdp1_hw_params.hpp`), and `CommonRenderParams::spriteScale` = N selects:
- an **N x sprite pass**: `cs_vdp2_render_sprite_nx.hlsl` (the sprite shader with `VDP2_SPRITE_NX`), a thread
  per dot, writing N x sprite layer and attribute images (bindings 14/22 and 9/17 on the N x images, 23 the N x
  surface). Windows, the field and every
  per-native-pixel decision stay native; the framebuffer position is taken at N x and read at sub-texel FB_N % N of the
  N x surface: normal and deinterlaced `(N x + i, N fieldLine + j)`, doubled 8-bit input `2 (N x + i)`, doubled hi-res
  output `N (x >> 1) + ((x & 1) N + i) / 2` (smooth; the odd column's sample point reads sub-texel N / 2, excluded like
  the hi-res RBG), rotation `floor(N c_sub / 1024)` at the sub-pixel (S = 2N per dot of half the width in hi-res; the
  sample point reads sub-texel floor(frac N): an exception class). The native sprite pass runs only when the
  sprite window of bgs or the fetch pass needs it (`Vdp2Batch::usesSpriteWindow`);
- compose reads the sprite and mesh layers and the sprite attributes at the N x pixel (`SpritePos`); the colour
  calculation window, line colours and the other native inputs stay native.
Otherwise (option off, N = 1, Software VDP1 mode) `spriteScale` is 0 and everything is exactly section 1b.

Sample points: at N = 2-4 the composite at (N x, N y) equals the 1x output at (x, y) for every native pixel, except
where the span rules above deliberately move the sample point (correct by design, excluded from the comparisons in
`tests/unit/vdp2_scene.*` and, conservatively from the frame size alone, in `brimir_vkhost --hash-sample`): odd native
columns where an RBG is enabled in a hi-res mode; odd composite rows where an RBG is drawn in an interlaced mode
(deinterlaced or woven); the second row of each identical pair for NBGs in single-density interlace. Known limits:
- perspective floors from per-line coefficients were vertically stepped at N > 1 in stage 1C (design Ruling 11);
  the coefficient interpolation above closes that (non-constant blocks on Virtua Fighter 2's floor 7.5% -> 22.9% at
  2x, 11.0% -> 31.4% at 4x; Panzer Dragoon II Zwei's floor 12.9% -> 39.1% and 18.9% -> 50.7%). The horizon line and
  coefficient plateaus from a fractional dKAst still step;
- a double-density bitmap NBG with vertical line scroll (alternate-line off) can show a sub-row sawtooth at N > 1
  (parked; the sample points are unchanged);
- exception W5 is unchanged at N (its NBG does not use the character table).

### 2. Software semantics (Brimir's software renderer is the reference)

Where Ymir's shaders differ from Brimir's software renderer (`src/core/src/ymir/hw/vdp/renderer/vdp_renderer_sw.cpp`,
"sw:" line references in the comments), the software behaviour is ported, marked `// Brimir: matches software
(sw:<lines>)`. Letters are those of `docs/ymir-hw-renderer-notes/stage1b-port-inventory.md` section 4.1 and the stage
1B rulings; each has a scene in `tests/unit/test_gpu_vdp2_scenes.cpp`.

Sprite (`cs_vdp2_render_sprite.hlsl`):
- framebuffer offsets wrap within the 256 KiB framebuffer (q);
- under deinterlacing the row is `(line << 1) | alt field`: rotated sprites use the line's coordinates and the alt
  fields read the framebuffers software reads (s, u);
- doubled hi-res output (16-bit framebuffer; rotated or not) repeats the even pixel, with rotated coordinates at half x
  (v; software fixed on master in 53bfa4c for rotated 8-bit hi-res sprites).

Backgrounds (`include/vdp2_bgs.hlsli`):
- RBG line colours are the RGB555 colour of CRAM word `address & 0x7FF` (r);
- NBG scroll, line scroll/zoom, mosaic, vertical cell scroll (with zoom, repeat and delay) and the data access shift use
  the per-row state the front half computes exactly as software (`g_nbgLines`, `vdp2_nbg_line.hlsli`) instead of
  Ymir's closed-form scroll (b, d-f, h);
- character pattern delay, and vertical cell scroll on 2x2 characters: a pixel shows the character software's fetcher
  shows there, from the NBG character table (`g_nbgChars`, written by `cs_vdp2_nbg_fetch.hlsl`: the fetcher replayed
  per row with windows, mosaic, the per-fetch bank delay, the 2x2 cell switch rule and the fetcher's `nextChar` at the
  line start, decoded on the CPU); no cell swap for delayed two-word 2x2 characters (g; stage 1C replaced the per-pixel
  walk back over earlier fetches, O(width²) per line with windows);
- `FetchScrollBGPixel` split into locate + fetch so that the NBGs using the character table take only the dot and cell
  from the pixel's own position;
- RBG mosaic is applied by `DrawRBG` (scroll RBGs repeat every mosaicH-th pixel, line colour of the repeated pixel;
  software fixed on master in 53bfa4c); bitmap RBGs have no mosaic, as in software (c).

Compose (`cs_vdp2_compose.hlsl`):
- per-layer shadow enable; a sprite on top uses its own shadow bit (a);
- extended colour calculation: layer 1's enable checks the layer itself (`IsLayer1ColorCalcEnabled`) (i);
- the back screen uses its own colour calculation ratio (j);
- LNCL/BACK and the RBG line colours are per VDP line (field line under interlace), and display-off lines use the
  latched border colour mode with the back colour as last computed (k, t);
- line colour screen reads use the output position;
- transparent meshes: only normal mesh pixels are inserted; the mesh layer's colour calculation uses the sprite enable
  and condition with the mesh pixel's own colour MSB (l; software fixed on master in 7d1cb66);
- the sprite layer's colour offset enable and select as software;
- no first-interlaced-frame duplication: Ymir's irstInterlacedFrame (copying the row into the other field on the first
  frame after switching to interlace with deinterlacing off) is removed, since software clears the composite on a
  resolution change instead and the front half never sets the bit.

## Documented exceptions

Cases where the GPU output intentionally differs from software (software stale or ambiguous) are listed, with their
tests, in the design doc (`docs/superpowers/specs/2026-10-24-vulkan-gpu-renderer-design.md`, stage 1): U2 (sprites in
exclusive-monitor modes), X1 (the alternate field in exclusive-monitor modes under deinterlacing) and W2-W5 (character
delay / window / mosaic edge cases), each a `[!shouldfail]` scene named
"exception <id>", with a must-pass companion ("exception <id> is confined ...") that pins the difference to the pixels
the exception describes.
