# src/gpu/gl - the OpenGL renderer's library (brimir-gl)

The foundation of the OpenGL 4.3 renderer (design: `docs/superpowers/specs/2026-12-11-opengl-renderer-design.md`;
stage 2's decisions: `2026-12-13-opengl-stage2-decisions.md` beside it). Built when `BRIMIR_OPENGL` is on: the default
on Windows x64 and Linux x64/arm64, off elsewhere (Android, macOS, 32-bit). It links no GL library; consumers get
`BRIMIR_OPENGL=1` through it, as `brimir-gpu` gives `BRIMIR_VULKAN=1`. The two options are independent.

**Stage.** Stage 2a: the library, the generated GLSL and their tests (one of them runs the frame output program on GL
against the software bridge). The renderer itself is not here yet: no GL back half (VDP2 or VDP1), no libretro output,
and the core does not link `brimir-gl`. Stage 2b brings VDP2 on GL (VDP1 in software), 2c the core on GL (`GlOutput`,
the libretro side, the test host).

| File | Holds |
|---|---|
| `gl_functions.hpp/.cpp` | `GlFunctions`: every GL function the renderer uses (`BRIMIR_GL_FUNCTIONS`), loaded per context |
| `gl_context_probe.hpp/.cpp` | `GlContextCurrent()`: is any GL context current on this thread |
| `gl_version.hpp/.cpp` | the baseline: OpenGL 4.3 core and `kRequiredGlLimits`; `UnmetGlRequirement` names the first miss |
| `gl_program.hpp/.cpp` | `GlProgram`: a compute program from a generated `GlProgramSource`, bound by Vulkan binding |
| `gl_program_list.hpp` | every generated program the renderer runs (the set the limit minimums come from) |
| `headless_gl_context.hpp/.cpp` | `brimir-gl-headless`: GL 4.3 core contexts with no window, for tests and tools |

## The loader rule

GL is reached only through a `GlFunctions` table, loaded with `GlFunctions::Load` from the frontend's
`get_proc_address` (or a headless context's). The Khronos headers (`vendor/OpenGL-Registry/BRIMIR_VENDOR.md`) give
types and `PFNGL...PROC` typedefs, never prototypes: `gl_functions.hpp` is the only file that includes
`<GL/glcorearb.h>`, and it refuses `GL_GLEXT_PROTOTYPES`. To use a new function, add one line to `BRIMIR_GL_FUNCTIONS`
(in its area); never call GL any other way, never link `opengl32`, `libGL` or `libEGL` into `brimir-gl`. Every function
in the list is required: a context missing one is refused. Every one must be core in OpenGL 4.3: a `[gl-loader]` test
checks the list against the vendored `glcorearb.h`. On Windows the GL 1.1 functions, which `wglGetProcAddress` does
not answer, come from `opengl32.dll`'s exports. Write GL callbacks with `BRIMIR_GL_APIENTRY`.

## The probe

`GlContextCurrent()` loads nothing: on Windows it asks `opengl32.dll`'s `wglGetCurrentContext` only when the process
has the DLL loaded already (`GetModuleHandle`), on Linux `eglGetCurrentContext` and `glXGetCurrentContext` through
`dlsym(RTLD_DEFAULT, ...)`. The GL back half's teardown uses it from stage 2b on, to delete GL objects only with a
context current. Other platforms do not compile until their query is added.

## Headless contexts (tests and tools only)

`brimir-gl-headless` is never linked into the core, which gets its context from the frontend. Windows: a hidden window
and WGL (links `opengl32`). Linux: `libEGL.so.1` through `dlopen` and Mesa's surfaceless platform. Both ask for a 4.3
core debug context, load the functions and check `UnmetGlRequirement`; `Create` returns null with the reason otherwise.

The `[gl]` tests (`tests/unit/test_gl_*.cpp`, `gl_test_context.hpp`) need such a context and SKIP without one (CI's
Windows runner has only GDI Generic OpenGL 1.1); with `BRIMIR_REQUIRE_GL=1` they FAIL instead, and FAIL too on a
context without the debug flag. Any error the debug output or `glGetError` reports fails the test. `[gl-loader]`
needs no GL. CI's `gl-llvmpipe` job runs both on Mesa llvmpipe (`LIBGL_ALWAYS_SOFTWARE=1`), once more with
`MESA_GL_VERSION_OVERRIDE=4.3 MESA_EXTENSION_OVERRIDE=-GL_ARB_buffer_storage` for the plain 4.3 path, without Mesa's
shader cache (`MESA_SHADER_CACHE_DISABLE=true`), so every program is compiled there again.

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
