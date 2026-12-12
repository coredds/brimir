# gpu_hash_runs.ps1: per-frame hash baseline for the GPU shared-layer refactor

`gpu_hash_runs.ps1` runs `brimir_vkhost` on the Vulkan renderer (`--vulkan --hash --fixed-date`) over a fixed list of
cases and writes one `<case>.txt` per case to `-Out`:

- `exit <code>`: the host's exit code;
- every stdout line `frame <i> <w>x<h> <hash>`: the hash of each recorded frame at internal resolution;
- `sync <ops-only> <total> <reads> <saves> <detaches> <dumps>`: the submit counts of the core's
  `VDP1 on the GPU: ...` summary, one line per summary on stderr (one per renderer: none for the `--software-vdp1`
  cases, two for the reset cases).

Times, fence waits and merge counts are left out: they depend on GPU timing. Raw stdout and stderr go to `<Out>-logs`.
A refactor that changes no behaviour leaves every file the same: compare a run on the refactored code with the baseline
recorded on master using `git diff --no-index --stat <baseline> <new>` (no output = identical).

```
pwsh tools/perf/gpu_hash_runs.ps1 -Out <dir> [-Bin <dir> = build\bin] [-Games -Roms <dir> [-BiosDir <dir> = tests\fixtures]]
```

## Cases

BIOS cases: `--bios tests\fixtures\mpr-17933.bin --warmup 60 --frames 300` (US BIOS menu, no disc), with
`--gpu-vdp1` at 1x, 2x and 4x; `--software-vdp1` at 1x and 2x; 2x with VDP1 upscaling disabled, a state round-trip
every frame, runahead, rollback, every second frame hidden, a reset inside `retro_run` and a reset between runs at
frame 150; and live option changes (resolution 2, 4, upscaling off, resolution 1).

Game cases (`-Games`): `<game>_1x`, `<game>_2x` and `<game>_4x` with
`--gpu-vdp1 --game <Roms>\<file> --warmup 600 --frames 1200` for `rally`, `vf2`, `pdz`, `burning`, `gh` and `sfz3`
(file names and BIOS regions from `$PerfWindows` in `common.ps1`; the Japanese games get the Japanese BIOS). VDP1
upscaling stays at its default (on). A game whose ROM or BIOS file is missing is skipped with a warning, and the
script then exits 1.

Case count: 13 without `-Games`, 31 with it (13 BIOS + 18 game: six games at 1x, 2x and 4x). The `<game>_4x` cases
were added on 2026-12-12; the runs of 2026-12-11 below have 25 cases (13 BIOS + 12 game).

The script first deletes `*.txt` in `-Out` and the files in `<Out>-logs`, so a re-run into the same directory cannot
keep a passing result for a case it did not run.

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
