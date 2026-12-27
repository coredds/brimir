# Brimir tools

## brimir_bench — headless frame benchmark

Runs real content without a frontend and reports host time per frame and the
share of emulation time spent in each SH-2 CPU. Used for the SH-2 JIT baseline
(`design/sh2-baseline.md`) and for before/after comparisons.

Build:

```powershell
cmake --build build --target brimir_bench
```

**Developer log.** The core's developer log (Ymir's `devlog`, printed to stdout) is compiled out by default, as in
the release cores; it is on in builds configured with `-DBRIMIR_BUILD_TESTS=ON` (the unit test `test_dev_log` needs it)
and can be set with `-DBrimir_ENABLE_DEVLOG=ON|OFF`. CMake caches the option, so an existing build directory keeps the
value it was first configured with; pass it explicitly or use a fresh directory. Formatting the log costs time (a game that logged thousands of
lines per frame ran at 16 fps instead of 290 fps), so benchmark with a build without tests, for example
`cmake -B build-release -G Ninja -DBRIMIR_BUILD_TESTS=OFF`, and expect the bench's stdout to be only its own lines.

Run `brimir_bench --help` for all options.

Benchmark a game from boot (no controller input, so it stays on the title or
attract screens):

```powershell
build\bin\brimir_bench.exe --bios system\sega_101.bin --game "D:\Saturn\Game.cue" --system-dir system --frames 1800
```

`--system-dir` must point to a directory that holds a configured
`brimir_saturn_rtc_<jp|us_eu>.smpc` (BIOS language and clock settings, STE=1).
The suffix follows the region of the BIOS image, not the disc, so you need a
configured file for each BIOS region you use. Completing the BIOS
language/clock setup once in RetroArch with Brimir only configures the file for
the region of the BIOS used there. Either repeat the setup with each BIOS
region, or copy the configured file to the other name (for example
`brimir_saturn_rtc_us_eu.smpc` to `brimir_saturn_rtc_jp.smpc`; this is how the
committed baseline was measured). Without a configured file the BIOS stops at
its first-boot setup screen, waits for input, and never boots the disc (the
slave SH-2 then reports 0.000 ms).

The core writes RTC files back into the system directory, as it does under
RetroArch (before 0.7.0 it could also write a stray `brimir_saturn_rtc_none.smpc`). Use a
scratch copy of the system directory rather than the real RetroArch folder.
`--system-dir` has no effect without `--game` (the no-disc path does not load
SMPC settings). If it is omitted, the per-run temp directory is used, which is
always unconfigured.

An ST-V ROM set (MAME's zip, for example `--game "D:\ROMs\bakubaku.zip"`) needs no
`--bios`: the core takes the ST-V BIOS for the game's regions from `--system-dir`
(MAME's file names, for example `epr-20091.ic8`). Copy the BIOS file into a scratch
directory and pass that; the ST-V path writes no RTC file.

By default the disc image is copied into RAM in the background, if it is no bigger than an eighth of the host's memory,
as with the `brimir_cd_preload`
core option's default. For a CHD that holds the whole compressed file in memory
(peak RSS 366–489 MB for Panzer Dragoon II Zwei and Street Fighter Zero 3 on a
Raspberry Pi 3, against 45–53 MB without it). `--no-cd-preload` reads the image from the file
instead. It does not change emulation, only host memory and I/O; use it for
`--lockstep` on hosts with little RAM, where two cores would otherwise each hold
a copy. The report prints `cd preload : on|off` when a game is loaded.

Backup RAM (`.srm`) and cartridge RAM (`.cart`) are written to a fresh
directory under `%TEMP%\brimir_bench\run-*` that is removed on exit, so saves
from earlier runs never affect results.

Benchmark gameplay: create a save state at the point of interest, then measure
from it. `--dump-at` runs N frames from the loaded content (and optional
`--state`) and writes the core's raw state data:

```powershell
build\bin\brimir_bench.exe --bios system\sega_101.bin --game Game.cue --system-dir system --dump-at 3600 --dump-state game.bstate
build\bin\brimir_bench.exe --bios system\sega_101.bin --game Game.cue --system-dir system --state game.bstate --frames 1800
```

RetroArch `.state` files are accepted only if they contain the raw core data
(no RetroArch container header, no compression); otherwise loading fails with an
error.

`--sh2-jit` runs both SH-2s through the experimental JIT (`design/sh2-jit.md`)
instead of the interpreter, the same as the `brimir_sh2_jit` core option. Run
the same content with and without it to compare. The report then also prints
the JIT backend (`SH2 JIT backend: ir|x64`) and per-CPU executor totals since
startup (warmup included): `blocksRun` (compiled blocks executed),
`interpreted` (instructions handed to the interpreter), `nativeBlocksRun`
(compiled blocks executed as native code), `compileFallbacks` (blocks the
native backend could not compile; they run on the IR interpreter) and
`staleEntries` (native blocks dropped at entry because their code or a code
page changed since they were compiled; each is recompiled and run) and
`chainedBlocks` (native blocks entered directly from the previous block,
without returning to the executor; `nativeBlocksRun / (nativeBlocksRun -
chainedBlocks)` is the average chain length), `resumes` (steps that entered
native code at the PC where the previous slice stopped, without a cache
lookup: the slice ended at a block end or in the middle of a block, at the
cycle limit or for an interrupt; the interrupt, delay-slot and fetch-buffer
gates of a step apply first, so a pending interrupt is still interpreted) and
`runs` (scheduler slices, `Executor::Run` calls; `resumes / runs` is the share
of slices resumed). A `cache` line per CPU adds the block cache's totals: `compiles` (blocks built as IR), `nativeCompiles`
(blocks compiled natively: with a native backend a block runs on the IR
interpreter until its 16th run, `kNativeCompileThreshold`), `compileMs` (host
time building blocks and compiling them natively), `nativeBytesPerBlock`,
`invalidations`, `cachedInsts` (IR instructions of IR-only blocks, against the
IR cap), `irEvictions` (times the IR cap was reached, and how many live IR-only
blocks it evicted; it frees the least recently used IR blocks, live and
retired together, until the IR is below 7/8 of the cap), `irReuses` (IR blocks
dropped because their code changed and taken back from the IR pool when the
same code returned, instead of being built again; `retiredIrInsts` is the IR
the pool holds, counted in `cachedInsts`; `irPoolFreed` counts the pool blocks
the IR cap freed, and `irCapMs` the emulation-thread time of the cap events,
not part of `compileMs`), and flushes by trigger (`codeCap`: native code cap, `requested`:
CPU reset, state load, ...). Every 1800 measured frames a `jit progress` line
per CPU shows the cache occupancy. After the
measured frames, `jit window` sums both CPUs' compile work over the measured
frames (`compileMs` is emulation-thread time only: with the compile worker, the
worker's own time is `workerMs` per frame, and `async` and `dropped` count
the background compiles installed and discarded; `irReuses`, `irPoolFreed` and `irCapMs` as above), and five `slow frame` lines list the slowest measured frames (frame
number counted from startup) with their compile work.

`--jit-backend ir|x64` selects the JIT's code backend (`design/sh2-jit-m2.md`):
`ir` runs compiled blocks on the IR interpreter, `x64` compiles them to native
x86-64 code (only in x86-64 builds; elsewhere the option is rejected). The
default is `x64` when it is built, else `ir`. It needs `--sh2-jit` or
`--lockstep` (where it applies to the JIT core); otherwise it is a usage error.
To compare the backends with the interpreter, run the same content three
times: without `--sh2-jit`, with `--sh2-jit --jit-backend ir` and with
`--sh2-jit --jit-backend x64` (`design/sh2-x64-performance.md` uses the
scenes, warmup and frame counts of `design/sh2-baseline.md`).

On x86-64 with the `x64` backend and at least 4 hardware threads, the JIT
compiles native code on one worker thread, like the `brimir_sh2_jit_compile_thread`
core option set to `auto` (`SH2 JIT compile` shows `worker thread` or
`emulation thread`). `--jit-sync-compile` turns it off: compiles run on the
emulation thread, as with the option OFF. It needs `--sh2-jit` or `--lockstep`
(where it applies to the JIT core), and is the baseline for A/B runs of the
worker.

Output:

```
content      : Game.cue
frames       : 1800 (warmup 120)
sh2 jit      : off
ms/frame     : avg 7.912  p50 7.804  p95 9.120  p99 10.301  max 14.022  over16.7 0
fps (host)   : 126.4
Ymir_RunFrame: 7.850 ms/frame
SH2 master   : 3.120 ms/frame (39.7% of Ymir_RunFrame)
SH2 slave    : 1.004 ms/frame (12.8% of Ymir_RunFrame)
SH2 total    : 4.124 ms/frame (52.5% of Ymir_RunFrame)
```

`over16.7` counts the measured frames whose wall time exceeds 16.7 ms (one
60 Hz frame): the stutter count.

SH-2 time is measured inside `SH2::Advance` and includes on-chip peripherals
(DMA, timers) and bus accesses the CPUs make. VDP rendering runs on worker
threads by default, so `Ymir_RunFrame` is the emulation thread's time only.
With threaded VDP the emulation thread also waits at the end of each frame for
the VDP2 thread, so the frame time can hide a change in SH-2 time.
`--no-threaded-vdp` renders VDP1 and VDP2 on the emulation thread instead (the
report prints `threaded VDP : on|off`); `--lockstep` always runs unthreaded.

### Lockstep validation

```powershell
build\bin\brimir_bench.exe --bios <bios> --game <game> --system-dir <dir> --lockstep 36000 [--jit-backend ir|x64] [--jit-sync-compile]
```

`--jit-backend` selects the JIT core's backend (default `x64` when built).
The JIT core compiles on the worker thread where supported (`asyncCompiles` above 0 on the
`cache` lines shows it was used); `--jit-sync-compile` runs it without. The
lockstep summary prints the executor and block-cache counters of both CPUs;
with `x64`, `compileFallbacks 0` means that every block that reached its native
compile threshold compiled; `blocksRun - nativeBlocksRun` are the IR runs before
that threshold.

`--lockstep N` loads the same content (and optional `--state`) into two cores,
one running both SH-2s through the JIT and one through the interpreter, runs
them side by side for N frames, and compares them after every frame (see
`design/sh2-jit.md` section 7.2). Compared after every frame, in this order:

- the audio samples produced during the frame (count and values);
- both SH-2s: registers, pipeline state, cache arrays and the on-chip
  peripherals (FRT, WDT, DMAC, DIVU, BSC, INTC and the pending interrupt), plus
  the slave SH-2 enable flag;
- low and high work RAM;
- the 32 KiB internal backup RAM, and the contents of a backup memory
  cartridge if one is inserted;
- the save state of every other subsystem (scheduler, system, SCU, SMPC, VDP,
  SCSP, the CD block -- HLE, or SH-1/YGR/CD drive/DRAM when LLE -- and the
  spillover cycle counters);
- the output frame.

In this mode threaded VDP rendering is turned off, and the RTC runs on emulated
time (virtual mode) instead of the host clock, so both cores see the same date
and time. Unless `--state` is given (a save state carries its own RTC time),
both cores' RTC starts at 1994-11-22 00:00:00, so runs are reproducible.
Lockstep runs write the virtual RTC timestamp back to the RTC file in
`--system-dir`, so point `--system-dir` at a scratch copy, not your real
RetroArch system folder.

Before the first frame the JIT core is synchronized from the interpreter core's
full state (`brimir::SyncLockstepCores`: save state plus backup RAM), because
some upstream Ymir fields are never initialized and two fresh cores can
otherwise differ in heap garbage that the comparison sees (see
`design/sh2-jit.md` section 7.2). A failed synchronization exits with code 2.

`--lockstep-reload K` (only with `--lockstep`) tests state loads: after every K
compared frames the run saves the interpreter core's state, runs and compares
K / 2 more frames, then loads the saved state into both cores
(`brimir::LoadLockstepState`) and continues; the cores are compared right after
the load too. Replayed frames count toward N. The JIT core keeps its compiled
code across the load, so this checks that cached blocks never run against
memory they were not compiled for.

Progress is printed every 600 frames (with `--lockstep-reload`, after every
reload cycle):

```
lockstep: 600/36000 frames identical
...
lockstep: OK, 36000 frames identical
SH2 JIT backend: x64
jit master   : blocksRun ...  interpreted ...  nativeBlocksRun ...  compileFallbacks ...  staleEntries ...  chainedBlocks ...  resumes ...  runs ...
cache master : compiles ...  nativeCompiles ...  compileMs ... (build ...  native ...)
               nativeBytesPerBlock ...  invalidations ...  cachedInsts ...
               irEvictions ... (blocks ...)  flushes codeCap ...  requested ...
jit slave    : blocksRun ...  interpreted ...  nativeBlocksRun ...  compileFallbacks ...  staleEntries ...  chainedBlocks ...  resumes ...  runs ...
cache slave  : ...
```

On the first difference it prints the frame number (0-based) and the first
differing field, for example
`lockstep divergence at frame 1234: master SH-2 R4 differs: a=0x... b=0x...`,
`internal backup RAM[0x0123] differs: a=0x... b=0x...` or
`vdp state differs (byte offset N)` (subsystem save states are compared
bytewise, so only the offset within the state is reported)
(`a` is the JIT core), and exits with code 3. `--lockstep` cannot be combined
with `--dump-at`, `--sh2-jit`, `--frames` or `--warmup` (usage error, exit 1):
it always runs one JIT core and one interpreter core for exactly N frames.

Exit codes: 0 success (including `--help`), 1 usage error (usage is printed to
stderr), 2 load or setup failure (BIOS, game, state, missing `--system-dir`,
temp directory errors), 3 lockstep divergence.

### Frame hashes

`--hash` prints one line per measured frame, after the warmup and before the report:

```
frame 0 320x224 65d0bc3658c2307f
```

`<i>` counts from 0, then the frame size and a 64-bit FNV-1a hash of the width, the height and the XRGB8888 pixels
(`tools/frame_hash.hpp`, shared with `brimir_vkhost`, so the two tools' lines compare directly). The hash is computed
outside the timed region. It cannot be combined with `--lockstep` or `--dump-at`. A core built with the developer
log on (the default in builds with `BRIMIR_BUILD_TESTS=ON`, see "Developer log" above) also logs to stdout, so filter
for lines that start with `frame `.

### Audio hashes, per-frame states, fixed RTC

Used by the performance harness (`tools/perf/`, `prove.ps1`) to prove a change leaves the output byte for byte alone.

- `--audio-hash` drains the core's audio output after every measured frame (and once before the window, dropping the
  warmup's output) and prints `audio <i> <samples> <hash>`: the stereo sample count and a 64-bit FNV-1a of the count
  (4 little-endian bytes) and the int16 samples (L, R, ... as little-endian bytes), `tools/stream_hash.hpp`.
- `--save-state-every N <dir>` writes the raw core state (what `--dump-state` writes) to `<dir>/frame_<i>.state` after
  measured frames i = N-1, 2N-1, ... and prints `state <i> <bytes> <hash>` (64-bit FNV-1a of the state bytes). `<dir>`
  must exist; `<dir>` = `-` prints the lines without writing any file. N must be at least 1. At about 7 MB per
  state, N = 1 over 600 frames writes about 4 GB (`prove.ps1` therefore hashes with `-` and writes only the first
  differing state, in a second run with `--frames i+1 --save-state-every i+1 <dir>`).
- `--fixed-rtc` (without `--state`): the RTC runs on the virtual clock from `--lockstep`'s date instead of the host
  clock, so two runs from boot (the BIOS menu) produce identical work RAM and states. A state carries its own RTC.
  With or without `--state`, `--fixed-rtc` also runs the bench process on UTC (`TZ=UTC0`): the core converts RTC dates
  with the C library's local time, so the RTC timestamp and the date the guest reads would otherwise follow the host's
  zone rules (e.g. glibc applies historical daylight saving time, the MSVC runtime the current year's rules) and states
  from different hosts or architectures would differ. The core itself keeps following the user's local time.

The lines are printed after the `frame` lines, outside the timed region; none of the three can be combined with
`--lockstep` or `--dump-at` (`--fixed-rtc` only not with `--lockstep`).

### Widescreen hack and game start

- `--widescreen`: the Widescreen Hack core option on (`brimir_widescreen_hack`, `include/brimir/widescreen.hpp`);
  prints `widescreen: <title> (<region>), tested|untested`, or `widescreen: no hack for this disc`.
- With a disc, every run prints `game started after frame <k>` once the BIOS has started the game (the master SH-2 ran
  IP.BIN's code at the end of frame k, `include/brimir/game_start_gate.hpp`): cheats and the widescreen hack apply
  from frame k + 1 on. From a `--state` saved after that point the line is not printed (the gate is in the state).

### Compatibility sweep (screenshots, input script, summary)

For running many games unattended (`tools/bench_sweep.hpp`). Frame numbers count from 0 over all frames run, warmup
included; the three options below default `--warmup` to 0 (give `--warmup` to keep one). None of them combines with
`--lockstep` or `--dump-at`, and none changes what the other options print.

- `--game <disc> --system-dir <dir>` without `--bios`: the BIOS is chosen as the core's `brimir_bios=auto` does: the
  disc's region (its header's area codes) picks the BIOS file from `<dir>` (any available one if that region's is
  missing). Copy the BIOS files and `brimir_saturn_rtc_<jp|us_eu>.smpc` into a scratch directory. With `--bios` the
  behaviour is as before. The cartridge is the core's `brimir_cartridge=auto`: the game database's cartridge (the bench
  never overrides the core's default), e.g. a 1 MB RAM cartridge for The King of Fighters '97.
- `--screenshot-every N <dir>`: after frames k = N-1, 2N-1, ... (k + 1 frames run), a PNG of the output frame, as
  RetroArch would show it (after the core's overscan crop and rotation), to `<dir>/f<k>.png`. `<dir>` must exist.
- `--input-script <spec>`: Saturn Control Pad on port 1. `button:hold/period` items, comma separated: the button is
  down for `hold` frames at the start of every `period` frames. `start:120/600,a:30/900` holds Start in frames 0-119,
  600-719, ... and A in frames 0-29, 900-929, ... Buttons: `up down left right start a b c x y z l r`; anything else is
  a usage error (exit 1).
- `--sweep-summary <file>`: JSON with `frames_run`; `load_error` (null, or the text; a failed load also exits 2);
  `identical_frames` (`start` and `length` of the longest run of frames with the same frame hash); `audio` (`peak`, and
  the first frame and length in frames of the longest stretch where every sample has |sample| <= 16); `master_pc` and
  `slave_pc` after the last frame (null on a failed load); `wall_seconds` (load included); `bios` (the file used; for an
  ST-V set, the load description) and `cartridge` (what was inserted, `none` for no cartridge) with
  `cartridge_message`. The audio is drained after every frame for it.

#### `compat_sweep.ps1` - the sweep over a game folder

```powershell
pwsh tools\compat_sweep.ps1 [-GameDir F:\OneDrive\Roms\saturn] [-BiosDir F:\OneDrive\Roms\BIOS] [-OutDir <dir>]
    [-Frames 10800] [-InputScript 'start:120/600,a:30/900'] [-ScreenshotEvery 600] [-TimeoutMinutes 15]
    [-LogFloodMB 64] [-LogLimitKB 1024] [-Bench <brimir_bench.exe>] [-Scratch <dir>] [-KeepScratch]
    [-Only <wildcard>,...] [-SheetsOnly] [-CompareWith <other OutDir>]
```

Give `-Bench` a bench from a build without tests (log off, see "Developer log" above), for example
`cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release`, then `cmake --build build-release --target brimir_bench`
and `-Bench build-release\bin\brimir_bench.exe`; the default is `build\bin\brimir_bench.exe`, which is a test build
with the log on (the driver warns when the build's `CMakeCache.txt` says so). Give `-OutDir` for a new run: the default
is the records folder, and a run replaces the folders of the games it runs there.

Runs one `brimir_bench` process per top-level `*.chd` of `-GameDir` (default 10,800 frames, 3 minutes of emulated
time, one screenshot every 600 frames), so a crash or hang ends only that game and the sweep goes on. Each run uses
the options above: BIOS Auto, `--fixed-rtc`, the game database's cartridge, the software renderer, default core
settings. The BIOS files Brimir accepts, the two ROM cartridge dumps (`mpr-18811-mx.ic1`, `mpr-19367-mx.ic1`) and
`brimir_saturn_rtc_<jp|us_eu>.smpc` are copied from `-BiosDir` into a scratch system directory (the subfolder
`sweep-work` of `-Scratch`, default `%LOCALAPPDATA%\Temp\opencode\compat-sweep`), freshly for each game because the core
rewrites the RTC files; nothing is written into `-BiosDir` or `-GameDir`, and the scratch is deleted at the end
(`-KeepScratch` keeps it). The driver deletes only a `sweep-work` folder that holds its marker file
`.compat-sweep-scratch` and refuses any other (it stops with an error, so a mistyped `-Scratch` cannot empty a folder
that is not its own). The default input script holds Start for 120 frames every 600 and A for 30 frames every 900 (Start
gets past title screens, A confirms a menu; the periods differ so the two also come apart).

`-OutDir` (default `docs\superpowers\records\2026-11-27-compat-sweep`, git-ignored) gets per game a folder with the
screenshots `f<k>.png`, `summary.json`, `run.log`/`run.err` (the bench's output), `result.json` and `sheet.png` (the
screenshots in a grid, the frame number under each, via System.Drawing); and `results.json` (all games),
`index.md` (one line per game: status, longest identical-frame run, audio peak and longest silence, BIOS, cartridge,
link to the sheet), `sweep.log` and `sweep.done` (written when the run has ended; remove it before starting a run you
wait on). Status: `loaded` (the process wrote a summary and exited 0), `load error` (the summary has `load_error`),
`crash` (the process ended without a summary; `exit_code` is recorded), `timeout` (killed after `-TimeoutMinutes`) or
`log flood` (see below). `result.json` also holds the SHA-256 of each screenshot.

A bench built with the core's developer log on (a test build, `-DBRIMIR_BUILD_TESTS=ON`, such as the default
`build\bin`) prints the log to stdout, and one game wrote 13 GB of it in 15 minutes and ran at 4 fps. Sweep with a bench
from a build without tests (log off, `-Bench` above). As a guard, the driver checks the size of `run.log` + `run.err`
every second while a game runs; past `-LogFloodMB` (64) it kills the process tree and records `log flood` with the size
reached (`log_bytes_reached` in `result.json`, in MB in `index.md`); the screenshots taken until then stay. After every
run the logs are cut to their first `-LogLimitKB` (1024; normal games write 0.1-0.2 MB).

- `-Only 'Sega Rally*','Panzer*'`: only the games whose name (without `.chd`) matches a wildcard; the other games'
  folders in `-OutDir` stay, so use another `-OutDir` for a trial run. Run it with `pwsh -Command "& ..."` when a
  pattern holds a space or quote.
- `-SheetsOnly`: rebuild the sheets, `results.json` and `index.md` from the folders already in `-OutDir`.
- `-CompareWith <other OutDir>`: compare the games of `-OutDir` with the same games of another sweep (status,
  summary fields without the wall time, screenshot hashes); exit 0 when all are identical. With `--fixed-rtc` two
  sweeps of the same build are identical.

### Instruction and I/O traces (test and diagnostic builds)

Built only with `-DBRIMIR_BUILD_TESTS=ON` or `-DBRIMIR_TRACE=ON` (`tools/bench_trace.hpp`); release builds do not have
these options. They run the interpreter in the core's debug tracing mode (slower) and cannot be combined with
`--sh2-jit` or `--lockstep`. Frames count from 0 over the warmup and measured frames (or `--dump-at`'s).

- `--trace-msh2 <file>`: one line per master SH-2 instruction, `<frame> <PC hex8>`. About 2 MB per frame (0.1 GB per emulated second):
  `--trace-msh2-frames A-B` limits it to frames A..B.
- `--trace-io <file>`: one line per master SH-2 access (or SH-2 DMA transfer unit) to the SMPC (`0x00100000-7F`), the
  IOGA (`0x00400000-7F`), the cartridge beyond the game's ROM data (up to `0x04FFFFFF`, the 315-5881 registers
  included), `0x05000000-0x058FFFFF` (A-bus CS2, CD block) and the SCU registers (`0x05FE0000-CF`):
  `<frame> <PC hex8> <R|W><8|16|32> <addr hex8> <value hex>`. The address is physical (cache-through mirror folded).

The fields match what MAME's debugger prints from watchpoint actions, so an ST-V boot can be compared with MAME's.

## brimir_vkhost - headless libretro host

A frontend without a window: it loads the built `brimir_libretro` library dynamically (LoadLibrary/dlopen), as
RetroArch does, answers the core's environment calls, runs it and records every frame the core displays. Unlike
`brimir_bench` it goes through the libretro API, so it exercises the core options, geometry and video callback paths
that a frontend sees. It is built with `BRIMIR_VULKAN` or `BRIMIR_OPENGL`: the context providers that hardware frames
need are added to it, each with its option (the Vulkan one for `--vulkan`, the OpenGL one for `--opengl`; a flag whose
provider is not built exits 4, as on a machine without the API):

```powershell
cmake --build build --target brimir_vkhost
```

```powershell
build\bin\brimir_vkhost.exe --bios F:\Roms\BIOS\mpr-17933.bin --system-dir %TEMP%\scratch-system --frames 300 --hash
build\bin\brimir_vkhost.exe --bios <bios> --system-dir <dir> --game Game.chd --option brimir_overscan=1 --dump-dir frames
```

`brimir_vkhost` assumes rotation 0 unless `--option brimir_rotation=...` is given, while the core's own default is now
Auto (vertical ST-V games are turned upright, Saturn games never). For a vertical game such as `shienryu` (MAME's ROT270),
pass the game's rotation (`--option brimir_rotation=270`) when using `--hash-sample`, so the sample points map to the
frame the core outputs.

| Flag | Meaning |
| --- | --- |
| `--core <library>` | core to load (default: `brimir_libretro.dll` next to the executable, or `brimir_libretro.so` (`brimir_libretro.dylib` on macOS) next to it or in `../lib`) |
| `--bios <file>` | BIOS image. It is copied into the system directory under its own file name (the core searches that directory) and selected with the `brimir_bios` option, so other BIOS files in the directory are ignored |
| `--game <file>` | content (`cue`, `chd`, `ccd`, `mds`, `iso`, `m3u`). Omit it to run the BIOS menu on its own |
| `--system-dir <dir>` | system directory; default is a fresh temporary one. As for `brimir_bench`, a game needs a configured `brimir_saturn_rtc_<jp\|us_eu>.smpc` in it, and the BIOS is copied into it, so use a scratch copy. One of `--bios` and `--system-dir` is required |
| `--save-dir <dir>` | an existing save directory (`GET_SAVE_DIRECTORY`) in which the host also handles the `.srm` as RetroArch 1.22.2 does (`save.c`): `<content name, or the core's library_name without content>.srm` is copied into `RETRO_MEMORY_SAVE_RAM` right after `retro_load_game` and written back from it before the core is unloaded (not for the `--runahead` second instance, which gets the same directory). `vkhost: srm:` lines say what the core exposed after `retro_load_game` (`formatted`, `all zero (unformatted)`, `unformatted`, or no save RAM), what was loaded and what was saved (vkhost check `save_ram_without_content`). The core reads and writes its own files there too, so use a scratch directory. The directory and the `.srm` name are handled as UTF-8, as the core reads them (on Windows non-ASCII arguments need the UTF-8 code page) |
| `--autosave-every N` | with `--save-dir`: RetroArch's autosave (`save.c` `autosave_thread`, every 10 s by default on Windows and Android): after every Nth frame (counting warmup frames from 0) the `.srm` is written from the `RETRO_MEMORY_SAVE_RAM` pointer kept after `retro_load_game` when the buffer differs from the autosave's copy; RetroArch never asks the core for the pointer again until Close Content. Logs `vkhost: srm: autosave after frame F wrote <file> (<kind>, N non-zero bytes)` and, at the end, the number of autosave writes |
| `--frames N` | recorded frames (default 300) |
| `--warmup N` | frames run before recording (default 120, the same as `brimir_bench`) |
| `--option key=value` | core option override (repeatable). Every other option answers with the default the core declares through `SET_CORE_OPTIONS_V2` |
| `--hash` | one line per recorded frame, `frame <i> <w>x<h> <hash>`, the same as `brimir_bench --hash` |
| `--dump-dir <dir>` | write each recorded frame as `frame_<i>.ppm` |
| `--verbose` | also log core debug messages, geometry changes and AV info changes |
| `--vulkan` | act as a Vulkan frontend (below) and select `brimir_renderer=vulkan` (an explicit `--option` wins) |
| `--opengl` | act as an OpenGL frontend (RetroArch's glcore driver; below) and select `brimir_renderer=opengl` (an explicit `--option` wins). Not with `--vulkan` |
| `--refuse-hw` | refuse `SET_HW_RENDER` and the negotiation interface, as RetroArch does on a gl/d3d driver without driver switching (and in a run-ahead second instance) |
| `--reset-at F` | with `--vulkan` or `--opengl`: a video driver reinit before frame F (counted from 0, warmup included): `context_destroy`, the old device destroyed, a new one through the negotiation (OpenGL: the context and the framebuffer destroyed, new ones made), `context_reset` |
| `--reset-context-at F` | with `--opengl`: the context lost before frame F (counted as `--reset-at`): destroyed without `context_destroy`, a new one made (it may get the old one's handle value) and `context_reset` called. The core must forget the lost context's objects (no GL call on them: the debug output reports a call on a name the new context does not have) and attach again; the summary counts these resets apart (`without context_destroy`) |
| `--fake-gl-version X.Y` | with `--opengl` (not `--compare`): the core's `glGetString(GL_VERSION)` answers `X.Y vkhost --fake-gl-version (the context's: <real>)` and `glGetIntegerv(GL_MAJOR_VERSION / GL_MINOR_VERSION)` X and Y, on any driver (`MESA_GL_VERSION_OVERRIDE` cannot do it: the host needs a 4.3 context itself). 3.3: the core's draw-only frame output (software frames through the blit); 2.1: no usable context (`OpenGL context unusable, no frames presented`; with no earlier frame to repeat nothing is recorded). The value must be `X.Y` and nothing else |
| `--serialize-context released\|other` | with `--opengl` (without `--refuse-hw`; with `--compare opengl` the OpenGL run only): around every `retro_serialize` (and `retro_serialize_size`) the host releases its context (`released`: none current, as on a thread without the frontend's context) or makes a second context of its own current (`other`: a threaded frontend's shared context, or another core's), and makes its own current again afterwards. A core GL call made then reaches no GL and is a problem naming it (`GL calls with no context current (in retro_serialize; the first: ...)`, `... with another context current ...`), counted with the calls outside `retro_run` and the context callbacks. Logs `vkhost: opengl: --serialize-context <mode>: ...` at the start |
| `--fail-serialize-waits` | a test-only fault (`tests/gl_checks.cmake`'s `fence_failed` run), with `--opengl` (without `--refuse-hw`; with `--compare opengl` the OpenGL run only): the core's `glClientWaitSync` in `retro_serialize` answers `GL_WAIT_FAILED` without reaching GL, as a hung GPU's fence would (counted as a serialize wait). The save fails, and the core drops the OpenGL VDP renderer before the next run's emulation (decision 6 of plan 3b) and continues on the software renderer with the frame output. Logs `vkhost: opengl: --fail-serialize-waits: ...` at the start |
| `--reset-in-run F` | the same reinit from inside frame F's `retro_run`, at the core's first environment call, the way RetroArch reinits inside a `SET_SYSTEM_AV_INFO` from `retro_run`. A `SET_SYSTEM_AV_INFO` that changes the frame rate or the maximum geometry while a context is live also triggers one |
| `--reset-in-present F` | the same reinit at frame F's `GET_AUDIO_VIDEO_ENABLE`, after the core emulated the frame (its VDP2 frame ended) and before it records and presents it: that frame is lost with the device (a dupe) |
| `--hide-every N` | before every Nth frame (frames N-1, 2N-1, ... counted from 0, warmup included) one extra frame with video disabled, not recorded (fast-forward or run-ahead frames); compare against a software run with the same N |
| `--state-roundtrip N` | `retro_serialize` + `retro_unserialize` after every Nth frame |
| `--save-state-at F <file>` | `retro_serialize` after frame F (counted from 0, warmup included) into `<file>`; with `--compare` each child writes `<file>.software` or `<file>.vulkan` (`<file>.opengl` with `--compare opengl`) |
| `--load-state <file>` | `retro_unserialize` of `<file>` before the first frame (after `context_reset`, so with the Vulkan renderer installed) |
| `--preferred-hw gl` | with `--vulkan`: `GET_PREFERRED_HW_RENDER` reports GL (RetroArch on the gl driver with driver switching allowed); `SET_HW_RENDER` would still be accepted. The core must not ask. With `--opengl`: it reports `RETRO_HW_CONTEXT_OPENGL` (RetroArch's gl driver, which makes core contexts too): the core asks |
| `--preferred-hw vulkan` | with `--opengl`: `GET_PREFERRED_HW_RENDER` reports Vulkan (RetroArch on the vulkan driver); `SET_HW_RENDER` for OpenGL would still be accepted. The core must not ask (it runs the software renderer) |
| `--fake-api X.Y` | with `--vulkan`: `vkGetPhysicalDeviceProperties` (through the core's `get_instance_proc_addr`) caps `apiVersion` at X.Y; with 1.1 the core uses its copy-only output |
| `--grow-mask F` | with `--vulkan`: sync index mask `0b1` until frame F, then `0b111` (after waiting for the device) |
| `--fail-compute-on-grow` | with `--grow-mask`: the core's `vkCreateComputePipelines` fails once the mask has grown (fault injection: the core degrades to copy-only) |
| `--fail-compute-on-reset` | with `--vulkan`: the core's `vkCreateComputePipelines` fails for every context after the first (a reinit then ends in the copy-only output) |
| `--runahead` | run-ahead simulation: before each frame the main instance runs one hidden frame (`GET_AUDIO_VIDEO_ENABLE` without video); a second instance (a copy of the library, refused a hardware context) runs one frame per frame with audio and video disabled. With `--vulkan` it models RetroArch 1.22.2 on the vulkan driver (its `GET_PREFERRED_HW_RENDER` reports Vulkan, a `SET_HW_RENDER` from it is a problem, a failed `retro_load_game` is followed by `retro_unload_game` and `retro_deinit`): the core must decline it while the main instance holds the context, at the start and when it is created again half way; it then runs no frames. Prints `vkhost: runahead: second instance declined to load N times`. Hidden frames are not rolled back (a pre-existing heap corruption in `retro_unserialize` was observed on BIOS-menu states; it may affect any state), so compare against a software run with `--runahead` |
| `--rollback` | RetroArch's single-instance run-ahead of one frame: per frame one hidden frame, `retro_serialize`, the recorded frame, `retro_unserialize` (so the recorded frames run one frame ahead and every frame after the first is emulated twice). Prints `vkhost: N rollbacks`; compare against a software run with `--rollback`. With VDP1 on the GPU the core logs, when the renderer detaches, `VDP1 state loads L: main and mesh slices uploaded U, kept K` (a slice whose loaded bytes equal what the GPU holds is not uploaded and keeps its N x detail) |
| `--no-validation` | with `--vulkan` or `--compare`: do not load the Vulkan validation layer (the layer slows the Vulkan run; use it for timing). With `--opengl`: the host's contexts are made without the debug flag, so there is no debug output (the summary says `debug output off` and debug-output errors are not counted), as a frontend's context; use it for timing. Refused with `--compare opengl`, which needs the debug output |
| `--gpu-vdp1` | with `--vulkan`, `--opengl` or `--compare` (the GPU run only; a usage error otherwise, and with `--software-vdp1`): sets `BRIMIR_VDP1_GPU=1` for the core, whose Vulkan VDP renderer then draws VDP1 on the GPU (GPU stage 2; the default, so this only makes it explicit; the log says `Vulkan VDP1 renderer active`, and `VDP1 on the GPU: N ops-only submits, M sync submits (...)` with the waits by kind and their times when the renderer detaches). With `--opengl` it sets the same variable, for the OpenGL VDP renderer |
| `--software-vdp1` | with `--vulkan`, `--opengl` or `--compare` (the GPU run only; a usage error otherwise): sets `BRIMIR_VDP1_GPU=0` (the core's debug override): VDP1 in software inside the Vulkan (or OpenGL) VDP renderer, as in stage 1. With `--vulkan` the host also prints `submits: sync S, context C, refused R, ops-only after refused E, outside O; waits: frame F, sync W, serialize Z, context X, outside the allowed list Y`: a submit with the fence the core logs for its VDP1 sync context (`VDP1 sync submit fence 0x...`, debug level) is a sync submit (not one of the run's frame submits); a refused submit (`--fail-submit-at`) is counted apart, and one accepted submit after it in the same run is allowed only with the core's `VDP1 ops-only submit after a refused frame submit` line; submits and waits outside `retro_run`, `retro_serialize` (waits only) and the context callbacks are problems. With `--state-roundtrip` it prints the mean and maximum `retro_serialize` time. |
| `--probe` | not with `--compare`. With `--vulkan` or `--opengl`: sets `BRIMIR_VDP2_PROBE=1` for the core, whose Vulkan or OpenGL VDP renderer then logs one `VDP2 probe:` debug line per VDP2 frame (the front half's `Vdp2FeatureCounters` and its CPU time for the frame; with VDP1 on the GPU also, since the previous frame, the VDP1 front half's CPU time `vdp1_front_us`, the CPU time recording the VDP1 work `vdp1_record_us` and its GPU time `vdp1_gpu_us` from timestamp queries, which trails by the frames in flight; 0 where the queue family has no timestamps (`timestampValidBits` 0), logged once as `VDP1 probe: no GPU timestamps on this queue`; on OpenGL the timestamps are `GL_TIMESTAMP` queries around the VDP1 back half's record calls, read only once their results are available, and a context whose `GL_QUERY_COUNTER_BITS` is 0 logs the same line). With `--opengl` the frame output also stamps each shown frame from its record to its draw and logs `OpenGL probe: frame_gpu_us N` (debug) as each result becomes available (`GlOutput::SetFrameProbe`; a context without timestamps logs `OpenGL probe: no GPU timestamps on this context` once); the host collects them into the summary's `vkhost: probe: frame_gpu_us   median ... max ... mean ... p99 ...` line (only when there are any). With `--probe` off, none of these timestamps are made. The summary's `probe-vdp1:` lines also give each counter's total over the recorded frames. Any renderer: sets `BRIMIR_VDP1_PROBE=1`; a core configured with `-DBRIMIR_VDP1_PROBE=ON` (counters in `src/core/include/ymir/hw/vdp/renderer/vdp1_probe.hpp`; other builds compile them out) logs one `VDP1 probe:` debug line per `retro_run` with the software VDP1 renderer's work: commands, lines, pixel writes, `VDP1SyncFB` calls, those of them after a draw or erase (`dirtysyncs`), CPU framebuffer writes and erases, the GPU VDP1 front half's batches by end reason and the N× VDP1 generator's spans by kind (`nx_rect`, `nx_quad`, `nx_repl`), slots (`nx_slots`), sub-batches (`nx_subb`) and CPU time (`nx_gen_us`; all zero with VDP1 upscaling off). The host collects the recorded frames' lines instead of printing them and prints a summary (below; `probe-vdp1:` lines give median, maximum, mean and frames with a non-zero count) |
| `--probe-passes` | with `--vulkan`, not with `--compare`: sets `BRIMIR_GPU_PASS_PROFILE=1` for the core (diagnostics; `src/gpu/gpu_pass_profile.hpp`), whose back halves then write a GPU timestamp after every VDP1 and VDP2 pass they record and log one `GPU passes:` debug line per VDP2 frame. The host prints, per pass kind with any time, the mean, median, 99th percentile and maximum microseconds per VDP2 frame, the frames with that kind of work (`active`) and their mean, then the VDP1 total (every `vdp1_*` and `nx_*` kind), its N x part (`nx_total`) and the total of every kind (`all_total`: every VDP1 and VDP2 pass, no frame output pass; the nearest Vulkan figure to OpenGL's `frame_gpu_us`, which also covers the frame output and the blit). The extra timestamps perturb the timing a little: measure frame times with `--probe` alone. Unavailable results (the frame's command buffer not complete when its context is reused) are dropped, never waited for |
| `--compare` | run the content on the software and on the Vulkan renderer in two child processes and compare the frame hashes (below). Exit 3 on any difference or when the Vulkan run was not on the compute output with the Vulkan VDP2 renderer (log line `Vulkan VDP2 renderer active`) for every frame |
| `--compare opengl` | the same with the OpenGL renderer (`--opengl`) as the second run (below); `--compare vulkan` is plain `--compare` |
| `--compare opengl-vulkan` | the OpenGL run against the Vulkan run, which takes the software run's place as the reference (below); needs a host built with both (a usage error, exit 1, otherwise) |
| `--compare-vulkan-option key=value` | with `--compare`: a core option for the GPU run only, the second one: the Vulkan run with `--compare`, the OpenGL run with `--compare opengl` and with `--compare opengl-vulkan` (whose Vulkan reference does not get it) (repeatable; to check that a difference is reported) |
| `--compare-state N` | with `--compare`, N at most `--frames` (otherwise a usage error: no state pair would be compared): both children save a state after every Nth recorded frame (`--save-state-every`) and each pair is diffed by `brimir_state_diff` (next to `brimir_vkhost`): the VDP1 framebuffers (`vdp.FBRAM`, `displayFB`) strictly, the rest of the VDP section (VDP1/VDP2 VRAM, CRAM, registers, VDP1 state, phases) strictly, the renderer section (`vdp1State` with `doubleV` and the mesh framebuffers, layer and rotation states, ...) up to its allowlist of line-local fetcher caches; differing work RAM offsets and SMPC output registers are named for information (two runs started at different host times differ there: the RTC follows the host clock). A differing pair fails the compare (exit 3); the first one's diff is printed and both states are copied to `<dump-dir>/states`. The other sections' differing bytes are printed for information (`compare: states:` line) |
| `--save-state-every N <dir>` | `retro_serialize` after every Nth recorded frame (recorded frames N-1, 2N-1, ...) into `<dir>/state_<frame>.bin` (not with `--compare`) |
| `--fixed-date [date]` | pin the RTC for deterministic runs from boot: sets `BRIMIR_RTC_FIXED` for the core (inherited by the `--compare` children, which also get the flag). After loading the content the core switches the RTC to the virtual (emulated-time) clock at that date and logs `RTC fixed to <date> (virtual clock, guest time <date>)`: the guest time is the date read back from the RTC after setting it. Without a date (or `1`): `brimir_bench --lockstep`'s date, 1994-11-22 00:00:00 (`brimir::kDeterministicRtcDate`); otherwise `YYYY-MM-DD` or `YYYY-MM-DDTHH:MM:SS` (an invalid date, or one the host cannot represent, is logged as an error and leaves the RTC alone). **Host time zone:** Ymir converts the date to the RTC's timestamp and back through the host's local time zone (`mktime` with `tm_isdst` 0, `localtime`). The core therefore reads the guest time back and, where daylight saving time would make the guest read another hour, shifts the request once so the guest reads the requested date; a date the zone or C library cannot represent (east of UTC in the first hours of 1970, years beyond 3000 on MSVC) fails with the error above. The stored timestamp still depends on the host zone, so `--fixed-date` runs (and their `rtcTimestamp`) are comparable on one machine, not across machines in different zones; a zone-independent pin would need a fork change (`timegm`/`gmtime` in virtual mode), which has not been made. **Persistence:** on a real system directory the core rewrites `brimir_saturn_rtc_<jp\|us_eu>.smpc` on unload (and when the guest sets the time) with the pinned 1994 timestamp, so use a scratch copy (`--compare` copies the directory per child; a plain run does not). With it two runs of the same content are identical, including the SMPC RTC fields and the work RAM the BIOS keeps the time in. A `--load-state` state carries its own RTC time. With `--compare-state` the pairs are diffed with `brimir_state_diff --strict`: every section (SH-2s, work RAM, SCU, SMPC with its RTC fields, SCSP, CD block, ...) must be identical too, not only the VDP section |
| `--dump-frame I` | with `--dump-dir`: write only recorded frame I |
| `--dump-every N` | with `--dump-dir`: write only recorded frames 0, N, 2N, ... (a usage error together with `--dump-frame`) |
| `--dump-vdp1-ops F <dir>` | with `--vulkan` and VDP1 on the GPU: sets `BRIMIR_VDP1_DUMP_OPS` so the core captures the VDP1 work of its VDP2 frame F (1 or more, counted from the renderer's attach: about frame F counting warmup frames from 0) into `<dir>/vdp1ops_<F>.bin` (`src/gpu/vdp1/vdp1_op_dump.hpp`): the op lists taken during the frame, all eight FBRAM slices before and after them (two Dump syncs), VDP1 VRAM, the VDP2 registers and the CRAM colours. Exit 2 when the file was not written (the core logs why, for example an FBRAM upload during the frame). Games drawing at 30 fps have frames without VDP1 work: capture the next one. Read by the N x VDP1 reference tests (`tests/unit/test_vdp1_nx_*.cpp`) |
| `--internal-resolution N` | the same as `--option brimir_internal_resolution=N` (1-4). With `brimir_vdp1_upscaling` enabled (the default; GPU stage 3) VDP1 is drawn at N x too and VDP2 shows it (logs `VDP1 upscaling: sprite surface at Nx (M MiB)`, and at the end `VDP1 upscaling: N x sprite frames shown S, hidden H; N x VDP1 passes shown s, hidden h`); `--option brimir_vdp1_upscaling=disabled` keeps the sprites native. With `--opengl` the OpenGL VDP2 renderer renders at N x and, with VDP1 on the GPU (the default), VDP1 upscaling applies as on Vulkan (plan 4b; the same `VDP1 upscaling: sprite surface at Nx (M MiB)` line) |
| `--set-option-at F key=value` | a live option change before frame F (counting warmup frames from 0, as `--reset-at`), reported to the core by the next `GET_VARIABLE_UPDATE` (repeatable); with `--compare` both runs get it |
| `--dump-view-at F OFFSET LEN` | after frame F (counting warmup frames from 0) print LEN bytes of the core's `RETRO_MEMORY_SYSTEM_RAM` (`retro_get_memory_data`: what RetroArch's cheats, memory viewer and achievements read) from OFFSET (decimal or `0x` hex) on stdout as `view frame F offset 0xOFFSET: xx xx ...` (repeatable). The first one also logs the size, whether the core declared achievements and where each memory map descriptor points (`vkhost: memory map N: flags ... start ... len ... -> RETRO_MEMORY_SYSTEM_RAM + 0x...`). Brimir's view is Beetle Saturn's layout: Work RAM Low at 0, High at 0x100000, the bytes of each 16-bit word swapped on little-endian hosts (Saturn address A in High RAM is view byte `0x100000 + ((A - 0x06000000) ^ 1)`; a 16-bit little-endian read at an even offset is the Saturn word) |
| `--write-view-at F OFFSET HEX` | before frame F write the bytes HEX (`ab01...`) into `RETRO_MEMORY_SYSTEM_RAM` at OFFSET, as a frontend's cheat or memory editor does (repeatable). The core applies them to work RAM before the frame; `--dump-view-at` after a later frame shows whether they stuck (vkhost check `ram_view`) |
| `--dump-ram-at F ADDR LEN` | after frame F print LEN bytes of work RAM from the Saturn address ADDR (`0x00200000`-`0x002FFFFF` or `0x06000000`-`0x060FFFFF`) in the Saturn's byte order, as `ram frame F 0xADDR: xx xx ...` (repeatable). Read through `RETRO_MEMORY_SYSTEM_RAM` with the view's 16-bit byte swap undone, so `--dump-ram-at 900 0x0601DBA4 2` shows the word a cheat `1601dba40900` writes as `09 00` |
| `--cheat CODE` | after loading the content, `retro_cheat_reset` and then `retro_cheat_set(i, true, CODE)` for the i-th `--cheat`, as RetroArch applies a `.cht` file (repeatable): Action Replay codes such as `1601dba40900` or `D6033C60+270F+16033C60+0001` (vkhost checks `cheat_pins_ram`, `cheats_rollback_deterministic`) |
| `--device PORT KIND` | test only: after loading the content, `retro_set_controller_port_device(PORT, ...)` with KIND's device type, as RetroArch sets the ports' device types (repeatable): PORT 0 or 1, KIND `pad`, `3dpad`, `wheel`, `missionstick`, `mouse`, `gun` or `none` |
| (every run) | each `RETRO_ENVIRONMENT_SET_MESSAGE` call prints `vkhost: message (<frames> frames): <text>`, and the unload `vkhost: messages: <N>` (the calls over the run; Brimir shows an untested ST-V game's notice once, at `retro_load_game`) |
| `--input-pattern SEED` | test only: scripted input on every port for every device type (RetroPad buttons, sticks, analog triggers, mouse movement and buttons, light gun position, off-screen, trigger, reload, start), a function of SEED and the frame index only: held 6 frames at a time, mouse movement every frame. The hidden and shown frames of an iteration (`--rollback`, `--runahead`) read the input of the plain run's frame with that index, as in RetroArch. Without it every input reads 0 (vkhost check `peripherals_rollback_deterministic`) |
| `--input-offset N` | test only: with `--input-pattern`, frame i reads the scripted input of frame N + i: a run started with `--load-state` from a state saved after frame N - 1 of another run gets the input that run gave its following frames (a second instance, as in netplay; vkhost check `peripherals_rollback_deterministic`) |
| `--press F BUTTON HOLD` | test only: port 1's RetroPad BUTTON (`b y select start up down left right a x l r l2 r2`) held for frames F .. F+HOLD-1, counting warmup frames from 0 as `--input-pattern` does (repeatable; not with `--input-pattern`). For input lag: two runs from the same `--load-state`, with and without the press, `--hash`; the first frame that differs minus F is the lag in frames (0: the frame of the press already shows it). With `--rollback` or `--runahead` the press reaches the same input frame, so the difference is what run-ahead removes |
| (every run) | at the unload, `vkhost: input: N runs, input_poll A..B per run, C input calls outside retro_run; first input request X ms mean (max Y) after retro_run started, in M runs (a run takes Z ms mean)`. A run whose `input_poll` count is not 1, and any input call outside `retro_run`, is a problem (libretro: at least one poll per `retro_run`; Brimir makes exactly one). The first-request time shows `brimir_input_read_timing`: about 0 with `frame_start`, most of the run with `game_read` in games that read their controllers late |
| `--hash-sample N` | with `--hash`: hash the sample points instead of the frame (below). With `--compare` the software run gets `--hash-sample 1` |
| `--sharpness N` | print, per recorded frame and as a summary, how much the N x frame differs from a nearest upscale (below) |
| `--region x,y,w,h` | with `--sharpness`: only these native output pixels (after crop and rotation; clamped to the frame) |
| `--fail-alloc-above MiB` | with `--vulkan`: the core's `vkAllocateMemory` fails (`VK_ERROR_OUT_OF_DEVICE_MEMORY`) for allocations above MiB (fault injection: a GPU short of memory); the summary counts the refused allocations. With `--opengl` the core's `glBufferData`, `glTexStorage2D`, `glTexStorage3D` and `glTexImage2D` above MiB (below) |
| `--fail-alloc-total-above MiB` | with `--vulkan` or `--opengl`: the same for the allocations that would take the core's live device memory above MiB (a GPU with that much memory for the core) |
| `--fail-alloc-runs A B` | with `--vulkan` or `--opengl` and `--fail-alloc-above` (not `--compare`): that limit applies only in runs A .. B-1 (counting warmup frames from 0): memory pressure for a moment (vkhost check `scale_restore_lost`: a scale change that cannot restore the previous scale's resources) |
| `--fail-submit-at F` / `--fail-submits N` | with `--vulkan`: the core's command-buffer submit (`vkQueueSubmit`) fails (`VK_ERROR_OUT_OF_DEVICE_MEMORY`, nothing reaches the queue) in runs F .. F+N-1 (frame numbers count warmup frames from 0; N defaults to 1): the core logs the failure and repeats the frontend's image (`video_refresh(NULL)`). With `--defer-image-read` the repeat reads the held image again at its own time |
| `--fail-output-images-above N` | with `--vulkan`: the core's `vkCreateImage` fails (`VK_ERROR_OUT_OF_DEVICE_MEMORY`) for its output images (created `MUTABLE_FORMAT`, which `libretro_vulkan.h` requires for `set_image` images; its internal images do not use it; they are exactly the frame size) wider than 352 x N (N = 1-3; the widest low-res frame at N x): the output images of an internal resolution fail while the renderer's resources do not. With `--opengl` the core's `glTexImage2D` (the frame output's texture) of a texture that wide |
| `--fail-output-images-on-grow` | with `--grow-mask` and `--fail-output-images-above N`: the limit applies only once the sync index mask has grown (the output images re-created for the larger ring fail above N) |
| `--fail-output-images-runs A B` | with `--vulkan` or `--opengl` (not `--compare`): the output images (OpenGL: textures) fail only in runs A .. B-1 (counting warmup frames from 0): those above the `--fail-output-images-above` limit, or all of them without one (the core's retry backoff and scale restore) |
| `--defer-image-read N` | with `--vulkan` (not with `--grow-mask`): read each `set_image` image N (1-2) displayed frames later, from the handles copied at `video_refresh` as RetroArch's threaded video path keeps them (the latest legal read: before the core's next `wait_sync_index` for that sync index on the 3-slot ring). The core destroying such an image or its view before the read (wrapped `vkDestroyImage` / `vkDestroyImageView`) fails the run; reads still pending are done before a reinit, a sync-mask change and at the end. Dupes repeat the frame before them, in order |

Without `--save-dir` the save directory is a fresh temporary directory that is removed on exit. Core log messages go to stderr,
prefixed `[core <level>]` (`[core#2 ...]` for the run-ahead instance); the Ymir library's own log lines (only in a build with the developer log on) go to stdout,
so filter hash output for lines that start with `frame `. Exit codes: 0 success, 1 usage error, 2 load or setup
failure, 3 a check failed (the `vkhost: FAILED:` lines say which), 4 `--vulkan` without a usable Vulkan device or
`--opengl` without an OpenGL 4.3 core context (or a host built without that API).

### Vulkan host (`--vulkan`)

The host creates its own instance and device (`gpu::CreateHeadlessDevice`, validation layer on when installed;
`BRIMIR_VK_DEVICE` picks the GPU, `BRIMIR_VK_SYNC_VALIDATION=1` adds synchronization validation,
`BRIMIR_VK_GPU_VALIDATION=1` GPU-assisted validation; the tests' devices take the same variables) before loading the
core, then plays RetroArch's vulkan driver: `GET_PREFERRED_HW_RENDER` answers Vulkan, `SET_HW_RENDER` (Vulkan) and the
negotiation interface (v2) are accepted, and after `retro_load_game` it calls `get_application_info` and
`create_device2` (with a `create_device_wrapper` that creates the device on the host's instance) and then
`context_reset`. `GET_HW_RENDER_INTERFACE` returns a version 5 `retro_hw_render_interface_vulkan` with a 3-slot sync
ring (mask `0b111`, the index advancing each displayed frame, `wait_sync_index` waiting for that slot's fence).
Each `video_refresh(RETRO_HW_FRAME_BUFFER_VALID)` reads back the last `set_image` image (`GENERAL` layout) and
records it as XRGB8888, so `--hash` lines compare directly with a software run.

The host also checks the core's side of the contract and fails the run (exit 3) on: `vkQueueSubmit` (wrapped
through the interface's `get_device_proc_addr`/`get_instance_proc_addr`) without `lock_queue` held, any wait
(`vkWaitForFences`, `vkDeviceWaitIdle`, `vkQueueWaitIdle`, `wait_sync_index`) while holding it, presentation calls
(`set_image`, `get_sync_index`, `wait_sync_index`, `vkQueueWaitIdle`) or hardware frames in frames with video disabled
(submits are allowed there and counted: the Vulkan VDP2 renderer still submits a hidden frame's VDP2 work), more than
one command-buffer submit in one `retro_run`, `set_image` outside `GENERAL`/`VK_QUEUE_FAMILY_IGNORED` or with
semaphores, a hardware frame whose `set_image` image (its extent recorded by the wrapped `vkCreateImage`) is not
exactly the `video_refresh` width x height (RetroArch's filter chain samples the whole image as a frame of that size),
features requested through `VkPhysicalDeviceVulkan1xFeatures`, a `create_device2` refusal (RetroArch may be
left without a GPU after its retry), unreadable frames, failed state saves/loads and validation errors. The
queue-lock check runs a self-test each time a context is created. The summary line reports context resets, the
core's submits and each counter. A second line, `vkhost: vulkan: core device memory: X MiB after the last frame, peak
Y MiB, N allocations`, sums the core's device memory (its `vkAllocateMemory` / `vkFreeMemory` calls, wrapped like
`vkQueueSubmit`; the host's own readback memory is not counted): X is what is live after the last recorded frame, Y
the most that was live at once over the run (every context; a live internal-resolution change briefly holds the old
and the new resources), N the number of successful `vkAllocateMemory` calls over the whole run, freed ones included
(a count of calls, not of live allocations; it grows with every context reset and live resolution change).

Core diagnostics read from the environment (tests and measurements only; not options, and nothing a player needs):
`BRIMIR_GPU_PASS_PROFILE=1` (set by `--probe-passes`) times every GPU pass; `BRIMIR_VDP1_NX_OVERWRITE=0` turns off
the VDP1 upscaling fast path for sub-batches whose fragments only overwrite (every N x sub-batch then takes the
ordered resolve; the frames are the same, slower; logged as `VDP1 upscaling: overwrite-class fast path off`), to
measure the fast path or rule it out when chasing a difference.

The host's volk and the core's are separate copies (the core is its own library with its own globals): the core's
`VulkanDevice::WrapExternal` loads its volk from the host's `vkGetInstanceProcAddr` and instance without touching the
host's function pointers.

The ctest entry `brimir_vkhost_vulkan` (`tests/vkhost_checks.cmake`) runs the BIOS menu (US BIOS from
`tests/fixtures`, 60 + 300 frames) in software, `--vulkan` (the Vulkan VDP2 renderer; also with rotation and
overscan), `--vulkan --refuse-hw`, `--vulkan --reset-at 120`, `--vulkan --reset-in-run 150`,
`--vulkan --reset-in-present 150` (alone and with `--fail-compute-on-reset`: exactly one frame repeats the previous
one, the operational exception "context destroyed during present"), `--vulkan --preferred-hw gl`,
`--vulkan --option brimir_renderer=software` (`software_vulkan_driver`: the software renderer on the vulkan driver,
the device report in its Vulkan form), `--vulkan --fake-api 1.1` (software renderer, copy-only output),
`--vulkan --grow-mask 100` (also around hidden frames, and with `--fail-compute-on-grow`: one repeated frame, then
software with copy-only), `--hide-every 2` with deinterlacing on and off, `--state-roundtrip 37`, cross-renderer
state loads (a software state loaded by Vulkan and a Vulkan state loaded by software, compared from recorded frame 2;
the two states' renderer sections may differ only in `brimir_state_diff`'s allowlist of line-local fetcher caches,
`tools/state_diff.cpp`) and `--vulkan --runahead`, plus `--compare` (identical runs pass, also with hidden frames and
state round trips; a Vulkan run rotated 180 degrees exits 3 and names the first differing pixel), the internal
resolution (2x from the start, also rotated and cropped, with `--sharpness 2` all-constant on the menu; live changes 1x
-> 2x -> 4x -> 1x with deinterlacing on and off under synchronization validation: SET_GEOMETRY N x native, no
SET_SYSTEM_AV_INFO; `--hide-every 2` and `--reset-in-run 150` at 2x; the copy-only output at 4x stays native;
`--fail-alloc-above 64` at 4x falls back to 1x, a live 2x works, a live 4x stays at 2x; `--fail-output-images-above 3`
with a live 2x -> 4x stays at 2x, a live 3x works, and at load 4x with `--fail-output-images-above 2` attaches at 1x; a
mask growth at 4x with `--fail-output-images-above 2 --fail-output-images-on-grow` continues at 2x; `--defer-image-read`
with live 1x -> 4x -> 2x, also with hidden frames and weave, and across a reinit; `--compare --internal-resolution 2
--hash-sample 2`; `--state-roundtrip 1` at 2x with VDP1 upscaling, where every load keeps all six main and mesh slices
(`uploaded 0`); every Vulkan run at N compared with software through `--hash-sample`), and requires identical frame
hashes, the Vulkan VDP2 renderer active where the context allows it (and not where it does not), the validation layer on
and zero validation errors, queue-lock violations and hidden-frame presentation calls, and at most one submit per
`retro_run`. It also checks `rollback_deterministic`: 600 BIOS frames from boot (`--fixed-date`, software) with
`--rollback` against a plain run, the frames one apart and every 60th state identical in every section
(`brimir_state_diff --strict`), and `ram_view` (before the Vulkan runs, so it also runs without a device): the 2 MiB
work RAM view, the memory map's two descriptors into it, the achievements declaration, and that a `--write-view-at`
write is still in the view 200 frames later (the view is republished from work RAM every frame, so it reached work RAM),
`cheat_pins_ram` (`--cheat` codes on bytes the BIOS menu does not use: a 16-bit and an 8-bit write, a true and a false
conditional, Low RAM, a master code, read back with `--dump-ram-at`; a pinned BIOS countdown differs from the run
without cheats) and `cheats_rollback_deterministic` (the same cheats, `--rollback` against a plain run over 300 frames,
frames one apart and every 60th state identical) and `peripherals_rollback_deterministic` (every peripheral type on the
two ports with `--input-pattern`: the input changes the BIOS frames, `--rollback` against a plain run over 200 frames
with every 5th state identical, and plain states loaded into a fresh instance continuing with `--input-offset` identical
20 frames on, for the 3D pad and the Shuttle Mouse; the mouse runs at `brimir_mouse_sensitivity=35`, its movement must
change the emulated state against a 5 % run, and as a negative control a plain state whose mouse movement built up was
dropped (`brimir_state_diff --drop-mouse-movement IN OUT`, test only: exit 4 when there was none to drop) must not
continue as the plain run, while the same state through `--reencode IN OUT` (decoded and encoded again, nothing dropped)
must; the TH/TR handshake fields are covered by unit tests only) and `accuracy_rollback_deterministic`
(`brimir_sh2_cache=enabled`, `brimir_scsp_granularity=3` and `brimir_cdblock_lle=enabled` without a CD Block ROM, whose
high-level fallback must be logged: `--rollback` against a plain run over 300 frames, frames one apart and every 60th
state identical). It is skipped without the BIOS or a Vulkan device (`BRIMIR_REQUIRE_VULKAN=1` fails instead;
`BRIMIR_VKHOST_ALLOW_NO_VALIDATION=1` only warns without the layer).
A `video_refresh(NULL)` (dupe) is recorded as a repeat of the last frame.

To compare against `brimir_bench` use the same BIOS, game, `--warmup` and `--frames`, and separate scratch system
directories that each hold a copy of the RTC file (the core rewrites it):

```powershell
build\bin\brimir_vkhost.exe --bios <bios> --system-dir <dirA> --warmup 120 --frames 300 --hash
build\bin\brimir_bench.exe  --bios <bios> --system-dir <dirB> --warmup 120 --frames 300 --hash
```

The `frame ...` lines are identical for the software path.

### OpenGL host (`--opengl`)

The host creates its own OpenGL 4.3 core context with the debug flag (`brimir-gl-headless`: a hidden window and WGL on
Windows, surfaceless EGL on Linux; `LIBGL_ALWAYS_SOFTWARE=1` picks Mesa's llvmpipe) before loading the core, current on
the thread that drives the core, then plays RetroArch's glcore driver: `GET_PREFERRED_HW_RENDER` answers
`RETRO_HW_CONTEXT_OPENGL_CORE` (`--preferred-hw gl`: `RETRO_HW_CONTEXT_OPENGL`, `--preferred-hw vulkan`: Vulkan),
`SET_HW_RENDER` is accepted for `RETRO_HW_CONTEXT_OPENGL_CORE` up to 4.3 and `RETRO_HW_CONTEXT_OPENGL`, and after
`retro_load_game` it makes an RGBA8 framebuffer of the maximum geometry (the frontend's framebuffer:
`get_current_framebuffer`; bound before every `retro_run`, as RetroArch's GL drivers leave it) and calls
`context_reset`. Each `video_refresh(RETRO_HW_FRAME_BUFFER_VALID, w, h)` reads the framebuffer's w x h corner back
with `glReadPixels` (`GL_BGRA`, alpha masked; rows flipped when the core set `bottom_left_origin`) and records it as
XRGB8888, so `--hash` lines compare directly with a software run. A `SET_SYSTEM_AV_INFO` changing the maximum geometry
reinits (a new context and framebuffer); unload is `context_destroy`, `retro_unload_game`, the context destroyed,
`retro_deinit`.

`get_proc_address` hands the core a wrapper for every function of brimir-gl's list (`src/gpu/gl/gl_functions.hpp`, the
ones the core loads), forwarding to the context's function; the host's own GL calls do not go through them. Through
them and the context's debug output (synchronous; `GL_DEBUG_TYPE_ERROR` and `GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR` count,
the first 20 are printed as `vkhost: opengl: debug output (error, ...)`, every message with `--verbose`) the host fails
the run (exit 3) on: a GL call outside `retro_run` and the context callbacks (`retro_serialize`, `retro_unserialize`,
`retro_load_game`, ...), from another thread, with no context, or with the host's context not current (`with no
context current`, `with another context current`: `--serialize-context`), except in `retro_serialize` (and
`retro_serialize_size`) the fence waits and readback maps a save with VDP1 work on the GPU makes on the core's context
(`glClientWaitSync`, `glGetSynciv`, `glMapBufferRange`, `glUnmapBuffer`, `glBindBuffer`, `glGetError`, with the
host's context current; any other call there is a problem naming it); a draw (`glDrawArrays`, `glBlitFramebuffer`,
`glClearBufferuiv`) into the frontend's framebuffer (or the default one) or a bind of the frontend's framebuffer in a
frame with video disabled (the host follows the core's `glBindFramebuffer` calls from the binding it makes before each
`retro_run`; a draw into the core's own framebuffers is not counted); a hardware frame in such a frame or one larger
than the framebuffer; a debug-output error; a name `get_proc_address` was asked for that the host
does not wrap (except the current-context queries the core's context probe asks for, `eglGetCurrentContext`,
`glXGetCurrentContext` and `wglGetCurrentContext`: not GL calls, handed out as the context's getter answers them);
under a `--fake-gl-version` below 4.3, a call to a GL 4.x function (they are still handed out and work,
as many older drivers do, but a core told the context is older must not use them). The host restores what its frame
read changes (the read framebuffer, pack buffer and `GL_PACK_*` state). The summary is two lines; every counter of the
second must be 0. The first says what ran: the core's GL calls (those in `retro_run`, the context callbacks, the
allowed ones in `retro_serialize` and any outside them), the frames with video disabled in which the core made no
compute dispatch (`glDispatchCompute`, `glDispatchComputeIndirect`) in `retro_run` (`hidden frames without GL work`: 0
when the OpenGL VDP2 renderer is on the compute output, which records every frame's VDP2 work, shown or not; every
hidden frame on the draw-only output, the software renderer's frames, a hidden one not drawn), and of the allowed
calls in `retro_serialize` the `glClientWaitSync` calls (`serialize waits`) and the `glMapBufferRange` calls
(`serialize maps`):

```
vkhost: opengl: context resets 1 (0 without context_destroy), core GL calls 88942 (retro_run 88720, context callbacks 222), debug output on, hidden frames without GL work 0, serialize waits 0, serialize maps 0
vkhost: opengl: debug-output errors 0, hidden-frame draws 0, hidden-frame frontend framebuffer binds 0, hidden-frame presents 0, GL calls outside retro_run and the context callbacks 0, unwrapped functions 0, GL 4.x calls under an older fake version 0
```

A third line, `vkhost: opengl: core device memory: X MiB after the last frame, peak Y MiB, N allocations`, is the
Vulkan host's for the core's GL allocations: `glBufferData`, `glTexStorage2D`, `glTexStorage3D` and `glTexImage2D`,
each of the object bound to the call's target (read with the context's own `glGetIntegerv`), 4 bytes a texel and one
level as every format the core allocates; a re-specification replaces the object's bytes, `glDeleteBuffers` /
`glDeleteTextures` and the end of the context (`DestroyContext`, a context loss) free them. X and Y as with Vulkan, N
the successful allocation calls over the run (each re-specification of an upload arena counts). The Vulkan
host's fault options work the same way: an allocation above `--fail-alloc-above` (or in its `--fail-alloc-runs`
window), one that would take the live bytes above `--fail-alloc-total-above`, or a `glTexImage2D` wider than
352 x `--fail-output-images-above` (or every one inside `--fail-output-images-runs`) does not reach GL, and the core's
next `glGetError` answers `GL_OUT_OF_MEMORY` before the context's own flags. Each refusal is logged
(`vkhost: opengl: glTexStorage3D of 132 MiB refused (--fail-alloc-above)`, `vkhost: opengl: <function> of N MiB
refused at M MiB live (--fail-alloc-total-above)`, `vkhost: opengl: glTexImage2D of a WxH texture refused
(--fail-output-images-above)`) and, with any of these options, the summary counts them: `vkhost: opengl: N
allocations refused (--fail-alloc-above A, --fail-output-images-above B, --fail-alloc-total-above C)`.

`--reset-at`, `--reset-in-run` and `--reset-in-present` reinit the driver as with Vulkan (`context_destroy`, a new
context, `context_reset`); `--reset-context-at` loses the context instead (no `context_destroy`), and
`--fake-gl-version` makes the core see an older context. With `--runahead` the second instance's
`GET_PREFERRED_HW_RENDER` reports OpenGL core, as on RetroArch's glcore driver.

The ctest entry `brimir_vkhost_opengl` (`tests/gl_checks.cmake`, registered with `BRIMIR_OPENGL`) runs the BIOS menu
(US BIOS from `tests/fixtures`, 60 + 300 frames) with `--opengl`, the renderer running VDP1 on the GPU unless stated,
and requires frame hashes identical to a software run with the same pattern and the second summary line's counters at
0, in: a plain run (the OpenGL VDP2 and VDP1 renderers active, the device report naming a version of at least 4.3, its
state after frame 100 equal to software's up to `brimir_state_diff`'s allowlist), `--compare opengl`, `--compare
opengl-vulkan` (the Vulkan renderer's frames the reference, VDP1 on the GPU on both sides, where the build has Vulkan
and a device; a Vulkan child left on software fails it, and a host built without Vulkan refuses it, exit 1),
`--software-vdp1` (VDP1 in software inside the OpenGL renderer: no VDP1 renderer, no statistics line), `--refuse-hw`
and `--preferred-hw vulkan` (software, the reason logged and in the device report, no context: no GL call and the
debug output off), an OpenGL chooser on the Vulkan driver at 2x (`--preferred-hw vulkan --internal-resolution 2`: the
no-op line names OpenGL), `--option brimir_renderer=software` (`software_gl_driver`: the software renderer on the
glcore driver: the device report's OpenGL form; with `--preferred-hw gl`, `software_gl_legacy`: the same on the gl
driver), a `--vulkan` run on the copy-only output switched to OpenGL, then to 2x (the no-op line stays Vulkan's; where
the build has Vulkan and a device), a software run switched to OpenGL, then to 2x (`noop_software_switch`: the no-op
line names OpenGL, with the software renderer's plain reason), `--fake-gl-version 3.3` (draw-only frame output; also
with hidden frames and a context loss, where every hidden frame is without GL work) and `2.1` (no usable context: 0
frames presented, logged, no GL call in `retro_run`), `--reset-at 120`, `--reset-in-run 150`, `--reset-in-present 150`
(one repeated frame, as with Vulkan), each reinit with two contexts and the frame output and renderer ready on both,
`--hide-every 2`, `--runahead`, `--rollback`, `--state-roundtrip 1` (each save waits for the VDP1 readbacks' fences and
maps them: core GL calls in `retro_serialize`), `serialize_released` and `serialize_other` (`--save-state-at 100` with
`--serialize-context released` or `other`: no context or another one current in `retro_serialize`, so with VDP1 on the
GPU the save is refused, exit 3, the core's refusal line logged once and 0 core GL calls in `retro_serialize`), a
generated PAL and NTSC data disc (30 frames each, no frame comparison: 50 and 59.94 fps from `retro_get_system_av_info`
after the load, no `SET_SYSTEM_AV_INFO`), and states across renderers: software to OpenGL and back, and, where the build
has Vulkan and a device, Vulkan to OpenGL and back (else only that part is skipped). Three runs lose the VDP1 readbacks
not yet merged, so their frames may differ from software's in a loss window: at most 4 contiguous recorded frames from
the loss frame, every other frame identical (`check_loss_window` prints the window measured): `--reset-context-at 120`
(and 101 with `--hide-every 2`), each a context loss with two contexts and the frame output and renderer ready on
both, and `fence_failed` (`--save-state-at 100 --fail-serialize-waits`: the save's fence wait fails, exit 3, the
renderer is dropped once at the next run's start and the core goes on with the software renderer and every frame
presented). Internal resolution 2x-4x (plan 4a): the mirrors of the Vulkan entry's checks, each named after the one it
mirrors, every run at N compared with software through `--hash-sample N` and VDP1 upscaling left at its default
(enabled) unless stated: `scale2` (2x from the start: `SET_GEOMETRY 640x448` within the 2816 x 2816 maximum, no
`SET_SYSTEM_AV_INFO`, `--sharpness 2` all-constant, `VDP1 upscaling: sprite surface at 2x (20 MiB)` logged, no `VDP1
upscaling off` and no `needs the OpenGL VDP2 renderer` note), `scale2_transformed` and `scale4_transformed` (rotated
90 and cropped, at 2x and 4x), `live_bob` and `live_none` (live 1x -> 2x -> 4x -> 1x with deinterlacing on and off:
`SET_GEOMETRY` N x native, each frame at its scale, `waits for option changes 3, fallbacks 0`), `live_hidden` (hidden
frames and weave, live 1x -> 4x -> 2x), `runahead_scale2`, `hidden_scale2`, `reset_in_run_scale2`, `reset_in_run_live`
(a live 1x -> 4x in the run of a reinit, which the host makes before the core reads the change: one wait),
`vdp1_nx_context_loss` (2x kept on the new context with the N x sprite surface made again there, logged twice; the
loss window as above; plan 4a's `context_loss_scale2`), `draw_only_scale4` (`--fake-gl-version 3.3` at 4x: native
frames and the note `Internal resolution 4x needs the OpenGL VDP2 renderer; frames stay native with the draw-only
frame output`), `alloc_fail` (`--fail-alloc-above 64` at 4x: 1x at load, a live 2x works, a live 4x
stays at 2x), `lowvram_base` (a 4x run with VDP1 upscaling disabled), `lowvram_a` and `lowvram_b`
(`--fail-alloc-total-above` 24 and 100 MiB above `lowvram_base`'s memory: the 4x sprite surface, or VDP2's 4x sprite
layers, cannot be allocated: VDP1 upscaling off at 4x, `N x sprite frames shown 0, hidden 0`, 4x kept) and `lowvram_c`
(40 MiB below: a lower scale with VDP1 still on the GPU), `memory_scale4` (4x takes 147-150 MiB more than 1x),
`vdp1_nx_memory` (VDP1 upscaling at 4x takes 168.0-168.5 MiB more than `lowvram_base`), `lowvram_on_short` (4x with
VDP1 upscaling and every output texture refused in runs 100-101 across an overscan change: upscaling off at 4x, the
scale kept, `fallbacks 2`, recorded frames 40-42 repeating frame 39; Vulkan's memory cap cannot fire on OpenGL, whose
frame output frees the old texture first), `scale_restore_lost` and `scale_restore_lost_later` (`--fail-alloc-above
30` in run 150 of a live 2x -> 4x: the back half lost and attached again at 1x with one repeated frame; 4x restored
600 runs later), `output_images_fail` (`--fail-output-images-above 3`: a live 2x -> 4x stays at 2x, a live 3x works) and
`output_images_fail_load` (4x at load with `--fail-output-images-above 2`: attached at 2x), `output_images_backoff` and
`output_images_backoff_4x` (every texture failing in runs 100-159 across a size change: tried again after 1, 2, 4 ... 32
runs, the frames between repeating the last one; at 4x, VDP1 upscaling disabled, each scale backed off on its own, 6
fallbacks), `restore_after_fallback` (4x falls back to 3x at a size change and is restored 600 runs later, `restores
tried 1, succeeded 1`), `attach_fail` and `attach_fail_native` (`--fail-alloc-above 8`: the software renderer on the
compute output, the note `... frames stay native with the software renderer (the OpenGL VDP2 renderer is unavailable)`
at 2x and none at 1x, the same memory at both), `state_scale4` (a state saved at 4x with VDP1 upscaling equal to
software's, and software loads it) and `opengl_loads_scale4` (OpenGL at 1x loads it), `compare_scale2` (`--compare
opengl --internal-resolution 2 --hash-sample 2`) and `compare_vulkan_scale2` (`--compare opengl-vulkan
--internal-resolution 2`, whole frames, VDP1 upscaling at its default, enabled, on both sides, where the build has
Vulkan and a device). VDP1 upscaling (plan 4b): the mirrors of the Vulkan entry's VDP1 upscaling checks, each named
after the one it mirrors, which read the N x line logged at the detach (`VDP1 upscaling: N x sprite frames shown S,
hidden H; N x VDP1 passes shown s, hidden h`, the Vulkan output's text): `vdp1_nx_live` (live 1x -> 2x -> 4x -> 1x:
the 2x and 4x surfaces logged, N x sprite frames shown, none hidden, and the state saved at 2x equal to software's),
`vdp1_nx_hidden` (`--hide-every 2` at 2x: 180 hidden N x sprite frames and at least 180 hidden VDP1 N x passes),
`vdp1_nx_off` (upscaling disabled at 2x: no surface, every count 0), `vdp1_nx_roundtrip` (`--state-roundtrip 1` at
2x: every load keeps the six main and mesh slices), `vdp1_nx_toggle_weave` and `vdp1_nx_toggle_runahead` (upscaling
off and on and 2x -> 4x -> 3x live, with weave and with run-ahead: the four surfaces, `SET_GEOMETRY calls 3`, hidden
counts with run-ahead), `vdp1_nx_toggle_1x` (toggled at 1x: no surface, no wait) and `runahead_live` (a live 1x ->
2x during run-ahead). `gl_probe` (the Vulkan entry's `gpu_vdp1_probe`; `--probe` at 2x): the `vdp1_gpu_us` and
`frame_gpu_us` means above 0 from GL timestamps, unless the context has none (`VDP1 probe: no GPU timestamps`).
`-DSTAND_IN=ON` (CI, below) drops the requirements only the BIOS menu's VDP1 drawing can meet: the hidden VDP1 N x
passes of `vdp1_nx_hidden` and `vdp1_nx_toggle_runahead` (`gl_probe`'s `vdp1_gpu_us` stays required above 0: VDP1's
record calls do GPU work without VDP1 drawing). Every run with a context needs the debug output on, and every run
with the renderer on the compute output 0 hidden frames without GL work. The draw-only and no-context runs use
`--fake-gl-version` rather than `MESA_GL_VERSION_OVERRIDE`, which would take the host's own 4.3 context away. It
prints `GL_CHECKS_SKIPPED` (ctest: skipped) without the BIOS or when the host exits 4 (no OpenGL 4.3 core context);
`BRIMIR_REQUIRE_GL=1` makes the latter fail.

The checks on the BIOS menu need the BIOS (copyrighted, not in the repository), so they run locally, with the BIOS in
`tests/fixtures` (and at a stage's exit check); in CI the ctest entry skips. CI's `gl-llvmpipe-host` job runs the same
script on Mesa llvmpipe with a stand-in instead, `tests/stub_ipl.py` (a few SH-2 instructions that turn the display on
with a red back screen):
`cmake -DVKHOST=... -DSTATE_DIFF=... -DBIOS=<stand-in> -DSTAND_IN=ON -P tests/gl_checks.cmake`, and `tests/gl_smoke.sh`
(a plain run that must be on the compute output with every frame a hardware frame and the red picture, `--compare
opengl`, draw-only and no usable context). With one colour on screen those runs check the frontend situations and the
GL counters, not the VDP2 picture. `stub_ipl.py` refuses to write over an existing file or anywhere
under `tests/fixtures` (the stand-in takes a real BIOS's file name), so write it into a scratch directory
(`tests/test_stub_ipl.sh` checks the refusals).

### Software vs Vulkan comparison (`--compare`)

```powershell
build\bin\brimir_vkhost.exe --compare --bios <bios> --system-dir <dir> --game Game.chd --warmup 600 --frames 3600 --option brimir_overscan=2
```

Runs the same content twice, each in its own child process (a copy of this executable, so the Vulkan run's volk and
device state cannot disturb the software run): first the software renderer, then `--vulkan`, both with `--hash`. All
other flags (`--option`, `--warmup`, `--frames`, `--game`, ...) go to both runs; the Vulkan-only switches
(`--reset-at`, `--fake-api`, `--gpu-vdp1`, `--software-vdp1`, ...) go to the Vulkan run only,
`--compare-vulkan-option` adds core options to the Vulkan run only. Each child gets its own copy of `--system-dir`
(the core rewrites the RTC file), so the directory is never modified. The children's own summary lines are printed
with a `compare: software:` / `compare: vulkan:` prefix; their full logs are in the work directory
(`%TEMP%\brimir_vkhost\compare-*`), which is removed after a successful comparison.

The per-frame hash lines are compared one by one. On the first difference the tool prints the frame index and both
hash lines, re-runs both configurations up to that frame with `--dump-frame`, writes both images as PPM
(`<dump-dir>/software/frame_NNNNN.ppm` and `<dump-dir>/vulkan/...`; `--dump-dir` or else a kept directory inside the
work directory) and prints the first differing pixel and both values:

```
compare: FAILED: 5 of 5 frames differ, first at frame 0
compare:   software: frame 0 320x224 248b219b61e6fcef
compare:   vulkan  : frame 0 320x224 b1da07f6d5775943
compare:   first differing pixel (7,0): software 0x000808, vulkan 0x000008
compare:   67432 of 71680 pixels differ
```

(that output came from `--compare-vulkan-option brimir_rotation=180`). A re-run that does not reproduce the original
hashes is noted. A differing frame count, a failed check of the Vulkan run (queue lock, validation, ... exit 3) or a
software run that fails also fail the comparison. Exit codes: 0 identical (`compare: OK, N frames identical`), 3
differences or a failed check, 2 setup failure, 4 no usable Vulkan device. A Vulkan run that silently stays on software
(or on the copy-only output) would match trivially, so `--compare` also requires: exactly `--frames` frames from both
runs, a `Vulkan frame output ready` log line in the Vulkan run, no fallback or copy-only log line, as many hardware frames
as frames and more than 0 core submits; otherwise it fails with exit 3 and says which. The result line states what was
verified (`compare: OK, 3600 frames identical (software vs vulkan compute output: 3600 hardware frames, 4200 core
submits, validation on, 0 validation errors)`). `--compare` is refused (exit 1) together with `--refuse-hw`,
`--preferred-hw`, `--fake-api`, `--fail-compute-on-grow` and any `brimir_renderer` option. The environment variable
`BRIMIR_VKHOST_COMPARE_VULKAN_ARGS` adds arguments to the Vulkan child only (a test hook: ctest uses it to check that
the vacuous cases fail). The hash covers the width, height and the
XRGB8888 pixels exactly as `--hash` does; the output parity rule (RGB equal at 1x, alpha not compared) is satisfied by
the host converting the Vulkan image to XRGB8888.

The GPU run must also have presented every frame at the internal resolution asked for: the last `--internal-resolution
N` or `--option brimir_internal_resolution=N` on the command line, 1 without one. Each of its `Internal resolution:
frames at Mx` lines must say N, and there must be one: otherwise the comparison fails with `no "Internal resolution:
frames at Nx" in the vulkan run's log` or `the vulkan run presented frames at Mx, expected only Nx` (a run that fell
back to a lower scale would only compare the sample points at that scale). The check is off when a `--set-option-at`
changes `brimir_internal_resolution` live, `--compare-vulkan-option` sets it for the GPU run alone, or an allocation
fault (`--fail-alloc-above`, `--fail-alloc-total-above`, `--fail-output-images-above`) may make the GPU run fall back;
the test hooks' arguments below do not count.

`--compare opengl` runs the second child with `--opengl` instead, with the same rules read from the OpenGL log
(`OpenGL frame output ready`, `OpenGL VDP2 renderer active`, no fallback or draw-only line, as many hardware frames as
frames, more than 0 core GL calls, and the debug output on: without it the error count proves nothing); the GPU-only
flags (`--reset-at`, `--reset-context-at`, `--gpu-vdp1`, `--software-vdp1`, `--serialize-context`, ...) go to the
OpenGL run only, the dumps go to `<dump-dir>/opengl`,
`BRIMIR_VKHOST_COMPARE_OPENGL_ARGS` is its test hook, and exit 4 means no OpenGL 4.3 core context. The result line:
`compare: OK, 300 frames identical (software vs opengl VDP2 renderer: 300 hardware frames, 107416 core GL calls, debug
output on, 0 debug-output errors)`. It is refused with `--fake-gl-version` as well, with `--refuse-hw` or
`--preferred-hw vulkan` (`--compare opengl cannot be combined with --refuse-hw or --preferred-hw vulkan (...)`; with
`--preferred-hw gl`, RetroArch's gl driver, the OpenGL run still gets its core context and is compared), and with
`--no-validation` (a usage error, exit 1; `brimir_vkhost_opengl` checks it). The children's command lines and what the
GPU child's log says are header-only (`tools/vkhost/compare_child.hpp`) and unit-tested
(`tests/unit/test_vkhost_compare_child.cpp`, tag `[vkhost]`).

`--compare opengl-vulkan` compares the OpenGL run with the Vulkan run instead of software: the reference child runs
`--vulkan` in the software child's place, with the software child's command line (the GPU-only flags go to the OpenGL
run only; VDP1 runs on the GPU on both sides by default), and runs first. Everything else is as with `--compare opengl`
(the exit codes, `--compare-state`, the `--save-state-at` files, now `<file>.vulkan` and `<file>.opengl`), and the
Vulkan run must pass the same checks as a Vulkan GPU child (`Vulkan frame output ready`, `Vulkan VDP2 renderer active`,
no fallback or copy-only line, as many hardware frames as frames, more than 0 core submits, every frame at the internal
resolution asked for): otherwise the OpenGL run would only have been compared with software. Its own failed checks
(exit 3) fail the comparison, exit 4 means no usable Vulkan device, the dumps go to `<dump-dir>/vulkan` and
`BRIMIR_VKHOST_COMPARE_VULKAN_ARGS` adds arguments to it. The result line: `compare: OK, 300 frames identical (vulkan vs
opengl VDP2 renderer: 300 hardware frames, 132015 core GL calls, debug output on, 0 debug-output errors; vulkan VDP2
renderer: 300 hardware frames, 360 core submits, validation on, 0 validation errors)`. A host built without Vulkan or
OpenGL refuses it (exit 1); `brimir_vkhost_opengl` runs it on the BIOS menu where both are built and a Vulkan device is
present, and checks the refusal otherwise.

Each run also prints `vkhost: timing: X ms/frame (Y without the host readback)`: the wall time of the recorded frames'
`retro_run` calls, minus the time spent hashing or writing PPMs. With `--vulkan`, X includes the host's readback of
every frame (a wait for the GPU, a copy to a host buffer and a conversion; a real frontend presents the image
instead), Y leaves that out. With the software renderer both are the same. Time Vulkan runs with `--no-validation`:
the validation layer is on by default and slows the Vulkan run.

With `--probe` the run ends with `vkhost: probe:` lines over the VDP2 frames that ended while recording: batches,
arena bytes, VRAM/CRAM copy bytes and the front half's CPU time in microseconds per frame (`median`, `max`, `mean`;
the time covers `VDP2BeginFrame`, the lines with their sprite captures and `VDP2EndFrame`, not the register and memory
writes, which only mark state dirty), then per feature of `Vdp2FeatureCounters` (mosaic, vertical cell scroll,
character pattern delay, double-density line scroll, extended colour calculation and shadow lines, mesh slices) the
frames using it, the total and the most per frame, and the CRAM modes used (bit n: mode n). With `--opengl` a
`frame_gpu_us` line (after `vdp1_gpu_us`) gives the shown frames' GPU time from GL timestamps (`median`, `max`,
`mean`, `p99`), when the context has timestamps. Probe lines that arrive during warmup or hidden frames are dropped.
The core logs a frame's span when a later frame finds its result available (usually the next one) and the rest at
`context_destroy`, so the `frame_gpu_us` values are shifted by one frame: the first recorded frame logs the last
warmup frame's span, and the last recorded frame's, logged at `context_destroy` after recording, is dropped. That
does not matter for the means.

### Internal resolution (`--hash-sample`, `--sharpness`)

With `brimir_internal_resolution` N > 1 the Vulkan VDP2 renderer hands over N x the native frame (after crop and
rotation). The core logs `Internal resolution: frames at Mx (requested Nx)` before the first frame and whenever the
scale of the frames it hands over changes (M is 1 for the software renderer and the copy-only output, and after an
allocation fallback the effective scale); the host follows that line, so a frame's scale M is known even across live
changes (`--set-option-at`) and fallbacks. The N given to `--hash-sample` / `--sharpness` is only used until the core
logs a scale (the software renderer without a Vulkan output logs none). Each SET_GEOMETRY and SET_SYSTEM_AV_INFO is
printed (`vkhost: geometry: ...`) and the summary counts them (`vkhost: av: SET_SYSTEM_AV_INFO calls A, SET_GEOMETRY
calls G`): a change of the internal resolution must be a SET_GEOMETRY of M x the native size, never a
SET_SYSTEM_AV_INFO. The AV info the host reads after `retro_load_game` (where RetroArch takes the frame rate) is
printed as `vkhost: av: retro_get_system_av_info after retro_load_game: WxH (max MWxMH) F fps, R Hz` (50 fps for a PAL
disc, 59.94 otherwise), and a SET_SYSTEM_AV_INFO outside `retro_run` is the problem `SET_SYSTEM_AV_INFO outside
retro_run` (libretro.h allows it only there; RetroArch 1.22.2, given one inside `retro_load_game`, built its drivers
twice and its Vulkan driver failed).

The sample point of native output pixel (x, y) of a frame at scale M (native output size W/M x H/M) is the N x pixel
that shows N x source pixel (M px, M py), where (px, py) is the pre-rotation native pixel the presenter reads for (x,
y): rotation 0 (px, py) = (x, y) and output (M px, M py); 90: (y, w-1-x), output (M w-1-M py, M px); 180: (w-1-x,
h-1-y), output (M w-1-M px, M h-1-M py); 270: (pw-1-y, x), output (M py, M pw-1-M px), with w x h the native output
size and pw the pre-rotation native width (`brimir_rotation` is taken from `--option`; a live change of it is not
followed). The overscan crop only offsets the frame by 8 px per step, so it does not change parities.

`--hash-sample`: the hashed image is the W/M x H/M native image of the sample points, with these points set to 0 in
every frame (a conservative host-side form of the brief's excluded lattice, Ruling 2): odd pre-rotation native columns
when the pre-rotation native width is above 400 (the hi-res widths 640/704 minus at most 48 px of crop; low-res is at
most 352), and odd pre-rotation native rows when the height is above 300 (448/480/512 minus the crop; progressive is at
most 256). The line is `frame <i> <W/M>x<H/M> <hash>` (the same FNV-1a as `--hash`). With M = 1 and a low-res
progressive frame nothing is excluded and the hash equals `--hash`'s. A frame whose size is not a multiple of M fails
the run (exit 2). So `--compare --internal-resolution N --hash-sample N` compares the Vulkan run at N with software at 1x
through the sample-point invariant. At the end of the run `vkhost: hash-sample: sampled P of Q points over F frames
(X%)` says how much of the frames the hashes covered: Q is every native pixel of the F frames, P those not in the
excluded lattice (100% on the low-res progressive BIOS menu, 25% on hi-res interlaced screens such as Virtua Fighter 2's
704x448 ones, where only the even columns of even rows are compared).

`--sharpness`: for each recorded frame at scale M (from the log line; frames at 1x give 0 and are counted
separately), over the native output pixels of `--region` (default the whole frame): for each native pixel, its M x M
block of the frame (output pixels [M x, M x + M) x [M y, M y + M)) and its reference, the frame's sample point of that
pixel (above; by the invariant this is the 1x image, so the reference image is nearest(img1) without a second run).
Printed per frame (`vkhost: sharpness: frame i Mx region x,y wxh: blocks B, non-constant K (P%), mean abs diff D`) and
at the end (`vkhost: sharpness: F frames (S at more than 1x), mean non-constant blocks P%, mean abs diff D`, both the
mean over the frames):

- non-constant block fraction K / B: the share of blocks with a pixel whose RGB differs from the reference (a nearest
  upscale has 0);
- mean abs diff D: the mean over every pixel of the region's blocks and its R, G and B channels of |pixel - reference|
  (0-255).

The reference at an excluded lattice point (an odd column of a hi-res RBG, ...) is the N x frame's own pixel there, not
the software 1x pixel, so the metric is relative to the N x frame's sample points, not to a 1x run.

The sample-point mapping and the metric are header-only (`tools/vkhost/sample_points.hpp`) and unit-tested
(`tests/unit/test_vkhost_sample_points.cpp`, tag `[vkhost]`): a nearest upscale gives 0 non-constant blocks and a mean
difference of 0 and samples back to the 1x image in every rotation; detail in one sub-pixel of every 4th block gives
exactly 25% and the expected mean difference; the excluded lattice is 0. On content: the BIOS menu at 2x is 0% (no
sub-pixel features), Virtua Fighter 2's attract fight at 2x about 17%.

Environment calls answered: `GET_CORE_OPTIONS_VERSION` (2), `SET_CORE_OPTIONS_V2`, `GET_VARIABLE`,
`GET_VARIABLE_UPDATE` (true once after a `--set-option-at` change), `SET_PIXEL_FORMAT` (XRGB8888 only), `GET_SYSTEM_DIRECTORY`,
`GET_SAVE_DIRECTORY`, `SET_SYSTEM_AV_INFO`, `SET_GEOMETRY`, `GET_LOG_INTERFACE`, `GET_INPUT_BITMASKS`,
`GET_AUDIO_VIDEO_ENABLE`, `GET/SET_DISK_CONTROL_(EXT_)INTERFACE`, the hardware rendering calls above (with
`--vulkan`; refused otherwise), `SET_MEMORY_MAPS` and `SET_SUPPORT_ACHIEVEMENTS` (kept for `--dump-view-at`'s log),
`SET_MESSAGE` (returns true; each call is printed as `vkhost: message (<frames> frames): <text>` and the unload prints
`vkhost: messages: <N>`, the number of calls), and `SET_SUPPORT_NO_GAME` and `SET_INPUT_DESCRIPTORS` (accepted,
ignored). Any other call returns false and is logged once
as `environment call N not supported`. Audio and input are no-ops.

## stv_db_gen - the ST-V game table from MAME's driver

`tools/stv_db_gen/` (plain C++20, no dependencies; built with the other tools, tests on or off) reads MAME's ST-V
driver, vendored byte for byte in `vendor/mame/stv.cpp` at the commit in `vendor/mame/COMMIT` (see
`vendor/mame/README.md`), and writes `src/bridge/stv/stv_game_db_generated.cpp`: one entry per `GAME` line (119 at
`6743eb6`), with the cartridge ROM files, regions, title, controls, protection chip, rotation, EEPROM image, gap fill,
MAME's not-working flag, the hardware Brimir lacks and, for the exceptions list, the refusal. The thirteen tested games
keep their hand-written entries in `stv_game_db.cpp` (only MAME's parent set and not-working flag are taken from the
generated ones of the same sets).

```powershell
brimir_stv_db_gen --input vendor\mame\stv.cpp --commit-file vendor\mame\COMMIT `
                  --output src\bridge\stv\stv_game_db_generated.cpp [--check]
```

Exit 0: written (only when its text changed), or with `--check` up to date (CRLF read as LF); 1: `--check` and out of
date; 2: usage, an unreadable file, or a construct the generator does not know. Every macro, machine, input, init, state
class or rotation it has no row for is a hard error naming the set and the `stv.cpp` line: add the row to the hand table
in `tools/stv_db_gen/stv_db_table.cpp` (the parser is `stv_db_parse.cpp`, the C++ text `stv_db_emit.cpp`) and
regenerate. Never edit the generated file by hand.

- `cmake --build build --target stv_db_generate` runs it with the paths above (after a hand-table change or a new
  `stv.cpp`).
- The ctest entry `stv_db_generated_current` runs it with `--check`, so a stale generated file fails the test suite
  (building `brimir_tests` builds the tool). The `[stv-db-gen]` unit tests check the parser, table and emitter on
  excerpts.

## stv_sweep.ps1 - every ST-V zip of a folder through brimir_vkhost

```powershell
pwsh tools\stv_sweep.ps1 [-RomDir 'F:\OneDrive\Roms\saturn\stv roms'] [-BiosDir F:\OneDrive\Roms\BIOS] [-OutDir <dir>]
    [-VkHost build-release\bin\brimir_vkhost.exe] [-Frames 4800] [-TimeoutMinutes 10] [-Only <wildcard>,...]
    [-LogLimitKB 1024] [-LogFloodMB 64] [-Scratch <dir>] [-KeepScratch] [-SelfTest]
```

Runs one `brimir_vkhost` process per `*.zip` of `-RomDir` (the zip is read in place, so a split clone finds its
parent's zip beside it), software renderer, default core options, `--warmup 0 --frames 4800 --hash`, with a coin
(Select) at frame 1800 and Start at 1920, again at 3000 and 3120 (each held 5 frames), and the last frame dumped as PPM
(`--dump-frame 4799`). The ST-V BIOS files the core accepts (`src/bridge/stv/stv_bios.cpp`) that exist in `-BiosDir`
are copied into a fresh scratch system directory per zip, with a fresh save directory; nothing is written into
`-BiosDir` or `-RomDir`. The scratch is the subfolder `sweep-work` of `-Scratch` (default
`%LOCALAPPDATA%\Temp\opencode\stv-sweep`), marked with `.stv-sweep-scratch`; the script deletes only such a folder.
Use a host from a build without tests (the default `build-release`, configured as in `COMPATIBILITY.md`, How to
reproduce, and built with `--target brimir_vkhost`); with a build whose `CMakeCache.txt` has the developer log on the
script warns, as `compat_sweep.ps1` does.

Result per zip, K being the frame where the picture last changed (the first frame of the final run of identical
frame hashes; 0 when it never changed):

| Result | When |
|---|---|
| `refused: <error>` | the host exited 2 and the core logged `Failed to load game: <error>` (unknown zip, incomplete set, exceptions list, missing BIOS, ...) |
| `freeze (at frame N of M)` | still running after `-TimeoutMinutes` (killed with `taskkill /T /F`; a frontend would hang). N is the number of frames whose hash reached `run.log` (the host's stdout buffer may hold about 110 more), M is `-Frames`: a `retro_run` that never returns stops N early, while a slow run reaches a higher N with a longer timeout |
| `log flood (<n> MB)` | killed because `run.log` + `run.err` passed `-LogFloodMB` while it ran |
| `host check failed: <text>; <picture>` | the host exited 3: the run completed, but `brimir_vkhost` recorded a libretro contract problem (its first `vkhost: FAILED: <text>` line, e.g. an `input_poll` count or an `.srm` it could not write); `<picture>` is one of the three picture results below, or `no frames`. Not a crash |
| `crash (exit <code>)` | any other non-zero exit (a Windows exception as `0xC0000005`), or no `frame` line |
| `no picture (black from frame K)` | over the last 1200 frames one distinct frame hash, and every byte of the dumped last frame below 0x10 |
| `static picture (from frame K)` | over the last 1200 frames one distinct frame hash, the dumped frame not all below 0x10 |
| `moving picture` | over the last 1200 frames more than one distinct frame hash |

The picture results describe the last 1200 frames and K only, not whether the game plays. `result.json` also has
`distinct_hashes_all` (over the whole run), `distinct_hashes_last` (the last 1200 frames), `last_change_frame` (K),
`frames_hashed`, `dump_max_byte` and `host_failure`. `freeze`, `log flood` and `crash` are the candidates for the
exceptions list (`kExceptions` in `tools/stv_db_gen/stv_db_table.cpp`; `sweep.log` names them at the end); `host check
failed` is not. The title is the core's `ST-V game <set> (<title>), BIOS ...` line, the notice the `vkhost: message`
line that starts with `Untested ST-V game:`. `pwsh tools\stv_sweep.ps1 -SelfTest` runs the classification on synthetic
runs (one per result, black and dark thresholds, exit codes) and exits 0 when every one gives the expected text.

`-OutDir` (default `docs\superpowers\records\<yyyy-MM-dd>-stv-sweep`, git-ignored) gets per zip a folder (the zip's
name) with `run.log` (stdout: the frame hashes), `run.err` (the core log and the `vkhost:` lines), the dumped
`frame_04799.ppm` and `result.json`; and `results.json`, `stv_sweep.md` (a header line with the date, Brimir's commit,
the MAME commit and the run's settings, then `| MAME set | Title | Result | Notice |` sorted by set, a zip that did not
load under its file name), `sweep.log` and `sweep.done` (written when the run has ended). The reports are built from
every `result.json` in `-OutDir`, so `-Only` reruns into the same folder replace those zips and keep the others. Logs
are cut to their first `-LogLimitKB` after the hashes are read.

- `-Only 'bakubaku,pclub*'`: only the zips whose name (without `.zip`) matches one of the comma-separated wildcards
  (a single string, as `pwsh tools\stv_sweep.ps1 -Only a,b` passes it, or an array inside PowerShell).

## bench/ - benchmark hosts (Linux devices)

Scripts that run the `design/sh2-baseline.md` method (the BIOS menu and the six
reference titles) on a dedicated Linux device, such as an ARM single-board
computer or handheld. All of them use one data directory (default `/mnt/data`,
or `BRIMIR_BENCH_DATA`):

```
bios/mpr-17933.bin                          US BIOS
bios/Sega Saturn BIOS v1.01 (JAP).bin       JP BIOS
bios/system/brimir_saturn_rtc_us_eu.smpc    configured RTC file (see above),
bios/system/brimir_saturn_rtc_jp.smpc       copied under both names
games/<No-Intro name>.chd                   the six reference titles
build/bench/bin/brimir_bench                default binary (BENCH overrides)
results/<host>/                             output, one folder per device
```

`setup_host.sh [data dir]` prepares a Debian/Ubuntu-based device once: build and
measurement tools (cmake, ninja, clang, perf, hyperfine, stress-ng), a
`cpu-performance` service that sets the `performance` governor at every boot,
and the directory layout. Build on the device with the bench configuration:

```sh
cmake -S <source> -B /mnt/data/build/bench -G Ninja -DCMAKE_BUILD_TYPE=Release -DBRIMIR_LTO=ON
ninja -C /mnt/data/build/bench -j2 brimir_bench   # LTO peaks at ~520 MB with -j2
```

`run_bench.sh [rounds] [mode...]` runs every title once per round and mode
(`interp`, or a JIT backend name such as `ir` or `x64`), with the warmup and
frame counts of the baseline. Each run starts only when the hottest thermal zone
is at or below `COOL_C` (default 55 °C). Once a second it samples the
temperature, the lowest current/maximum frequency ratio over all CPU policies
and, on a Raspberry Pi, the firmware throttle flags (`vcgencmd`). A run is
marked invalid if it failed, any CPU policy dropped below 97% of its hardware
maximum, or the Pi flags show throttling. `summary.tsv` lists every run,
`medians.tsv` the run with the median average per title and mode (valid runs
only). `ONLY="pd2 sfz3"` restricts the titles; `PIN=4-7` runs `brimir_bench`
under `taskset` (for example on the big cores of a big.LITTLE device). Without
`PIN`, the VDP worker threads run on other cores as they do in the default
configuration.

`run_lockstep.sh [frames] [backend]` runs `--lockstep` on every title (default
1800 frames, backend `ir`) and lists the result line of each. It exits 1 if any
title diverged or failed. It passes `--no-cd-preload` to the game titles
(`EXTRA_ARGS` overrides it): with preloading, a Virtua Fighter 2 lockstep needs
more than the 905 MiB of a Raspberry Pi 3.

Start long runs detached so they survive a dropped SSH session, for example
`setsid -f tools/bench/run_bench.sh 3 interp ir > bench.out 2>&1 < /dev/null`.
