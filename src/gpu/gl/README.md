# src/gpu/gl - the OpenGL renderer's library (brimir-gl)

The foundation of the OpenGL 4.3 renderer (design: `docs/superpowers/specs/2026-12-11-opengl-renderer-design.md`;
stage 2's decisions: `2026-12-13-opengl-stage2-decisions.md` beside it). Built when `BRIMIR_OPENGL` is on: the default
on Windows x64 and Linux x64/arm64, off elsewhere (Android, macOS, 32-bit). It links no GL library; consumers get
`BRIMIR_OPENGL=1` through it, as `brimir-gpu` gives `BRIMIR_VULKAN=1`. The two options are independent.

**Stage.** Stage 2b: VDP2 on GL. `GlVDPRenderer` renders VDP2 on the GPU through the GL back half (`Vdp2GlBackend`),
VDP1 in software, at internal resolution 1x only. It is not in the core yet: nothing installs it, there is no libretro
output, and the core does not link `brimir-gl`. Stage 2c brings the core on GL (`GlOutput`, the libretro side, the test
host).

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
The back half logs `OpenGL VDP2 uploads: buffer orphaning` with its first `Record` (on stderr without a log sink).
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
