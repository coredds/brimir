# gpu_hash_runs.ps1: per-frame hash baseline for the GPU shared-layer refactor

`gpu_hash_runs.ps1` runs `brimir_vkhost` on the Vulkan renderer (`--vulkan --hash --fixed-date`) over a fixed list of
cases and writes one `<case>.txt` per case to `-Out`:

- `exit <code>`: the host's exit code;
- every stdout line `frame <i> <w>x<h> <hash>`: the hash of each recorded frame at internal resolution;
- `sync <ops-only> <total> <reads> <saves> <detaches> <dumps>`: the submit counts of the core's
  `VDP1 on the GPU: ...` summary, one line per summary on stderr (one per renderer: none for the `--software-vdp1`
  cases, two for the reset cases);
- `dump <sha256>`, for a case with `--dump-vdp1-ops`: the SHA-256 of the dump file (the op lists and the FBRAM slices
  before and after them). `dump missing` when the file was not written; the case then counts as failed.

Times, fence waits and merge counts are left out: they depend on GPU timing. Raw stdout and stderr go to `<Out>-logs`.
A refactor that changes no behaviour leaves every file the same: compare a run on the refactored code with the baseline
recorded on master using `git diff --no-index --stat <baseline> <new>` (no output = identical).

Two runs that are short alike also compare as identical. So before its first case each run writes
`<Out>-logs\cases.txt`: the name of every case it set out to run, one per line, the cases of a skipped game included.
A complete run has exactly one `<case>.txt` for each name. `regression_gate.ps1` requires that of both runs, and that
the two lists are the same: a case without a file, a file that is not in the list, a run without a list or two
different lists are an `ERROR` of its `vk-output` check (`Get-GateHashStatus` in `gate_lib.ps1`). The list is not in
`-Out`, so it is not compared.

A case fails (it is listed under `FAILED`, and the script exits 1) when the host exits non-zero, prints no frame,
leaves no dump file, or did not stay on the GPU renderer. For the last, the case's log (stderr) must show one GPU
renderer with VDP1 on the GPU, frames at the case's internal resolution only, and no VDP1 upscaling switched off for
lack of GPU memory (`Get-PerfGpuFallback` in `common.ps1`, the rule `gpu_measure.ps1` applies to its runs). A host run
that fell back to the software renderer or to a lower scale still exits 0 and prints its frames, and on a machine short
of GPU memory both sides of a comparison would fall back alike and compare as identical. The reason is printed on the
case's line and in the `FAILED` line (`<case> [not on the GPU renderer: <reason>]`); it is not written to `<case>.txt`,
so the compared files are what they were.

Five BIOS cases are not judged, because they do by design what the rule rejects (`$notJudged` in the script, with the
reasons): `bios_1x_swvdp1` and `bios_2x_swvdp1` (VDP1 in software), `bios_2x_reset_in_run` and `bios_2x_reset_at` (a
context reset, so two renderers) and `bios_live` (the internal resolution changes during the run). A fallback in one of
these five is not detected. The other 46 cases are judged, `bios_2x_noup` at 2x and every game case among them.

Two directories written by the same binaries are identical whatever the code under test, and the comparison cannot
tell. So each run writes `<Out>-logs\provenance.json`: the full path and SHA-256 of `brimir_vkhost.exe` and of the
`brimir_libretro.dll` it loads (next to it, else in `..\lib`: the code under test), and the `commit` and `status` of
`<Bin>\provenance.json` when `baseline.ps1` wrote one (`(no provenance.json)` otherwise; a `warning` names a binary
whose hash is no longer the one recorded at build time). Check that the two sides of a comparison differ there. The
file is not in `-Out`, so it is not compared.

```
pwsh tools/perf/gpu_hash_runs.ps1 -Out <dir> [-Bin <dir> = build\bin]
     [-Games -Roms <dir> [-BiosDir <dir> = tests\fixtures] [-Records <dir>]]
```

`-Records` (default as in `measure.ps1` and `prove.ps1`: `$env:BRIMIR_PERF_RECORDS` if set, else
`docs\superpowers\records\2026-11-11-perf-recon`) holds the recon states `states\<window>.state` (`README.md`,
"Inputs"); it is used with `-Games` only.

## Cases

BIOS cases: `--bios tests\fixtures\mpr-17933.bin --warmup 60 --frames 300` (US BIOS menu, no disc), with
`--gpu-vdp1` at 1x, 2x and 4x; `--software-vdp1` at 1x and 2x; 2x with VDP1 upscaling disabled, a state round-trip
every frame, runahead, rollback, every second frame hidden, a reset inside `retro_run` and a reset between runs at
frame 150; live option changes (resolution 2, 4, upscaling off, resolution 1); and `bios_2x_dump`, 2x with
`--dump-vdp1-ops 150 <Out>-logs\dump-bios_2x_dump`. The dump makes sync submits (`sync 0 2 0 0 0 2`: two submits,
both dumps), which no other BIOS case does. The dump file stays in `<Out>-logs` (4.7 MB; a `-Games` run leaves two,
about 9.6 MB together) and its hash is the case's `dump` line.

Boot cases (`-Games`): `<game>_1x`, `<game>_2x` and `<game>_4x` with
`--gpu-vdp1 --game <Roms>\<file> --warmup 600 --frames 1200` for `rally`, `vf2`, `pdz`, `burning`, `gh` and `sfz3`
(file names and BIOS regions from `$PerfWindows` in `common.ps1`; the Japanese games get the Japanese BIOS). VDP1
upscaling stays at its default (on). They run from power-on without input, so they mostly show logos and attract
screens (66 distinct frames of 1200 for `vf2`, 85 for `burning`), and none makes a sync submit.

In-game cases (`-Games`): `<game>_state_1x` and `<game>_state_4x` with `--gpu-vdp1 --game <Roms>\<file>
--load-state <Records>\states\<game>.state --warmup <the window's warmup in $PerfWindows> --frames 600` for the eight
windows with a state: `rally`, `vf2`, `burning`, `pdz`, `megamix`, `gh`, `sfz3` and `astal`. These are the scenes of
the performance windows (a race, the fights, a level), and three more cases use them:

- `vf2_state_1x_dump`: `vf2_state_1x` with `--dump-vdp1-ops 300 <Out>-logs\dump-vf2_state_1x_dump` (sync submits on
  in-game VDP1 work: `sync 0 2 0 0 0 2`, and the `dump` line of a fight's op lists);
- `vf2_state_2x_roundtrip`: the vf2 state at 2x with `--state-roundtrip 1`, 300 frames (a state save and load after
  every frame);
- `pdz_state_2x_runahead`: the pdz state at 2x with `--runahead`, 300 frames (a hidden frame before every frame).

`burning_state_1x` and `burning_state_4x` make sync submits by themselves (`sync 0 240 240 0 0 0`: 240 reads). The
round-trip's saves show only in the fence waits, which are left out, so its `sync` line is all zeros like the
runahead's.

A game whose ROM, BIOS or state file is missing is skipped with a warning (for a missing state only its in-game
cases), and the script then exits 1. Its cases stay in `cases.txt` and have no file.

Case count: 14 without `-Games`, 51 with it (14 BIOS + 18 boot + 19 in-game). History: the runs of 2026-12-11 below
have 25 cases (13 BIOS + 12 boot); the `<game>_4x` cases (31) and then `bios_2x_dump` and the in-game cases (51) were
added on 2026-12-12.

The script first deletes `*.txt` in `-Out` and everything in `<Out>-logs` (an earlier `cases.txt` with it), so a
re-run into the same directory cannot keep a passing result for a case it did not run.

## Baseline (shared-layer refactor, 2026-12-11)

- Master commit: `7f6cb03b9cfaee1e9d53f49ac2ab875604cc7950`.
- 25 cases: 13 BIOS + 12 game (all six games present).
- Two runs on master (`baseline-a`, `baseline-b`) were identical: no case is non-deterministic.
- Excluded cases: none (every case exits 0 on master).
- The baselines live in `$env:TEMP\opencode\gpu-shared\baseline-{a,b}` and are not committed.

## Exit gate (shared-layer refactor, 2026-12-11)

- Branch commit: `d2470d8` (`refactor/gpu-shared-layer`).
- `ctest --test-dir build` with `BRIMIR_REQUIRE_VULKAN=1`: `100% tests passed out of 5` (`brimir_tests`,
  `brimir_tests_jit_ir`, `brimir_tests_gpu_vdp1`, `brimir_tests_gpu_vdp1_upscaled`, `brimir_vkhost_vulkan`).
- `brimir_vkhost --compare` at 1x, at 2x (`--hash-sample 2`) and with `--fixed-date --compare-state 60`: exit 0,
  300 frames identical, 5 of 5 state pairs identical.
- Hashes (`after-final`, with `-Games`) against `baseline-a`: 25 cases compared, 0 differences.
- Hashes (`after-fix`, with `-Games`, 2026-12-11 13:34, after `88c2357`) against `baseline-a`: 25 cases compared,
  0 differences (run on the day, recorded on 2026-12-12).
- `build-novk` (Vulkan off): `brimir_tests` and `brimir_libretro` build; `[gpu-common]`: all 25 test cases pass.

## Audit of the merged refactor (2026-12-12)

- The script of `ae4b9e7` with `-Games`: 51 cases on `7f6cb03` (master before the merge), `a8c72d5` (the merge) and
  `d5a6a9a` (master), each run exit 0.
- `7f6cb03` against `a8c72d5` and `a8c72d5` against `d5a6a9a`: 51 cases compared, 0 differences, the two `dump` lines
  included.
- The three `provenance.json` name three different builds (three commits, three core hashes, three host hashes).
- The hashes and the case groups are in `regression_gate.md`, "Audit of the shared-layer refactor".

## The GPU-renderer rule (2026-12-13)

- The rule applied to the recorded logs of the audit's three runs (the script's own case table and judgement, with
  the host call replaced by the recorded stdout and stderr): 51 cases each, no judged case rejected, exit 0, and every
  `<case>.txt` identical to the recorded one. So the audit's runs were on the GPU renderer in all 46 judged cases.
- A real run of the 14 BIOS cases on `a8c72d5`: exit 0, the 14 files identical to the audit's.
- A real run with two more cases forced to fall back by the host's fault injection, both with host exit 0 and 300
  frames: `--internal-resolution 2 --fail-alloc-above 8` (`Vulkan VDP2 renderer unavailable ...; software renderer
  with the GPU frame output`) and `--internal-resolution 4 --fail-alloc-above 64` (`frames at 1x (requested 4x)`).
  Both were listed under `FAILED` with the reason, and the script exited 1.
