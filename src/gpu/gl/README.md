# src/gpu/gl - the OpenGL renderer's library (brimir-gl)

The foundation of the OpenGL 4.3 renderer (design: `docs/superpowers/specs/2026-12-11-opengl-renderer-design.md`;
stage 2's decisions: `2026-12-13-opengl-stage2-decisions.md` beside it). Built when `BRIMIR_OPENGL` is on: the default
on Windows x64 and Linux x64/arm64, off elsewhere (Android, macOS, 32-bit). It links no GL library; consumers get
`BRIMIR_OPENGL=1` through it, as `brimir-gpu` gives `BRIMIR_VULKAN=1`. The two options are independent.

**Stage.** Stage 2c: the core on GL. `GlVDPRenderer` renders VDP2 on the GPU through the GL back half
(`Vdp2GlBackend`), VDP1 in software, at internal resolution 1x only, and the core runs it in a libretro frontend:
`brimir_renderer = opengl` asks for a GL 4.3 core context when the frontend's preferred context is `OPENGL_CORE` or
`OPENGL` (RetroArch's `glcore` driver, the one to use, or its `gl` driver; never a driver switch),
`CoreWrapper::InstallGlRenderer` installs the renderer (the same install path as Vulkan's), and `GlOutput`
(`src/libretro/libretro_gl.*`) presents through the frontend's framebuffer. The core links `brimir-gl` but no GL
library (CI checks the core's imports: `dumpbin /dependents` on Windows, `readelf -d` on Linux).

| File | Holds |
|---|---|
| `gl_functions.hpp/.cpp` | `GlFunctions`: every GL function the renderer uses (`BRIMIR_GL_FUNCTIONS`), loaded per context |
| `gl_context_probe.hpp/.cpp` | `GlCurrentContextHandle()`: which GL context is current on this thread, if any |
| `gl_version.hpp/.cpp` | the baseline: OpenGL 4.3 core and `kRequiredGlLimits`; `UnmetGlRequirement` names the first miss |
| `gl_program.hpp/.cpp` | `GlProgram`: a compute program from a generated `GlProgramSource`, bound by Vulkan binding |
| `gl_program_list.hpp` | every generated program the renderer runs (the set the limit minimums come from) |
| `headless_gl_context.hpp/.cpp` | `brimir-gl-headless`: GL 4.3 core contexts with no window, for tests and tools |
| `gl_vdp_renderer.hpp/.cpp` | `GlVDPRenderer`: `GpuVdpRendererCore`'s back-half hooks on GL; VDP1 in software, 1x |
| `vdp2_gl_backend.hpp/.cpp` | `Vdp2GlBackend`: the VDP2 back half (its GL resources; `Record` replays a frame) |
| `gl_frame_output.hpp/.cpp` | `GlFrameOutput`: the presented frame, an `r32ui` texture; `DrawCrosshairs` |
| `gl_blit.hpp/.cpp` | `GlBlit`: the hand-written GLSL 330 draw of that texture into the frontend's framebuffer, flipped |
| `gl_state.hpp/.cpp` | `ResetToNeutral`, `ResetBindingsToNeutral`: the state the core leaves the frontend; `SetClientUnpack` |

`GlOutput` and `RequestGlContext` (the libretro side) are in `src/libretro/libretro_gl.hpp/.cpp`, outside this
library.

## Presenting a frame

`GlFrameOutput` holds the frame the core presents in one `r32ui` texture of exactly the output size (packed XBGR, row 0
at the top; reallocated when the size changes). Three ways in: `Run`, the generated `cs_frame_output` pass (crop and
rotation, `MakeFrameOutputParams`' push block) on the renderer's composite; `RunRaw`, a software frame
(`CoreWrapper::RawFrame`) put into the output's own storage buffer and run through the same pass, as Vulkan's
`FramePresenter` does; `Upload`, a frame the bridge has already cropped and rotated on the CPU, with `glTexSubImage2D`
(no compute: the GL 3.3 path). `DrawCrosshairs` writes the light gun crosshairs into the texture. `GlBlit` then draws
it into `get_current_framebuffer()`: a full-screen triangle whose fragment shader `texelFetch`es the texel and unpacks
XBGR to RGBA. Its GLSL (`#version 330 core`) is the one GLSL not generated from the HLSL: it holds no emulation logic.
The core sets `bottom_left_origin`, so the blit flips (framebuffer row y gets the frame's row h - 1 - y).

## `GlOutput`: modes, the state contract, context loss

`context_reset` loads the functions through the frontend's `get_proc_address` in the loader's two tiers and picks a
mode (`GlOutputMode`):

- `Compute`: every GL 4.x function loaded, `UnmetGlRequirement` empty, and the frame output pass and the blit built.
  The renderer attaches (`GlVDPRenderer::AttachContext`); its frames go through `Run`, the software renderer's (when
  the renderer is not active) through `RunRaw`.
- `DrawOnly`: GL 3.3 or later (either profile) without compute (older, a limit short, a 4.x function missing): the
  software renderer, its frames uploaded (`Upload`) and drawn by the blit, with GL 3.3 functions alone. Logged once
  with the reason (`using draw-only frame output`) and named in the device report.
- `None`: no context the core can draw with (below 3.3, or the blit does not build): nothing is presented and the
  frontend repeats its last frame (`OpenGL context unusable, no frames presented`).

The GL state contract (decision 5): the frontend shares the context with no state isolation. The core sets what each
draw and pass needs whatever the frontend left, and after its frame work leaves the neutral state of
`ResetToNeutral`: no program; `GL_TEXTURE0` active with units 0-7 empty (textures and samplers); in `Compute` mode
image units and storage buffer bindings 0-7 empty; no buffer on the generic bindings; vertex array 0; the framebuffer
it drew into bound (libretro's contract); scissor, blend, depth, cull, stencil, dither, sRGB writes and rasterizer
discard off; colour writes on; the viewport the blit set; the pixel unpack state at GL's initial values after a frame
that uploaded (the pack state untouched). A frame that stops before the blit (a hidden frame, a failed pass or upload)
binds no framebuffer (`ResetBindingsToNeutral`); a failed blit binds it all the same. Polygon mode, logic op, clip
distances and the sample mask are neither set nor reset: a frontend is expected not to leave them set (RetroArch's
`glcore` leaves none). `libretro_gl.hpp` has the full list, and a `[gl]` test reads the state back after a frame. Error
flags (decision 10): flags left set before the core's frame work (by the frontend or anything else on the context) are
taken then (and logged once per context), so its own out-of-memory checks see only theirs.

Context loss (decision 6): a `context_reset` with no `context_destroy` before it means the old context is gone and the
new one may have its handle value, so nothing is deleted: the renderer's `AbandonContext()` first, then the output's
objects (`GlFrameOutput::Abandon`, `GlBlit::Abandon`), before anything is made on the new context; then the renderer
attaches again. `context_destroy` (`glFinish`, the renderer detached and its back half deleted, the output's objects
deleted) keeps the renderer installed for the next `context_reset`.

## The host checks

`brimir_vkhost --opengl` plays RetroArch's `glcore` driver with a headless context of its own and counts what the core
must not do (GL calls outside `retro_run` and the context callbacks, draws or frontend framebuffer binds in hidden
frames, debug-output errors, GL 4.x calls under `--fake-gl-version` below 4.3); `tools/README.md` ("OpenGL host").
The ctest entry `brimir_vkhost_opengl` (`tests/gl_checks.cmake`) runs the design's frontend situations on the BIOS
menu against software: a plain run, `--compare opengl`, a refused context, another video driver, `--fake-gl-version`
3.3 (`DrawOnly`) and 2.1 (`None`), driver reinits and context losses (also with hidden frames), hidden frames,
run-ahead, rollback, state round trips, a PAL and an NTSC disc's frame rate at load (no `SET_SYSTEM_AV_INFO`) and
states across renderers. It needs the BIOS, so it runs locally (and at a stage's exit check) with
`BRIMIR_REQUIRE_GL=1`; it skips without the BIOS, as in CI. CI's `gl-llvmpipe` job runs the same script and
`tests/gl_smoke.sh` with a stand-in BIOS (`tests/stub_ipl.py`: one red screen), which checks the situations and the
counters but not the VDP2 picture; `DrawOnly`/`None` are also pinned by the `[gl]` cases with fake version strings
(`tests/unit/test_libretro_gl.cpp`).

## Compile time

`context_reset` compiles and links every program once and logs `OpenGL programs compiled in T ms (frame output and
blit F ms, VDP2 renderer V ms)`. Measured at stage 2 (`tools/perf/regression_gate.md`, "Compile time of
`context_reset`"): on an AMD RX 9060 XT about 1.25 s cold (the VDP2 renderer's programs about 1.15 s of it) and
0.13-0.15 s warm; on llvmpipe 0.31-0.33 s cold and 0.03-0.04 s warm. The AMD driver caches per executable (the
frontend's) and per set of programs, so a frontend pays the cold time on its first content load with the core, and
again after a core update that changes the programs (that case was not measured). Accepted for stage 2. Open item
for stage 4: a program-binary cache (`glGetProgramBinary`, keyed on the driver and the programs) in the frontend's
save or system directory.

## The loader rule

GL is reached only through a `GlFunctions` table, loaded with `GlFunctions::Load` from the frontend's
`get_proc_address` (or a headless context's). The Khronos headers (`vendor/OpenGL-Registry/BRIMIR_VENDOR.md`) give
types and `PFNGL...PROC` typedefs, never prototypes: `gl_functions.hpp` is the only file that includes
`<GL/glcorearb.h>`, and it refuses `GL_GLEXT_PROTOTYPES`. To use a new function, add one line to `BRIMIR_GL_FUNCTIONS`
(in its area, with its tier); never call GL any other way, never link `opengl32`, `libGL` or `libEGL` into `brimir-gl`.
Two tiers: a function of GL 3.3 or earlier (tier 33) is required, a context missing one is refused; a GL 4.x function
(tier 43) is needed only by the compute passes, and a context missing one can still present (`ComputeLoaded()` false).
Every one must be core in OpenGL 4.3, in the tier of its version: a `[gl-loader]` test checks the list against the
vendored `glcorearb.h`. On Windows the GL 1.1 functions, which `wglGetProcAddress` does not answer, come from
`opengl32.dll`'s exports. Write GL callbacks with `BRIMIR_GL_APIENTRY`.

## The probe

`GlCurrentContextHandle()` (and `GlContextCurrent()`, whether it is non-null) loads nothing: on Windows it asks
`opengl32.dll`'s `wglGetCurrentContext` only when the process has the DLL loaded already (`GetModuleHandle`), on Linux
`eglGetCurrentContext` and then `glXGetCurrentContext` through `dlsym(RTLD_DEFAULT, ...)`. The GL back half records the
handle at its creation and deletes its GL objects only while that context is current. The check cannot tell a new
context that has a lost one's handle value: after a context loss (a `context_reset` without `context_destroy`) the
objects are abandoned first (`GlVDPRenderer::AbandonContext`, `GlOutput::ContextReset`). Other platforms do not compile
until their query is added.

## Headless contexts (tests and tools only)

`brimir-gl-headless` is never linked into the core, which gets its context from the frontend. Windows: a hidden window
and WGL (links `opengl32`). Linux: `libEGL.so.1` through `dlopen` and Mesa's surfaceless platform. Both ask for a 4.3
core debug context, load the functions and check `UnmetGlRequirement`; `Create` returns null with the reason otherwise.

The `[gl]` tests (`tests/unit/test_gl_*.cpp`, `gl_test_context.hpp`) need such a context and SKIP without one (CI's
Windows runner has only GDI Generic OpenGL 1.1); with `BRIMIR_REQUIRE_GL=1` they FAIL instead, and FAIL too on a
context without the debug flag. Any error the debug output or `glGetError` reports fails the test. `[gl-loader]`
needs no GL. CI's `gl-llvmpipe` job runs both on Mesa llvmpipe (`LIBGL_ALWAYS_SOFTWARE=1`), once more with
`MESA_GL_VERSION_OVERRIDE=4.3 MESA_EXTENSION_OVERRIDE=-GL_ARB_buffer_storage` for the plain 4.3 path, without Mesa's
shader cache (`MESA_SHADER_CACHE_DISABLE=true`), so every program is compiled there again. The VDP2 scenes in that run
(below) get a fresh, empty cache of their own instead (`MESA_SHADER_CACHE_DIR`): each program compiled once under 4.3.

## The VDP2 scenes on GL

`tests/unit/test_gpu_vdp2_scenes.cpp` compares the GPU renderer with the software one scene by scene, on the API
`BRIMIR_SCENE_API` selects (`vulkan` or `gl`; unset: Vulkan when it is built, else GL). On GL (`GlSceneGpu`,
`tests/unit/scene_gpu_gl.cpp`) a headless context hosts a `GlVDPRenderer`. ctest's `brimir_tests_gl_vdp2_scenes` runs
them so, and counts as skipped when every case SKIPs for want of a 4.3 context (CI's `test-windows`, and its
`test-linux-x64`, which installs no Mesa EGL). By hand:

```sh
BRIMIR_SCENE_API=gl BRIMIR_REQUIRE_GL=1 ./build/bin/brimir_tests "[gpu][vdp2][scene]"
```

Two differences from Vulkan: no poisoned layer images (`BRIMIR_VDP2_POISON=1` SKIPs the scenes on GL; the "with poisoned
images" cases SKIP in a build with Vulkan and are not built without it: GL 4.3 has no `glClearTexImage`), and 1x only
(a scene at a higher internal resolution SKIPs). The Vulkan-only scenes (VDP1 on the GPU, dropped frames, FBRAM
checkpoints, timestamps) SKIP too, or are not built without Vulkan.

The uploads: each `Record` re-specifies one arena buffer (`glBufferData(nullptr)`, buffer orphaning: the commands
issued before keep its old storage), fills it with `glBufferSubData` and copies from it with `glCopyBufferSubData`.
The back half logs `OpenGL VDP2 uploads: buffer orphaning` with its first `Record`, as information (`SetInfoLog`: the
core logs it at INFO; the failures' sink without one, stderr without either).
`gl-llvmpipe` runs the scenes in both of its steps, each failing unless the summary shows exactly 7 skipped cases (the
2x, 3x and 4x ones); the plain 4.3 one also fails if that line is missing from the output or its shader cache holds no
file (the cache is checked to be enabled, not that a program was read back from it).

## The GLSL

`src/gpu/shaders/generated_gl/<name>.glsl.h` is generated from the HLSL with the SPIR-V headers, committed, and needs
nothing at build time. After a shader change, regenerate everything with the Vulkan SDK's DXC, spirv-val, spirv-cross
and glslangValidator (`$VULKAN_SDK`, or PATH):

```powershell
cmake -P tools/shaders/build_shaders.cmake                          # write the headers
cmake -DBRIMIR_SHADERS_CHECK=ON -P tools/shaders/build_shaders.cmake  # fail if one is out of date (CI's shaders-check)
```

The header comment of `tools/shaders/build_shaders.cmake` has the details: the per-program binding tables, the
push-constant block as `uniform uvec4 <name>[n]`, the source split into chunks of at most 16,000 bytes.
