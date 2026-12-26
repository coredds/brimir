# tools/perf - proof and measurement harness (Windows, PowerShell 7)

The scripts that every speed-up and every renderer branch uses. Three run the software renderer with `brimir_bench` on
the windows of the performance recon (`docs/superpowers/records/2026-11-11-perf-recon/report.md`, "Content and
windows"): build the base (`baseline.ps1`), prove the output is byte-identical (`prove.ps1`), measure the gain
(`measure.ps1`). Two run the Vulkan renderer with `brimir_vkhost`: `gpu_hash_runs.ps1` hashes its frames (described in
`gpu_hash_runs.md`) and `gpu_measure.ps1` times it (and the OpenGL and software renderers with `-Api`);
`gpu_probe.ps1` collects the GPU times of the Vulkan and OpenGL renderers. `regression_gate.ps1` runs the first five as
one gate with a pass/fail verdict: see "The bar for a renderer branch" below. The results of audits and gate runs are
recorded in `regression_gate.md`.

| window | BIOS | content | warmup |
|---|---|---|---|
| bios | US mpr-17933 | BIOS menu, no disc (`--fixed-rtc` in `prove.ps1` when both benches have it) | 300 |
| rally | US | `states\rally.state` | 1000 |
| vf2 | JP v1.01 | `states\vf2.state` | 120 |
| burning, pdz, megamix, gh, astal | US | `states\<name>.state` | 120 |
| sfz3 | JP v1.01 (4 MB cart) | `states\sfz3.state` | 120 |

Each window runs threaded (`thr`, the default) and with `--no-threaded-vdp` (`unthr`).

## Inputs (not in git)

- `-Records` (default: the recon records folder, or `$env:BRIMIR_PERF_RECORDS`): `states\<window>.state` (bench
  states, BIOS-dependent) and `sys\<window>\brimir_saturn_rtc_*.smpc` (configured RTC files).
- `-BiosDir` (default `F:\OneDrive\Roms\BIOS`, read only): the BIOS images are copied into a fresh scratch system
  directory for every run, with the window's RTC file (the core may write the RTC file back on exit).
- `-Roms` (default `F:\OneDrive\Roms\saturn`): the disc images.
- `tools\perf\vsrun.cmd` (used by `baseline.ps1`): runs a command inside the VS x64 developer environment (vswhere +
  vcvarsall).

The Vulkan scripts differ: `gpu_measure.ps1` has the same `-Records` and `-Roms` defaults; `gpu_hash_runs.ps1` has the
same `-Records` default but no `-Roms` default (`-Games` needs `-Roms <dir>`, or the script ends with exit 2). The
`-BiosDir` of both defaults to `tests\fixtures`.

**Quote lists.** A list parameter (`-Windows`, `-Modes`, `-SelfCheckWindows`, and the gate's `-Skip`, `-SwWindows`,
`-VkGames`, `-VkScales`) is one comma-separated string. Typed in a PowerShell session, an unquoted `gh,vf2` is an
array, and the parameter receives it as `gh vf2` (`Unknown window 'gh vf2'`): write `-Windows 'gh,vf2'`. Started as
`pwsh -File <script> -Windows gh,vf2` the list is one argument and needs no quotes. `gpu_measure.ps1`'s `-Games`,
`-Scales` and `-SelfCheckGames` take either form.

## baseline.ps1 - Release+LTO build with provenance

```powershell
tools\perf\baseline.ps1 -Commit f395c6f   # -> %TEMP%\opencode\perf-base-f395c6f\build-lto\bin
tools\perf\baseline.ps1 -Tree .           # -> .\build-lto\bin (the working tree, uncommitted changes recorded)
```

The configuration of `release.yml` (`-G Ninja -DCMAKE_BUILD_TYPE=Release -DBRIMIR_LTO=ON`), targets `brimir_bench`,
`brimir_state_diff`, `brimir_libretro`, `brimir_vkhost` (`-Targets` to change). `-Commit` runs `git worktree prune`,
adds a detached `git worktree` at `%TEMP%\opencode\perf-base-<sha7>` and reuses an existing build whose
`provenance.json` matches the commit and the binaries' SHA-256 (`-Rebuild` to force). `bin\provenance.json` holds the
commit, `git status --porcelain`, the SHA-256 of `git diff HEAD --binary` and of each untracked file (so a `-Tree` build
of uncommitted work is identifiable), the CMake flags, the compiler and each binary's SHA-256. The last output line is
the bin directory. About 2.5 min from scratch with the four targets on the development machine (16 threads; 134 to
160 s in four builds on 2026-12-12); a tree that is already built takes seconds. Remove a base worktree with
`git worktree remove --force <dir>`.

## prove.ps1 - byte-identical output

```powershell
tools\perf\prove.ps1 -Base <bin dir> -New <bin dir> [-States] [-NoAudio] [-Frames 600] [-Windows 'gh,vf2'] [-Modes 'thr,unthr'] [-AllowSame]
```

- Every frame from the state load (or the boot, for the bios window) is checked: `--warmup 0 --frames <the window's
  warmup + Frames>` (rally: 1600 frames, bios 900, the others 720).
- Always: `--hash` (per-frame frame hashes) and `--audio-hash` (per-frame hash of the PCM output) on every window x
  mode. `-NoAudio` for benches older than Task 0.
- `-States`: `--save-state-every 1 -` (hash of the raw core state after every frame, `-StateEvery N` for every Nth) on
  the unthreaded runs. For SH-2, SCSP and save-state tasks. Nothing is written to disk; on a difference at frame i both
  sides are re-run with `--frames i+1 --save-state-every i+1 <dir>` so the first differing state of each side is kept
  in `states\<window>-unthr-{base,new}\` for `brimir_state_diff --strict <base> <new>` (~7 MB each).
- Saving states does not disturb the run: the unthreaded frame and audio hashes are identical with and without
  `--save-state-every` (checked in Task 0 on all 9 windows), so a `-States` run also proves the unthreaded frames.
- Exit 0: identical. Exit 1: a difference; prints `FIRST DIFFERENCE: <window> <mode>: <frame|audio|state> at frame
  <i> from load (window frame <i - warmup>): base '<line>' new '<line>'`. Exit 2: a run failed, a line count was wrong,
  or a script/setup error (the first non-empty stderr line of each side is shown in the `checked` column).
- Base and new must be different benches (SHA-256): comparing a bench with itself aborts with `SELF-COMPARE` unless
  `-AllowSame` (harness self-checks only).
- Time zone: every bench runs with `TZ=UTC0`, and `--fixed-rtc` (bios window) also pins the bench process to UTC
  (Task 2b). The core converts RTC dates with the C library's local time, so the RTC timestamp in the save state (and
  the date a game reads from a state's timestamp) followed the host's zone rules: the bios state differed from frame 0
  between the Windows x64 bench and the aarch64 bench under glibc (Brazil's 1994 daylight saving time, 3600 s). Runs
  on another host or architecture (the aarch64 qemu checks) need `--fixed-rtc` or `TZ=UTC0` as well; benches from
  before Task 2b follow `TZ` too.
- Base and new run one after the other per window x mode; `-Jobs` (default 6) pairs run at once.
- Output (`-Out`, default `%TEMP%\opencode\perf-prove\<timestamp>`): `prove.md`, `prove.csv`, `provenance.json`,
  `logs\<window>-<mode>-<base|new>.txt`.
- Time (16 threads): about 2 min with `-States` (2.2 min measured, as the gate's `sw-output`); no more without it.

## measure.ps1 - paired timing

```powershell
tools\perf\measure.ps1 -A <bin dir> -B <bin dir> -SelfCheck                                     # all windows, 6 rounds
tools\perf\measure.ps1 -A <bin dir> -B <bin dir> -Windows 'vf2,megamix' -Modes unthr -Rounds 8  # a task's target
```

- **Isolation.** Each bench is started with `ProcessorAffinity` = one logical CPU per physical core, leaving out
  CPU 0's core (`-Affinity <hex mask>` to override), and `PriorityClass` High. Before each run the script samples the
  whole machine's CPU load for 1 s (`GetSystemTimes`) and waits (up to `-QuietWaitSeconds`, 120) until it is at most
  `-MaxLoad` (5 %); a run started above that is flagged busy (`-RequireQuiet` fails instead). The affinity, priority
  and active power scheme are recorded in `provenance.json`. One discarded warm-up run per build starts the session.
- **Self-check** (`-SelfCheck`): A against A on `-SelfCheckWindows` (gh, vf2) x the modes for `-SelfCheckRounds` (4)
  rounds first; aborts (exit 3) if any paired spread exceeds `-SelfCheckLimit` (3 %), or if a self-check cell has no
  result or fewer than `-SelfCheckRounds` paired rounds. A result needs two ratios, so `-SelfCheckRounds` below 2 is
  refused at the start, like `-Rounds` below 2.
- **Pairing.** Rounds are the outer loop; inside a round every window x mode runs A then B (B then A in even rounds).
  Default 6 rounds (even, so both orders count equally; use at least 5). For each round the ratio B/A of the p50
  ms/frame is taken (p50, not the average: single slow frames and stalls do not move it); the result is the median
  ratio as a change %, with [min..max] over the rounds. The verdict is `faster`/`SLOWER` only if at least 80 % of the
  rounds have the sign of the median (4 of 5, 5 of 6), else `noise`; `keep` marks faster by 3 % or more.
- **Outliers.** A run whose p50 is more than `-OutlierPercent` (8 %) from its cell's median is re-run (up to
  `-MaxReruns`, 3) and the re-run used in its round; rejected runs are listed in `measure.md` and `rejected.csv`.
- **Stages.** The same paired change, range and verdict for the SH-2 time (master + slave, from the SH-2 host-time
  profiling) and "other" (`Ymir_RunFrame` minus SH-2: VDP, SCSP, SCU, CD block, ...), from the bench's per-run
  averages. In thr mode "other" includes the emulation thread's wait for the VDP threads at the end of the frame: a VDP
  speed-up may show only in unthr, or in thr only as less waiting.
- **Same bench on both sides.** brimir_bench is built into the LTO/IPO set with the core, so a change to the bench's
  own code moves the core's code generation: Task 0's bench (2620854) measured 0-1.5 % slower in p50 and 3-6 % in
  the SH-2 split than f395c6f's on the identical core (consistent over 6 rounds; Astal, which runs the cache-emulation
  SH-2 path, unchanged). Measure against a base whose `tools/brimir_bench.cpp` matches the new build (Task 0 or later),
  so only the change under test differs.
- **Keep/drop decisions:** measure the windows and mode the task targets with `-Windows ... -Modes ... -Rounds 8` or
  more on a quiet machine (nothing else running: no ctest, WSL or builds), after a `-SelfCheck`.
- **The display must not go on or off during a session** (its idle timeout, or input that wakes it): the Vulkan run it
  falls into was 4 to 10 % slower in `cpu`, which failed the gate's self-check twice (`regression_gate.md`, 2026-12-25).
  Keep it on, for example with a process that calls `SetThreadExecutionState(ES_DISPLAY_REQUIRED)` now and then.
- **Exit codes.** 0: every window x mode has a result. 2 (after the outputs are written): a used run failed, or a cell
  has no p50 result (verdict `n/a`: fewer than two paired rounds). 3: the self-check failed; nothing was measured. 1:
  the script stopped on an error (a wrong parameter, a missing input) when run with `pwsh -File`. There is no exit
  code for a slowdown: read `p50_verdict` and `p50_change` in `measure-summary.csv` (`regression_gate.ps1` does).
- Output: `measure.md`, `measure-summary.csv`, `measure.csv` (every run with load, wait and status), `rejected.csv`,
  `selfcheck*.csv`, `logs\`, `provenance.json`. Time: about 25 s per run (1200 frames); the full default (6 rounds x 9
  windows x 2 modes x 2 builds = 216 runs) takes about 1.5 h, so split it by `-Windows` to stay under 2 h shells.

- **Self-check window.** Threaded vf2 can't serve as a self-check window on a busy desktop: its deinterlacer threads
  gave a 13 % A-vs-A spread in the final round. Use `-SelfCheckWindows gh` (1-2 % spread).

## corner_log.py - what VDP1 exact corners recover

```powershell
brimir_bench ... --vertex-tracking --corner-log rally.log
python3 tools/perf/corner_log.py rally.log
```

Prints how many corner coordinates have a known fraction, and how often a slowly moving corner jumps by a pixel or more
with the rounded and with the exact coordinates.

## gpu_measure.ps1 - paired timing of the Vulkan renderer

```powershell
tools\perf\gpu_measure.ps1 -A <bin dir> -B <bin dir> -SelfCheck                               # 6 games at 1x and 4x, 6 rounds
tools\perf\gpu_measure.ps1 -A <bin dir> -B <bin dir> -Games 'vf2,burning' -Scales 4 -Rounds 10
```

- **A run** is one game at one internal resolution on `brimir_vkhost`, in game from the recon state:
  `--bios <bios> --fixed-date --vulkan --gpu-vdp1 --no-validation --hash --game <rom> --load-state
  <Records>\states\<game>.state --warmup <the window's warmup> --frames <Frames> [--internal-resolution <N>]`
  (`-Frames` 1200). A case is a game x scale: `-Games` (rally, vf2, pdz, burning, gh, sfz3) x `-Scales` (1, 4).
- **Two metrics**, both from the host's `vkhost: timing:` line (means over the recorded frames): `total`, the ms/frame
  with the host's readback of every frame (its wait for the GPU and its copy), and `cpu`, the ms/frame without that
  readback.
- **Method**: `measure.ps1`'s. The same isolation (affinity, High priority, the wait for a quiet machine), one discarded
  run per build, rounds as the outer loop with A then B (B then A in even rounds), and for each metric the median B/A
  ratio as a change % with [min..max] and the verdict that needs the same sign in 80 % of the rounds. A run more than
  `-OutlierPercent` (8 %) from its cell's median total is re-run (`-MaxReruns`, 3).
- **A valid run** exits 0, prints the timing line and was on the GPU for the whole run: its log shows one GPU renderer
  with VDP1 on the GPU, frames at the case's scale only, and no VDP1 upscaling switched off for lack of GPU memory
  (`Get-PerfGpuFallback` in `common.ps1`; a run that fell back to software also exits 0 with a timing line). Any other
  run is re-run and never enters a ratio.
- **A case fails** when total or cpu is `SLOWER` by `-FailPercent` (2 %) or more, or when fewer than `-Rounds` rounds
  have a valid A and B run.
- **Self-check** (`-SelfCheck`): A against A on `-SelfCheckGames` (gh) x the scales for `-SelfCheckRounds` (4) rounds
  first; it fails when the paired spread of total or of cpu exceeds `-SelfCheckLimit` (3 %), or when a round has no
  valid pair. `-SelfCheckRounds` below 2 is refused at the start, like `-Rounds` below 2 (exit 2).
- **Exit codes.** 0: no case fails. 1: a case is slower by the rule, and every case was measured. 2: a script error, a
  missing ROM, BIOS, state or `brimir_vkhost.exe` (all checked before the first run), or a case with too few valid
  pairs (2 wins over 1). 3: the self-check failed; nothing was measured.
- Output (`-Out`, default `%TEMP%\opencode\perf-gpu-measure\<timestamp>`; the script's earlier outputs there are
  deleted first): `gpu_measure.md`, `gpu_measure-summary.csv`, `gpu_measure.csv` (every run; its last columns,
  `spacers` and `coreBase`, are `-FreshCopies`' spacers and the core's module base of the run: the host's
  `vkhost: core module base 0x...`), `rejected.csv`, `selfcheck*.csv`, `logs\` (each run's stderr), `provenance.json`
  (host and core SHA-256, commit, GPU and driver).
- **`-FreshCopies`** (the gate's re-measure below; refused with `-SelfCheck`, exit 2): before every run, the warm-up
  and the re-runs included, its build's `brimir_vkhost.exe`, every DLL beside it, the core (beside it or in `..\lib`,
  where `Get-PerfHostProvenance` finds it) and `provenance.json` are copied into a new `<Out>\copies\<tag>\`. Windows
  maps a new image at the base the copy before had once that copy is gone (in the stage 4b smokes every copy of a
  sequence loaded at one base, and a copy started while another was mapped loaded at another), so the script then
  maps 0-3 spacers, further copies of the core mapped as images (`LoadLibraryEx` with
  `LOAD_LIBRARY_AS_IMAGE_RESOURCE`: nothing in them runs), their number drawn from a random generator whose seed
  `gpu_measure.md` gives. The copy runs; then the spacers are released and the directory removed (no `copies`
  directory is left; without `-FreshCopies` the script never touches one). A spacer that cannot be copied or mapped
  ends the script with an error, after the spacers already mapped are released. Every run so loads its own image of
  the core, on new physical pages, at a base set by its spacer count. A host too old to log its core's base has it
  read from the process (`Invoke-PerfPinnedRun -ModuleName`). `gpu_measure.md` counts the distinct bases of each
  side's used runs per game x scale case. The verdicts are then the median's alone (`Get-PerfMedianVerdict`):
  `SLOWER` for a median B/A above 1, `faster` below, `noise` at exactly 1, no 80 % same-sign rule; the 2 % rule, the
  outputs and the exit codes are as above, and `gpu_measure.md` states the method.
- Time: a gh run at 1x takes about 15 s; the default (6 rounds x 6 games x 2 scales x 2 builds, with the self-check:
  162 runs) took 56 min as the gate's `vk-speed` on 2026-12-13.
- **OpenGL** (`-Api`, default `vulkan`): `-Api opengl` runs both sides on the OpenGL renderer, `-Api vulkan,opengl`
  A on Vulkan and B on OpenGL (A and B may be the same bin directory: the B/A ratio is then OpenGL against Vulkan).
  An OpenGL run is `--opengl --no-validation` in place of `--vulkan --gpu-vdp1 --no-validation` (`--no-validation`:
  a context without the debug flag, as a frontend's), with `--internal-resolution <N>` above 1x as on Vulkan; the
  OpenGL renderer draws VDP2 and VDP1 on the GPU at 1x-4x, with VDP1 upscaling at the core's default, on (stage 4b).
  D14's speed record is `-Api vulkan,opengl -Scales 1,4`. A valid OpenGL run shows one OpenGL VDP renderer on the
  compute frame output with VDP1 on the GPU (its `OpenGL VDP1 renderer active (VDP1 on the GPU)` line and one `VDP1
  on the GPU: ...` statistics line, no `VDP1 on the GPU unavailable`), every frame a hardware frame, frames at the
  case's scale only and no VDP1 upscaling switched off (`VDP1 upscaling off at ...`, `VDP1 upscaling: the Nx sprite
  surface could not be allocated`) (`Get-PerfGlFallback -Scale` in `common.ps1`; `-SoftwareVdp1` judges a
  `--software-vdp1` case, which shows neither VDP1 line). The self-check runs A's API. Without `-Api` the runs, the
  outputs and the exit codes are unchanged (the gate's `vk-speed`; Pester pins the host arguments and the report
  text, `Get-GpuMeasureHostArgs` and `Get-GpuMeasureApiText` in `common.ps1`); with it `gpu_measure.md` names each
  side's API (`provenance.json`'s `api` field always does). With two different APIs the slowdown rule still decides
  the verdicts, the FAIL column and the exit code, across two different renderers: not a regression verdict, read the
  table (`gpu_measure.md` and the console say so, and that the self-check covers A's API only).
- **`-Api software`** times the software renderer through the same `brimir_libretro.dll` instead, the path of a
  frontend without Vulkan (RetroArch's `gl` or `d3d` drivers): the host offers no hardware context
  (`--bios <bios> --fixed-date --hash --game <rom> --load-state <state> --warmup <warmup> --frames <Frames>`), so the
  core runs its software renderer, threaded VDP as by default. 1x only (`-Scales` defaults to 1; another scale is
  refused at the start). A valid run's log has the core's `Device report: renderer software` and the host's
  `recorded N frames (0 hardware)` (`Get-PerfSwFallback`); `total` and `cpu` are then the same figure. Everything else
  (self-check, rounds, re-runs, verdicts, the 2 % rule, the outputs and exit codes) is as above. Without `-Api` the
  runs are the Vulkan runs above, unchanged (`Get-GpuMeasureHostArgs`). Time: a software run takes 9 to 14 s (gh, sfz3,
  vf2); `-Games gh,vf2,sfz3 -SelfCheck` is 46 runs, about 9 min. `software` combines with the other APIs as above
  (`-Api vulkan,software`: A on Vulkan, B on the software renderer, at 1x).

## gpu_probe.ps1 - the GPU times of one build (D14)

```powershell
tools\perf\gpu_probe.ps1 -Bin <bin dir> -Passes          # Vulkan and OpenGL, 6 games, 1x-4x, 1200 frames
tools\perf\gpu_probe.ps1 -Bin <bin dir> -Api opengl -Games gh -Scales '1,4' -Frames 600
```

- **A run** per API (`-Api`, `vulkan,opengl`) x game (`-Games`, the six of `gpu_measure.ps1`) x internal resolution
  (`-Scales`, 1-4): `gpu_measure.ps1`'s host arguments (`Get-GpuMeasureHostArgs`; VDP1 upscaling at the core's
  default, on) plus `--probe`, pinned at High priority on a quiet machine (`Invoke-PerfPinnedRun`). With `-Passes`,
  each Vulkan case has a second run with `--probe-passes` in place of `--probe`. One discarded run per API comes
  first. A gh run takes about 15 s, so the default with `-Passes` (6 games x 4 scales x 3 runs, 74 runs with the
  warm-ups) should take about 20 min (an estimate, not yet timed).
- **The figures**, from the host's summary lines (`Get-PerfProbeStat`, `Get-PerfPassStat` in `common.ps1`): mean and
  99th percentile over the recorded frames, in microseconds.
  - `vdp1_gpu_us` (`vkhost: probe: vdp1_gpu_us`): VDP1's GPU time per VDP2 frame, from GPU timestamps around its
    record calls, on both APIs.
  - `frame_gpu_us` (`vkhost: probe: frame_gpu_us`, OpenGL only): the GPU wall time between two GL timestamps, one
    before a shown frame's record and one after its draw (`GlOutput`'s frame probe). The GPU writes a timestamp when
    it reaches it, so on GL the span includes any time the GPU sat idle inside it while the CPU was still recording.
    It is the GPU time of the shown frame's record and draw (an upper bound for that work); VDP1 work recorded in sync
    submits is in `vdp1_gpu_us`, which covers every VDP1 record call, so the conservative bound for a frame's GPU time
    is `frame_gpu_us + vdp1_gpu_us` (the stage 4 speed record in `regression_gate.md` gives it). A span is
    logged when a later frame finds its result available, and the host keeps the lines logged while it records: the
    first recorded frame logs the last warmup frame's span, and the last frame's span, logged at `context_destroy`,
    is dropped. The figures are shifted, usually by one frame, which does not matter for the means.
  - `all_total` (`vkhost: passes: all_total`, Vulkan with `-Passes`): every VDP1 and VDP2 pass of a frame added up,
    no frame output pass, measured with a timestamp after each pass (which perturbs the timing a little).
  - `cpu`: the probe run's own ms/frame without the host readback, with the probe on. Context only: D14's `cpu`
    figures are `gpu_measure.ps1 -Api vulkan,opengl -Scales 1,4`'s.
- **Vulkan has no whole-frame GPU time** (plan 4b, correction 2): its `vdp1_gpu_us` and `all_total` measure other spans
  than OpenGL's `frame_gpu_us`. They are recorded beside it with that caveat (R-4b-3), and D14's bar is judged on
  OpenGL's own figures only, on their **means**: the `cpu` mean at 1x and 4x (`gpu_measure.ps1`'s) and the
  `frame_gpu_us` mean at 1x-4x. The 99th percentiles are reported beside them, not held to the bar.
- **A rejected run** (its reason in the `rejected` column): no exit 0 with a timing line; a log that does not show the
  whole run on the GPU renderer with VDP1 on the GPU at the case's scale and VDP1 upscaling never switched off
  (`Get-PerfGpuFallback`, `Get-PerfGlFallback -Scale`); a core that logged no GPU timestamps; or no summary line for a
  figure the run is for. A case with a rejected run has every figure empty, those of its other run (the `--probe` run
  beside a rejected `--probe-passes` run) and the figures its run did log too (`New-GpuProbeRow` in `common.ps1`).
- Output (`-Out`, default `%TEMP%\opencode\perf-gpu-probe\<timestamp>`; its earlier outputs there are deleted first):
  `gpu_probe.md` (the table, with what each figure is and the caveats above in its header), `provenance.json`,
  `logs\` (each run's stderr) and `gpu_probe.csv`, whose columns are
  `api,game,scale,cpu,vdp1_gpu_mean,vdp1_gpu_p99,frame_gpu_mean,frame_gpu_p99,passes_mean,passes_p99,rejected`.
- **Exit codes.** 0: every run gave its figures. 2: a script error, a missing ROM, BIOS, state or `brimir_vkhost.exe`
  (all checked before the first run), or a rejected run.

## regression_gate.ps1 - the gate of a renderer branch

```powershell
tools\perf\regression_gate.ps1 -Base <commit>    # the working tree against <commit>: the five checks at their defaults
tools\perf\regression_gate.ps1 -Base <commit> [-Out <dir>] [-Skip 'sw-speed,sw-dll-speed,vk-speed'] [-Rounds 6]
    [-FailPercent 2]
    [-SwWindows 'gh,vf2,sfz3'] [-VkGames 'rally,vf2,pdz,burning,gh,sfz3'] [-VkScales '1,4']
```

Builds the base (`baseline.ps1 -Commit <Base>`) and the working tree with its uncommitted changes (`baseline.ps1 -Tree`,
into `.\build-lto\bin`), then runs five checks of the tree against the base, one after the other (a timing check never
runs beside another check):

| check | what runs | passes when |
|---|---|---|
| `sw-output` | `prove.ps1 -States` | frames, audio and states are identical on the 9 windows x 2 modes |
| `vk-output` | `gpu_hash_runs.ps1 -Games` on each build | both runs exit 0 (no case failed or left the GPU renderer), each has a `<case>.txt` for every case of its `cases.txt` and no other (51 cases, the same list on both sides), and the files are the same on both sides |
| `sw-speed` | `measure.ps1 -SelfCheck -SelfCheckWindows gh` on `-SwWindows`, `-Rounds` rounds | no window x mode is `SLOWER` by `-FailPercent` or more in p50 |
| `sw-dll-speed` | `gpu_measure.ps1 -Api software -SelfCheck` on the windows of `-SwWindows` that load a game, at 1x, `-Rounds` rounds | no game is `SLOWER` by `-FailPercent` or more in total or cpu (the software renderer through `brimir_libretro.dll` and `brimir_vkhost`); a slowdown of one game alone is re-measured (below) |
| `vk-speed` | `gpu_measure.ps1 -SelfCheck` on `-VkGames` x `-VkScales`, `-Rounds` rounds | no game x scale is `SLOWER` by `-FailPercent` or more in total or cpu; a slowdown of one game alone is re-measured (below) |

- **A check ends as** `pass`; `FAIL` (a difference or a slowdown, with the cases); `NOT MEASURED` (the self-check of a
  timing check failed, exit 3 of its script: one build against itself differed by more than the self-check's limit,
  so the machine could not measure then; run the gate again); `ERROR` (a build or a script failed, a script left no
  result or a short one, a Vulkan case has no file because its game was skipped, or a timing case ended without a
  result, exit 2 of its script); or `skipped` (`-Skip`). `NOT MEASURED` does not need a busy machine: in the first
  gate run of 2026-12-13 no run of the failed self-check started above 3.7 % load.
- **How a status is decided.** `gate_lib.ps1` maps each script's exit code and the rows of its result to the status
  (`Get-GateProveStatus`, `Get-GateHashStatus`, `Get-GateSpeedStatus`), and the statuses to the exit code and the
  verdict (`Test-GateSameSource`, `Get-GateExitCode`, `Get-GateVerdict`; all tested in `tests\perf.Tests.ps1`). A
  result must have exactly one row for every case the check asked for: 18 window x mode pairs in `prove.csv`,
  `-SwWindows` x 2 modes in `measure-summary.csv`, the games of `-SwWindows` at 1x in `sw-dll-speed`'s and
  `-VkGames` x `-VkScales` in `vk-speed`'s `gpu_measure-summary.csv`. For
  `vk-output` each `gpu_hash_runs.ps1` run writes the cases it set out to run to `<Out>-logs\cases.txt`, the cases of
  a skipped game included; its `<case>.txt` files must be exactly that list, and the two runs' lists the same, so two
  runs that are short alike do not compare as identical. An exit code that is not listed, no exit code at all, a
  missing result or a short one is `ERROR`, never `pass`.
- **A Vulkan case that left the GPU renderer fails.** `gpu_hash_runs.ps1` fails a case whose log shows a fallback to
  software, a lower scale or VDP1 upscaling switched off (`gpu_hash_runs.md`): otherwise the same fallback on both
  builds would compare as identical. Five BIOS cases are exempt by design.
- **The timing rule** is `Test-PerfSlowdownFails`: only a consistent slowdown fails, verdict `SLOWER` (the same sign in
  80 % of the rounds) with a median of `-FailPercent` (2 %) or more. `noise` passes, and so does a consistent slowdown
  below the limit (it is in `measure.md` or `gpu_measure.md`; explain it in the results).
- **The re-measure of a lone game's slowdown** (added in stage 4b, R-4b-2). `sfz3`'s time through the DLL flips by
  about +-3.5 to 3.9 % per session with identical builds: in the stage 4a gate every A run took 4.91-4.99 ms and every
  B run 5.10-5.19 ms, and a later run with the same files had A 5.15 and B 4.98 (R-4a-3). The mode is fixed per
  cached DLL image within a session, so 6 rounds read it as a consistent slowdown of one game. When `sw-dll-speed` or
  `vk-speed` fails by the slowdown rule with every case measured and every failing row of one game
  (`Get-GateRemeasureGame`), the gate runs `gpu_measure.ps1` once more for that game alone: the same `-Api`, `-Scales`
  and `-FailPercent`, `-Rounds 11 -FreshCopies`, no self-check, into `<Out>\<check>-remeasure` with its output in
  `logs\<check>-remeasure.log` (`Resolve-GateSpeedCheck` decides, from the re-measure's summary and its
  `gpu_measure.csv`). At most one re-measure per check; any other result (two games, a metric not measured, an error,
  a self-check that failed) stands as before.
- **The re-measure decides only when the core's load address varied per run.** It may turn the failure into a pass
  only when its own `coreBase` column shows 3 or more distinct bases on each side in every game x scale case, over
  that case's used runs (`Get-GateCoreBases`: counted per case, since a case is judged on its own runs; bases pooled
  over the scales could reach 3 with fewer in each); then the check takes the re-measure's status (`pass`, `fail`,
  `NOT MEASURED` or `ERROR`), but a `pass` only when the lower quartiles pass too (below). Otherwise the first failure
  stands, and the line says so. The line in `gate.md` always gives both results, both figures and the bases:
  `<first result>; re-measured: <game> on fresh copies of both builds, 11 rounds, by the median and the lower
  quartiles: <status> (<result>); figures <case> <metric> median x %, lower quartile y %; ...; core bases <case>: A: n
  distinct (...), B: m distinct (...); <case>: ...`, and when a case did not vary `; re-measure inconclusive: core
  bases did not vary (<case>: A: n distinct, B: m distinct)` for each such case (`Get-GateRemeasuredStatus`). Why: with
  A and B at one shared base, where the two builds' code sits against that base can favour B, and a real slowdown could
  read as `faster` and pass. Fresh copies alone do not vary the base (every copy of a sequence loaded at one base in the
  stage 4b smokes), so `gpu_measure.ps1 -FreshCopies` maps 0-3 spacer images of the core before each run; in its smokes
  the base followed the spacer count on both builds (11 rounds: 5 distinct bases on one side, 4 on the other; two builds
  of different sizes, each its own bases). Should a re-measure still show fewer than 3 bases on a side, the gate keeps
  the failure and stops for the maintainer.
- **A pass by the median needs the lower quartiles too** (added after the stage 4b review, I1). For every case and
  metric each side's 25th percentile of its used runs in `gpu_measure.csv` is taken (`Get-PerfQuantile`, linear
  between the closest ranks), and B's over A's must be below `-FailPercent`, as the median must
  (`Get-PerfLowerQuartileChange`, `Get-GateRemeasureFigures`). If one fails, or cannot be computed, the first failure
  stands, marked `; lower quartiles not passed: <case> <metric> y % (B's over A's, 2 % or more fails)`. Why: the flip
  can strike one side only. In the stage 4b gate's re-measure (Task 13, sfz3 1x) A was slow in 5 of 11 runs
  (5.375-5.398 ms cpu against 5.175-5.258) and B in none (5.169-5.218), and 4 of A's 5 slow runs had 3 spacers (the
  spacer layout may itself put a copy into a mode). The slow A runs pulled the median of 1x's cpu B/A down to -1.26 %;
  with every B run 3 % slower it is +1.71 %, which the median alone passes, while B's lower quartile over A's is
  +2.9 % and fails. A one-sided slow mode cannot raise a side's lower quartile while that side has 4 or more fast runs
  of 11 (the 25th percentile of 11 runs lies between the 3rd and 4th fastest, `Get-PerfQuantile`).
- **What the re-measure can tell.** On fresh copies at varied bases the flip is no longer fixed per build. When it
  strikes both sides alike, a code change shifts every round's B/A alike and the median of 11 rounds follows it: the
  flip alone (`1.037, 1, 1, 0.963, 1, 1, 1.037, 1, 0.963, 1, 1`) reads 0 % and passes, a real +2 % with the flip
  (`1.057, 1.02, 1.02, 0.983, 1.02, 1.057, 1.02, 0.983, 1.02, 1.02, 1.02`) reads +2 % (`Get-PerfMedianVerdict`'s cases
  in `tests\perf.Tests.ps1`). But the flip can strike one side only (Task 13's re-measure: A slow 5/11, B 0/11), and
  then the median alone is not enough: slow A runs pull it down, and on Task 13's own 1x cpu figures a real slowdown
  of up to about +3.3 % would have passed it. The odds of the re-measure passing, from a Monte Carlo of 11 rounds
  (each run of a side slow by +3.7 % with the probability given, per-run noise 0.3 %, 20000 trials; the pass rules
  are `Get-PerfMedianVerdict`'s and `Get-PerfLowerQuartileChange`'s at 2 %; the script is kept with plan 4b's fix-wave
  evidence, outside the repository):

  | real effect | both sides, slow half the time: median alone | the same: median and lower quartiles | A only, slow 45 %: median alone | the same: median and lower quartiles | A only, slow 60 %: median alone | the same: median and lower quartiles |
  |---|---|---|---|---|---|---|
  | 0 % (the flip alone) | 97 % | 94 % | 100 % | 100 % | 100 % | 100 % |
  | +2 % | 49 % | 37 % | 94 % | 81 % | 99 % | 92 % |
  | +2.5 % | 9 % | 5 % | 55 % | 13 % | 85 % | 40 % |
  | +3 % | 4 % | 2 % | 38 % | 6 % | 76 % | 29 % |
  | +4 % | 3 % | 1 % | 37 % | 4 % | 75 % | 19 % |
  | +5.5 % | 1 % | 0.2 % | 12 % | 1 % | 33 % | 7 % |

  The first two columns are the page-driven model the stage 4b review's table assumed (it gave 96 %, 50 %, 9-26 %,
  3-12 % and 3.5 %); the next two are about Task 13's re-measure. The lower quartiles cost little when the flip
  strikes both sides (identical builds fail 6 % of re-measures instead of 3 %), and cut a one-sided mix's passes of a
  real +3 % from 38 % to 6 %. They do not help once a side is slow in most of its runs (A slow 60 %: still 29 %): a
  re-measure whose runs show a one-sided mode in most of one side's runs is for the maintainer to read, whatever its
  status. Why the flip struck A only there is R-4a-3's open investigation item (the spacers, the pages or the layout).
  The base check above is what keeps a layout x base effect from passing a real slowdown; the table does not cover
  that case. The 80 % same-sign rule is not used in the re-measure: with per-run noise of +-3.7 % it would read a real
  +2 % as `noise`. The gate's own runs keep the cached builds and the same-sign rule (fresh copies in every gate would
  make that rule blind); a re-measure in a fresh session was rejected (the cached image may keep its mode).
- **`sw-dll-speed`** (added 2026-12-16) times the software renderer in the DLL, the path RetroArch users without
  Vulkan run: `sw-speed` times `brimir_bench.exe`, whose layout is not the DLL's, and in the 2026-12-16 investigation
  the two disagreed in sign for one build. It takes the games of `-SwWindows` (gh, vf2, sfz3 at the defaults; the BIOS
  window loads no game and is left out: a `-SwWindows` without a game is refused unless the check is skipped), 1x,
  `-Rounds` rounds, the self-check on gh, and the 2 % rule on total and cpu.
- **What the timing checks cannot see or tell.** `sw-speed` times `brimir_bench.exe`, not the `brimir_libretro.dll` a
  frontend loads; `sw-dll-speed` and `vk-speed` run the DLL. The gate cannot tell a slower renderer from an effect of
  where the linker placed the code. In the gate run of 2026-12-13 and the runs made after it, the DLL needed about 1 %
  more CPU time per frame on the development machine, on both renderers, and the bench did not: a change in the size
  of code linked ahead of the emulator had moved the code behind it. The 2026-12-16 investigation measured 1 to 2.7 %
  for such moves of identical machine code, in the bench and in the DLL. Since then the core's code has a fixed place
  at the start of `.text` with MSVC ("Code layout" below), so code added ahead of it no longer moves it; the code
  outside the core (the C runtime's `memcpy` and `memset` among it) still moves, and the builds without MSVC (Linux,
  Android) keep their layout. A consistent slowdown below the limit is listed in the gate run's record with what is
  known of its cause (`regression_gate.md`, "Gate runs").
- **`gate.md`** in `-Out` (default `%TEMP%\opencode\gate\<timestamp>`): the two builds (commit, `git status --porcelain`
  at build, `DIRTY` with its lines for uncommitted changes, the SHA-256 of bench, core and host), the parameters that
  are not at their defaults, one line per check, and the verdict: `GATE: PASS`, `GATE: PASS (reduced: ...)`,
  `GATE: FAIL` or `GATE: INCOMPLETE (...)`. The scripts' output is in `logs\<name>.log`, their results in `sw-output`,
  `hash-base`, `hash-new` (with `hash-base-logs` and `hash-new-logs`), `sw-speed`, `sw-dll-speed` and `vk-speed`
  (and `sw-dll-speed-remeasure` or `vk-speed-remeasure` after a re-measure). An earlier `gate.md` in `-Out` is deleted
  as soon as the gate starts; the gate's other earlier results there are deleted once the parameters are checked, so
  a typo on a rerun costs only the old `gate.md`.
- **Base and tree the same commit.** When `-Base` is the tree's own commit and the tree's `git status --porcelain` at
  build has no line other than untracked files (`??`), both builds are of one source and there is nothing to compare:
  the gate says so after the builds, still runs its checks, and ends with
  `GATE: INCOMPLETE (nothing to compare: base and tree are the same commit)` and exit 3, unless a check failed or
  ended with an error (two builds of one source that differ are a finding: `GATE: FAIL`). This is what `-Base master`
  gives on `master`, or after the branch is merged. A tree with a change to a tracked file is a real comparison with
  its HEAD and can pass; `gate.md` then says in a line of its own that it compared the commit with the tree's
  uncommitted changes, which says nothing about a branch. `-Base` must be the commit the branch started from. A branch
  whose commit differs from its base is compared like any other, also when its binaries equal the base's (docs or
  scripts only).
- **Exit codes.** 0: every check passed (`GATE: PASS`, or `GATE: PASS (reduced: ...)`). 1: a check failed or was not
  measured (`GATE: FAIL`). 2: a build or a check ended with an error (`GATE: FAIL`), or the gate stopped before its
  report and wrote no `gate.md`: a wrong parameter value, an unknown argument, or an error of the gate itself outside a
  check. 3: nothing failed, but a check was skipped or there was nothing to compare (`GATE: INCOMPLETE`, with the
  reason). 2 wins over 1, and 1 over 3.
- **Exit 1 without a new `gate.md`.** Started with `pwsh -File`, a parameter PowerShell cannot bind (`-Rounds abc`)
  ends with exit 1 before the script runs: nothing is written, and an earlier `gate.md` in `-Out` stays as it was.
  The verdict of a run is the `gate.md` with that run's date.
- **`-Skip` never passes.** It is for working on the gate itself, or for the output checks alone on a machine in use
  (`-Skip 'sw-speed,sw-dll-speed,vk-speed'`): the best such a run can end with is exit 3.
- **Other parameters than the defaults** (fewer rounds, windows, games or scales, another limit) are named in
  `gate.md`, and in the verdict when the run passes: `GATE: PASS (reduced: -Rounds 2 -SwWindows gh)`, exit 0. Every
  parameter that is not at its default is named so, whichever way it differs. Such a run is not the bar below, which
  is the plain `GATE: PASS`.
- **The same binaries on both sides.** When both `brimir_bench.exe` have the same SHA-256, the gate passes `-AllowSame`
  to `prove.ps1`, which otherwise refuses to compare a bench with itself, and `gate.md` names every binary that is the
  same file on both sides. Two builds of one commit in two directories were not byte-identical (the gate of a tree
  against its own HEAD: three different SHA-256 on each side), so this is rare.
- Each script runs in a child PowerShell, so the exit code the gate reads is the script's own.
- Time (the development machine): the gate run of 2026-12-13 that passed took 95 min at the defaults, with the base
  build reused and the tree's build up to date: `sw-output` 1.7 min, `vk-output` 20.5 min (two runs of 51 cases), so
  about 23 min before the timing checks, then `sw-speed` 16 min (90 `measure.ps1` runs) and `vk-speed` 56 min (162
  `gpu_measure.ps1` runs). A build from scratch adds about 2.5 min for each side (a base already built is reused, an
  unchanged tree takes seconds), and runs that wait for a quiet machine add their waits (3 s at most in that run).
  `sw-dll-speed`, added after that run, adds about 9 min at the defaults (46 runs: one discarded run per build, 8 of
  the self-check, 36 in 6 rounds of 3 games), so about 105 min in all.

## Code layout (MSVC)

The emulator's machine code runs 1 to 2.7 % faster or slower depending only on where the linker puts it, and code
linked ahead of it (the frontend, the renderers, the C++ runtime's static initializers) moved it with every change in
their size (`.superpowers/sdd/2026-12-16-sw-slowdown/phase1-report.md`, not in git). With MSVC the core's code
therefore has a fixed place at the start of `.text`, and the GPU code a Vulkan frame runs right after it
(`src/core/CMakeLists.txt`, `BRIMIR_CORE_CODE_SECTION`, ON):

- The linker sorts the `.text$<x>` sections by `<x>`. `.text$a0`, `.text$a1`, `.text$b0` and `.text$b1` come ahead
  of `.text$di` (static initializers) and `.text$mn` (all other code), so `.text` starts with the core whatever is
  linked ahead of it. The four sections, in this order:
  - `.text$a0`: the core's per-frame code;
  - `.text$a1`: the rest of the core;
  - `.text$b0`: the API-neutral GPU code (`brimir-vdp2-front`, `brimir-vdp1-front`, `brimir-gpu-common`);
  - `.text$b1`: the Vulkan renderer (`brimir-gpu`; Vulkan builds only).
- `.text$c0`, behind those four, holds the core's code that only runs with an option on and would move the code above
  if it were among it: the vertex tracker of VDP1 Exact Corners (a pragma in `vertex_tracker.cpp`) and, in the hot
  sources, the functions marked `BRIMIR_NOT_HOT` (`ymir/util/inline.hpp`). With the tracker in `.text$a0`, Vulkan
  `cpu` time with the option off was 0.5 to 1.9 % higher in all 12 cases; with it in `.text$a1` the Vulkan code still
  moved 64 to 87 KB. The check below does not look at this section.
- The GPU libraries got their sections because their code moved too: with the core fixed, every `brimir-gpu`,
  `brimir-gpu-common` and VDP front-end function still moved 27 to 74 KB in the DLL when the frontend and the OpenGL
  renderer grew, and Vulkan `cpu` time on one game moved 0.6-1.3 % with it (`regression_gate.md`, the entry "2026-12-17,
  `feature/opengl-renderer` after the core code section"). A second graphics API's renderer stays in `.text$mn`, behind
  the Vulkan code, so it does not move it either.
- `.text$a0` holds the per-frame code: `sh2.cpp`, `saturn.cpp`, `memory.cpp`, `scu.cpp`, `scu_dsp.cpp`, `vdp.cpp`,
  `vdp_renderer_sw.cpp`, `scsp.cpp`, `scsp_slot.cpp`, `scsp_dsp.cpp`, `m68k.cpp`. Each is compiled through a generated
  unit (`<build>/src/core/code_seg_hot/<name>.cpp`) that includes `code_seg/hot.h` behind the precompiled header and
  then the source. `.text$a1` holds the rest of the core: `code_seg/rest.h` is force-included (`/FI`) into every unit
  of `brimir-core`, its precompiled header included, so the PCH carries the pragma.
- A per-source `/FI` does not work here: with `/Yu` the compiler skips everything ahead of the precompiled header, so
  such a pragma is dropped without a warning (tried: the objects had `.text$mn` only).
- The GPU libraries get theirs the same way, one header per section: `code_seg/gpu_front.h` (`.text$b0`) and
  `code_seg/gpu_vulkan.h` (`.text$b1`), force-included into every unit of the target, its precompiled header
  included (`brimir_code_section(<target> <header>)` in `src/core/CMakeLists.txt`).
- Only these targets get a pragma. The frontend, the bridge, the libretro API, the JIT, the tests and the tools keep
  `.text$mn`; the other targets that build their own PCH from `brimir-core`'s header list do not get it.
- Not with clang-cl, GCC or Clang: their layout is as before. GCC's `-falign-functions` is not used.
- The static initializers, `memcpy` / `memset` and the `std::` functions shared with other targets stay in `.text$mn`
  and still move with the code ahead of them.
- In a Release+LTO build `.text$a0` and every core function in it are at the same offsets in `brimir_bench.exe` and
  `brimir_libretro.dll`, so `sw-speed` (the bench) and the DLL time the same layout of the hot code.

**The check.** MSVC links `brimir_libretro.dll` and `brimir_bench.exe` with `/MAP` (`bin\<name>.map`; it leaves the
image as it is: a relink without it gave the same `.text`, 0 bytes different). The ctest entry `code_layout`
(`tests/code_layout_check.cmake`, MSVC builds only, run by CI's Windows job) reads both maps and fails unless:

- `.text` starts with `.text$a0` at offset 0, then `.text$a1`, then `.text$b0` and `.text$b1` (the DLL in a Vulkan
  build has both, in an OpenGL-only build `.text$b0`, since `brimir-gl` links the front ends and `brimir-gpu-common`;
  no build without Vulkan has `.text$b1`). Only the libretro API installs a GPU renderer: the bench, and the DLL with
  neither API, have the `b` sections of the GPU code they link, if any (the bench: the few `brimir-gpu-common`
  functions the bridge calls). `tests/CMakeLists.txt` passes `-DVULKAN=` and `-DOPENGL=` from `BRIMIR_VULKAN` and
  `BRIMIR_OPENGL`;
- every function below the end of `.text$a1` comes from `brimir-core`, and every function from there to the end of
  the last `b` section from `brimir-vdp2-front`, `brimir-vdp1-front`, `brimir-gpu-common` or `brimir-gpu` (or is
  folded by `/OPT:ICF` into one of those functions, at the same address), so `brimir-gl` stays in `.text$mn`;
- the SH-2 interpreter (`SH2::Advance`), the scheduler (`Saturn::Run`), `SCU::RunDMA`, `VDP::VDP1ProcessCommand`,
  `SoftwareVDPRenderer::VDP2DrawLine`, `SCSP::SCSPThreadLoop` and `MC68EC000::Execute` are in `.text$a0`;
- in the DLL with Vulkan or OpenGL, `Vdp2FrontEnd::RenderLine`, `Vdp1FrontEnd::ExecuteCommand` and
  `GpuVdpRendererCore::RecordVdp1Work` are in `.text$b0`; with Vulkan, `Vdp2VulkanBackend::Record` and
  `Vdp1VulkanBackend::Record` in `.text$b1`;
- `CoreWrapper::RunFrame` (and `retro_run` in the DLL) come after the last of these sections;
- the map's timestamp is the binary's (a stale map fails).

It prints each section's size, each hot function's offset and its offset mod 64. A build with
`-DBRIMIR_CORE_CODE_SECTION=OFF` (the layout before) fails it: ".text does not start with .text$a0 at offset 0 and
.text$a1 (it starts with .text$di, .text$mn, ...)".

## The bar for a renderer branch

A branch that changes a renderer, or code a renderer shares, is ready to merge when all four hold:

1. `tools\perf\regression_gate.ps1 -Base <the branch's base>` at its default parameters ends with `GATE: PASS`
   (exit 0; not `GATE: PASS (reduced: ...)`). The base is `master` at the branch point, and the tree is the branch
   head without changes to tracked files: `gate.md`'s tree line names the head commit, what it lists after `DIRTY`,
   if anything, is only untracked files (`??`) that are not part of the build, and there is no "base and tree are the
   same commit" line. The gate does not pass a clean tree compared with its own commit (`GATE: INCOMPLETE`, exit 3).
   It reports a tree with changes to tracked files, also against its own HEAD, but does not fail it: that is for
   whoever reads `gate.md` to see.
2. `ctest --test-dir build` with `BRIMIR_REQUIRE_VULKAN=1` is 100 % green (with it a missing Vulkan device fails
   instead of skipping).
3. CI is green on the pushed branch (lavapipe, the `BRIMIR_VULKAN=OFF` TSan job, Android; its macOS job is off at
   present).
4. An intended output change is named, explained and approved by the maintainer before a baseline moves. The gate
   reports it as a `FAIL` of `sw-output` or `vk-output` like any other difference; it is not settled with `-Skip`.

The gate needs the ROMs, the BIOS images, the perf records and a GPU, so it runs locally, not in CI. Each gate run is
recorded in `regression_gate.md`.

## Against a release older than the harness

Benches from before Task 0 (v0.7.2 and older) have no `--audio-hash`, `--save-state-every` or `--fixed-rtc`. The bench
is also part of the LTO set, so a different bench source moves the core's code. To compare against such a release, build
the release's core with the current bench source:

```powershell
git worktree add --detach $env:TEMP\opencode\perf-v072-hb f395c6f
git -C $env:TEMP\opencode\perf-v072-hb checkout <head> -- tools/brimir_bench.cpp tools/stream_hash.hpp
tools\perf\baseline.ps1 -Tree $env:TEMP\opencode\perf-v072-hb
```

The bench source only adds tools and changes no output. `prove.ps1 -NoAudio` of the original v0.7.2 bench against
this build was identical on 18/18 windows.

## Results of the 2026-11 round

Head `765ba81` against v0.7.2 (the build above), 8 rounds, p50 ms/frame, v0.7.2 -> head:

| window | threaded | unthreaded |
|---|---|---|
| bios | 7.71 -> 4.00 (-48 %) | 9.86 -> 5.89 (-40 %) |
| rally | 7.03 -> 4.97 (-29 %) | 15.14 -> 10.47 (-31 %) |
| vf2 | 18.43 -> 6.72 (-64 %) | 41.96 -> 16.19 (-61 %) |
| burning | 9.08 -> 6.78 (-25 %) | 15.31 -> 9.81 (-36 %) |
| pdz | 8.04 -> 6.00 (-25 %) | 13.66 -> 9.02 (-34 %) |
| megamix | 17.62 -> 6.91 (-61 %) | 39.38 -> 16.17 (-59 %) |
| gh | 7.18 -> 5.03 (-30 %) | 12.20 -> 6.83 (-44 %) |
| sfz3 | 11.09 -> 4.80 (-57 %) | 16.55 -> 7.57 (-54 %) |
| astal | 9.03 -> 7.25 (-20 %) | 16.46 -> 11.72 (-29 %) |

Every round had the same sign (8/8). The machine ran on the Balanced power plan, with Zoom and Radeon Software open,
using `measure.ps1`'s isolation.

## Typical task flow

```powershell
$base = tools\perf\baseline.ps1 -Commit <task base> | Select-Object -Last 1
$new  = tools\perf\baseline.ps1 -Tree . | Select-Object -Last 1
tools\perf\prove.ps1 -Base $base -New $new -States
tools\perf\measure.ps1 -A $base -B $new -SelfCheck -Windows <targets> -Rounds 8
```

A renderer branch, before it merges (on a quiet machine):

```powershell
tools\perf\regression_gate.ps1 -Base <master at the branch point>; "exit $LASTEXITCODE"
```
