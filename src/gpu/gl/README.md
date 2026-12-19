# src/gpu/gl - the OpenGL renderer's library (brimir-gl)

The foundation of the OpenGL 4.3 renderer (design: `docs/superpowers/specs/2026-12-11-opengl-renderer-design.md`;
stage 2's and stage 3's decisions: `2026-12-13-opengl-stage2-decisions.md` and `2026-12-17-opengl-stage3-decisions.md`
beside it). Built when `BRIMIR_OPENGL` is on: the default on Windows x64 and Linux x64/arm64, off elsewhere (Android,
macOS, 32-bit). It links no GL library; consumers get `BRIMIR_OPENGL=1` through it, as `brimir-gpu` gives
`BRIMIR_VULKAN=1`. The two options are independent.

**Stage.** Stage 3a: VDP1 on the GPU at the renderer level. `GlVDPRenderer` renders VDP2 on the GPU through the GL
back half (`Vdp2GlBackend`), and VDP1 in software or, in Gpu mode, on the GPU through the GL VDP1 back half
(`Vdp1GlBackend`, below), at internal resolution 1x only. The core still sets VDP1 to software on OpenGL
(`sync_gl_vdp_renderer` in `src/libretro/libretro.cpp`) until stage 3b turns it on. Since stage 2c the core runs the
renderer in a libretro frontend: `brimir_renderer = opengl` asks for a GL 4.3 core context when the frontend's
preferred context is `OPENGL_CORE` or `OPENGL` (RetroArch's `glcore` driver, the one to use, or its `gl` driver; never
a driver switch), `CoreWrapper::InstallGlRenderer` installs the renderer (the same install path as Vulkan's), and
`GlOutput` (`src/libretro/libretro_gl.*`) presents through the frontend's framebuffer. The core links `brimir-gl` but
no GL library (CI checks the core's imports: `dumpbin /dependents` on Windows, `readelf -d` on Linux).

| File | Holds |
|---|---|
| `gl_functions.hpp/.cpp` | `GlFunctions`: every GL function the renderer uses (`BRIMIR_GL_FUNCTIONS`), loaded per context |
| `gl_context_probe.hpp/.cpp` | `GlCurrentContextHandle()`, `GlContextId`: the current context, and whether it is ours |
| `gl_version.hpp/.cpp` | the baseline: OpenGL 4.3 core and `kRequiredGlLimits`; `UnmetGlRequirement` names the first miss |
| `gl_program.hpp/.cpp` | `GlProgram`: a compute program from a generated `GlProgramSource`, bound by Vulkan binding |
| `gl_program_list.hpp` | every generated program the renderer runs (the set the limit minimums come from) |
| `headless_gl_context.hpp/.cpp` | `brimir-gl-headless`: GL 4.3 core contexts with no window, for tests and tools |
| `gl_vdp_renderer.hpp/.cpp` | `GlVDPRenderer`: `GpuVdpRendererCore`'s back-half hooks on GL; VDP1 software or GPU, 1x |
| `vdp2_gl_backend.hpp/.cpp` | `Vdp2GlBackend`: the VDP2 back half (its GL resources; `Record` replays a frame) |
| `vdp1_gl_backend.hpp/.cpp` | `Vdp1GlBackend`: the VDP1 back half (its GL resources; `Record` issues an op list) |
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
attaches again. `context_destroy` (`glFinish`, the renderer detached and its back halves deleted, the output's objects
deleted) keeps the renderer installed for the next `context_reset`. `GlOutput::AbandonRenderer` forgets the renderer
alone, with no GL call, for an unload whose `context_destroy` did not come.

With VDP1 on the GPU `GlOutput` meets the duties the core puts on an owner (plan 3b, decisions 2-4 and 6-8;
`libretro_gl.hpp` has the details):

- Three frame contexts (`GlOutput::kFrameContexts`) and a round-robin counter: every record call (a shown frame, a
  hidden frame, the ops-only record) takes the next one, so the ops-only record never waits for the frame record of
  the same run. The renderer's sync context is the fourth.
- `BeginRun` polls the readbacks (`PollVdp1Readbacks`, no wait). `FinishRun`, at the end of every `retro_run`, takes a
  frame a sync submit recorded (it is in the composite), records the VDP1 work no frame record took (the ops-only
  record) and then leaves the neutral bindings, also after a sync submit no present reset after (any whose work was
  recorded, `GlVDPRenderer::SyncRecordCalls`); a run with nothing to do makes no GL call. A save between runs then only
  waits for fences. A detach with VDP1 on the GPU on our context, and a drop after such a sync submit, leave the
  neutral bindings too.
- The sync gate (`SetSyncSubmitGate`) answers `SetGpuWorkAllowed` (inside `retro_run` and the context callbacks) and
  counts each refusal as the output's. It is installed before the attach and cleared after every detach (whose sync
  needs it) and abandon.
- A fence wait that fails (`GlVDPRenderer::FenceWaitFailed`: 10 s, or `GL_WAIT_FAILED`; a hung GPU) drops the renderer
  as for a lost context (`AbandonContext`, no GL call), logged once at ERROR, checked in `BeginRun`, `FinishRun` and
  before and after every record call; `RendererLost()` (and `AttachRenderer` refused) until the next `context_reset`.
  So a hang costs one stall.
- At every detach of a renderer with VDP1 on the GPU (not at an abandon) the two lines of
  `gpu/common/vdp1_sync_summary.hpp`, byte for byte the Vulkan output's (`VDP1 on the GPU: N ops-only submits, ...`
  and `VDP1 state loads ...`), with the output's ops-only records and refusals since the attach. GL has no N x line.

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
save or system directory. `GlOutput::AttachRenderer` times `GlVDPRenderer::AttachContext`; in Gpu VDP1 mode the VDP1
back half is created, and its programs compiled, inside that call, so the line then reads `OpenGL programs compiled
in T ms (frame output and blit F ms, VDP2 renderer V ms, VDP1 renderer W ms)`, W being
`GlVDPRenderer::Vdp1CompileSeconds()` and V the rest of the attach. With VDP1 in software the line is the one above.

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
`eglGetCurrentContext` and then `glXGetCurrentContext` through `dlsym(RTLD_DEFAULT, ...)`. When those answer no context
(a frontend that loads its GL library privately, so its symbols are not in global scope), it asks the same query taken
from the frontend's `get_proc_address` (`SetGlContextProbeProcAddress`, looked up once when it is set: the first of
`eglGetCurrentContext`, `glXGetCurrentContext` and, on Windows, `wglGetCurrentContext` it answers, and only that one,
since Mesa's `eglGetProcAddress` answers a GL dispatch stub for `glXGetCurrentContext`; decision 22 of the stage 3
addendum). Other platforms do not compile until their query is added.

The identity (`GlContextId`): the three classes that call GL outside `retro_run` only on their own context
(`GlVDPRenderer`, `Vdp1GlBackend`, `Vdp2GlBackend`) take `CurrentGlContextId()` at their creation, the current handle
and the creating thread, and test it with `IsCurrentGlContext`, step by step:

1. With a handle: the context is ours when the current handle equals it.
2. Without one (the probe found none at the creation, the frontend's `get_proc_address` included): it is ours when the
   call runs on the creating thread, the one that ran `context_reset`, whatever is current there. That is what a
   frontend that runs the core on one thread gives (RetroArch does, decision 25); the renderer logs it once,
   `OpenGL: the current GL context could not be identified (no context function found); GL work outside retro_run is
   limited to the thread that ran context_reset`.
3. A default identity (none taken, or forgotten) is never current.

Each GL back half deletes its GL objects only while its context is current (the renderer's VDP1 hooks check it too:
"VDP1 on the GPU", below). `GlFrameOutput` and `GlBlit` compare the handle alone. The check cannot tell a new context
that has a lost one's handle value: after a context loss (a `context_reset` without `context_destroy`) the objects are
abandoned first (`GlVDPRenderer::AbandonContext`, `GlOutput::ContextReset`). The fallbacks are unverified on a Linux
frontend (the headless tests hide the platform symbols and stand in for the frontend's `get_proc_address`).

## Headless contexts (tests and tools only)

`brimir-gl-headless` is never linked into the core, which gets its context from the frontend. Windows: a hidden window
and WGL (links `opengl32`). Linux: `libEGL.so.1` through `dlopen` and Mesa's surfaceless platform. Both ask for a 4.3
core debug context, load the functions and check `UnmetGlRequirement`; `Create` returns null with the reason otherwise.

The `[gl]` tests (`tests/unit/test_gl_*.cpp`, `gl_test_context.hpp`) need such a context and SKIP without one (CI's
Windows runner has only GDI Generic OpenGL 1.1); with `BRIMIR_REQUIRE_GL=1` they FAIL instead, and FAIL too on a
context without the debug flag. Any error the debug output or `glGetError` reports fails the test. `[gl-loader]`
needs no GL. CI's `gl-llvmpipe` job runs both on Mesa llvmpipe (`LIBGL_ALWAYS_SOFTWARE=1`), once more with
`MESA_GL_VERSION_OVERRIDE=4.3 MESA_EXTENSION_OVERRIDE=-GL_ARB_buffer_storage` for the plain 4.3 path, without Mesa's
shader cache (`MESA_SHADER_CACHE_DISABLE=true`), so every program is compiled there again. The scenes in that run
(below) get a fresh, empty cache of their own instead (`MESA_SHADER_CACHE_DIR`, shared by the VDP2 scenes and then the
scenes with VDP1 on the GPU): each program compiled once under 4.3.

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
(a scene at a higher internal resolution SKIPs). The scenes with a Vulkan-only option (`SkipVulkanOnlyOptions`:
`dropFrame`, the Vulkan frame hooks `beforeFrame`/`afterFrame`, `gpuMilliseconds`, `vdp1Upscaling`,
`nativeSpriteLayers`, `nxInspect`) SKIP too, or are not built without Vulkan. The scenes also run on GL with VDP1 on
the GPU ("VDP1 on the GPU", below).

The uploads: each `Record` re-specifies one arena buffer (`glBufferData(nullptr)`, buffer orphaning: the commands
issued before keep its old storage), fills it with `glBufferSubData` and copies from it with `glCopyBufferSubData`.
The back half logs `OpenGL VDP2 uploads: buffer orphaning` with its first `Record`, as information (`SetInfoLog`: the
core logs it at INFO; the failures' sink without one, stderr without either).
`gl-llvmpipe` runs the scenes in both of its steps, each failing unless the summary shows exactly 7 skipped cases (the
2x, 3x and 4x ones); the plain 4.3 one also fails if that line is missing from the output or its shader cache holds no
file (the cache is checked to be enabled, not that a program was read back from it).

## VDP1 on the GPU

The renderer runs VDP1 in the mode the caller set before `AttachContext` (`SetVdp1Mode`; Software until set); the
attach forces none. In Gpu mode the attach creates the VDP1 back half on its context, which compiles VDP1's programs
then, and takes our context's identity (`CurrentGlContextId()`: its handle, or the attaching thread when none is
found; "The probe", above). The core keeps setting Software on OpenGL until stage 3b, so for now only the tests run it.

The block size: VDP1's fragment buffer, bound whole, needs a `GL_MAX_SHADER_STORAGE_BLOCK_SIZE` of 32 MiB
(`Vdp1GlBackend::kRequiredStorageBlockSize`), above GL 4.3's guaranteed 16 MiB; `kRequiredGlLimits` stays at VDP2's.
`Vdp1GlBackend::CheckLimits` reads it before anything is built. Below it the attach logs, once per renderer, `VDP1 on
the GPU needs GL_MAX_SHADER_STORAGE_BLOCK_SIZE of 33554432 bytes; this context has <N>: VDP1 stays in software`, the
core logs `VDP1 on the GPU unavailable; VDP1 stays in software`, and VDP2 stays on the GPU. A back half that cannot be
created (out of memory) leaves VDP1 in software the same way.

The back half's resources: the ten native programs (raster, batch_range, bucket, bucket_sums, scatter, resolve,
erase, fb_write_mark, fb_write, fb_write_clear) and eleven storage buffers of the sizes `Vdp1VulkanBackend` allocates
(67.8 MiB in all, `GL_DYNAMIC_COPY`, zeroed at creation). FBRAM is not one of them: it is the VDP2 back half's sprite
framebuffer (`SpriteFBBuffer`), made external at the attach (`SetSpriteFBExternal`) so that VDP2's zero fill does not
wipe the first record's FBRAM upload; leaving Gpu mode re-arms the fill.

Records: GL executes work in the order it is issued, so a record call issues it at once, in the order of Vulkan's
native path, with Vulkan's barriers as `glMemoryBarrier` bits (`SHADER_STORAGE | COMMAND` after every pass; none
before a copy over what earlier passes read: GL orders the copy after the reads). Each pass binds its program and every
storage buffer it reads, so a frontend's leftovers do not matter; a record call leaves `GL_COPY_READ_BUFFER`,
`GL_COPY_WRITE_BUFFER` and `GL_DISPATCH_INDIRECT_BUFFER` unbound.

Uploads: one arena of VDP1's own (not VDP2's), re-specified per `Record` and `RecordFbramUpload` call with
`glBufferData(nullptr, GL_STREAM_DRAW)` at the largest size so far (orphaning), filled with `glBufferSubData` and
copied out with `glCopyBufferSubData`. All or nothing: when the arena cannot grow, nothing is issued (`OpenGL VDP1: the
upload arena of N KiB could not be allocated (GL_OUT_OF_MEMORY)...`, logged once until a call succeeds).

Readbacks: per context a 2 MiB `GL_STREAM_READ` buffer, created at the context's first readback, mapped by the first
`Vdp1ReadbackData` after a readback (the core asks once the context's fence has signaled), and unmapped by that
context's next `Vdp1BeginContext`, before any copy into it and at destruction: no persistent map.

Fences: one `GLsync` per context (the frame contexts and the sync context), made with `glFenceSync` + `glFlush` after
a record call in which the back half's `BeginContext` succeeded for that context (`Vdp1BeginContext` answered true),
and passed to `Submitted` as its `GpuFence`; deleted at the context's next `Vdp1BeginContext` (the sync context's at
the next sync submit), and every one at the detach and at destruction. A wait polls `glClientWaitSync` in 100 ms steps,
10 s at most, then fails. When `glFenceSync` returns no fence (a lost context), the renderer calls `glFinish` and
reports `GpuFence::None` (the work has completed); a sync submit then calls `glFinish` and answers `Completed`.

Sync submits (a CPU read of newer sprites, a save): refused (`NotIssued`, nothing recorded) unless the gate
(`SetSyncSubmitGate`) allows GPU work and our context is current; else issued and waited for: `Completed`, or
`IssuedIncomplete` with its fence when the wait fails (the work is never replayed). `GlOutput` sets the gate from its
"GPU work allowed" flag (`GlOutput`, above). A wait that fails leaves `FenceWaitFailed()` set until the next attach.

The context rule: "our context" is the one current at the attach that created the VDP1 back half, by its identity
(`GlContextId`, "The probe", above): its handle or, when the probe found none, the thread that ran the attach. The
hooks the core can call outside `retro_run` and the context callbacks (`FenceSignaled`, `WaitFence`,
`Vdp1ReadbackData`, `SubmitSync`, `Vdp1DestroyBackend`: a save, a destructor) make no GL call unless it is current
(`IsCurrentGlContext`); otherwise they answer false, false, null, `NotIssued`, and forget the objects. With a
thread-only identity they work on that thread and refuse on any other. `AbandonContext` forgets the fences, both back
halves' objects and our context's identity without a GL call. `gl_vdp_renderer.hpp` and `vdp1_gl_backend.hpp` have the
details.

The scenes: with `BRIMIR_VDP1_MODE=gpu`, every native VDP1 and VDP2 scene compares the GL renderer's FBRAM (read back
from the sprite framebuffer) and frames with software's. The cases that stay Vulkan-only SKIP naming the reason, or are
not built without Vulkan: N x (stage 4), a dropped command buffer (GL never drops one), Vulkan memory types. The random
tables run 10 seeds on llvmpipe (a CPU device, as lavapipe), 40 elsewhere. ctest's `brimir_tests_gl_vdp1` runs them,
counted as skipped without a 4.3 context as above. By hand:

```sh
BRIMIR_SCENE_API=gl BRIMIR_VDP1_MODE=gpu BRIMIR_REQUIRE_GL=1 \
  ./build/bin/brimir_tests "[gpu][vdp2][scene],[gpu][vdp1][scene]"
```

The pipelined mode (`BRIMIR_SCENE_PIPELINED=1`; ctest's `brimir_tests_gl_vdp1_pipelined`) drops the `glFinish` after
each submit: the waits left are the maps of the composite and FBRAM reads and the core's own fence polls and waits.
The scenes read FBRAM after every frame, so little work overlaps in them; the case "GPU VDP1 scene: pipelined frames
with VDP1 work in flight equal software at the end" compares only at the end and, on a GPU, requires records issued
while another context's VDP1 work runs (about 515 of 640 on an AMD RX 9060 XT). llvmpipe executes work at issue, so
there it only reports the count. That is the evidence for the barriers across frames.

`gl-llvmpipe` runs the set in both of its steps, after the VDP2 scenes, each failing unless the summary shows exactly 9
skipped cases (the 7 above and two cases whose N 2 section SKIPs). The host checks there use the stand-in BIOS, which
draws no VDP1, so the VDP1 pictures through the core are checked locally.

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
