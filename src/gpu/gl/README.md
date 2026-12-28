# src/gpu/gl - the OpenGL renderer's library (brimir-gl)

The foundation of the OpenGL 4.3 renderer (design: `docs/superpowers/specs/2026-12-11-opengl-renderer-design.md`;
stage 2's, stage 3's and stage 4's decisions: `2026-12-13-opengl-stage2-decisions.md`,
`2026-12-17-opengl-stage3-decisions.md` and `2026-12-19-opengl-stage4-decisions.md` beside it). Built when
`BRIMIR_OPENGL` is on: the default on Windows x64 and Linux x64/arm64, off elsewhere (Android, macOS, 32-bit). It links
no GL library; consumers get `BRIMIR_OPENGL=1` through it, as `brimir-gpu` gives `BRIMIR_VULKAN=1`. The two options
are independent.

**Stage.** Released (plan 4c), with stage 4b's VDP1 upscaling (plan 4b; "VDP1 upscaling (stage 4b)", below) after stage
4a's VDP2 at internal resolution 2x-4x ("Internal resolution 2x-4x", below). `GlVDPRenderer` renders VDP2 on the GPU
through the GL back half (`Vdp2GlBackend`) at internal resolution 1x-4x and, in Gpu mode, VDP1 on the GPU through the GL
VDP1 back half (`Vdp1GlBackend`, below), at the internal resolution too with VDP1 upscaling (`brimir_vdp1_upscaling`,
enabled by default), as on Vulkan. The core sets Gpu mode on OpenGL as on Vulkan (`sync_gl_vdp_renderer` in
`src/libretro/libretro.cpp`; "The core with VDP1 on the GPU", below); VDP1 stays in software with the debug override
`BRIMIR_VDP1_GPU=0` or when the back half cannot be created. Since stage 2c the core runs the renderer in a libretro
frontend: `brimir_renderer = opengl` asks for a GL 4.3 core context when the frontend's preferred context is
`OPENGL_CORE` or `OPENGL` (RetroArch's `glcore` driver, the one to use, or its `gl` driver; never a driver switch),
`CoreWrapper::InstallGlRenderer` installs the renderer (the same install path as Vulkan's), and `GlOutput`
(`src/libretro/libretro_gl.*`) presents through the frontend's framebuffer. The core links `brimir-gl` but no GL library
(CI checks the core's imports: `dumpbin /dependents` on Windows, `readelf -d` on Linux).

| File | Holds |
|---|---|
| `gl_functions.hpp/.cpp` | `GlFunctions`: every GL function the renderer uses (`BRIMIR_GL_FUNCTIONS`), loaded per context |
| `gl_context_probe.hpp/.cpp` | `GlCurrentContextHandle()`, `GlContextId`: the current context, and whether it is ours |
| `gl_version.hpp/.cpp` | the baseline: OpenGL 4.3 core and `kRequiredGlLimits`; `UnmetGlRequirement` names the first miss; `GlMaxInternalScale` |
| `gl_resources.hpp/.cpp` | the helpers the back halves, the frame output and `GlOutput` share (D11): `TakeGlErrors`, `LogGl`, `DeleteOnOwnContext`, `AllocateGlStorage` |
| `gl_program.hpp/.cpp` | `GlProgram`: a compute program from a generated `GlProgramSource`, bound by Vulkan binding |
| `gl_program_list.hpp` | every generated program the renderer runs (the set the limit minimums come from) |
| `headless_gl_context.hpp/.cpp` | `brimir-gl-headless`: GL 4.3 core contexts with no window, for tests and tools |
| `gl_vdp_renderer.hpp/.cpp` | `GlVDPRenderer`: `GpuVdpRendererCore`'s back-half hooks on GL; VDP2 at 1x-4x, VDP1 software or GPU (at N x with VDP1 upscaling) |
| `vdp2_gl_backend.hpp/.cpp` | `Vdp2GlBackend`: the VDP2 back half (its GL resources, at N x the scaled ones and the N x sprite layers; `Record` replays a frame) |
| `vdp1_gl_backend.hpp/.cpp` | `Vdp1GlBackend`: the VDP1 back half (its GL resources, and the N x ones of VDP1 upscaling; `Record` issues an op list) |
| `gl_timestamps.hpp/.cpp` | `GlTimestamps`: spans of `GL_TIMESTAMP` queries, read only once available (`--probe`'s GPU times) |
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
(no compute: the GL 3.3 path). At internal resolution N (`OutputSettings::scale`, at most `kMaxScale` 4) `Run` reads
the N x composite (pitch N * w) and the texture is N x the native output, up to 2816 px a side (a rotated 704 x 512
frame at 4x: 2048 x 2816); `RunRaw` takes native frames only. `DrawCrosshairs` writes the light gun crosshairs into
the texture. `GlBlit` then draws it into `get_current_framebuffer()`: a full-screen triangle whose fragment shader
`texelFetch`es the texel and unpacks XBGR to RGBA. Its GLSL (`#version 330 core`) is the one GLSL not generated from
the HLSL: it holds no emulation logic. The core sets `bottom_left_origin`, so the blit flips (framebuffer row y gets
the frame's row h - 1 - y).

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

Two notes on programs (ruling R13(d) of stage 2c). Between the frame output pass and the blit the core makes no
`glUseProgram(0)`: the blit's `glUseProgram` replaces the pass's program and `ResetToNeutral` after the blit leaves
none, so one there would be optional, with no effect on the state the frontend gets. And Mesa's llvmpipe answers
`glIsProgram` true for the blit's program after its `glDeleteProgram` although no program is in use
(`GL_CURRENT_PROGRAM` 0 at every delete; a standalone repro shows it, and AMD answers false): a Mesa quirk, not a leak
of the core's, so the `[gl]` case that checks `context_destroy` deletes every object checks programs by the deletes it
records (`UndeletedObjects` in `tests/unit/test_libretro_gl.cpp`), the other kinds by `glIs*` too.

Context loss (decision 6): a `context_reset` with no `context_destroy` before it means the old context is gone and the
new one may have its handle value, so nothing is deleted: the renderer's `AbandonContext()` first, then the output's
objects (`GlFrameOutput::Abandon`, `GlBlit::Abandon`), before anything is made on the new context; then the renderer
attaches again. `context_destroy` (`glFinish`, the renderer detached and its back halves deleted, the output's objects
deleted) keeps the renderer installed for the next `context_reset`. `GlOutput::AbandonRenderer` forgets the renderer
alone, with no GL call, for an unload whose `context_destroy` did not come.

With VDP1 on the GPU `GlOutput` meets the duties the core puts on an owner (plan 3b, decisions 2-4 and 6-8;
`libretro_gl.hpp` has the details):

- Three frame contexts (`GlOutput::kFrameContexts`) and a round-robin counter: every record call (a shown frame, a
  hidden frame, `FinishRun`'s record) takes the next one, so `FinishRun`'s record never waits for the frame record of
  the same run. The renderer's sync context is the fourth.
- `BeginRun` polls the readbacks (`PollVdp1Readbacks`, no wait). `FinishRun`, at the end of every `retro_run`, takes a
  frame a sync submit recorded (it is in the composite), records the VDP1 work no frame record took and then leaves
  the neutral bindings, also after a sync submit no present reset after (any whose work was recorded,
  `GlVDPRenderer::SyncRecordCalls`); a run with nothing to do makes no GL call. The record (plan 4b, Task 8b): a frame
  that is still pending, because `PresentRenderer` returned before its record (its texture refused, say), is recorded
  as a hidden frame with every VDP1 op before and after it (`RecordPendingFrame`, as Vulkan's hidden submit at the end
  of a run), and the composite then holds it; without a pending frame the ops go alone (the ops-only record,
  `RecordPendingVdp1Work`, counted as `ops-only submits` in the statistics line). A save between runs then only waits
  for fences. A detach with VDP1 on the GPU on our context, and a drop after such a sync submit, leave the neutral
  bindings too.
- The sync gate (`SetSyncSubmitGate`) answers `SetGpuWorkAllowed` (inside `retro_run` and the context callbacks) and
  counts each refusal as the output's. It is installed before the attach. A detach clears it after `DetachContext`,
  not before, since the detach's sync submit needs it open (plan 3b's decision 4 said "first"; that would refuse the
  sync and leave software older VDP1 framebuffers); an abandon and a drop clear it first.
- A fence wait that fails (`GlVDPRenderer::FenceWaitFailed`: 10 s, or `GL_WAIT_FAILED`; a hung GPU) drops the renderer
  as for a lost context (`AbandonContext`, no GL call), logged once at ERROR, checked in `BeginRun`, `FinishRun` and
  before and after every record call; `RendererLost()` (and `AttachRenderer` refused) until the next `context_reset`.
  Until that drop the renderer itself waits no more: after the first failure every fence wait fails at once, without a
  `glClientWaitSync`, and every sync submit is `NotIssued` without recording (the shared layer then counts a refused
  sync and logs its usual per-wait line). So a hang costs one stall, however many waits a save or the rest of a run
  asks for.
- At every detach of a renderer with VDP1 on the GPU (not at an abandon or a drop) the three lines of
  `gpu/common/vdp1_sync_summary.hpp`, byte for byte the Vulkan output's (`VDP1 on the GPU: N ops-only submits, ...`,
  `VDP1 state loads ...` and, since plan 4b, D13's `VDP1 upscaling: N x sprite frames shown S, hidden H; N x VDP1
  passes shown s, hidden h`), with the output's ops-only records and refusals since the attach; the renderer's counts
  are its own since it was installed (it stays installed across context resets), as Vulkan's. The N x line counts the
  output's record calls since the attach whose VDP2 work decoded the N x sprite surface, and the VDP1 N x passes they
  carried, at Vulkan's points: shown after `PresentRenderer`'s record, hidden after `SubmitHidden`'s and after
  `FinishRun`'s when it issued work.

Context loss and destroy with VDP1 on the GPU (decision 18 of the stage 3 addendum): a loss loses the VDP1 work of the
runs whose readbacks were not merged yet (the shared layer's rule 8). VDP1 continues from the CPU copy as of the last
merge, so frames from the loss on may differ from software's until the game draws them again; `BeginRun`'s poll keeps
that to the work in flight. `gl_checks` allows at most 4 recorded frames, contiguous, from the loss's (the 3 frame
contexts' unmerged runs and the loss frame); every later frame must equal software's. Measured on the BIOS menu, the
same on AMD and llvmpipe: 1 frame for `context_loss` (`--reset-context-at 120`: recorded frame 60 only) and 0 for
`context_loss_hidden` (`--hide-every 2 --reset-context-at 101`: a hidden run redraws before the next shown frame). A
loss logs no statistics line (an abandon). A `context_destroy` reads back first: `glFinish`, then the detach
(`LeaveGpuVdp1`) waits for every context's work, merges the readbacks and makes one Detach sync submit only when
something is still newer on the GPU (`context_destroy` runs in a `GpuWorkScope`, so the gate allows it); every frame
afterwards equals software's. How many Detach syncs depends on where the destroy falls (ruling R-3b-2 of plan 3b: the
same as Vulkan's for each shape). Between runs (`--reset-at`) and at a run's first environment call (`--reset-in-run`,
before any VDP1 op of the run) it is `detaches 0`, since `FinishRun` left nothing newer; after the emulation and before
the present (`--reset-in-present`) it is `detaches 1`, the frame's VDP1 ops pending.

## The core with VDP1 on the GPU (`libretro.cpp`)

The mode (decision 13 of the stage 3 addendum): `sync_gl_vdp_renderer` sets `Vdp1Mode::Gpu` unless
`BRIMIR_VDP1_GPU=0` (`vdp1_mode_requested()`, one function for both APIs; `brimir_vkhost --software-vdp1`) before
`GlOutput::AttachRenderer`, and logs after `OpenGL VDP2 renderer active` either `OpenGL VDP1 renderer active (VDP1 on
the GPU)` (INFO) or, when Gpu was asked for and the renderer has no VDP1 back half, `VDP1 on the GPU unavailable; VDP1
in software` (WARN, Vulkan's sentence; the shared layer has logged `VDP1 on the GPU unavailable; VDP1 stays in
software` before it). `gl_checks` and `tools/perf`'s `Get-PerfGlFallback` parse these lines.

A run: `retro_run` holds a `GpuWorkScope` (so do the context callbacks), which opens the gate (`SetGpuWorkAllowed`).
`prepare_gpu_frame` calls `BeginRun` before the emulation; `present_gl_frame` records the frame (`PresentRenderer`, or
`SubmitHidden` for a frame with video disabled) and then, on every exit while the output is live (a hidden frame, a
frame presented or not), `finish_gl_run`, which calls `FinishRun`: on the shown path after the blit and before
`video_cb`, as Vulkan's end-of-run `SubmitHidden`. `FinishRun` records a frame the present did not record, as a
hidden frame with all its VDP1 ops, else the ops alone (the ops-only record; "`GlOutput`", above). It resets no
framebuffer binding, so the frontend's stays bound for `video_cb`. A `FinishRun` failure that is not a drop is logged
once, `OpenGL frame output failed (VDP1 ops): ...` (`recording a hidden VDP2 frame failed`, Vulkan's text, or
`recording the pending VDP1 ops failed`); this line and the present's own `OpenGL frame output failed: ...` share one
flag, so only the first failure is logged. After a frame the present could not draw that is the present's line when
`FinishRun` records the frame (it then reports no failure); when that record fails, the `(VDP1 ops)` line takes the
flag, as `finish_gl_run` runs before the present logs its line.

The fence-failure drop (decision 6 of plan 3b) reaches the core at three points, and the core switches to the software
renderer with the GL frame output, as for an attach that fails (`switch_from_dropped_gl_renderer`, once per drop):

1. in `BeginRun`, a wait that failed between the runs (a save's): `prepare_gpu_frame` switches before the emulation, so
   the run is emulated in software;
2. in the run's frame record (`PresentRenderer` or `SubmitHidden`: their own reuse waits, or a CPU read's sync submit
   during the emulation): `finish_gl_run` switches after the run;
3. in `FinishRun`: on entry, a CPU read's failed sync wait in a run where no frame record ran (as a hidden run with
   VDP1 work alone, which `SubmitHidden` leaves to `FinishRun`), and after its record, that record's reuse wait:
   `finish_gl_run` switches after the run.

The switch sets `g_glRendererFailed` and the device report's fallback reason (`OpenGL VDP renderer dropped: a GPU fence
wait failed`), and `sync_vdp_renderer()` logs `OpenGL VDP2 renderer off (frame output compute); software renderer`.
The run that dropped logs no error line of its own (`OpenGL frame output failed` is not logged for it), and the drop
logs no statistics line (an abandon). Later frames go through the frame output (`Present`, `RunRaw`) until the next
`context_reset`, which clears both `g_glRendererFailed` and `RendererLost()`. The drop forgets the renderer's GL
objects without a GL call, as a context loss does, so when the wait only timed out and the context lives on they stay
allocated on it until it is destroyed, while the software renderer runs (plan 4a's final review, M8): at 4x with VDP1
upscaling about 322 MiB in VDP2's scaled layers and composite (154 MiB), VDP1's N x buffers (80 MiB) and VDP2's N x
sprite layers (88 MiB), besides the rest of both back halves. The host pins the first point
(`gl_checks`' `fence_failed`: `--fail-serialize-waits` with a save after frame 100; every frame a hardware frame, and
at most 4 contiguous frames from the drop's may differ from software's, as after a context loss: 0 differed when
measured; the save makes `serialize waits 1`, the first failed wait ending the waiting). `GlOutput`'s drop is pinned
by the `[gl]` case "GL output: a fence wait that times out drops the renderer once" (`tests/unit/test_libretro_gl.cpp`:
a `glClientWaitSync` that times out after 50 ms, in the records' reuse waits and in a CPU read's sync submit before a
present), the drop on `FinishRun`'s entry by "GL output: FinishRun drops the renderer on entry after a CPU read's
failed sync wait", and the single stall by "GL output: after a failed fence wait, a save waits no more" and "... CPU
reads in the same run wait no more"; no test drives the core's switch at the other two points.

An unload with no `context_destroy` before it (libretro.h does not order the two; RetroArch destroys first):
`revert_gpu_renderer` calls `GlOutput::AbandonRenderer()` while the output is live, since a renderer identified by its
thread alone ("The probe", below) would pass the context check on that thread whatever is current there.

The statistics lines are logged at every detach of a Gpu-mode renderer, the host's end-of-run `context_destroy`
included, and the compile line names the VDP1 renderer's share ("Compile time", below). On the BIOS menu and on the six
games of `tools/perf` (from boot and from a saved state, against software and against Vulkan; AMD, and the states on
llvmpipe too) the ops-only count was 0 in every run, on OpenGL and on Vulkan alike: no real content has used the
ops-only record yet, so only the `[gl]` cases exercise it. The only sync submits there were Burning Rangers' 240 CPU
reads in its state case, the same count on both APIs.

## Saves with VDP1 on the GPU (`retro_serialize`)

After `FinishRun` every readback is pending and nothing is newer on the GPU, so a save between runs only waits for
fences and maps readback buffers (`PreSaveStateSync`, the shared layer's rule 5); it never records or dispatches. A
sync submit is made only for a save inside `retro_run` with newer GPU data. In `gl_checks` a save after frame 100, the
`rollback` run and a state round trip every frame make serialize waits and maps on the host's context and no other GL
call in `retro_serialize`.

Where saves run (decision 25 of the stage 3 addendum, from a spike on RetroArch 1.22.2, Windows, AMD): every
`retro_serialize_size`, `retro_serialize` and `retro_unserialize` ran on the main thread with the core's own context
current, about 13,000 calls in 30 runs, for saves, loads, rewind, run-ahead and preemptive frames, under `glcore` and
`gl`, with `video_threaded` and `video_shared_context` each on and off, and after a fullscreen context rebuild.
RetroArch turns threaded video off for every hardware-render core, and `glcore` gives the core its own context and
switches back to it after each of its own video calls. So no save is refused in a usual setup. The stage 3b check
with VDP1 on the GPU in RetroArch (on Windows saves and loads, rewind, run-ahead, preemptive frames, the two settings
in all four combinations and fullscreen context rebuilds; on Linux under WSLg saves and loads) logged `refused 0
(output 0)` in every statistics line and no failed readback wait. Run-ahead and preemptive frames serialize every frame
(rewind every `rewind_granularity` frames), so the fence waits and maps are frame time there, as on Vulkan.

The refusal: a save while our context is not current (none, or another: a threaded frontend, a shared context) makes
no GL call. The renderer's fence hooks answer false off our context (decision 5), so the shared layer logs, for every
failed wait (once per pending frame context, at every refused save; `GpuVdpRendererCore::WaitContext`, shared with
Vulkan), `VDP1: waiting for a framebuffer readback failed; the CPU copy stays behind`, then, once per renderer, `VDP1:
the GPU framebuffers could not be read back before a save; a save state fails rather than hold older framebuffers`;
`CoreWrapper::SaveState` fails (`SaveSyncFailed`), so `retro_serialize` answers false, and the emulation goes on. In
`gl_checks`' `serialize_released` and `serialize_other` runs (`--serialize-context`, a save after frame 100) that is two
per-wait lines and one refusal line, `fence waits (reads 0, saves 2; ...)` and `refused 0 (output 0)` in the statistics
line (no sync submit is asked for, nothing being newer than the pending readbacks), no GL call in `retro_serialize`,
and every frame equal to software's. A save whose fence wait fails on our context (a hung GPU) fails too, and the next
`BeginRun` drops the renderer (above). RetroArch's own reaction to a refused save is stronger than the log line: a
failed run-ahead save turns run-ahead off (`runahead_err` clears `RUNLOOP_FLAG_RUNAHEAD_AVAILABLE`, with a "failed to
save state" message) until the content is closed, and a failed preemptive-frames save frees the preemptive frames
(`preempt_deinit`) until they are set up again (RetroArch 1.22.2, `runahead.c`).

## Internal resolution 2x-4x (stage 4a)

`brimir_internal_resolution` 2x, 3x and 4x render VDP2 at N x on OpenGL as on Vulkan, and a change of the option
applies live. The option and `brimir_vdp1_upscaling` exist in every build with a GPU renderer, an OpenGL-only one too
(`BRIMIR_GPU_RENDERER` in `src/libretro/options.cpp`). With `brimir_vdp1_upscaling=disabled`, OpenGL's N x frames
equal Vulkan's bit for bit: whole frames at 2x, 3x and 4x on the six games of `tools/perf`, 600 frames each from their
saved states (AMD, `brimir_vkhost --compare opengl-vulkan`, which also requires every frame of both children at N x),
and Virtua Fighter 2's states at 4x every 100 frames (`--compare-state 100`; plan 4a, Task 9). With it enabled, the
default, they equal Vulkan's too ("VDP1 upscaling (stage 4b)", below).

**The back half at N** (`Vdp2GlBackend`). Two resources scale, everything else stays native: the background layers, a
`GL_TEXTURE_2D_ARRAY` of 6 `GL_RGBA8UI` layers of 704N x 512N texels, and the composite, a storage buffer of 704N x
512N `uint`s (`vdp2::ScaledResH`, `ScaledResV`, `CompositeBufferSize`). Together (`ScaledResourceBytes`) they take
9.6 MiB at 1x, 38.5 MiB at 2x, 86.6 MiB at 3x and 154 MiB at 4x (132 MiB of layers, 22 MiB of composite). The
creation tries the scale it is given, then the renderer's previous effective scale when that lies between 1 and it,
then 1, each allocated directly; a failure logs `VDP2 internal resolution Nx: allocating M MiB failed
(GL_OUT_OF_MEMORY); trying Kx`, and when no candidate fits nothing is left behind. The shared layer gives it the
requested scale, at most `AttachContext`'s trailing `maxScale` (`GlOutput` passes the scale its texture could be made
at), logs `VDP2 internal resolution: requested Nx, using Kx` when it ends lower, and tries one scale lower when the VDP1
back half then does not fit (`VDP1 on the GPU unavailable at Nx; trying Kx`), as on Vulkan.

`SetScale(n)`, a live change (the caller has waited for the core's work): takes the error flags left set before it
(logged), deletes the old layers first (the largest allocation, so a GPU short of memory can still take a lower scale),
then makes the new layers and composite. A failure logs `VDP2 internal resolution Nx: allocating M MiB failed (...);
staying at Kx` and makes the old scale's layers again; when even those cannot be made, the back half is unusable (`...
its layers could not be allocated again (...); the back half is unusable`, then the shared layer's `VDP2 back half lost
at the internal resolution change; the renderer has to be attached again`): `GlOutput` detaches the renderer and the
core attaches it again in the same run, whose frame repeats. After a change, a composite that holds a frame is the
source of a rescale (a woven field survives the change); with nothing to keep, the new composite starts black (a
pending coloured clear keeps its colour); a second change before a `Record` keeps the last `Record`'s composite as the
source.

The rescale: the next `Record`, after its first barrier (`GL_BUFFER_UPDATE_BARRIER_BIT`, earlier frames' composite
writes before this frame's fills and copies) and before the pending clear, dispatches the generated `vdp2_rescale`
program, `glDispatchCompute(ceil(w * N / 32), h * N, 1)` with `VDP2RescalePushConstants{w, h, srcScale, N}`, then
`glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT)`: the rescale's writes come before the
pending clear's `glClearBufferSubData` and the frame's compose writes. The source composite is deleted right after the
dispatch (the GL keeps it until the rescale is done): no retirement per frame context as on Vulkan, and no dropped
frame (recording a frame submits it). Two pipelined scene pins, "Scene (GL, pipelined): the rescale's writes come
before the frame's compose writes" and "... the rescale comes before a pending composite clear", check the order with
no `glFinish` between frames. They are evidence, not proof: without `GL_BUFFER_UPDATE_BARRIER_BIT` the second still
passed 20 of 20 runs on AMD and on llvmpipe (plan 4a, Task 3), while skipping the pending clear fails it.

**The storage-block cap** (D3). The composite is bound whole as one storage block, so the context's
`GL_MAX_SHADER_STORAGE_BLOCK_SIZE` caps the scale (`MaxInternalScaleForBlockSize`, `GlMaxInternalScale` in
`gl_version.hpp`): the composite takes 5.5 MiB at 2x (the baseline's `kRequiredGlStorageBlockSize`, so every context
the renderer runs on allows 2x), 12.4 MiB at 3x and 22 MiB at 4x, so a context with GL 4.3's guaranteed 16 MiB stops at
3x (VDP1 on the GPU needs 32 MiB, below, which allows 4x). `GlOutput` reads it at every `context_reset` that gives the
compute output and targets the requested scale capped by it everywhere (the attach, a live change, a restore); below
4x it logs, once per output, at INFO, `OpenGL: internal resolution at most Nx on this context
(GL_MAX_SHADER_STORAGE_BLOCK_SIZE B < C for (N+1)x)`.

**`GlOutput`'s changes** mirror `VulkanOutput`'s, with the frame output's one texture for the output images (no image
cache, retirement or sync index bookkeeping). `SetInternalScale` and `SetVdp1Upscaling` (the core's options, also
before the attach at `context_reset`) mark a change; it waits for the next shown frame with a VDP2 frame pending
(`PresentRenderer`: hidden frames record at the old scale and never apply it), so the record right after it writes the
new composite. Before that frame's work the error flags left set (the frontend's, or a driver's late
`GL_OUT_OF_MEMORY` after an earlier change) are taken, so they fail no allocation of the change. The apply step
(`ApplyInternalScale`):

1. one `glFinish` (D5: the GL deletes an object only once no queued work uses it, so this bounds what the two scales
   hold to one frame's), counted as a wait for an option change; a change at 1x of VDP1 upscaling alone needs none;
2. the texture of a larger scale, before anything changes: when it cannot be made the renderer stays (`Internal
   resolution Nx: creating the WxH output texture failed: GL_OUT_OF_MEMORY; staying at Kx`);
3. the renderer's `SetInternalScale` (`Internal resolution Nx could not be allocated; staying at Kx` when it fails);
4. the texture follows the renderer's scale (a failure is retried by the frame's fit).

`GlFrameOutput::Fit` deletes the old texture before it makes the new one, so a failed grow needs one more allocation
to get the old size back: short of memory, OpenGL can end one scale lower than Vulkan, which keeps its old images. At
the attach the texture comes first too, at the target or the highest scale below it that can be made (`Internal
resolution Nx: creating the WxH output texture failed: GL_OUT_OF_MEMORY; at most Kx`), and the renderer is attached at
most at that scale; a failed attach above 1x fits the texture back to 1x for the software renderer's frames.

When a frame's texture cannot be made at the renderer's scale (a new native size), the output falls back
(`FallBackOutput`): one `glFinish`, counted as a fallback, then the first lower scale whose texture and renderer
resources can be made (`Internal resolution Nx: creating the WxH output texture failed: GL_OUT_OF_MEMORY; using Kx`).
At 1x, or while every lower scale's texture is backed off, nothing is drawn and the frontend repeats its frame. A
texture request that failed is tried again only after 1, 2, 4 ... at most 120 runs, each scale on its own
(`OutputRetryBackoff`; `OpenGL frame output: creating the WxH output texture failed: GL_OUT_OF_MEMORY at Nx; the same
request is retried after a backoff`). Below the requested scale the restore (`ScaleRestoreSchedule`) tries it again as
a change at the next native size change or 600 runs after the drop (twice that after each try), 3 times per request
(`Internal resolution: trying Nx again (attempt i of 3)`, then `Internal resolution: restored Nx`; a live increase
that succeeds is counted as a restore too, as on Vulkan).

These waits, for an option change, a fallback and VDP1 upscaling's suspension ("VDP1 upscaling (stage 4b)", below),
are `glFinish`, without a timeout, as Vulkan's `WaitOwnWork` waits without one (`vkWaitForFences` with `UINT64_MAX`).
A GPU that hangs at that moment stalls there until the driver resets it (Windows' default TDR delay is 2 s); the
fence wait that follows should then fail and drop the renderer (plan 3b's drop, "The core with VDP1 on the GPU",
above), though no hang here has exercised that path. That is two waits, the `glFinish` and the fence wait, and up to
four when a suspension, an apply and a fallback meet in one frame: each makes its own `glFinish` (`PresentRenderer`,
`ApplyInternalScale`, `FallBackOutput`), then comes the fence wait, only one, as none waits after one has failed. A
timed fence wait in the `glFinish`'s place would cost one. Accepted at the release (plan 4c, decision 4): it needs a
hang to coincide with an option change, a fallback or a suspension, and a fenced wait would be a GL-only failure path
no driver here can trigger.

The counts line, at INFO at every `context_destroy` of a compute output (its counts since the output was made), has
Vulkan's tail byte for byte, so one regex reads both: `OpenGL frame output: output textures created N, failed N,
retries backed off N; internal resolution restores tried N, succeeded N; waits for option changes N, fallbacks N`.
`Internal resolution: frames at Nx (requested Mx)` is logged when the scale of the frames handed over changes
(`brimir_vkhost --hash-sample` follows it). The core declares a 2816 x 2816 maximum geometry at load whenever OpenGL
is requested, at every scale (D16: `kGlMaxSize` in `libretro.cpp`, square so a 90/270 rotation fits): a change of the
option is then a `SET_GEOMETRY`, never a `SET_SYSTEM_AV_INFO` (which reinits the frontend's video driver), at the cost
of a frontend framebuffer of about 30 MiB (2816 x 2816 RGBA8) even at 1x.

The option has no effect without the renderer, said once per content (D12): `Internal resolution Nx needs the OpenGL
VDP2 renderer; frames stay native with the draw-only frame output`, or `... with the software renderer (the OpenGL
VDP2 renderer is unavailable)`, or plain `... with the software renderer` when Renderer = OpenGL but this run has no
OpenGL context requested (another video driver, a refused request, or a run loaded with the software renderer and
switched to OpenGL live, which applies at the next load); nothing while the renderer is attached. With Vulkan
requested, Vulkan's line is unchanged.

With VDP1 on the GPU, VDP1 upscaling follows these changes (plan 4b): with `brimir_vdp1_upscaling` enabled, at each
attach or live change to a scale above 1x the shared layer gives the VDP1 back half an N x sprite surface at that
scale (`Vdp1SetNxScale`) and logs `VDP1 upscaling: sprite surface at Nx (M MiB)`; `PresentRenderer` turns it off
when VDP1 ops could not be recorded (`TakeVdp1RecordFailed`), as Vulkan's output does. "VDP1 upscaling (stage 4b)",
below, has the details.

The tests: the `[gl]` cases of `test_gl_vdp_renderer.cpp` (the candidates, `SetScale`, the rescale, the clears),
`test_gl_frame_output.cpp` ("Run at internal resolution N against the N x reference", the rotated 704 x 512 frame at
4x among them) and `test_libretro_gl.cpp` (the apply step, the fallback, the restore, the late out-of-memory flag, a
change before a context reset); the `[gl-loader]` case "GL limits: the internal resolution the storage block size
allows" (`test_gl_context.cpp`); the VDP2 scenes at 1x-4x ("The VDP2 scenes on GL", below), with two API-neutral
scenes of live changes and ctest's `brimir_tests_gl_vdp2_scaled` (every scene at 2x, VDP1 on the GPU, pipelined; not
in CI); and the host checks (next section).

## The host checks

`brimir_vkhost --opengl` plays RetroArch's `glcore` driver with a headless context of its own and counts what the core
must not do (GL calls outside `retro_run` and the context callbacks, draws or frontend framebuffer binds in hidden
frames, debug-output errors, GL 4.x calls under `--fake-gl-version` below 4.3); `tools/README.md` ("OpenGL host").
The ctest entry `brimir_vkhost_opengl` (`tests/gl_checks.cmake`) runs the design's frontend situations on the BIOS
menu against software: a plain run, `--compare opengl`, a refused context, another video driver, `--fake-gl-version`
3.3 (`DrawOnly`) and 2.1 (`None`), driver reinits and context losses (also with hidden frames), hidden frames,
run-ahead, rollback, state round trips, a PAL and an NTSC disc's frame rate at load (no `SET_SYSTEM_AV_INFO`) and
states across renderers. It needs the BIOS, so it runs locally (and at a stage's exit check) with
`BRIMIR_REQUIRE_GL=1`; it skips without the BIOS, as in CI. CI's `gl-llvmpipe-host` job (split off `gl-llvmpipe` by
plan 4b) runs the same script, with `-DSTAND_IN=ON`, and `tests/gl_smoke.sh` with a stand-in BIOS (`tests/stub_ipl.py`:
one red screen), which checks the situations and the counters but not the VDP2 picture; `DrawOnly`/`None` are also
pinned by the `[gl]` cases with fake version strings (`tests/unit/test_libretro_gl.cpp`).

With VDP1 on the GPU (stage 3b) every run on the OpenGL VDP renderer requires `OpenGL VDP1 renderer active (VDP1 on
the GPU)` and the statistics lines (`check_gl_sync_counts`: one line per detach of a Gpu-mode renderer, the last
line's reads, saves and detaches, `refused 0 (output 0)` in each; the detach counts per run shape as in "`GlOutput`"
above, `reset_in_present`'s first line carrying `detaches 1`) and forbids the drop's ERROR line. Beyond 2c's runs:
`software_vdp1` (`--software-vdp1`: no VDP1 renderer line, no statistics line), `--compare opengl-vulkan` (the same
300 frames as the Vulkan renderer's, VDP1 on the GPU on both sides; a usage error checked instead in a build without
Vulkan), the loss window (`check_loss_window`), the refused saves (`serialize_released`, `serialize_other`) and the
fence-failure drop (`fence_failed`). The stand-in BIOS draws no VDP1, so CI checks these mechanics and counters, and
the VDP1 pictures are checked locally with the BIOS (decision 17 of the stage 3 addendum).

Stage 4a adds the internal resolution checks, the mirrors of `vkhost_checks.cmake`'s, each named after the Vulkan
check it mirrors (`tools/README.md` lists them), with the host's GL faults: with `--opengl`, `--fail-alloc-above`,
`--fail-alloc-total-above`, `--fail-alloc-runs`, `--fail-output-images-above` and `--fail-output-images-runs` refuse
the core's `glBufferData`, `glTexStorage2D`, `glTexStorage3D` and `glTexImage2D` as the Vulkan host refuses its
allocations: the call does not reach GL and the core's next `glGetError` answers `GL_OUT_OF_MEMORY`
(`tools/vkhost/gl_provider.cpp`). The host's `vkhost: opengl: core device memory: X MiB after the last frame, peak Y
MiB, N allocations` line gives the core's live GL memory: 4x takes 147-150 MiB more than 1x (`memory_scale4`: the
scaled VDP2 resources' extra 144.4 MiB and the 4x texture's extra 4.1 MiB). Every fault run requires 0 debug-output
errors. These checks need no VDP2 picture, so CI's `gl-llvmpipe-host` runs them with the stand-in BIOS as well (the
host-check step took 409 s in CI run 50684868739, then in `gl-llvmpipe`, and 668 s with plan 4b's VDP1 upscaling
checks, CI run 51020656905; its limit is 20 min).

The host's serialize rules (plan 3b, decision 9): in `retro_serialize` (and `retro_serialize_size`) the host allows,
on its context, `glClientWaitSync`, `glGetSynciv`, `glMapBufferRange`, `glUnmapBuffer`, `glBindBuffer` and
`glGetError`, and counts the first as `serialize waits` and `glMapBufferRange` as `serialize maps` in the summary; any
other call there is an outside call, a problem naming the function. `retro_unserialize` allows none. The host also
asks, at every core GL call, whether its own context is current; a call made while it is not reaches no GL and is a
problem (`GL calls with no context current (in <phase>; ...)` or `... with another context current ...`), counted
with the outside calls. Two options drive the save paths: `--serialize-context released|other` releases the host's
context, or makes a second context of its own current, around every `retro_serialize` (a frontend that saves on
another thread, or with a shared context current); `--fail-serialize-waits`, a test-only fault, makes the core's
`glClientWaitSync` in `retro_serialize` answer `GL_WAIT_FAILED` without reaching GL (a hung GPU's fence). With
`--compare opengl` both go to the OpenGL run only.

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
VDP1 upscaling's 12 programs (plan 4b, D6) are compiled by each VDP1 back half at its first N x scale only, and logged
at INFO: `OpenGL VDP1: the 12 VDP1 upscaling programs compiled in N ms`. W includes them when the attach sets up the
N x surface (an attach at 2x-4x with upscaling on); a later live change compiles them outside the line. Measured
(plan 4b, Task 3): 151-165 ms on the AMD RX 9060 XT, 756 ms on llvmpipe without a shader cache and 32 ms with it warm.
Measured in RetroArch 1.22.2 at the stage 3b check (Windows, AMD RX 9060 XT, driver 26.12.1; the line in the core's
log): W was 793 ms at the first load with VDP1's programs new to the driver's cache (the line 974 ms, the frame output
and VDP2 cached already), 34-41 ms on later loads (the line 164-214 ms) and 28-30 ms at a context rebuild in the same
process (the line 140-148 ms). Under WSLg with Mesa 25.2 (Linux, each run with an empty shader cache): W 88-94 ms on
Mesa's d3d12 driver and 125-146 ms on llvmpipe. The stage 3 research (§3.3, decision 14) measured, in a standalone test
program, another 0.46 s or so at the VDP1 programs' first dispatch on the AMD GPU when cold; no line reports that part
and the RetroArch check did not measure it. They are compiled at the attach with VDP2's, with no warm-up dispatch.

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
abandoned first (`GlVDPRenderer::AbandonContext`, `GlOutput::ContextReset`). `GlOutput::ContextReset` sets the
frontend's query before anything is made on the context, and `ContextDestroy`, `Forget` and a failed reset clear it.

On Linux (decision 22) the stage 3b check ran RetroArch 1.22.2 (the buildbot AppImage, extracted) under WSLg with
Mesa 25.2, its `glcore` driver on a Wayland EGL context, on Mesa's d3d12 driver (`GALLIUM_DRIVER=d3d12`, the AMD GPU)
and on llvmpipe (Mesa's default there): VDP1 on the GPU, saves and loads with `refused 0` and no readback failure,
frames equal to software's. The handle came from the platform symbol: RetroArch links `libEGL` and `libGL`, so
`dlsym(RTLD_DEFAULT, "eglGetCurrentContext")` finds it (`LD_DEBUG=bindings` shows every probe's lookup bound to
`libEGL.so.1` and none of `glXGetCurrentContext`), and the thread rule's line was not logged. The core logs nothing
that tells the platform symbol from the frontend's `get_proc_address` (both give the same `libEGL` function there);
`LD_DEBUG=bindings` does. So both fallbacks, the frontend's `get_proc_address` and the creating thread, remain
unverified on a real Linux frontend: the headless tests on llvmpipe hide the platform symbols and stand in for the
frontend's `get_proc_address`, and the thread rule is tested with a probe that finds no handle. A thread-only identity
trusts whatever is current on its thread, so an unload without `context_destroy` abandons the renderer rather than
detach it ("The core with VDP1 on the GPU", above).

## Headless contexts (tests and tools only)

`brimir-gl-headless` is never linked into the core, which gets its context from the frontend. Windows: a hidden window
and WGL (links `opengl32`). Linux: `libEGL.so.1` through `dlopen` and Mesa's surfaceless platform. Both ask for a 4.3
core debug context, load the functions and check `UnmetGlRequirement`; `Create` returns null with the reason otherwise.

The `[gl]` tests (`tests/unit/test_gl_*.cpp`, `gl_test_context.hpp`) need such a context and SKIP without one (CI's
Windows runner has only GDI Generic OpenGL 1.1); with `BRIMIR_REQUIRE_GL=1` they FAIL instead, and FAIL too on a
context without the debug flag. Any error the debug output or `glGetError` reports fails the test. `[gl-loader]`
needs no GL. CI has three OpenGL jobs on Mesa llvmpipe (`LIBGL_ALWAYS_SOFTWARE=1`), each its own build with Vulkan off:
`gl-llvmpipe` runs the unit tests (`[gl]`, `[gl-loader]`, `[gpu-common]`) and the scenes (below); CI's
`gl-llvmpipe-43` job runs `[gl]` once more with `MESA_GL_VERSION_OVERRIDE=4.3` and
`MESA_EXTENSION_OVERRIDE=-GL_ARB_buffer_storage` for the plain 4.3 path, without Mesa's shader cache
(`MESA_SHADER_CACHE_DISABLE=true`), so every program is compiled there again; and `gl-llvmpipe-host` runs the core
(no GL library among its imports), the smoke run and `gl_checks` through `brimir_vkhost` ("The host checks", above).
The scenes of `gl-llvmpipe`'s plain 4.3 step (below) get a fresh, empty cache of their own instead
(`MESA_SHADER_CACHE_DIR`, shared by the VDP2 scenes and then the scenes with VDP1 on the GPU): each program compiled
once under 4.3.

## The VDP2 scenes on GL

`tests/unit/test_gpu_vdp2_scenes.cpp` compares the GPU renderer with the software one scene by scene, on the API
`BRIMIR_SCENE_API` selects (`vulkan` or `gl`; unset: Vulkan when it is built, else GL). On GL (`GlSceneGpu`,
`tests/unit/scene_gpu_gl.cpp`) a headless context hosts a `GlVDPRenderer`. ctest's `brimir_tests_gl_vdp2_scenes` runs
them so, and counts as skipped when every case SKIPs for want of a 4.3 context (CI's `test-windows`, and its
`test-linux-x64`, which installs no Mesa EGL). By hand:

```sh
BRIMIR_SCENE_API=gl BRIMIR_REQUIRE_GL=1 ./build/bin/brimir_tests "[gpu][vdp2][scene]"
```

One difference from Vulkan: no poisoned layer images (`BRIMIR_VDP2_POISON=1` SKIPs the scenes on GL; the "with
poisoned images" cases SKIP in a build with Vulkan and are not built without it: GL 4.3 has no `glClearTexImage`).
Since stage 4a the scenes run on GL at 1x-4x (`GlSceneGpu::MaxScale` 4; "Internal resolution 2x-4x", above). The
scenes with a Vulkan-only option (`SkipVulkanOnlyOptions`: `dropFrame`, the Vulkan frame hooks
`beforeFrame`/`afterFrame`, `gpuMilliseconds`) SKIP, or are not built without Vulkan; since plan 4b VDP1 upscaling's
options (`vdp1Upscaling`, `nativeSpriteLayers`, `nxCompareEvery`, `nxInspect`) work on both APIs. The scenes also run
on GL with VDP1 on the GPU ("VDP1 on the GPU", below).

The uploads: each `Record` re-specifies one arena buffer (`glBufferData(nullptr)`, buffer orphaning: the commands
issued before keep its old storage), fills it with `glBufferSubData` and copies from it with `glCopyBufferSubData`.
The back half logs `OpenGL VDP2 uploads: buffer orphaning` with its first `Record`, as information (`SetInfoLog`: the
core logs it at INFO; the failures' sink without one, stderr without either).
`gl-llvmpipe` runs the scenes in both of its steps, each failing when the summary shows a skipped case (the job sets
none of the variables behind the skips, and a build without Vulkan builds no Vulkan-only scene); the plain 4.3 one also
fails if that line is missing from the output or its shader cache holds no file (the cache is checked to be enabled,
not that a program was read back from it).

## VDP1 on the GPU

The renderer runs VDP1 in the mode the caller set before `AttachContext` (`SetVdp1Mode`; Software until set); the
attach forces none. In Gpu mode the attach creates the VDP1 back half on its context, which compiles VDP1's programs
then, and takes our context's identity (`CurrentGlContextId()`: its handle, or the attaching thread when none is
found; "The probe", above). The core sets Gpu unless `BRIMIR_VDP1_GPU=0` ("The core with VDP1 on the GPU", above).

The block size: VDP1's fragment buffer, bound whole, needs a `GL_MAX_SHADER_STORAGE_BLOCK_SIZE` of 32 MiB
(`Vdp1GlBackend::kRequiredStorageBlockSize`), above GL 4.3's guaranteed 16 MiB; `kRequiredGlLimits` stays at VDP2's.
`Vdp1GlBackend::CheckLimits` reads it before anything is built. Below it the attach logs, once per renderer, `VDP1 on
the GPU needs GL_MAX_SHADER_STORAGE_BLOCK_SIZE of 33554432 bytes; this context has <N>: VDP1 stays in software`, the
shared layer logs `VDP1 on the GPU unavailable; VDP1 stays in software` and the core then `VDP1 on the GPU
unavailable; VDP1 in software`, and VDP2 stays on the GPU. A back half that cannot be created (out of memory) leaves
VDP1 in software the same way.

The back half's resources: the eleven native programs (raster, batch_range, bucket, bucket_sums, scatter, resolve,
resolve_large, erase, fb_write_mark, fb_write, fb_write_clear) and eleven storage buffers of the sizes `Vdp1VulkanBackend` allocates
(68.3 MiB in all, `GL_DYNAMIC_COPY`, zeroed at creation). FBRAM is not one of them: it is the VDP2 back half's sprite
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

A driver note (plan 4b, Task 6; AMD RX 9060 XT, driver 32.0.32031.5009): in a test's runner, a `glBufferSubData` of
CPU memory was seen landing before an earlier, still pending `glClearBufferSubData` of the same buffer, which then
zeroed what it wrote (GL requires the two in order; the N x pass suite's GL runner `glFinish`es after its clears).
Production never clears a buffer and then writes it from the CPU: its CPU writes to buffers go only to the upload
arenas (VDP1's and VDP2's), orphaned per call and never cleared, and to the frame output's raw-frame buffer (`RunRaw`),
specified with the frame's data and never cleared (the frame output's texture, which `glTexSubImage2D` writes from the
CPU, is never cleared either); its clears are followed by shader passes or `glCopyBufferSubData`, which the GPU runs
in order. A future change must keep it that way, or `glFinish` between such a clear and the CPU write.

Readbacks: per context a 2 MiB `GL_STREAM_READ` buffer, created at the context's first readback, mapped by the first
`Vdp1ReadbackData` after a readback (the core asks once the context's fence has signaled), and unmapped by that
context's next `Vdp1BeginContext`, before any copy into it and at destruction: no persistent map.

Fences: one `GLsync` per context (the frame contexts and the sync context), made with `glFenceSync` + `glFlush` after
a record call in which the back half's `BeginContext` succeeded for that context (`Vdp1BeginContext` answered true),
and passed to `Submitted` as its `GpuFence`; deleted at the context's next `Vdp1BeginContext`, and every one at the
detach and at destruction. A wait polls `glClientWaitSync` in 100 ms steps, 10 s at most, then fails; after that every
wait fails at once, with no call, until the next attach (polls still ask). When `glFenceSync` returns no fence (a lost
context), the renderer calls `glFinish` and reports `GpuFence::None` (the work has completed); a sync submit then calls
`glFinish` and answers `Completed`.

Sync submits (a CPU read of newer sprites, a save): refused (`NotIssued`, nothing recorded) unless the gate
(`SetSyncSubmitGate`) allows GPU work, our context is current and no fence wait has failed since the attach; else
issued and waited for: `Completed`, or `IssuedIncomplete` with its fence (the sync context's until the detach) when
the wait fails (the work is never replayed). `GlOutput` sets the gate from its "GPU work allowed" flag (`GlOutput`,
above). A wait that fails leaves `FenceWaitFailed()` set until the next attach.

The context rule: "our context" is the one current at the attach that created the VDP1 back half, by its identity
(`GlContextId`, "The probe", above): its handle or, when the probe found none, the thread that ran the attach. The
hooks the core can call outside `retro_run` and the context callbacks (`FenceSignaled`, `WaitFence`,
`Vdp1ReadbackData`, `SubmitSync`, `Vdp1DestroyBackend`: a save, a destructor) make no GL call unless it is current
(`IsCurrentGlContext`); otherwise they answer false, false, null, `NotIssued`, and forget the objects. With a
thread-only identity they work on that thread and refuse on any other. `AbandonContext` forgets the fences, both back
halves' objects and our context's identity without a GL call. `gl_vdp_renderer.hpp` and `vdp1_gl_backend.hpp` have the
details.

The scenes: with `BRIMIR_VDP1_MODE=gpu`, every native VDP1 and VDP2 scene compares the GL renderer's FBRAM (read back
from the sprite framebuffer) and frames with software's, and since plan 4b the N x VDP1 scenes and fuzz too ("VDP1
upscaling (stage 4b)", below). The cases that stay Vulkan-only SKIP naming the reason, or are not built without
Vulkan: a dropped command buffer (GL never drops one), Vulkan memory types, the VDP1 back half's failure hook, a case
of the Vulkan back half (its GL counterpart is in `test_gl_vdp1_backend.cpp`) and the long fuzz run. The random tables
run 10 seeds on llvmpipe (a CPU device, as lavapipe), 40 elsewhere. ctest's `brimir_tests_gl_vdp1` runs them, counted
as skipped without a 4.3 context as above. By hand:

```sh
BRIMIR_SCENE_API=gl BRIMIR_VDP1_MODE=gpu BRIMIR_REQUIRE_GL=1 \
  ./build/bin/brimir_tests "[gpu][vdp2][scene],[gpu][vdp1][scene]"
```

The pipelined mode (`BRIMIR_SCENE_PIPELINED=1`; ctest's `brimir_tests_gl_vdp1_pipelined`) drops the `glFinish` after
each submit: the waits left are the maps of the composite and FBRAM reads and the core's own fence polls and waits.
The scenes read FBRAM after every frame, so little work overlaps in them; the case "GPU VDP1 scene: pipelined frames
with VDP1 work in flight equal software at the end" compares only at the end and, on a GPU, requires records issued
while another context's VDP1 work runs (about 515 of 640 on an AMD RX 9060 XT). llvmpipe executes work at issue, so
there it only reports the count. That is the evidence for the barriers across frames. The barrier use and that case's
assumption of work in flight (a count above 0) are verified on AMD only (Windows, and WSLg's d3d12, AMD silicon too),
not on NVIDIA or Intel, which the release states (D15); a first run on such hardware is welcome.

`gl-llvmpipe` runs the set in both of its steps, after the VDP2 scenes, each failing when the summary shows a skipped
case (before plan 4b it expected exactly 2: the N 2 sections of two VDP1 state cases, which now run on GL). The host
checks, in `gl-llvmpipe-host`, use the stand-in BIOS, which draws no VDP1, so the VDP1 pictures through the core are
checked locally.

## VDP1 upscaling (stage 4b)

With `brimir_vdp1_upscaling` enabled (the default) and VDP1 on the GPU, internal resolution N of 2x-4x draws VDP1 at
N x too: every VDP1 op also goes into an N x sprite surface, and VDP2 decodes its sprites from it, as on Vulkan. The
options apply live through `GlOutput` ("Internal resolution 2x-4x", above). OpenGL's frames equal Vulkan's bit for bit
with upscaling on (plan 4b, Task 11, AMD): the six games of `tools/perf` at 2x, 3x and 4x, 600 frames each from their
saved states (`brimir_vkhost --compare opengl-vulkan`, 18 runs, every log showing the surface on both sides), and
Virtua Fighter 2's states at 4x every 100 frames (`--compare-state 100`, 6 of 6 identical); on llvmpipe, `vf2`, `pdz`
and `sfz3` at 2x gave the AMD OpenGL run's 600 frame hashes, with each platform's software run equal as the control.

**The N x resources** (`Vdp1GlBackend::SetNxScale`, the shared layer's `Vdp1SetNxScale`; decision 3 of plan 4b). 0 or
1 frees them; the same N keeps them. A new N frees the old ones first (their contents come back from the GPU FBRAM, so
the peak is the larger of the two), takes the error flags left set before it (logged), then, in Vulkan's order: the
test limit (`SetNxAllocationLimitForTest`), the programs (below), and four storage buffers (`GL_DYNAMIC_COPY`): the
N x unit counts (N^2 MiB), the unit offsets (twice that: the second half holds the 8 bpp odd bytes' winners), the scan
sums (about 16 KiB x N^2) and the surface (`Vdp1NxFbramBufferSize`, 2 N^2 MiB, the layout of
`Vdp1NxFbramByteAddress`). The shared layer logs `VDP1 upscaling: sprite surface at Nx (M MiB)`: 20, 45 and 80 MiB at
2x, 3x and 4x. The counts, offsets and sums are zeroed then (`glClearBufferSubData`; the passes that read them come
later in the stream, so GL needs no deferred zero fill as Vulkan's), and the surface's rebuild from the GPU FBRAM waits
for the next record call (`HasPendingWork`; `RecordPendingWork` issues it alone for a record call without ops). A
failure deletes every N x buffer, leaves `NxScale()` 0 and `NxFailure()` `GL_OUT_OF_MEMORY` (an allocation or the test
limit) or a program's error, and the shared layer logs `VDP1 upscaling: the Nx sprite surface could not be allocated
(<failure>); VDP1 upscaling off at this internal resolution`. `NxMemoryBytes()` is the four sizes.

**The programs** (D6, decision 4): the 12 N x programs (raster_nx, its overwrite and hybrid variants, bucket_sums_nx,
bucket_sums_nx_add, resolve_nx, resolve_large_nx, resolve_fast_nx, filter_nx, erase_nx, fb_write_nx, rebuild_nx) are compiled by each
VDP1 back half at its first N above 1, after the test limit and before the buffers, and logged once through its info
log: `OpenGL VDP1: the 12 VDP1 upscaling programs compiled in N ms` (INFO; "Compile time", above). A compile or link
that fails deletes the ones made so far and is the failure; the next N above 1 tries again. Once made they stay until
the back half goes, as Vulkan's pipelines.

**Records at N x** (Vulkan's `Record`, in its order). The sizing pass runs the generator (`GenerateNx`) on every draw
and classifies its batch (`ClassifyNx`, `gpu/vdp1/vdp1_nx_path.hpp`, D7: the overwrite-class paths or ordered); each
sub-batch's N x spans are staged in the arena after the draw's native spans, so the upload stays all or nothing.
Native spans the generator skips as malformed are counted (the first logged, `VDP1: skipped N malformed native
span(s) at N x (data out of range); later ones are only counted`). After the native passes of a batch, each
sub-batch: its N x spans copied into the span buffer; when needed, the fills of the N x unit offsets (the first half
for a hybrid sub-batch, the second for 8 bpp odd bytes' winners), after `glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT)`
(decision 5: the bucket and filter passes' shader writes of the offsets before the fill); the raster variant and
`batch_range`; then on the overwrite path `resolve_fast_nx`, else `filter_nx` (hybrid sub-batches only), the native
`bucket` on the N x buffers, `bucket_sums_nx`, `bucket_sums_nx_add` (N^2 groups each), the native `scatter` on the
N x buffers and `resolve_nx`. That barrier is the only new one: `rebuild_nx` and every N x pass end with `Dispatch`'s
`SHADER_STORAGE | COMMAND` bits, the span copy and the uploads' copies follow shader reads only (GL orders them), and
VDP1's work barrier (`SHADER_STORAGE | BUFFER_UPDATE`) orders the surface's writes before VDP2 reads it. An erase with
a non-empty region runs `erase_nx` after the native erase (the same region, value and write limit on the N x blocks);
a run of CPU writes runs `fb_write_nx` after `fb_write_clear` (each record's N x blocks take its mask's bits of the
final native word); an FBRAM upload (`RecordFbramUpload`: the attach, a state load) rebuilds the uploaded slices with
`rebuild_nx` after the copies. The pipelined fuzz pin "GPU VDP1 fuzz (GL, pipelined): the unit offsets' fills come
after the bucket and filter passes' writes" (seeds 5, 6, 8, 9 and 11 at 2x and 4x) fails when the hybrid fills are
skipped; without the barrier it still passed 20 of 20 runs on AMD and on llvmpipe, so it is evidence, not proof, and
the bit stays for the GL memory model.

**VDP1 crack fill** (`brimir_vdp1_crack_fill`, off by default; `Vdp1GlBackend::SetCrackFill`, as Vulkan's; what it
does: `../shaders/vdp1/README.md`). While it is on and there is an N x surface, the back half has two more buffers, the
cover maps (8 N^2 MiB both: 16, 36 and 64 MiB at 2x, 3x and 4x; in `NxMemoryBytes()`), marks them with the N x work and
issues the fill's two passes for each `CrackFill` op. Its 6 programs are compiled the first time it is turned on with a
surface (logged, as the N x programs) and need no storage block more than the renderer already does. Maps that cannot
be made leave the fill off at that scale (`VDP1 crack fill off at this internal resolution: ...`) and upscaling on, and
maps that leave no room for VDP2's N x sprite images are given up before upscaling is; the fill is tried again at the
next scale or change of the option. `SuspendVdp1Upscaling` frees them with the surface.

**VDP2's N x sprites** (`Vdp2GlBackend`, decision 6). `SetSpriteSurfaceNx(surface)` makes, for a surface at a scale
above 1, two immutable 2D array textures of 704N x 512N texels and 2 layers each, the N x sprite layers (`RGBA8UI`)
and attributes (`R32UI`), the native ones' formats (`SpriteNxImageBytes`: 22, 49 and 88 MiB at 2x, 3x and 4x); a
failure logs `VDP1 upscaling: the Nx sprite layers (M MiB) could not be allocated (<error>)`, keeps nothing, and the
shared layer then logs `VDP1 upscaling off at this internal resolution` and frees the surface. `SetScale` frees them
first. With a surface, `Record` runs the N x sprite pass (`cs_vdp2_render_sprite_nx.hlsl`), after the native one where a
sprite window needs that (`Vdp2Batch::usesSpriteWindow`), storing only the N x images (no barrier between the two),
before the existing
`GL_TEXTURE_FETCH_BARRIER_BIT`; compose then reads the N x layers at the N x pixel (`spriteScale` N). `BindPass` picks
the objects by Vulkan binding, as everywhere: with `nx`, binding 23 (`kBindingSpriteFBNx`) is the VDP1 back half's
N x surface and the sprite layer and attribute images and textures are the N x ones; the GL units come from the
generated binding tables.

**The renderer's hooks** (`GlVDPRenderer`, Vulkan's): `Vdp1SetNxScale`, `Vdp1NxScale`, `Vdp1NxFailureName`,
`Vdp1NxMemoryBytes`, `Vdp1NxWorkPending` and `Vdp1RecordNxWork` forward to the VDP1 back half;
`Vdp2ShowSpriteSurfaceNx` gives VDP2 that back half's surface (or none) and `Vdp2ReleaseSpriteSurfaceNx` none;
`CollectNxRecordStats` feeds the N x statistics line. `Vdp1DestroyBackend` drops VDP2's N x sprite layers first
(deleted on their context; otherwise forgotten with no line of their own, since the core destroys the VDP2 back half
right after the VDP1 one and its line covers them), then the fences, then the VDP1 back half with its surface, so VDP2
never holds a deleted surface. `AbandonContext` forgets all of it with no GL call.

**`GlOutput`.** A change of the option waits for the next shown frame with a VDP2 frame pending and applies with one
`glFinish` (none for a change at 1x); hidden frames record at the old setting. When VDP1 ops could not be recorded for
upload space with upscaling active (a driver's late `GL_OUT_OF_MEMORY`; `TakeVdp1RecordFailed`), `PresentRenderer`,
before anything of the next frame is recorded, waits (`glFinish`, counted in `fallbacks`) and calls
`SuspendVdp1Upscaling`: `VDP1 upscaling off at Nx: the GPU is short of memory`, the internal resolution kept.
Upscaling stays off at that scale until the internal resolution or VDP1 upscaling option changes, VDP1 crack fill is
turned off, or the renderer is attached again (a context reset: `AttachRenderer`'s `SetInternalScale` clears the suspension). A texture that
cannot be made at the renderer's scale frees VDP1 upscaling first too (`FallBackOutput`: `Internal resolution Nx:
<reason>; using Nx without VDP1 upscaling`). At 4x the N x surface buffers and sprite layers take about 168 MiB
(`gl_checks`' `vdp1_nx_memory`: 168.2 MiB over the same 4x run with upscaling disabled, `lowvram_base`).

**Timestamps and the probe** (D9, decision 8; diagnostics, `brimir_vkhost --probe`, which sets `BRIMIR_VDP2_PROBE`).
`GlTimestamps` pairs `GL_TIMESTAMP` queries (`glQueryCounter`) around a span of GL work and reads them only once
`GL_QUERY_RESULT_AVAILABLE`, oldest first, never waiting; at most 64 spans wait, and a context whose
`GL_QUERY_COUNTER_BITS` is 0 has none. The VDP1 back half stamps each record call, as Vulkan's spans (`Record`,
`RecordFbramUpload` and `RecordPendingWork` from the Prologue to the Epilogue, `RecordReadback` its barrier and
copies), collects them at `BeginContext`, and the core reports their sum as `vdp1_gpu_us` in its `VDP2 probe:` line
(`Vdp1TakeGpuSeconds`; without timestamps the core logs `VDP1 probe: no GPU timestamps on this queue; the VDP1 GPU
time is not measured`, once per renderer, in Vulkan's words). `GlOutput::SetFrameProbe(true)`, set by
`gl_context_reset` with the probe requested, stamps each shown frame in `PresentRenderer`, from before its record to
after its draw, and logs each collected span at DEBUG as `OpenGL probe: frame_gpu_us N` when a later frame finds it
available, the rest at `context_destroy` after its `glFinish` (`OpenGL probe: no GPU timestamps on this context
(GL_QUERY_COUNTER_BITS 0); the frame GPU time is not measured` once per output without timestamps). Hidden frames and
`FinishRun`'s record are not stamped. The span is GPU wall time, so it includes any time the GPU sat idle inside it
while the CPU was still recording: it is the GPU time of the shown frame's record and draw (an upper bound for that
work). VDP1 work recorded in sync submits, hidden frames and `FinishRun` is outside it and in `vdp1_gpu_us`; the VDP2
work of hidden frames and of `FinishRun`'s record is in neither figure. So `frame_gpu_us + vdp1_gpu_us` is a
conservative bound for a frame's GPU time in runs that show every frame (no run-ahead or hidden frames), as the speed
record's runs did. `brimir_vkhost` prints the spans logged while it records as `vkhost: probe: frame_gpu_us ...`: the
first recorded frame logs the last warmup frame's span, and the last frame's, logged at `context_destroy`, is dropped, a
shift (usually of one frame) that does not matter for means. Without the probe no query is made.

**Tests.** `[gl]`: the back half's N x cases (`test_gl_vdp1_backend.cpp`: the resources, the lazy programs, the
rebuild, `Record` at N x against the CPU N x reference, uploads, erase, an abandon with no GL call); the N x pass
suite's GL runner (`test_gl_vdp1_nx_passes.cpp`, shared with Vulkan's through `vdp1_nx_pass_suite.*`); the renderer
(`test_gl_vdp_renderer.cpp`: the surface and sprite layers at 2x-4x, a scale change while the rebuild is pending, the
compose reading the N x layers, the destruction order, refusals for memory or a failed program build); `GlOutput`
(`test_libretro_gl.cpp`: the suspension, a change during hidden frames, the N x line, the frame probe); the timestamps
(`test_gl_timestamps.cpp`). The `[nx]` scenes and fuzz run on GL, plain and pipelined (`SceneGpu`'s `ReadNxSurface`,
`NxStats`, `SetNxFaults`, `Reattach`; ctest's `brimir_tests_gl_vdp1_upscaled` runs the VDP2 scenes at 2x on the N x
surface, pipelined, not in CI). `gl_checks` mirrors the Vulkan entry's VDP1 upscaling checks and adds its own
(`vdp1_nx_memory`, `vdp1_nx_context_loss`, `opengl_loads_scale4`, `gl_probe`; `tools/README.md` lists them).

One failure is unexplained: on 2026-12-23 `GL VDP1 back half: Record at N x draws the surface as the N x reference`
failed once at 4x in `build-novk` on an AMD RX 9060 XT. It was not reproduced and its cause is unknown
(`tools/perf/regression_gate.md`, the stage 4c gate entry, "Tests").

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
