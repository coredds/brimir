# Regression gate of the GPU renderers

This file records the checks that a change to the GPU renderers leaves the output and the speed as they were, and the
result of each run. It starts with the audit of the shared-layer refactor; the scripts are described in `README.md`
(`baseline.ps1`, `prove.ps1`, `measure.ps1`, `gpu_measure.ps1`, `regression_gate.ps1`) and `gpu_hash_runs.md`
(`gpu_hash_runs.ps1`).

## Method

`regression_gate.ps1` builds the base and the tree (Release+LTO) and runs its checks one after the other. Output:
`sw-output` (`prove.ps1 -States`, software renderer) and `vk-output` (`gpu_hash_runs.ps1 -Games`, Vulkan renderer).
Timing, every one by the same method (each run pinned to one logical CPU per physical core without CPU 0's core, at
High priority, started after the wait for a quiet machine; one discarded run per build; an A-against-A self-check of 4
rounds on `gh` with a 3 % spread limit; paired rounds alternating A,B and B,A; a run more than 8 % from its cell's
median re-run; per case the median B/A with its range and a verdict that needs the same sign in 80 % of the rounds; a
case fails when it is `SLOWER` by 2 % or more):

| check | binary | what | cases at the defaults |
|---|---|---|---|
| `sw-speed` | `brimir_bench.exe` | `measure.ps1`, p50 | `gh`, `vf2`, `sfz3`, threaded and unthreaded |
| `sw-dll-speed` | `brimir_libretro.dll` through `brimir_vkhost` | `gpu_measure.ps1 -Api software`, total and cpu | `gh`, `vf2`, `sfz3` at 1x |
| `vk-speed` | `brimir_libretro.dll` through `brimir_vkhost` | `gpu_measure.ps1`, total and cpu | six games at 1x and 4x |

`sw-dll-speed` was added on 2026-12-16. It times the software renderer in the DLL, the path RetroArch users without
Vulkan run, which no check timed before: in the 2026-12-13 gate run that path was 1 % slower and no check reported it,
and in the 2026-12-16 investigation the bench and the DLL gave opposite signs for one build. Its games are the
`-SwWindows` that load a game; its rounds are `-Rounds` (6). It adds about 9 minutes (46 runs) to the gate. The
defaults of the other checks are unchanged. On the same date the core's code got a fixed place at the start of
`.text` with MSVC (`README.md`, "Code layout"): the earlier entries below were measured without it.

## Audit of the shared-layer refactor (2026-12-12)

The refactor is the merge `a8c72d5` (`refactor/gpu-shared-layer`). Three Release+LTO builds
(`baseline.ps1 -Commit <sha>`):

| build | commit | what it is |
|---|---|---|
| pre | `7f6cb03` | `a8c72d5^1`, master before the merge |
| post | `a8c72d5` | the merge: pre and post differ only by the refactor |
| master | `d5a6a9a` | master on 2026-12-12, 30 commits after the merge (the ST-V work) |

### Output

Vulkan renderer, `gpu_hash_runs.ps1 -Out <dir> -Games -Roms F:\OneDrive\Roms\saturn -Bin <bin>` on each build
(`-Records` at its default): 51 cases, every case exit 0, each run exit 0.

- 14 BIOS cases (300 frames each).
- 18 boot cases: `rally`, `vf2`, `pdz`, `burning`, `gh` and `sfz3` from power-on at 1x, 2x and 4x (1200 frames each).
  They mostly show logos and attract screens: distinct frames of 1200 are vf2 66, burning 85, sfz3 178, gh 203,
  rally 430, pdz 527.
- 19 in-game cases, from the recon states: `<game>_state_1x` and `<game>_state_4x` for `rally`, `vf2`, `burning`,
  `pdz`, `megamix`, `gh`, `sfz3` and `astal` (600 frames each), `vf2_state_1x_dump`, `vf2_state_2x_roundtrip` and
  `pdz_state_2x_runahead` (300 frames each for the last two). Distinct frames of 600, the same at 1x and 4x: megamix
  600, gh 600, vf2 599, astal 597, sfz3 595, rally 365, pdz 300, burning 272; round-trip and runahead 300 of 300.
- Sync submits (the `sync` line) in four cases, the same on the three builds: `bios_2x_dump` and `vf2_state_1x_dump`
  `sync 0 2 0 0 0 2` (two dumps), `burning_state_1x` and `burning_state_4x` `sync 0 240 240 0 0 0` (240 reads). The
  other 47 cases make none, so they compare frame hashes only.
- VDP1 op dumps (the `dump` line: the SHA-256 of the op lists and the FBRAM slices before and after them), the same
  on the three builds: `bios_2x_dump` (frame 150) `e3b8c1ee2f39d3baf35edd310af6be8abbd2b2ae5516aec4d8c373804f993ffd`,
  `vf2_state_1x_dump` (frame 300) `43b34582bbb1379bfc6ae8ca6c6e8700de43a7e3d66b7e6f717962cbc41d7f4b`.

The cases are deterministic: two earlier runs on post were identical (51 cases, 0 differences; the script of
`fb25fec`, before it wrote the `dump` lines, and the dump files were byte-identical).

The runs below were made with the script of `ae4b9e7`. Their `<Out>-logs\provenance.json` show three different
builds (no `warning`, `status` empty: clean trees), SHA-256 in full:

- pre, commit `7f6cb03b9cfaee1e9d53f49ac2ab875604cc7950`:
  `brimir_libretro.dll` `675C75901A647A2BE6CE81F3B99D47F1873F613C45C7876B4D4098BC11AF9E60`,
  `brimir_vkhost.exe` `A6CD2C602933FEC19B0EDEF8456F67CEFAED66886E3B1FB068A17EBA786AE1A8`
- post, commit `a8c72d5bdcab42ce61aa1f46e5f205052b5def25`:
  `brimir_libretro.dll` `5B939CFB3EF232B77E0FD3B9FE6A8FA21A14F26E37171A96CC25704F40FC9461`,
  `brimir_vkhost.exe` `1E7E6D3200E31F9986FB1972A53D55E51C30395FDECEDE40080316BA9E632CB9`
- master, commit `d5a6a9acef722e436114819602a95b950c70791b`:
  `brimir_libretro.dll` `FC55EFF047528CBA8B4D18E46C59C6EC44757BFCD644E9370821D5DBACA39EFD`,
  `brimir_vkhost.exe` `0D8DC9B0163179BF59EC1F4E78F1DA7453E9805B252BC50C62275ADDCD1D21B4`

Compared with `git diff --no-index --stat <a> <b>`:

| pair | cases | differences |
|---|---|---|
| pre / post | 51 | 0 |
| post / master | 51 | 0 |

Software renderer, `prove.ps1 -Base <a> -New <b> -States`: 9 windows x 2 modes (18 pairs), every frame hash and audio
hash on all 18, and the state hash after every frame on the 9 unthreaded runs.

| pair | pairs | result |
|---|---|---|
| pre / post | 18 | identical (exit 0) |
| post / master | 18 | identical (exit 0) |

The three benches differ (first 16 digits of their SHA-256, as `prove.ps1` prints them: `1A1E98E16FFDBCAF`,
`A4273ED8D04773DD`, `5D3BD7D14E5412DC`), so neither run was a self-compare.

Result: on these cases the refactor changed no output, and neither did the commits on master after it.

### Speed

Pre (`7f6cb03`) as A against post (`a8c72d5`) as B, measured on 2026-12-13 between 02:42 and 04:55 local time with
the scripts of `a30cda6`, one run at a time. Rule: a case fails when its verdict is `SLOWER` (the same sign in at
least 80 % of the rounds) and the median slowdown is 2 % or more; `noise` passes.

Machine: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver 32.0.32029.2010), Balanced power plan; every
run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority. Open during the runs: Windows Terminal (the session
that ran the scripts), Spotify (idle) and the Windows Settings window. The CPU load sampled before each run was at
most 5.0 %, no run started above the limit, and the longest wait for a quiet machine was 3 s.

The binaries are those of the output audit above. From the runs' `provenance.json` (`status` empty, no `warning`):

- A, commit `7f6cb03b9cfaee1e9d53f49ac2ab875604cc7950`:
  `brimir_vkhost.exe` `A6CD2C602933FEC19B0EDEF8456F67CEFAED66886E3B1FB068A17EBA786AE1A8`,
  `brimir_libretro.dll` `675C75901A647A2BE6CE81F3B99D47F1873F613C45C7876B4D4098BC11AF9E60`,
  `brimir_bench.exe` `1A1E98E16FFDBCAF7857B5BAABE22CB1B6E1F6F3EB815CA60E7673696ECACB06`
- B, commit `a8c72d5bdcab42ce61aa1f46e5f205052b5def25`:
  `brimir_vkhost.exe` `1E7E6D3200E31F9986FB1972A53D55E51C30395FDECEDE40080316BA9E632CB9`,
  `brimir_libretro.dll` `5B939CFB3EF232B77E0FD3B9FE6A8FA21A14F26E37171A96CC25704F40FC9461`,
  `brimir_bench.exe` `A4273ED8D04773DDA9E96C2AB865B33FD9C913CB90E78A519BCFCD6F63E829D3`

#### Vulkan renderer

`gpu_measure.ps1 -A <pre> -B <post> -SelfCheck` (02:42 to 03:39): exit 0. What was measured: the six games `rally`,
`vf2`, `pdz`, `burning`, `gh` and `sfz3`, in game from the recon states (`states\<game>.state`, the window's warmup,
then 1200 frames), at internal resolution 1x and 4x, with `brimir_vkhost --vulkan --gpu-vdp1 --no-validation`: 12
cases, 6 paired rounds, 144 runs. No run was rejected or re-run; every case has 6 valid pairs. `total` is the ms/frame
with the host's readback of every frame (its wait for the GPU and its copy), `cpu` the ms/frame without it; the A and
B columns are the median `total`.

Self-check (A against A on `gh`, 4 rounds, limit 3 %), spread of the paired ratios: `gh` 1x `total` 1.42 %
[-0.97..0.45], `cpu` 1.35 % [-0.81..0.53]; `gh` 4x `total` 0.21 % [-0.22..-0.01], `cpu` 1.09 % [-0.32..0.77].

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 8.540 | 8.459 | -0.39 [-3.01..0.15] | noise (4/6) | -0.55 [-4.68..0.35] | noise (4/6) |
| rally 4x | 13.172 | 13.151 | -0.13 [-0.62..0.11] | faster (5/6) | -0.51 [-0.92..-0.29] | faster (6/6) |
| vf2 1x | 10.223 | 10.227 | -0.13 [-0.69..0.41] | noise (3/6) | -0.29 [-0.53..-0.06] | faster (6/6) |
| vf2 4x | 24.144 | 24.150 | 0.05 [-0.10..0.28] | SLOWER (5/6) | -0.01 [-0.15..0.86] | noise (3/6) |
| pdz 1x | 9.093 | 9.103 | -0.02 [-0.54..5.18] | noise (4/6) | -0.12 [-0.44..7.07] | noise (3/6) |
| pdz 4x | 12.354 | 12.410 | 0.30 [-0.10..1.20] | noise (4/6) | 0.19 [-0.81..0.83] | noise (4/6) |
| burning 1x | 10.526 | 10.523 | 0.00 [-0.59..1.06] | noise (3/6) | -0.11 [-0.61..0.30] | noise (3/6) |
| burning 4x | 14.730 | 14.724 | -0.09 [-1.08..0.94] | noise (4/6) | -0.61 [-0.91..0.06] | faster (5/6) |
| gh 1x | 8.131 | 8.120 | -0.07 [-0.41..0.77] | noise (4/6) | -0.01 [-0.20..0.82] | noise (3/6) |
| gh 4x | 11.280 | 11.238 | -0.24 [-0.78..0.06] | noise (4/6) | -0.51 [-0.68..0.12] | faster (5/6) |
| sfz3 1x | 8.294 | 8.272 | -0.17 [-0.73..0.25] | noise (4/6) | -0.03 [-0.44..0.52] | noise (4/6) |
| sfz3 4x | 12.067 | 12.080 | 0.12 [0.01..0.35] | SLOWER (6/6) | 0.14 [-0.17..1.32] | SLOWER (5/6) |

No case fails. Two cases are `SLOWER` below 2 %:

- `vf2` 4x: `total` 0.05 % (0.006 ms/frame) slower in 5 of 6 rounds, `cpu` `noise`; with 10 rounds it is `noise`.
- `sfz3` 4x: `total` 0.12 % (0.013 ms/frame) slower in 6 of 6 rounds and `cpu` 0.14 % in 5 of 6; with 10 rounds both
  are `noise`.

Two `noise` cases have a range wider than the self-check limit, each from one run: `pdz` 1x (round 5, B at 9.597 ms
against 9.02 to 9.38 for the other eleven runs) and `rally` 1x (round 3, A with `cpu` 5.706 ms against 5.41 to 5.48).

These four cases were measured once more with 10 rounds: `gpu_measure.ps1 ... -Games vf2,sfz3 -Scales 4 -Rounds 10
-SelfCheck` (03:39 to 04:08) and `... -Games rally,pdz -Scales 1 -Rounds 10 -SelfCheck` (04:08 to 04:21). Both exit 0,
40 runs each, none rejected, 10 valid pairs per case. Self-checks: `gh` 4x `total` 0.57 %, `cpu` 1.33 %; `gh` 1x
`total` 0.77 %, `cpu` 0.31 %.

| case, 10 rounds | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| vf2 4x | 24.098 | 24.085 | -0.04 [-0.27..0.26] | noise (5/10) | -0.14 [-0.71..0.52] | noise (6/10) |
| sfz3 4x | 12.068 | 12.078 | -0.02 [-0.45..0.41] | noise (5/10) | -0.24 [-0.97..0.41] | noise (7/10) |
| rally 1x | 8.640 | 8.608 | -0.32 [-1.58..0.05] | faster (9/10) | -0.50 [-1.30..0.13] | faster (8/10) |
| pdz 1x | 9.268 | 9.267 | 0.03 [-0.26..0.58] | noise (6/10) | 0.07 [-0.23..0.25] | noise (6/10) |

The absolute times moved by 1 to 3 % between the sessions for both builds alike (`gh` 1x A: 8.03 ms in the first
self-check, 8.28 ms in the last; `pdz` 1x 9.09 and 9.27 ms), so A and B are to be compared within one table only.

#### Software renderer

`measure.ps1 -A <pre> -B <post> -Windows 'gh,vf2,sfz3' -SelfCheck -SelfCheckWindows gh` (04:21 to 04:38): exit 0.
What was measured: `brimir_bench` on the windows `gh`, `vf2` and `sfz3`, threaded (`thr`) and unthreaded (`unthr`,
`--no-threaded-vdp`), 1200 frames after the window's warmup: 6 cells, 6 paired rounds, 72 runs and one re-run (`sfz3`
`thr` B in round 6: p50 5.708 ms, more than 8 % from its cell's median of 4.876; the re-run gave 4.823). The A and B
columns are the median p50 ms/frame; the SH-2 and "other" stages come from the bench's averages.

Self-check (A against A on `gh`, 4 rounds, limit 3 %), spread of the paired p50 ratios: `gh` `thr` 0.17 %
[0.00..0.17], `gh` `unthr` 1.45 % [-0.65..0.80].

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.174 | 5.107 | -1.28 [-2.64..-0.17] | faster (6/6) | -1.72 [-3.27..-0.56] faster | 0.17 [-2.75..1.83] noise |
| gh | unthr | 6.838 | 6.807 | -0.44 [-1.02..0.41] | faster (5/6) | -1.48 [-2.28..-0.42] faster | 0.42 [-0.17..1.40] SLOWER |
| vf2 | thr | 6.959 | 6.831 | -2.07 [-3.47..-0.47] | faster (6/6) | -4.32 [-5.82..0.05] faster | -1.11 [-3.45..1.24] faster |
| vf2 | unthr | 16.060 | 16.066 | -0.10 [-1.04..0.88] | noise (3/6) | -1.46 [-3.23..-1.08] faster | 0.24 [-0.94..0.67] SLOWER |
| sfz3 | thr | 4.914 | 4.855 | -1.23 [-1.75..2.20] | faster (5/6) | -1.57 [-1.98..2.94] faster | -0.35 [-1.64..0.83] noise |
| sfz3 | unthr | 7.459 | 7.452 | -0.19 [-0.82..0.31] | noise (4/6) | -0.93 [-1.80..-0.82] faster | 0.26 [-0.95..0.99] SLOWER |

No p50 verdict is `SLOWER`: four cells are `faster` (0.44 to 2.07 %) and two are `noise`. The rule is on the p50; of
the stages, "other" (the frame without the SH-2 time) is `SLOWER` below 2 % in the three unthreaded cells, in 5 of 6
rounds each:

- `gh` `unthr`: "other" 0.42 % slower, SH-2 1.48 % faster, p50 0.44 % faster; with 10 rounds "other" is `noise`.
- `vf2` `unthr`: "other" 0.24 % slower, SH-2 1.46 % faster, p50 `noise`; with 10 rounds "other" is `noise`.
- `sfz3` `unthr`: "other" 0.26 % slower, SH-2 0.93 % faster, p50 `noise`; with 10 rounds "other" is `noise`.

The unthreaded cells measured once more with 10 rounds, `measure.ps1 ... -Windows 'gh,vf2,sfz3' -Modes unthr -Rounds
10 -SelfCheck -SelfCheckWindows gh` (04:38 to 04:54): exit 0, 60 runs, none rejected. Self-check: `gh` `unthr` 0.22 %
[-0.03..0.19].

| window, 10 rounds | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | unthr | 6.821 | 6.771 | -0.77 [-1.53..-0.34] | faster (10/10) | -1.57 [-2.04..-1.08] faster | 0.04 [-2.68..0.44] noise |
| vf2 | unthr | 16.040 | 15.974 | -0.33 [-2.54..0.24] | faster (8/10) | -1.76 [-4.46..-1.19] faster | 0.10 [-3.89..0.82] noise |
| sfz3 | unthr | 7.446 | 7.426 | -0.21 [-1.08..0.66] | noise (7/10) | -1.01 [-1.79..0.30] faster | 0.30 [-1.00..1.42] noise |

The refactor changed no code of the software renderer, so `noise` was expected in every cell. What was measured is a
p50 0.4 to 2.1 % lower in four cells (five with the 10 rounds) and an SH-2 time lower in all six. A and B are two
different LTO builds (the benches differ); the cause was not looked for.

Result: by the rule above no case is slower on either renderer. Vulkan: 12 cases, none failing; the largest
consistent slowdown is 0.14 % (`sfz3` 4x), and it is `noise` with 10 rounds. Software: 6 cells, none `SLOWER` in the
p50. The run directories (`gm-audit2`, `gm-audit2-r10-4x`, `gm-audit2-r10-1x`, `measure-audit2`,
`measure-audit2-r10-unthr` under `%TEMP%\opencode\gpu-gate`) are not in git.

## Gate runs

One entry for each branch that ran `regression_gate.ps1` before its merge, the newest last.

### 2026-12-13, `refactor/gpu-gate` (`274c4e3`) against `master` (`d5a6a9a`)

The branch adds the gate (`tools/perf`) and changes the shared layer of the GPU renderers (`src/gpu/common`: what a
sync submit reports, the layer's own wait for a context's earlier GPU work, attaching and detaching). `d5a6a9a` is
`master` at the branch point.

Result: `GATE: PASS` at the default parameters, in the second of two runs; the first ended with `GATE: FAIL` because
its Vulkan timing was not measured. The output is identical on both renderers. One finding is below the limit:
`brimir_libretro.dll` built from the branch needs about 1 % more CPU time per frame than `master`'s, on the
development machine. The gate measured it on the Vulkan renderer, in all 12 cases (`cpu` 0.82 to 1.38 % slower). Runs
made after the gate measured it on the software renderer through the same DLL as well (`gh` and `burning`), where no
gate check times it. The slowdown was accepted and is in the DLL built from this branch. What was measured points to
the position of code in the DLL as its cause, not to what the branch's code does: in the two games tested, at 1x, the
`cpu` slowdown is gone in a build of the head with 48 bytes of padding that puts the emulator's code back at
`master`'s offset. Which code is sensitive to its position, and why, is not known.

What is known of the cause, in more words: the slowdown appears with commit `a30cda6`; it does not come from the
fence poll the branch added to every frame; and for `gh` and `burning` at 1x a build of the head with 48 bytes of
padding in one detach function has no `cpu` slowdown. That padding puts the emulator's code back at `master`'s
offset; the other code linked behind that function is expected to move with it and was not located. It is not shown
beyond that: the other ten cases were not measured again; a changed instruction in the moved code is not excluded;
all of it was measured on one CPU. The decision, its cost and the limits of the gate that this run showed are in
"The slowdown in `brimir_libretro.dll`" below.

Both runs compared the same two builds (the runs' `gate.md` and `provenance.json`; SHA-256 in full):

- base, commit `d5a6a9acef722e436114819602a95b950c70791b`, `git status --porcelain` at build: clean (the master build
  of the audit above):
  `brimir_bench.exe` `5D3BD7D14E5412DC271D46D6544960E447A533D3E3380156B7B5E37E2FFFF3B2`,
  `brimir_libretro.dll` `FC55EFF047528CBA8B4D18E46C59C6EC44757BFCD644E9370821D5DBACA39EFD`,
  `brimir_vkhost.exe` `0D8DC9B0163179BF59EC1F4E78F1DA7453E9805B252BC50C62275ADDCD1D21B4`
- tree, commit `274c4e3191e44bc3b0e26e2baa7756d926efa428`, `git status --porcelain` at build: DIRTY:
  `?? ocr_result.json` (`DIRTY` is the gate's label for a status that is not empty; the one line is an untracked
  file in the repository root, which no build file names, and there is no change to a tracked file):
  `brimir_bench.exe` `2B1C670CBC20D18BECCEE92C49E24AE023486886322BE7A01F0A4B69A8AB9272`,
  `brimir_libretro.dll` `2881899E7399A5025D75DA4BF1D3E09C8C7F8B8292182D67FAA4E03B2A0763B0`,
  `brimir_vkhost.exe` `4A59047EF13DF16679E0049BC62AFDF1838017208C8D1027E25879E234788BAE`

Machine, from the runs' `provenance.json`: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver
32.0.32029.2010), Balanced power plan; every timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority.
No timed run of either gate run started above the 5 % load limit: the highest load sampled before a run was 4.9 % and
the longest wait for a quiet machine 3 s. What else was open on the machine was not recorded.

#### Run 1: `GATE: FAIL`, the Vulkan timing not measured

`tools\perf\regression_gate.ps1 -Base d5a6a9a -Out <dir>`, 05:27 to 06:12 local time (45 min), exit 1. From its
`gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- vk-speed: NOT MEASURED (the self-check failed; gpu_measure.ps1 exit 3: SELF-CHECK FAILED: A vs A paired spread
  3.66 % > 3 % (total or cpu): the machine is too noisy to measure (logs\vk-speed.log))

The self-check of `vk-speed` (the base against itself on `gh` at 1x and 4x, 4 rounds, limit 3 %) had these spreads of
the paired ratios: `gh` 1x `total` 3.43 % [-2.37..1.06], `cpu` 3.66 % [-1.90..1.76]; `gh` 4x `total` 0.56 %
[-0.15..0.41], `cpu` 1.04 % [-0.05..0.98]. None of its 16 runs started on a busy machine (load at most 3.7 %). Two of
the eight `gh` 1x runs had a `cpu` of 5.109 and 5.083 ms against 4.991 to 5.012 for the other six; the cause was not
looked for. A check that was not measured is not a pass, so the verdict is `GATE: FAIL`. No limit was changed; the
gate was run again.

`sw-speed` of this run has one cell that is `SLOWER` below 2 %: `vf2` `unthr`, p50 0.41 % [-0.35..3.59] slower in 5
of 6 rounds, and its "other" stage 0.22 % [-0.40..3.98] in 5 of 6. The verdict does not rest on one round: rounds 2
to 5 are 0.26 to 0.54 % slower, round 6 is the 3.59 % (B at 16.516 ms against 15.948 to 16.063 for its other five
runs). Run 2 measured the same cell with the same binaries as `noise` (p50 0.03 %, "other" 0.09 %, 3 of 6 rounds
each). It was not looked into further.

#### Run 2: `GATE: PASS`

The same command, 06:13 to 07:48 (95 min), exit 0. From its `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- vk-speed: pass (12 cases, none SLOWER by 2 % or more in total or cpu)

`GATE: PASS`. Its `gate.md` names no parameter that is not at its default and has no "same commit" line.

Output, the same in both runs: `sw-output` is `prove.ps1 -States` on the 9 windows x 2 modes (every frame hash and
audio hash on the 18 pairs, the state hash after every frame on the 9 unthreaded ones); `vk-output` is
`gpu_hash_runs.ps1 -Games` on each build, the 51 cases described in the audit above. On these cases the branch changed
no output.

Software renderer (`sw-speed`, 06:36 to 06:52): `measure.ps1 -SelfCheck -SelfCheckWindows gh` on the windows `gh`,
`vf2` and `sfz3`, threaded and unthreaded, 6 rounds, 1200 frames after the window's warmup: 6 cells, 72 runs, none
rejected or re-run. Self-check (the base against itself on `gh`, 4 rounds, limit 3 %), spread of the paired p50
ratios: `gh` `thr` 0.88 % [-0.64..0.24], `gh` `unthr` 0.32 % [-0.24..0.09]. The A and B columns are the median p50
ms/frame of `brimir_bench`.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict |
|---|---|---|---|---|---|
| gh | thr | 5.063 | 5.049 | -0.28 [-0.98..-0.14] | faster (6/6) |
| gh | unthr | 6.778 | 6.767 | -0.20 [-0.44..0.21] | faster (5/6) |
| vf2 | thr | 6.784 | 6.796 | 0.51 [-0.79..0.86] | noise (4/6) |
| vf2 | unthr | 15.956 | 15.969 | 0.03 [-1.05..0.32] | noise (3/6) |
| sfz3 | thr | 4.807 | 4.808 | 0.03 [-0.48..6.41] | noise (3/6) |
| sfz3 | unthr | 7.429 | 7.422 | 0.06 [-0.39..0.97] | noise (3/6) |

No cell is `SLOWER` in the p50, and no stage (SH-2, "other") is: two cells are `faster` (0.20 and 0.28 %) and four
are `noise`. The 6.41 % of `sfz3` `thr` is one run (round 3, B at 5.129 ms against 4.791 to 4.837 for its other
five), below the 8 % from the cell's median at which a run is re-run.

Vulkan renderer (`vk-speed`, 06:52 to 07:48): `gpu_measure.ps1 -SelfCheck` on the six games `rally`, `vf2`, `pdz`,
`burning`, `gh` and `sfz3`, in game from the recon states, at internal resolution 1x and 4x, 6 rounds, 1200 frames
after the window's warmup: 12 cases, 144 runs, none rejected or re-run, 6 valid pairs in every case. Self-check (the
base against itself on `gh`, 4 rounds, limit 3 %), spread of the paired ratios: `gh` 1x `total` 1.22 %
[-1.02..0.20], `cpu` 0.88 % [-0.52..0.36]; `gh` 4x `total` 0.74 % [-0.20..0.54], `cpu` 1.07 % [-0.62..0.46]. `total`
is the ms/frame with the host's readback of every frame, `cpu` the ms/frame without it; the A and B columns are the
median `total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 8.289 | 8.354 | 0.78 [0.24..1.85] | SLOWER (6/6) | 1.06 [1.00..2.44] | SLOWER (6/6) |
| rally 4x | 12.994 | 13.055 | 0.42 [0.25..1.04] | SLOWER (6/6) | 1.08 [-0.10..1.66] | SLOWER (5/6) |
| vf2 1x | 10.012 | 10.096 | 0.86 [0.62..1.24] | SLOWER (6/6) | 1.07 [0.81..1.38] | SLOWER (6/6) |
| vf2 4x | 23.926 | 24.018 | 0.35 [0.03..0.47] | SLOWER (6/6) | 0.82 [0.37..0.97] | SLOWER (6/6) |
| pdz 1x | 8.944 | 9.004 | 0.84 [0.35..1.79] | SLOWER (6/6) | 1.27 [1.20..2.24] | SLOWER (6/6) |
| pdz 4x | 12.380 | 12.486 | 0.75 [-0.98..1.38] | noise (4/6) | 1.14 [-0.76..1.43] | SLOWER (5/6) |
| burning 1x | 10.296 | 10.366 | 0.80 [0.22..0.94] | SLOWER (6/6) | 1.33 [1.11..1.71] | SLOWER (6/6) |
| burning 4x | 14.444 | 14.624 | 1.25 [-0.69..1.85] | SLOWER (5/6) | 1.38 [-1.16..2.92] | SLOWER (5/6) |
| gh 1x | 7.990 | 8.044 | 0.80 [-0.01..1.63] | SLOWER (5/6) | 1.01 [0.56..2.06] | SLOWER (6/6) |
| gh 4x | 11.346 | 11.435 | 0.70 [0.36..1.71] | SLOWER (6/6) | 1.29 [0.60..3.86] | SLOWER (6/6) |
| sfz3 1x | 8.102 | 8.180 | 0.89 [0.30..1.25] | SLOWER (6/6) | 1.12 [0.62..1.35] | SLOWER (6/6) |
| sfz3 4x | 12.152 | 12.191 | 0.45 [-0.29..1.32] | noise (4/6) | 1.02 [-0.03..1.69] | SLOWER (5/6) |

No case fails: the largest median is 1.38 % (`burning` 4x, `cpu`) against the limit of 2 %. But the slowdown is
consistent. `cpu` is `SLOWER` in all 12 cases, by 0.82 to 1.38 % (a median paired difference of 0.05 to 0.11 ms per
frame), and `total` in 10 of 12, by 0.35 to 1.25 %; the other two `total` are `noise` with a positive median (`pdz`
4x, `sfz3` 4x). The self-check, the base against itself, was `noise` with medians of -0.19 to 0.02 %.

#### The slowdown in `brimir_libretro.dll`

What was found. The DLL built from the branch needs about 1 % more CPU time per frame than the DLL built from
`master`, on the development machine:

- Vulkan renderer, the gate's run 2: `cpu` 0.82 to 1.38 % `SLOWER` in all 12 cases (the table above).
- Software renderer through the same DLL (`brimir_vkhost` without `--vulkan`), measured after the gate on `gh` and
  `burning`: with `a30cda6` 1.05 and 1.40 % `SLOWER` (8 of 8 rounds each); with `274c4e3` 0.92 % `SLOWER` on
  `burning` (8 of 8) and 1.64 % on `gh` (`noise`, 6 of 8). No gate check reported this: `sw-speed` times
  `brimir_bench.exe`, where it does not show (no cell `SLOWER` in run 2), and `vk-speed` runs the DLL on the Vulkan
  renderer only.

What is known of the cause, and how far:

- The slowdown appears with commit `a30cda6` (the attach loop moved into the shared core), whose changes run at
  attach and detach only. The three commits measured before it, among them the one that added the fence poll, show
  no `cpu` slowdown.
- `a30cda6` changed the size of two functions that are linked ahead of the emulator's code. Since then the code
  behind them sits at other addresses; the emulator's is 48 bytes lower, with the same functions and labels of the
  same sizes.
- For `gh` and `burning` at 1x, a build of `274c4e3` with 48 bytes of padding in the second of those functions has
  no `cpu` slowdown against `master` and is 1.06 and 1.03 % faster than `274c4e3`. Every change of the branch is in
  that build.
- That points to the position of code in the DLL as the cause, not to what the branch's code does. It is not shown
  beyond these runs. The padding should move all code linked behind it, the emulator's and the GPU renderer's alike
  (only the emulator's was located in the padded builds), so the Vulkan runs do not say which code matters. The
  software runs, in which the GPU renderer's code does not execute, show the same dependence on the padding; that
  leaves the emulator's code and the other code a software frame executes behind the padding (the C runtime among
  it), which these runs do not tell apart. Which function or loop loses the time, and why its position matters, is
  not known. The ten gate cases other than `gh` and `burning` at 1x were not measured with the padded build. A
  changed instruction in the moved code is not excluded (its bytes were compared, not disassembled). All of it was
  measured on one CPU.

How it was looked for: on 2026-12-13 after run 2 (08:07 to 10:38), with `baseline.ps1 -Commit` builds of single
commits of the branch and scratch builds of `274c4e3` with one change each. The Vulkan runs below are
`gpu_measure.ps1 -A <A> -B <B> -Games 'gh,burning' -Scales 1 -Rounds 8 -SelfCheck -SelfCheckGames gh`: `gh` and
`burning` at 1x, 8 paired rounds, 32 runs, none rejected or re-run in any of them. The software runs use a scratch
script with the method of `gpu_measure.ps1` (pinned, High priority, the wait for a quiet machine, a self-check of 4
rounds, 8 alternating rounds) but without re-runs of outliers. The builds, logs and scripts are under
`%TEMP%\opencode\gpu-gate\slow`, not in git.

The level of these runs is not that of run 2. In all of the investigation's Vulkan runs (08:10 to 10:13) the same
binaries measured 4.9 to 6.0 % more `cpu` than in run 2 (06:52 to 07:48); the cause is not known. The base binary:
`gh` 1x `cpu` 5.002 ms (median) in run 2 against 5.274 to 5.296 ms in the six runs below that have `d5a6a9a` as A;
`burning` 1x 7.324 against 7.686 to 7.767 ms; `gh` 1x `total` 7.990 against 8.335 to 8.389 ms. `274c4e3` moved with
it (`gh` 1x `cpu` 5.061 ms in run 2, 5.359 ms as the A of the last scratch-build run). That shift is about five
times the effect in question, so a row is to be read by its paired ratios only, and run 2's rows stand in the first
table with this caveat. The paired ratios of the two builds that have the emulator's code 48 bytes lower agree at
both levels: on `gh` 1.01 % (`274c4e3`, run 2) and 0.96 % (`a30cda6`), on `burning` 1.33 and 1.28 %.

Commits of the branch against `master` (A is `d5a6a9a`; "code" is the offset of the emulator's code in the DLL
against its offset in `d5a6a9a`'s, from twelve of its large functions located in each DLL). `69e2e25` has the sync
result, `2adc531` adds the fence poll, `e315aa5` is the parent of `a30cda6`, `a30cda6` has the attach loop, and
`274c4e3` is the head, whose rows are run 2 (6 rounds, another level):

| B | code | game | cpu % [min..max] | total % |
|---|---|---|---|---|
| `69e2e25` | 0 | gh | 0.05 [-0.34..3.83] noise (5/8) | 0.13 noise (5/8) |
| `69e2e25` | 0 | burning | 0.18 [-0.31..0.65] noise (6/8) | 0.25 SLOWER (8/8) |
| `2adc531` | 0 | gh | -0.04 [-1.36..1.46] noise (4/8) | 0.03 noise (4/8) |
| `2adc531` | 0 | burning | 0.03 [-3.32..0.98] noise (4/8) | 0.25 noise (6/8) |
| `e315aa5` | 0 | gh | -0.09 [-0.45..0.15] noise (4/8) | -0.02 noise (4/8) |
| `e315aa5` | 0 | burning | -0.04 [-0.58..0.19] noise (6/8) | -0.31 noise (6/8) |
| `a30cda6` | -48 | gh | 0.96 [0.17..1.17] SLOWER (8/8) | 0.69 SLOWER (7/8) |
| `a30cda6` | -48 | burning | 1.28 [1.10..1.43] SLOWER (8/8) | 1.01 SLOWER (8/8) |
| `274c4e3` (run 2) | -48 | gh | 1.01 [0.56..2.06] SLOWER (6/6) | 0.80 SLOWER (5/6) |
| `274c4e3` (run 2) | -48 | burning | 1.33 [1.11..1.71] SLOWER (6/6) | 0.80 SLOWER (6/6) |

In run 2 the logs of the A and the B run of a case differ in the times only (compared on `gh` 1x, round 1: the same
counts of submits, readback slices and merges).

Scratch builds of `274c4e3` ("the poll removed" is the head without the fence poll at the record call; "padding" is
the head with 48 bytes of padding in `DetachRendererIdle`):

| A | B | code of B | game | cpu % [min..max] | total % |
|---|---|---|---|---|---|
| `d5a6a9a` | the poll removed | -48 | gh | 1.25 [-0.43..3.60] noise (6/8) | 0.73 noise (6/8) |
| `d5a6a9a` | the poll removed | -48 | burning | 1.25 [0.85..4.44] SLOWER (8/8) | 0.74 SLOWER (8/8) |
| `d5a6a9a` | padding | 0 | gh | 0.04 [-0.11..0.49] noise (5/8) | 0.17 SLOWER (7/8) |
| `d5a6a9a` | padding | 0 | burning | 0.13 [-2.83..0.26] noise (5/8) | -0.17 noise (5/8) |
| `274c4e3` | padding | 0 | gh | -1.06 [-1.47..3.47] faster (7/8) | -0.46 faster (7/8) |
| `274c4e3` | padding | 0 | burning | -1.03 [-2.42..-0.51] faster (8/8) | -0.79 faster (7/8) |

The self-checks of these runs (A against A on `gh` 1x, 4 rounds; the limit is 3 % on the spread of `cpu` and of
`total`):

| run | cpu % | cpu spread | total % | total spread |
|---|---|---|---|---|
| `69e2e25` (second try) | -0.11 noise (3/4) | 0.89 % | -0.07 noise (3/4) | 0.94 % |
| `2adc531` | 0.26 noise (3/4) | 0.70 % | 0.11 noise (2/4) | 0.88 % |
| `e315aa5` | -0.14 noise (2/4) | 0.60 % | -0.26 noise (3/4) | 0.68 % |
| `a30cda6` | 1.45 SLOWER (4/4) | 1.82 % | 1.06 noise (3/4) | 2.32 % |
| `274c4e3` (run 2) | 0.02 noise (2/4) | 0.88 % | -0.14 noise (2/4) | 1.22 % |
| the poll removed | -0.10 noise (3/4) | 2.54 % | 0.16 noise (3/4) | 1.55 % |
| padding against `d5a6a9a` (second try) | -0.23 faster (4/4) | 0.28 % | -0.07 noise (2/4) | 0.98 % |
| padding against `274c4e3` | 0.16 noise (2/4) | 0.56 % | -0.18 noise (2/4) | 1.19 % |

Two of them leaned although both sides were one build: that of the `a30cda6` run (`cpu` 1.45 % in 4 of 4 rounds; one
of its runs waited 8.1 s for a quiet machine, the only wait above 3 s in these runs) and that of the padded build
against `d5a6a9a` (`cpu` -0.23 % in 4 of 4). Both passed, because the self-check tests the spread only. The result
of the `a30cda6` run has 8 of 8 rounds on one side for both games in `cpu`, and the software run of `a30cda6`
(self-check 0.11 %, spread 0.83 %) and run 2 give the same size. The first self-check of two runs failed (spread
4.76 % for `69e2e25`, 4.88 % for the padded build against `d5a6a9a`); both were repeated ten minutes later and
passed.

The evidence in detail:

- The fence poll. The branch added one `vkGetFenceStatus` to every `retro_run` (the core asks whether a context's
  earlier work has completed before it records into the context again). A build that times that call measured a
  mean of 0.664 microseconds (`gh`) and 0.747 (`burning`) over 1317 calls in 1320 `retro_run`, the longest 4.7 and
  8.3: under a microsecond per frame, against a `cpu` difference of 50.5 (`gh` 1x) and 97.5 (`burning` 1x)
  microseconds per frame in run 2. The commit that added the poll shows no slowdown (`2adc531` above), and `274c4e3`
  without the poll is still slower (the first two rows of the scratch builds; `gh` has the same median as `burning`
  there, but in 6 of 8 rounds only).
- Where in the frame. The host logs the mean time from the start of `retro_run` to the game's first input request,
  which comes from inside the emulated frame, before the renderer records and submits. In run 2 (medians of the
  paired differences), 68 to 90 % of the `cpu` difference lies in that interval. The other 10 to 32 % (7 to 23
  microseconds per frame) lie after it, in the rest of the emulated frame and in the renderer's recording and
  submit, and are not divided between the two. The interval's share of the difference is close to its share of the
  frame's `cpu` time in most cases (the last two columns; up to 15 points apart, in `vf2` 4x), so the slowdown is
  spread over the frame roughly in proportion to time. What the split shows is that most of the slowdown lies
  before the renderer records and submits; it does not clear the renderer's part. On Vulkan the interval also
  contains renderer code: the poll for completed readbacks and their merges at the start of the run, both older
  than the branch (the fence poll the branch added runs at the record call, after the request). The merge time
  differs by at most 4.9 microseconds per `retro_run`.

  | case | cpu difference | of it before the request | share | the interval's share of A's cpu time |
  |---|---|---|---|---|
  | rally 1x | 56.0 | 42.5 | 76 % | 83 % |
  | rally 4x | 66.0 | 52.0 | 79 % | 72 % |
  | vf2 1x | 71.5 | 58.5 | 82 % | 87 % |
  | vf2 4x | 74.5 | 60.5 | 81 % | 66 % |
  | pdz 1x | 75.5 | 66.5 | 88 % | 88 % |
  | pdz 4x | 74.5 | 53.0 | 71 % | 80 % |
  | burning 1x | 97.5 | 87.0 | 89 % | 93 % |
  | burning 4x | 113.0 | 102.0 | 90 % | 84 % |
  | gh 1x | 50.5 | 43.5 | 86 % | 86 % |
  | gh 4x | 71.0 | 48.0 | 68 % | 79 % |
  | sfz3 1x | 57.0 | 46.5 | 82 % | 87 % |
  | sfz3 4x | 58.5 | 49.5 | 85 % | 79 % |

  The differences are in microseconds per frame. The time to the request is the host's mean over all `retro_run` of
  a run, the warmup included: 1320 with 120 of warmup, and for `rally` 2200 with 1000 of warmup. `cpu` is its mean
  over the 1200 recorded frames.
- The software renderer through the same DLL. `brimir_vkhost` without `--vulkan` (its log says `renderer software`,
  so none of the GPU renderer's code runs), `d5a6a9a` against `a30cda6`: `gh` `cpu` 1.05 % [0.39..2.45] `SLOWER`
  (8/8), `burning` 1.40 % [1.01..6.72] `SLOWER` (8/8); self-check 0.11 %, spread 0.83 %. That is the size measured on
  Vulkan (0.96 and 1.28 %). The gate's `sw-speed` did not see it because it times `brimir_bench.exe`: in the bench of
  `d5a6a9a`, `e315aa5`, `a30cda6` and `274c4e3` the emulator's code is at one and the same offset. One more scratch
  build was timed this way: `274c4e3` with `AttachBackHalves` and `DetachBackHalves` moved to the end of
  `gpu_vdp_renderer_core.cpp`, in which the emulator's code is still 48 bytes lower. Against `d5a6a9a` it is as
  slow: `gh` `cpu` 1.46 % [-0.51..2.73] `SLOWER` (7/8), `burning` 1.38 % [-0.99..6.66] `SLOWER` (7/8); self-check
  -0.36 %, spread 1.41 %.
- What moved in the binary. From the linker maps of `e315aa5` and `a30cda6` (rebuilt with `/MAP`; the `.text`
  sections of the rebuilds are byte-identical to those of the measured DLLs, 4078796 and 4079324 bytes). Two
  functions changed size, the call thunk of a lambda in `CoreWrapper::InstallVulkanRenderer` from 208 to 224 bytes
  and `VulkanOutput::Impl::DetachRendererIdle` from 5632 to 5568. By how far they moved, the map's functions and
  labels (those with the same name in both builds) fall into these groups, in the order of the image. The -48
  group lies behind both functions. The groups after it also lie behind functions that are in one build only, 8 in
  `e315aa5` and 7 in `a30cda6`. `VulkanVDPRenderer::AttachDevice` (2944 bytes) is gone and three backend hooks of
  that class are new (304, 112 and 80 bytes): -48 - 2944 + 304 + 112 + 80 = -2496.
  `GpuVdpRendererCore::AttachBackHalves` (3056 bytes) is new: -2496 + 3056 = +560.

  | moved by | functions and labels | bytes | `.text` offsets in `e315aa5` | what it holds |
  |---|---|---|---|---|
  | 0 | 324 | 122484 | 0x000000 to 0x01DDD0 | frontend; ends with the lambda's thunk |
  | +16 | 555 | 234352 | 0x01DEA0 to 0x055C10 | frontend; ends with `DetachRendererIdle` |
  | -48 | 3822 | 2857388 | 0x057210 to 0x316300 | the emulator |
  | -2496 | 680 | 342912 | 0x3174C0 to 0x36AB30 | asmjit and the GPU renderer |
  | +560 | 2647 | 466807 | 0x36B360 to 0x3E19E0 | the runtime, frontend and others |
  | +624 | 26 | 15184 | 0x36B930 to 0x36F330 | `gpu_vdp_renderer_core.cpp` |
  | +528 | 178 | 8736 | 0x3E1AA0 to 0x3E3C80 | runtime and GPU renderer |

  What the groups hold, by the number of functions and labels:

  - 0: `core_wrapper.cpp` 220 and other frontend files.
  - +16: `core_wrapper.cpp` 201, `libretro.cpp` 118, `libretro_vulkan.cpp` 39, the ST-V files.
  - -48: `brimir-core` 3489 (`sh2.cpp` 1025, `vdp_renderer_sw.cpp` 926, the disc loaders 328, `hash.cpp` 145,
    `m68k.cpp` 131, `scsp.cpp` 124, `vdp.cpp` 112, `cdblock.cpp` 102, `saturn.cpp` 93, `scu.cpp` 90), the JIT 274,
    `libretro_vulkan.cpp` 54.
  - -2496: asmjit 403; of the GPU renderer `brimir-gpu` 134, the VDP1 and VDP2 front ends 64 and 47,
    `brimir-gpu-common` 32.
  - +560: the C and C++ runtime 1347, frontend 598 (`core_wrapper.cpp` 345), `brimir-core` 287, the CHD and
    compression libraries, `brimir-gpu-common` 86.
  - +528: the runtime 76, `brimir-gpu-common` 28, `brimir-gpu` 27.

  These groups hold 8232 of the 8626 names common to both maps. Of the other 394, 374 are names that are not unique
  (343 of them compiler labels), which the comparison by name cannot place, and 20 have unique names: functions of
  the GPU renderer and exception funclets, which moved by -2992 (4), -2576 (7), +496 (5), +576 (2) and +592 (2),
  among them `RecordPendingFrame` and `EnterGpuVdp1`. No function or label of the -48 group changed
  size. The two measured DLLs compared byte for byte over that group's range, with the 48 bytes taken into account:
  27941 of 2879744 bytes differ, in 20182 runs of 1 to 3 bytes. Runs that short are what a move leaves in 4-byte
  displacements and addresses; the differing bytes were not disassembled, so a changed instruction among them is not
  excluded. The first 40 bytes of twelve large functions of the -48 group were then searched in every build's DLL:
  they are at the offset of `d5a6a9a` in `69e2e25`, `2adc531` and `e315aa5`, and 48 bytes lower in `a30cda6`,
  `274c4e3`, the build without the poll and the build with the two functions moved. Only these twelve functions
  were located: where the other groups are in `274c4e3` and in the padded builds was not looked up.
- The padded build. `274c4e3` with 48 one-byte `nop` instructions at the start of `DetachRendererIdle` (executed
  once per detach, never in a frame), with every change of the branch, the poll included, still in it. The
  emulator's code is then at the offset of `d5a6a9a` again (the twelve functions). By the order of the image the
  padding should move the rest of the code linked behind it as well, the GPU renderer, asmjit, the runtime and the
  part of the frontend that is linked there, and cannot move the +16 group, which is linked ahead of it; that is
  inferred, not looked up. Against `d5a6a9a` the padded build's `cpu` is `noise` (0.04 and 0.13 %), and it is 1.06
  and 1.03 % faster than `274c4e3` (the last four rows of the scratch builds): the `cpu` slowdown is gone for these
  two games at 1x. `gh` `total` stays 0.17 % `SLOWER` (7/8).
- Other amounts of padding give other speeds. Five builds of `274c4e3` that differ only in the number of `nop`
  instructions, each against `d5a6a9a` in the same rounds, software renderer through the DLL (8 rounds, 96 runs,
  none failed or started busy; self-check 0.02 %, spread 2.4 %):

  | padding | code | gh cpu % [min..max] | burning cpu % [min..max] |
  |---|---|---|---|
  | none (`274c4e3`) | -48 | 1.64 [-0.56..4.19] noise (6/8) | 0.92 [0.01..6.98] SLOWER (8/8) |
  | 48 bytes | 0 | 0.17 [-1.11..0.62] noise (4/8) | 0.18 [-0.79..1.09] noise (6/8) |
  | 64 bytes | +16 | 1.51 [-0.95..4.46] SLOWER (7/8) | 1.27 [0.18..1.83] SLOWER (8/8) |
  | 112 bytes | +48 | 0.72 [-0.76..2.90] noise (5/8) | 2.48 [1.36..3.73] SLOWER (8/8) |
  | 128 bytes | +64 | -0.11 [-1.30..0.22] noise (5/8) | 0.59 [-0.07..6.67] SLOWER (7/8) |

  In these runs the GPU renderer's code does not execute, so the dependence on the padding is not the GPU
  renderer's. Of the code behind the padding, a software frame executes the emulator's and parts of the other
  groups (the runtime's `memcpy` and `memset` are in the +560 group); the runs do not tell these apart.

Decision: the slowdown is accepted.

- What is accepted: about 1 % more CPU time per frame in `brimir_libretro.dll`, the binary that ships, on both
  renderers, as measured on this CPU with local builds of the release configuration (`baseline.ps1`; the DLL that CI
  builds for a release was not measured). It stays until a later change in the size of code linked ahead moves the
  code again, which can end at a faster or at a slower position.
- Not taken, padding. 48 bytes of `nop` instructions in `DetachRendererIdle` take the `cpu` slowdown away for the
  two games measured. It is not committed, because it would hold only until the next such change of size.
- Not taken, and not tested: placing the emulator's code so that it does not move with the size of the frontend's
  code (the link order, or a code section of its own ahead of the rest). It would be a change to the build of its
  own, and the gate would then no longer report a move of this kind.
- What a position can cost: of the five placements tested, the one 48 bytes above `master`'s was 2.48 % slower than
  `master` on `burning` (software renderer through the DLL, 8 of 8 rounds), above the gate's limit of 2 %.

Not known, or not measured:

- Which code is sensitive to its position, and why. The function or loop that loses the time was not found, nor the
  mechanism in the processor, nor whether it is in the emulator's group or in other code behind the padding. In the
  five placements the two that are a multiple of 64 bytes from `master`'s (0 and +64) are the fast ones, which fits
  a dependence on the position within 64-byte lines; five points do not prove it.
- How the part of the `cpu` difference after the first input request (10 to 32 % of it in run 2) divides between
  the rest of the emulated frame and the renderer's recording and submit.
- A residue with the emulator's code back at `master`'s offset. In the software runs of the padding table, the time
  before the first input request is still 0.31 % (`gh`) and 0.40 % (`burning`) slower with 48 bytes of padding, in 8
  of 8 rounds each (`cpu`: `noise`), and 0.22 % (5/8) and 0.56 % (8/8) with 128 bytes. On Vulkan the padded build's
  `gh` `total` is 0.17 % `SLOWER` (7/8) with `cpu` at `noise`. By their shifts, the groups other than the emulator's
  should not be back where they were in a padded build; they were not located. `69e2e25` showed `burning` `total`
  0.25 % `SLOWER` (8/8); `2adc531`, which contains its changes, has the same median as `noise` (0.25 %, 6/8), and
  `e315aa5` -0.31 % (`noise`).
- Scope. With the padded build only `gh` and `burning` at 1x were measured, and on the software renderer only these
  two games; the other four games and 4x have run 2 only. One CPU (Ryzen 7 5700G), one GPU and driver: on another
  processor the effect of the position may differ or vanish, and `vkGetFenceStatus` may cost more on another driver.
  Each DLL ran with the `brimir_vkhost.exe` of its own build.
- The noise of these runs. `gh` is `noise` at 6 of 8 rounds in two of the slow builds (the build without the poll,
  and `274c4e3` in the padding table), with medians like the others (1.25 and 1.64 %). Two self-checks leaned, and
  the level of the Vulkan runs differed from run 2's by five times the effect, for a reason that is not known (both
  above).

Limits of the gate that this run showed:

- `sw-speed` times `brimir_bench.exe`, not the DLL a frontend loads. In the bench the emulator's code did not move,
  and `sw-speed` reported no slowdown in run 2 (in run 1 the one cell described there, which run 2 did not repeat).
- `vk-speed` runs the DLL, on the Vulkan renderer only. No gate check times the software renderer in the DLL: its
  slowdown was found by the runs made after the gate.
- The gate cannot tell an effect of the code's position from a slower renderer. Here that was done by hand: the two
  DLLs timed on the software renderer through `brimir_vkhost`, the emulator's code located in each DLL, and the
  padded builds (scratch scripts and builds, not in git).
- A position alone cost more than the limit in one measurement: the 2.48 % above, on the software renderer through
  the DLL. That position was not run on Vulkan. If Vulkan follows the software renderer there, as it did at the -48
  position, `vk-speed` can end with `FAIL` for a branch whose logic costs nothing, and in the same way a move to a
  faster position can hide a slowdown of that size in the code. Both are inferences; neither has happened in a gate
  run.
- `NOT MEASURED` does not need a busy machine: in run 1 the self-check's spread was above its limit with no run
  started above 3.7 % load.

#### Tests

On `274c4e3`, 2026-12-13, after run 2:

- `ctest --test-dir build --output-on-failure` with `BRIMIR_REQUIRE_VULKAN=1`, on the dev build (up to date before
  the run: `ninja: no work to do`), 10:41 to 11:04, exit 0: `100% tests passed out of 7` (as the redirected log has
  the line), `Total Test time (real) = 1398.31 sec`.
- The build without Vulkan (`build-novk`, `BRIMIR_VULKAN=OFF`, targets `brimir_tests` and `brimir_libretro`)
  succeeds, and its `brimir_tests.exe "[gpu-common]"` ends with `All tests passed (2172 assertions in 56 test cases)`.
- `Invoke-Pester tools/perf/tests` (Pester 3.4.0): `Passed: 128 Failed: 0 Skipped: 0 Pending: 0 Inconclusive: 0`.

The result of CI on the pushed branch is not part of this entry.

### 2026-12-13/14, `feature/opengl-renderer` stage 2a (`7b64ec2`) against `master` (`549cfd8`)

Stage 2a of the branch builds the foundation of an OpenGL 4.3 renderer beside the software and Vulkan renderers (the
library `brimir-gl`) and cleans up the shared layer of the GPU renderers (`src/gpu/common`). `549cfd8` is `master` at
the branch point.

What the gate covers here: `brimir_libretro` does not link `brimir-gl` yet (only `brimir_tests` does), so no OpenGL
code is in either side's DLL, bench or host. The gate measures the shared-layer clean-up (Tasks 1 and 2 of the
stage's plan) and the move of the frame-output parameters (Task 6), as they reach the software and Vulkan renderers.
The OpenGL renderer itself has no gate check yet.

Result: `GATE: PASS` at the default parameters, in the first and only run. The output is identical on both renderers.
Below the limit, a consistent slowdown: on Vulkan, 11 of 12 cases are `SLOWER` in `total` or `cpu` (the largest
median 1.84 %, `rally` 4x `cpu`), and on the software renderer 4 of 6 `brimir_bench` cells in the p50 (the largest
0.89 %, `sfz3` `thr`). It is consistent with an effect of where the linker placed unchanged code, not with the cost
of the changed code: the software renderer executes none of the changed code, and on Vulkan the main added per-frame
work (at most one more fence poll per outstanding context, 0.66 to 0.75 microseconds each) would take about 30 more
polls per frame to reach even the smallest `cpu` slowdown, 21 microseconds (up to 114). No padded build was measured
this time, so that is not proven, and part of the Vulkan figure could still be real. Decision: accepted for stage 2a
without an investigation. Its cost: a real part, if there is one, is not found now; and with `rally` at 1.84 % `cpu`,
close to the 2 % line, a later gate run of this branch can fail on placement alone, and the investigation is then
owed ("What the slowdown is", below the tables).

The run compared these two builds (its `gate.md` and `provenance.json`; SHA-256 in full):

- base, commit `549cfd8260f93e4aeee98ba854d1e301c72f94d3`, `git status --porcelain` at build: clean (built by the
  gate in a new worktree, 2 min):
  `brimir_bench.exe` `D8752B7250F7E152A38AB565FE951F2C1330F665A2DF43631FBFEEC957E1B4CF`,
  `brimir_libretro.dll` `66EEC77158C238858203131BDBEA3E04A1D8B5812970C056885C99B14D6F6AF6`,
  `brimir_vkhost.exe` `EFF60C4EE81B2AC93C0132049C2F3F19662653AFABB0FDD03BDB638055C813EF`
- tree, commit `7b64ec23f7ef1f90a5c4adc3fce466038c12bb46`, `git status --porcelain` at build: DIRTY:
  `?? ocr_result.json` (an untracked file in the repository root, which no build file names; no change to a tracked
  file):
  `brimir_bench.exe` `0DC4FC157072D4FBEB11BCFC2184FD370865749D27FE4E139F754BE7AE50C384`,
  `brimir_libretro.dll` `A587DBC3AE3EEE629E9952FAA584C6AA00592B259FF0774841532A7665D94374`,
  `brimir_vkhost.exe` `3188B097C0D66BFC65F12A8A8F619728FC7D7D10EF04532B4D85E4618AD2336D`

All three binaries differ between the two sides.

Machine, from the run's `provenance.json`: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver
32.0.32029.2010), Balanced power plan; every timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority.
The run was made at night with nothing else started on the machine. No timed run started above the 5 % load limit:
the highest load sampled before a run was 4.7 %, and the longest wait for a quiet machine 9 s (one `sw-speed` run;
2 s at most in `vk-speed`).

#### Run 1: `GATE: PASS`

`tools\perf\regression_gate.ps1 -Base master -Out <dir>`, 2026-12-13 23:46 to 2026-12-14 01:25 local time (100 min),
exit 0. The builds took 4 min, `sw-output` 1.9 min, `vk-output` 21 min, `sw-speed` 17 min and `vk-speed` 56 min. From
its `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- vk-speed: pass (12 cases, none SLOWER by 2 % or more in total or cpu)

`GATE: PASS`. Its `gate.md` names no parameter that is not at its default and has no "same commit" line.

Output: `sw-output` is `prove.ps1 -States` on the 9 windows x 2 modes, `vk-output` is `gpu_hash_runs.ps1 -Games` on
each build, the 51 cases of the audit above. On these cases the branch changed no output.

Software renderer (`sw-speed`, 00:13 to 00:29): `measure.ps1 -SelfCheck -SelfCheckWindows gh` on the windows `gh`,
`vf2` and `sfz3`, threaded and unthreaded, 6 rounds, 1200 frames: 6 cells, 72 runs, none rejected or re-run.
Self-check (the base against itself on `gh`, 4 rounds, limit 3 %): `gh` `thr` 0.03 % [-0.18..0.70] (spread 0.88 %),
`gh` `unthr` 0.03 % [-0.10..2.30] (spread 2.40 %), both `noise`. The A and B columns are the median p50 ms/frame of
`brimir_bench`.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % | other change % |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.196 | 5.116 | -1.01 [-2.43..3.54] | noise (3/6) | -1.08 noise (4/6) | -2.55 noise (4/6) |
| gh | unthr | 6.806 | 6.854 | 0.70 [0.35..1.10] | SLOWER (6/6) | 0.54 SLOWER (6/6) | 0.82 SLOWER (6/6) |
| vf2 | thr | 6.781 | 6.782 | -0.14 [-1.89..2.91] | noise (4/6) | -0.17 noise (3/6) | -0.26 noise (3/6) |
| vf2 | unthr | 16.049 | 16.074 | 0.27 [-0.64..0.45] | SLOWER (5/6) | 0.57 SLOWER (6/6) | 0.08 noise (3/6) |
| sfz3 | thr | 4.826 | 4.864 | 0.89 [0.39..2.17] | SLOWER (6/6) | 0.77 SLOWER (6/6) | 1.10 SLOWER (6/6) |
| sfz3 | unthr | 7.472 | 7.531 | 0.73 [0.44..6.99] | SLOWER (6/6) | 1.16 SLOWER (6/6) | 0.44 SLOWER (6/6) |

Four cells are `SLOWER` in the p50, by 0.27 to 0.89 %; the other two are `noise`.

Vulkan renderer (`vk-speed`, 00:29 to 01:25): `gpu_measure.ps1 -SelfCheck` on the six games `rally`, `vf2`, `pdz`,
`burning`, `gh` and `sfz3` at 1x and 4x, 6 rounds, 1200 frames: 12 cases, 144 runs used, 6 valid pairs in every
case. Self-check (the base against itself on `gh`, 4 rounds, limit 3 %): `gh` 1x `total` 0.06 % [-0.63..0.15]
(spread 0.78 %), `cpu` -0.13 % [-0.39..0.08] (0.47 %); `gh` 4x `total` 0.09 % [-0.01..0.20] (0.21 %), `cpu` 0.21 %
[-0.07..0.34] (0.41 %); all `noise`. The A and B columns are the median `total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 7.734 | 7.843 | 1.28 [0.41..11.16] | SLOWER (6/6) | 1.81 [1.52..2.25] | SLOWER (6/6) |
| rally 4x | 13.387 | 13.494 | 1.00 [0.31..1.14] | SLOWER (6/6) | 1.84 [0.96..2.15] | SLOWER (6/6) |
| vf2 1x | 9.674 | 9.692 | 0.41 [-0.24..4.67] | SLOWER (5/6) | 0.10 [-0.25..0.44] | noise (4/6) |
| vf2 4x | 24.547 | 24.481 | 0.11 [-0.56..1.90] | noise (4/6) | 0.68 [-0.87..5.49] | SLOWER (5/6) |
| pdz 1x | 8.417 | 8.503 | 0.65 [-0.13..3.36] | SLOWER (5/6) | 0.78 [-0.05..4.52] | SLOWER (5/6) |
| pdz 4x | 11.836 | 11.877 | 0.28 [0.07..0.84] | SLOWER (6/6) | 0.43 [-0.11..1.13] | SLOWER (5/6) |
| burning 1x | 9.828 | 9.862 | 0.29 [-0.12..0.93] | SLOWER (5/6) | 0.11 [-0.44..0.67] | noise (4/6) |
| burning 4x | 14.908 | 14.908 | -0.01 [-1.01..0.29] | noise (3/6) | -0.05 [-1.78..0.37] | noise (4/6) |
| gh 1x | 7.451 | 7.485 | 0.13 [0.01..0.71] | SLOWER (6/6) | 0.57 [0.20..1.11] | SLOWER (6/6) |
| gh 4x | 10.721 | 10.732 | 0.10 [-0.11..0.80] | noise (3/6) | 0.37 [0.07..1.48] | SLOWER (6/6) |
| sfz3 1x | 7.565 | 7.651 | 1.03 [0.57..1.90] | SLOWER (6/6) | 1.26 [1.00..2.03] | SLOWER (6/6) |
| sfz3 4x | 11.537 | 11.582 | 0.41 [0.09..0.87] | SLOWER (6/6) | 0.45 [0.03..1.35] | SLOWER (6/6) |

No case fails: the largest median is 1.84 % (`rally` 4x, `cpu`) against the limit of 2 %. `total` is `SLOWER` in 9
cases (0.13 to 1.28 %), `cpu` in 9 (0.37 to 1.84 %); only `burning` 4x is `noise` in both. Single rounds go above
2 % in `cpu` in `rally` 1x and 4x, `vf2` 4x, `pdz` 1x and `sfz3` 1x.

Six runs were rejected and re-run for being more than 8 % from their cell's median, none started above 2.1 % load:
`rally` 1x A round 4, B round 3, B round 5 and its first two re-runs, and `vf2` 1x B round 3. Each was slower in
`total` only (`cpu` at its cell's level). The third re-run of `rally` 1x B round 5 was used (`total` 8.586 ms,
`cpu` 5.460, against a median of 7.867 for B at that point), which gives the round's `total` of 11.16 %, the
largest of the cell's six rounds; the round's `cpu` is 1.56 %, inside the cell's [1.52..2.25]. `gpu_measure.ps1`
used that run after three re-runs; nothing was changed by hand.

#### What the slowdown is

What was found: on this CPU, with these two builds, a consistent slowdown below the gate's limit on both renderers.
On Vulkan (`brimir_libretro.dll` through `brimir_vkhost`), `cpu` 0.37 to 1.84 % `SLOWER` in 9 of 12 cases and `total`
0.13 to 1.28 % in 9 (the table above; largest in `rally`, then `sfz3` 1x). On the software renderer
(`brimir_bench.exe`), the p50 0.27 to 0.89 % `SLOWER` in 4 of 6 cells, in the SH-2 stage of the same four and in the
"other" stage of three. Unlike the run of 2026-12-13, the bench shows it as well, not only the DLL.

The evidence, checked after the run (no new measurement):

- Nothing the software renderer executes changed. `git diff --stat 549cfd8 7b64ec2 -- src/core src/bridge
  src/libretro src/jit tools/brimir_bench.cpp` is empty. The changed source that the measured binaries build is in
  `src/gpu/common`, the Vulkan presenter (`src/gpu/frame_presenter.cpp`) and the Vulkan back half (`src/gpu/vdp`);
  `src/gpu/gl` and its generated shaders are in no measured binary. `brimir_bench.exe` links the Vulkan renderer
  (`brimir_bridge` links `brimir-gpu` in a `BRIMIR_VULKAN` build), so its binary changed, but `sw-speed` runs it on
  the software renderer, which calls none of that code (`tools/brimir_bench.cpp` names nothing of the GPU renderer).
  Its 0.27 to 0.89 %, the SH-2 stage included, can therefore only come from where the linker placed unchanged code,
  or from the machine.
- On Vulkan, little changed in what runs per frame. The start-of-run poll (`PollVdp1Readbacks`, Task 1) now asks
  every outstanding context's fence once (`vkGetFenceStatus`), where it asked before only for the contexts whose
  readbacks it merged; a fence it sees signaled is forgotten, so the record call that reuses the context does not ask
  again. That is at most one more `vkGetFenceStatus` per outstanding context per run. The investigation of 2026-12-13
  measured that call at a mean of 0.66 to 0.75 microseconds. Besides it: the frame-output parameters come from a
  function in another file (`MakeFrameOutputParams`, the same arithmetic as before, Task 6), and a reuse wait (a
  context whose fence had not signaled when it is reused) adds a counter and a clock read. The number of outstanding
  contexts was not counted in this run; at 0.66 to 0.75 microseconds a call, the poll would need about 30 more calls
  per run to reach the smallest `cpu` slowdown below (21 microseconds), and 150 to 170 to reach `rally` 4x (114).
- The `cpu` slowdown per frame of the 9 `SLOWER` cases, the `cpu` change times A's median `cpu` (the median paired
  difference agrees within 1 microsecond): `rally` 1x 97, `rally` 4x 114, `vf2` 4x 63, `pdz` 1x 47, `pdz` 4x 29,
  `gh` 1x 29, `gh` 4x 21, `sfz3` 1x 65, `sfz3` 4x 26 microseconds.
- Placement alone moves these timings: the entry of 2026-12-13 above measured about 1 % in `brimir_libretro.dll`
  with the emulator's code 48 bytes lower, and 2.48 % in one other placement.

What that supports: the slowdown is consistent with code placement, and not with what the changed code costs. On the
software renderer the changed code does not run at all; on Vulkan the added poll would reach the slowdown only with
some 30 or more extra calls per frame.
It is not proven: no padded build was measured this time, the positions of the code in the two binaries were not
compared, and part of the Vulkan figure could still be real (a cost in the changed code that the count of calls does
not show). It was measured in one gate run, on one CPU.

Decision: accepted for stage 2a without an investigation. The cost of that:

- If part of the slowdown is real, it is not found now.
- `rally` is at 1.84 % `cpu` (single rounds up to 2.25 %), close to the 2 % line. A later gate run of this branch may
  fail on placement alone; the investigation is then owed.

#### Tests

On `7b64ec2`, 2026-12-13, before the gate:

- `ctest --test-dir build --output-on-failure` with `BRIMIR_REQUIRE_VULKAN=1` and `BRIMIR_REQUIRE_GL=1`, on the dev
  build (up to date before the run: `ninja: no work to do`), 23:22 to 23:45, exit 0: `100% tests passed out of 7`,
  `Total Test time (real) = 1369.97 sec`.
- The build without Vulkan (`build-novk`, `BRIMIR_VULKAN=OFF`, target `brimir_tests`, up to date): its
  `brimir_tests.exe "[gpu-common],[gl-loader]"` ends with `All tests passed (3445 assertions in 75 test cases)`.

GL program compile times (all 31 programs of the renderer):

- AMD Radeon RX 9060 XT, the development machine (Task 6 of the plan): 5.18 s cold, 0.31 s with the driver's shader
  cache.
- llvmpipe in CI run 49190340460 (on `7b64ec2`): 1083.8 ms in the first step, 1009.0 ms in the plain 4.3 run with
  Mesa's shader cache off.

CI run 49190340460 on `7b64ec2` was green on all 10 jobs. The result of CI on the commit of this entry is not part of
it.

### 2026-12-15, `feature/opengl-renderer` stage 2c (`9eb930d`) against `master` (`549cfd8`)

Stage 2c, the end of stage 2 of the branch, puts the core on OpenGL: `brimir_renderer = opengl` (VDP2 on the GPU,
VDP1 in software, 1x) through the libretro OpenGL context, beside the software and Vulkan renderers. `549cfd8` is
`master` at the branch point, as in the stage 2a entry; `9eb930d` is the head after stage 2c's final review.

What the gate covers here: `brimir_libretro.dll` and `brimir_bench.exe` now contain the OpenGL renderer
(`brimir_bridge` links `brimir-gl`), but no gate check runs it: the gate times the software and Vulkan renderers,
as before. The OpenGL renderer's speed is in "Stage 2 OpenGL speed" below, its output in the `brimir_vkhost_opengl`
test (Tests, below).

Result: `GATE: PASS` at the default parameters, in the third of three runs; the first two ended with `GATE: FAIL`
because their Vulkan timing was not measured (a background Windows service, below). The output is identical on both
renderers in all three runs. Below the limit, a consistent slowdown on both renderers: on Vulkan `cpu` is `SLOWER` in
10 of 12 cases (0.48 to 1.39 %), and on the software renderer the p50 of `brimir_bench` in all 6 cells (0.28 to
1.95 %, `sfz3` `thr` the largest). Its SH-2 stage is above 2 % in three cells (2.15 to 2.45 %), and in two of them
(`vf2` `unthr`, `sfz3` `thr`) in all three runs; the gate's rule is on the p50, so that is not a failure, and it is
left to the maintainer whether it needs a placement check. As in stage 2a, the slowdown is consistent with where the
linker placed unchanged code, not with the cost of the changed code: the software renderer executes none of the
changed code, and the Vulkan frame gained a few pointer and flag tests (nanoseconds) against `cpu` differences of 24
to 102 microseconds. No padded build was measured, so that is not proven ("What the slowdown is", below).

All three runs compared the same two builds (the runs' `gate.md` and `provenance.json`; SHA-256 in full). The tree
was built by the first run; the second and third reused both builds.

- base, commit `549cfd8260f93e4aeee98ba854d1e301c72f94d3`, `git status --porcelain` at build: clean (the base build
  of the stage 2a entry, reused):
  `brimir_bench.exe` `D8752B7250F7E152A38AB565FE951F2C1330F665A2DF43631FBFEEC957E1B4CF`,
  `brimir_libretro.dll` `66EEC77158C238858203131BDBEA3E04A1D8B5812970C056885C99B14D6F6AF6`,
  `brimir_vkhost.exe` `EFF60C4EE81B2AC93C0132049C2F3F19662653AFABB0FDD03BDB638055C813EF`
- tree, commit `9eb930d36de073231aea9e20e7269b0b375344eb`, `git status --porcelain` at build: DIRTY:
  `?? ocr_result.json` (an untracked file in the repository root, which no build file names; no change to a tracked
  file):
  `brimir_bench.exe` `0CDFE7DB442130B1CF286E70D325096508E701BFFDC38A51F1DD4064B20D0B72`,
  `brimir_libretro.dll` `04CA3519EBFF59D7A2788232DB7D6B2720E4EBD0A1CFA8389CD85477C7D2C569`,
  `brimir_vkhost.exe` `1643DE1DFE3F55D0DA9825A82B77D8C9F6DF03D137063D40DC365F6C43728062`

All three binaries differ between the two sides. Sizes, base against tree: `brimir_bench.exe` 4472320 and 4475392
bytes, `brimir_libretro.dll` 6041600 and 6726144, `brimir_vkhost.exe` 745472 and 815616.

Machine, from the runs' `provenance.json`: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver
32.0.32029.2010), Balanced power plan; every timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority.

#### Runs 1 and 2: `GATE: FAIL`, the Vulkan timing not measured

`tools\perf\regression_gate.ps1 -Base master -Out <dir>`, run 1 01:53 to 02:53 local time (61 min) and run 2 05:28
to 06:24 (56 min), exit 1 each. From their `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- vk-speed: NOT MEASURED (the self-check failed; gpu_measure.ps1 exit 3: SELF-CHECK FAILED: A vs A paired spread
  6.82 % (run 1), 5.64 % (run 2) > 3 % (total or cpu): the machine is too noisy to measure (logs\vk-speed.log))

The self-check of `vk-speed` (the base against itself on `gh` at 1x and 4x, 4 rounds, limit 3 %), spreads of the
paired ratios: run 1 `gh` 1x `total` 3.11 %, `cpu` 3.74 %, `gh` 4x `total` 6.82 %, `cpu` 3.83 %; run 2 `gh` 1x
`total` 5.64 %, `cpu` 4.79 %, `gh` 4x `total` 3.10 %, `cpu` 3.36 % (in run 2 `gh` 4x `cpu` -2.03 % with all four
rounds on one side, one binary against itself). Between the two runs `gpu_measure.ps1 -SelfCheck` alone on the same
builds (02:54 to 03:01) stopped at its self-check as well (spreads 4.21 and 6.28 % in `total`).

No timed run started above the 5 % load limit, but the waits for a quiet machine were long: up to 56.5 s in run 1
and 53.5 s in run 2 (14 runs of run 2 waited more than 10 s), against 3 s and 9 s in the earlier entries. Spotify,
Edge and WhatsApp were open during run 1 and closed for run 2, which did not shorten the waits. The cause, found by
the maintainer after run 2: Windows' Inventory and Compatibility Appraisal service (`InventorySvc`) kept starting
`CompatTelRunner.exe`, which used about one full core for minutes at a time and was started again after it ended,
since the reboot after a power loss the day before. The service was stopped (and `CompatTelRunner` ended) before
run 3; it is to be started again afterwards (`Start-Service InventorySvc`). No limit was changed; the gate was run
again.

The software timing of runs 1 and 2 leaned the same way as run 3's (the table below has all three).

#### Run 3: `GATE: PASS`

The same command, 11:21 to 12:54 (93 min), exit 0, with `InventorySvc` stopped and no `CompatTelRunner` running at
the start. The builds were reused (0 min), `sw-output` took 1.7 min, `vk-output` 20 min, `sw-speed` 16.5 min and
`vk-speed` 54.5 min. Open during the run: Windows Terminal (the session that ran the script), the Windows Settings
window and the Radeon Software tray. No timed run started above the 5 % load limit: the highest load sampled before
a run was 4.6 %, and the longest wait for a quiet machine 3 s (`sw-speed`; 2 s in `vk-speed`). From its `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- vk-speed: pass (12 cases, none SLOWER by 2 % or more in total or cpu)

`GATE: PASS`. Its `gate.md` names no parameter that is not at its default and has no "same commit" line.

Output: `sw-output` is `prove.ps1 -States` on the 9 windows x 2 modes, `vk-output` is `gpu_hash_runs.ps1 -Games` on
each build, the 51 cases of the audit above. On these cases the branch changed no output (in all three runs).

Software renderer (`sw-speed`, 11:43 to 11:59): `measure.ps1 -SelfCheck -SelfCheckWindows gh` on the windows `gh`,
`vf2` and `sfz3`, threaded and unthreaded, 6 rounds, 1200 frames: 6 cells, 72 runs, none rejected or re-run.
Self-check (the base against itself on `gh`, 4 rounds, limit 3 %): `gh` `thr` 0.08 % [-1.01..0.37] (spread 1.38 %),
`gh` `unthr` 0.17 % [-0.42..0.22] (spread 0.64 %), both `noise`. The A and B columns are the median p50 ms/frame of
`brimir_bench`.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.113 | 5.175 | 1.46 [1.00..1.75] | SLOWER (6/6) | 1.86 [1.43..2.03] SLOWER (6/6) | 0.75 [-0.80..1.59] SLOWER (5/6) |
| gh | unthr | 6.834 | 6.888 | 0.73 [0.63..2.39] | SLOWER (6/6) | 1.78 [1.67..5.97] SLOWER (6/6) | -0.16 [-0.92..0.23] faster (5/6) |
| vf2 | thr | 6.815 | 6.907 | 1.49 [1.06..1.81] | SLOWER (6/6) | 2.45 [1.94..2.93] SLOWER (6/6) | 1.35 [0.53..2.20] SLOWER (6/6) |
| vf2 | unthr | 16.142 | 16.218 | 0.53 [0.21..0.80] | SLOWER (6/6) | 2.17 [2.03..3.30] SLOWER (6/6) | 0.12 [-0.21..0.31] SLOWER (5/6) |
| sfz3 | thr | 4.873 | 4.967 | 1.95 [1.21..6.63] | SLOWER (6/6) | 2.15 [1.45..9.56] SLOWER (6/6) | 0.64 [0.25..3.60] SLOWER (6/6) |
| sfz3 | unthr | 7.515 | 7.531 | 0.28 [-0.19..0.70] | SLOWER (5/6) | 1.34 [0.76..2.75] SLOWER (6/6) | -0.51 [-0.90..-0.26] faster (6/6) |

All six cells are `SLOWER` in the p50, by 0.28 to 1.95 %; `sfz3` `thr` is 0.05 points below the limit (its largest
round 6.63 %, one run, below the 8 % from the cell's median at which a run is re-run). The SH-2 stage is `SLOWER` in
all six, by 1.34 to 2.45 %, and above 2 % in `vf2` `thr`, `vf2` `unthr` and `sfz3` `thr`.

The same cells in the three runs (p50 and SH-2 change %, verdicts; runs 1 and 2 on the noisy machine):

| window | mode | p50 run 1 | p50 run 2 | p50 run 3 | SH-2 run 1 | SH-2 run 2 | SH-2 run 3 |
|---|---|---|---|---|---|---|---|
| gh | thr | 1.62 SLOWER | 1.62 SLOWER | 1.46 SLOWER | 1.51 SLOWER | 1.95 SLOWER | 1.86 SLOWER |
| gh | unthr | 0.89 SLOWER | 0.51 SLOWER | 0.73 SLOWER | 1.50 SLOWER | 1.24 SLOWER | 1.78 SLOWER |
| vf2 | thr | 1.54 SLOWER | 1.16 SLOWER | 1.49 SLOWER | 3.85 SLOWER | 2.30 noise | 2.45 SLOWER |
| vf2 | unthr | 1.34 SLOWER | 1.18 SLOWER | 0.53 SLOWER | 3.66 SLOWER | 3.18 SLOWER | 2.17 SLOWER |
| sfz3 | thr | 1.43 SLOWER | 1.51 SLOWER | 1.95 SLOWER | 2.08 SLOWER | 2.15 SLOWER | 2.15 SLOWER |
| sfz3 | unthr | -0.01 noise | -0.32 noise | 0.28 SLOWER | 0.86 SLOWER | 0.71 SLOWER | 1.34 SLOWER |

The SH-2 stage stays above 2 % and `SLOWER` in all three runs in `vf2` `unthr` (3.66, 3.18, 2.17 %; every round of
runs 2 and 3 at least 2.03 %) and `sfz3` `thr` (2.08, 2.15, 2.15 %), and in `vf2` `thr` in runs 1 and 3. The p50 is
below 2 % in every cell of every run.

Vulkan renderer (`vk-speed`, 11:59 to 12:54): `gpu_measure.ps1 -SelfCheck` on the six games `rally`, `vf2`, `pdz`,
`burning`, `gh` and `sfz3` at 1x and 4x, 6 rounds, 1200 frames: 12 cases, 144 runs used, 6 valid pairs in every
case. One self-check run was rejected and re-run (`gh` 1x B, round 1: `total` 9.969 ms, `cpu` 7.656, more than 8 %
from its cell's median; load 1.6 % at its start). Self-check (the base against itself on `gh`, 4 rounds, limit 3 %):
`gh` 1x `total` -0.32 % [-1.63..-0.01] (spread 1.62 %, `faster` 4/4), `cpu` 0.01 % [-0.31..0.25] (0.56 %, `noise`);
`gh` 4x `total` 0.12 % [-0.20..0.30] (0.50 %, `noise`), `cpu` -0.03 % [-0.05..-0.02] (0.04 %, `faster` 4/4). The
self-check tests the spread only; two of its four lean although both sides are one build, by 0.32 and 0.03 %. The A
and B columns are the median `total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 7.680 | 7.674 | 0.83 [-0.91..1.26] | SLOWER (5/6) | 1.28 [0.74..1.96] | SLOWER (6/6) |
| rally 4x | 13.168 | 13.214 | 0.44 [-0.80..0.59] | SLOWER (5/6) | 0.70 [-1.62..1.38] | SLOWER (5/6) |
| vf2 1x | 9.650 | 9.598 | -0.53 [-3.72..2.10] | noise (4/6) | 0.04 [-0.55..0.72] | noise (3/6) |
| vf2 4x | 24.173 | 24.175 | 0.12 [-0.20..4.79] | noise (4/6) | 0.21 [-0.54..7.59] | noise (4/6) |
| pdz 1x | 8.292 | 8.346 | 0.84 [-3.29..1.03] | SLOWER (5/6) | 1.39 [1.23..1.68] | SLOWER (6/6) |
| pdz 4x | 11.667 | 11.748 | 0.75 [-0.96..0.98] | SLOWER (5/6) | 1.20 [-1.51..1.96] | SLOWER (5/6) |
| burning 1x | 9.819 | 9.890 | 0.88 [-0.60..2.56] | SLOWER (5/6) | 1.36 [0.99..2.87] | SLOWER (6/6) |
| burning 4x | 14.657 | 14.723 | 0.54 [0.36..0.97] | SLOWER (6/6) | 0.97 [0.06..1.28] | SLOWER (6/6) |
| gh 1x | 7.338 | 7.339 | 0.25 [-0.45..3.67] | SLOWER (5/6) | 0.48 [-0.85..1.14] | SLOWER (5/6) |
| gh 4x | 10.582 | 10.628 | 0.43 [0.18..1.29] | SLOWER (6/6) | 0.68 [0.50..2.04] | SLOWER (6/6) |
| sfz3 1x | 7.459 | 7.478 | 0.61 [-2.34..2.54] | noise (4/6) | 1.19 [-0.08..1.96] | SLOWER (5/6) |
| sfz3 4x | 11.356 | 11.416 | 0.64 [-1.19..0.91] | SLOWER (5/6) | 0.82 [-2.29..1.82] | SLOWER (5/6) |

No case fails: the largest median is 1.39 % (`pdz` 1x, `cpu`) against the limit of 2 %. `cpu` is `SLOWER` in 10
cases (0.48 to 1.39 %), `total` in 9 (0.25 to 0.88 %); only `vf2` is `noise` in both, at 1x and 4x. Single rounds go
above 2 % in `cpu` in `burning` 1x (2.87 %), `gh` 4x (2.04 %) and `vf2` 4x (7.59 %).

#### What the slowdown is

What was found: on this CPU, with these two builds, a consistent slowdown below the gate's limit on both renderers.
On Vulkan (`brimir_libretro.dll` through `brimir_vkhost`), `cpu` 0.48 to 1.39 % `SLOWER` in 10 of 12 cases; on the
software renderer (`brimir_bench.exe`), the p50 0.28 to 1.95 % `SLOWER` in 6 of 6 cells and the SH-2 stage 1.34 to
2.45 % in 6 of 6. The p50 cells lean the same way in all three runs.

The evidence, checked after the run (no new measurement), by the method of the stage 2a entry:

- Nothing the software renderer executes changed. `git diff --stat 549cfd8 9eb930d -- src/core src/jit
  tools/brimir_bench.cpp` is empty. In `src/bridge` the changes are in `CoreWrapper`'s install, uninstall and
  shutdown of a GPU renderer, the threading hand-over to it, `SaveState`'s check of a GPU renderer's sync result,
  `GetActiveRenderer`, and three pointer members (`m_gpuRenderer`, `m_glRenderer`, `m_gpuRendererApi`); `sw-speed`
  runs the bench on the software renderer, which installs no GPU renderer, so none of that code runs in a timed
  frame. `brimir_bench.exe` differs because `brimir_bridge` links `brimir-gpu-common` and `brimir-gl` now (3072
  bytes larger). Its 0.28 to 1.95 % in the p50 and 1.34 to 2.45 % in the SH-2 stage can therefore only come from
  where the linker placed unchanged code, or from the machine.
- On Vulkan, little changed in what runs per frame. Since stage 2a's tree (`7b64ec2`) no file of the Vulkan renderer
  changed (`git diff --stat 7b64ec2 9eb930d -- src/gpu/vdp src/gpu/common/gpu_vdp_renderer_core.cpp
  src/gpu/frame_presenter.cpp` is empty); stage 2a's per-frame changes (at most one more `vkGetFenceStatus` per
  outstanding context) are in both stage 2a's run and this one. What stage 2c added to a Vulkan `retro_run` in
  `libretro.cpp`: the OpenGL half of `sync_vdp_renderer` (two flag tests and a read of `GetGlRenderer`, a plain
  pointer read), one more null test in `sync_gpu_output`, `prepare_gpu_frame` and `GpuWorkScope`, and one flag test
  before the frame is presented. That is some tens of instructions per frame, nanoseconds, against the `cpu`
  slowdowns below.
- The `cpu` slowdown per frame of the 10 `SLOWER` cases, the median paired difference in microseconds: `rally` 1x
  69.5, `rally` 4x 43.5, `pdz` 1x 84.5, `pdz` 4x 80.5, `burning` 1x 101.5, `burning` 4x 81.5, `gh` 1x 24.5, `gh` 4x
  38.0, `sfz3` 1x 62.0, `sfz3` 4x 47.5 (`vf2` 1x 3.0 and 4x 19.5, `noise`).
- The code moved: `brimir_libretro.dll` is 684544 bytes larger (the OpenGL renderer and the libretro OpenGL output),
  and the bench 3072 bytes. Placement alone moves these timings: the entry of 2026-12-13 above measured about 1 % in
  `brimir_libretro.dll` with the emulator's code 48 bytes lower, and 2.48 % in one other placement.

What that supports: the slowdown is consistent with code placement, and not with what the changed code costs. On the
software renderer the changed code does not run in a timed frame; on Vulkan the added tests are too few by about
three orders of magnitude. It is not proven: no padded build was measured, the positions of the code in the two
binaries were not compared, and the SH-2 stage of the bench above 2 % in three cells (two of them in all three runs)
was not looked into. It was measured in one passing gate run (and two runs on a noisy machine), on one CPU.

Decision: the p50 and `cpu` slowdowns are below the limit and listed here (plan 2a ruling R9: a consistent slowdown
below 2 % is listed and explained, not investigated). The SH-2 stage above 2 % is not a gate failure (the rule is on
the p50) and is left to the maintainer's ruling: whether it needs a placement check. The cost of not investigating:

- If part of the slowdown is real, it is not found now.
- `sfz3` `thr` is at 1.95 % in the p50 (one round 6.63 %), close to the 2 % line. A later gate run of this branch
  may fail on placement alone; the investigation is then owed.

The software slowdown was kept open as a must-do before the release merge (ruling R14). **Resolved, 2026-12-17:**

- The 2026-12-16 investigation found the cause: the placement of the core's code in `.text`.
- The core code section on `master` fixes that placement.
- In the gate run of the branch after the merge with `master`, both software checks are `noise` or `faster`. This
  is the entry "2026-12-17, `feature/opengl-renderer` after the core code section (`7c47fea`) against `master`
  (`57c14d6`)" below.

#### Tests

On `9eb930d`, 2026-12-15, before the gate:

- `ctest --test-dir build --output-on-failure` with `BRIMIR_REQUIRE_VULKAN=1` and `BRIMIR_REQUIRE_GL=1`, on the dev
  build (up to date before the run: `ninja: no work to do`), 01:15 to 01:41, exit 0: `100% tests passed out of 9`,
  `Total Test time (real) = 1534.56 sec` (`brimir_vkhost_vulkan` 380.95 s, `brimir_vkhost_opengl` 61.78 s). A test
  that passes prints nothing with `--output-on-failure`, so `brimir_vkhost_opengl` was run once more with `-V` (exit
  0, 61.50 s) to see that its Vulkan <-> OpenGL state loads ran rather than skipped (a skip also reports Passed):
  `vulkan_saves`, `opengl_loads_vulkan` and `vulkan_loads_opengl`, 300 frames each, 0 of frames 0..299 different from
  software (300 hardware frames each), and `vulkan_loads: a Vulkan state loaded on OpenGL and an OpenGL state on
  Vulkan, identical to software`.
- The OpenGL-only build (`build-novk`, `BRIMIR_VULKAN=OFF`, up to date), `ctest --test-dir build-novk
  --output-on-failure` with `BRIMIR_REQUIRE_GL=1`, 01:42 to 01:53, exit 0: `100% tests passed out of 6`, `Total Test
  time (real) = 627.43 sec` (`brimir_vkhost_opengl` 54.93 s).

CI run 49453660102 on `9eb930d` was green. The result of CI on the commit of this entry is not part of it.

### 2026-12-16, `perf/core-code-section` (`83a90d2`) against `master` (`68dded3`)

The branch gives the core's code a fixed place at the start of `.text` with MSVC (`README.md`, "Code layout") and
adds the `sw-dll-speed` check ("Method" above). It changes no source of the emulator. `68dded3` is `master` at the
branch point.

Result: all five checks passed, but **in two runs of the same tree, not one**. Run 1 passed four checks, and its
`vk-speed` was not measured. Two runs of `vk-speed` alone followed: the first was again not measured, and the second,
after a reboot with Task Manager closed, passed. So no single `gate.md` says `GATE: PASS`: run 1 ends `GATE: FAIL`
(the unmeasured `vk-speed`), and the passing `vk-speed` run ends `GATE: INCOMPLETE`, because it skipped the other
four checks.

Findings:

- The output is identical on both renderers.
- The bench (`sw-speed`) is `SLOWER` below 2 % in 4 of 6 cells. That is the placement only, accepted under ruling R17
  and explained below.
- The DLL is the same or faster:
  - the software renderer (`sw-dll-speed`): 2 games `noise`, 1 `faster`;
  - Vulkan (`vk-speed`): `cpu` `faster` in 9 of 12 cases, by 0.24 to 1.44 %, and `SLOWER` in none.

All three runs compared the same two builds (the runs' `gate.md` and `provenance.json`; SHA-256 in full):

- base, commit `68dded33bbb39b3d96c5723be236a72025a768e0`, `git status --porcelain` at build: clean (reused in each
  run):
  `brimir_bench.exe` `864B9E1B1E17E73392878F89050A7E6660DFE556F712C703F3B5689C5FB0A88B`,
  `brimir_libretro.dll` `DE7B07A42D412E60C04CD4BDB576468B7BF5D92D8DB697BCDFB8ADCEAD329658`,
  `brimir_vkhost.exe` `2B58D83D30A31132E59FB86386322F27D3B856F90710EAB55AF20042323A5B60`
- tree, commit `83a90d258917aea765f361e468c89091122efcd1`, `git status --porcelain` at build: clean:
  `brimir_bench.exe` `81AE7CA9A2279670B4A92D4BF121D7286A75CB33654F3586CDDC468138BD3C77`,
  `brimir_libretro.dll` `84B009F0B2994C5D101E75AEB16D185C727E5D55172BD0428060B7002837F2D9`,
  `brimir_vkhost.exe` `FB7357F67501F7CA77010C29D381F002CBC7D6E105434F97DDF61166B5BF74C9`

Machine, from the runs' `provenance.json`: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver
32.0.32029.2010), Balanced power plan; every timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority.
No timed run of the three started above the 5 % load limit: the highest load sampled before a run was 4.7 %, and the
longest wait for a quiet machine was 5 s.

#### Run 1: `GATE: FAIL`, the Vulkan timing not measured

`tools\perf\regression_gate.ps1 -Base master`, 15:56 to 16:46 local time (50 min), exit 1, results in
`%TEMP%\opencode\gate\core-section`. From its `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- sw-dll-speed: pass (3 cases, none SLOWER by 2 % or more in total or cpu)
- vk-speed: NOT MEASURED (the self-check failed; gpu_measure.ps1 exit 3: SELF-CHECK FAILED: A vs A paired spread
  5.22 % > 3 % (total or cpu): the machine is too noisy to measure (logs\vk-speed.log))

**Output.** `sw-output` is `prove.ps1 -States` on the 9 windows x 2 modes, and `vk-output` is `gpu_hash_runs.ps1
-Games` on each build, the 51 cases of the audit above. On these cases the branch changed no output.

**Software renderer, the bench** (`sw-speed`, 16:18 to 16:34):

- What ran: `measure.ps1 -SelfCheck -SelfCheckWindows gh` on `gh`, `vf2` and `sfz3`, threaded and unthreaded, 6
  rounds, 1200 frames after the window's warmup. 72 runs, none rejected or re-run.
- Self-check (the base against itself on `gh`, 4 rounds, limit 3 %), spread of the paired p50 ratios: `gh` `thr`
  0.57 % [-0.33..0.24], `gh` `unthr` 0.64 % [-0.60..0.04].
- The A and B columns are the median p50 ms/frame of `brimir_bench`.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.078 | 5.124 | 0.86 [0.35..1.16] | SLOWER (6/6) | 1.37 [0.94..1.67] SLOWER (6/6) | 0.06 [-0.29..0.59] noise (4/6) |
| gh | unthr | 6.814 | 6.825 | 0.38 [-1.33..1.92] | SLOWER (5/6) | 0.88 [-2.34..1.51] SLOWER (5/6) | -0.01 [-5.15..3.70] noise (3/6) |
| vf2 | thr | 6.780 | 6.842 | 0.61 [-0.74..1.53] | noise (4/6) | 1.32 [0.62..2.32] SLOWER (6/6) | -0.25 [-1.84..2.00] noise (3/6) |
| vf2 | unthr | 15.934 | 16.014 | 0.39 [-0.04..2.31] | SLOWER (5/6) | 1.27 [0.65..2.10] SLOWER (6/6) | -0.23 [-0.65..0.49] noise (4/6) |
| sfz3 | thr | 4.810 | 4.860 | 0.97 [-1.16..1.14] | SLOWER (5/6) | 1.25 [-1.33..1.37] SLOWER (5/6) | 0.58 [-1.40..0.71] SLOWER (5/6) |
| sfz3 | unthr | 7.435 | 7.444 | 0.12 [-0.52..0.45] | noise (4/6) | 1.14 [0.27..1.79] SLOWER (6/6) | -0.73 [-1.60..-0.14] faster (6/6) |

**Software renderer through the DLL** (`sw-dll-speed`, 16:35 to 16:42):

- What ran: `gpu_measure.ps1 -Api software -SelfCheck` on `gh`, `vf2` and `sfz3` at 1x, 6 rounds, 1200 frames after
  the window's warmup. 44 runs, none rejected or re-run, 6 valid pairs in every case.
- Self-check (`gh` 1x, 4 rounds, limit 3 %): spread 2.55 % [-1.71..0.84].
- `total` and `cpu` are the same figure on the software renderer; the A and B columns are the median ms/frame.

| case | A | B | change % [min..max] | verdict |
|---|---|---|---|---|
| gh 1x | 4.967 | 4.906 | -1.05 [-2.19..0.72] | noise (4/6) |
| vf2 1x | 7.237 | 7.242 | 0.07 [-1.22..4.03] | noise (3/6) |
| sfz3 1x | 4.978 | 4.922 | -1.22 [-1.92..0.40] | faster (5/6) |

**Vulkan, not measured** (16:42 to 16:46). The self-check of `vk-speed` (the base against itself on `gh`, 4 rounds,
limit 3 %) had these spreads:

| case | `total` spread | `cpu` spread |
|---|---|---|
| `gh` 1x | 5.22 % [-5.08..0.14] | 0.70 % [-0.18..0.52] |
| `gh` 4x | 0.43 % | 0.47 % |

`cpu` held while `total` did not. The eight `gh` 1x runs had `cpu` 5.016 to 5.054 ms. Their `total` fell into two
groups: 7.800 and 7.847 ms in two runs, 8.138 to 8.267 ms in the other six. None of the 16 runs started above 3.3 %
load.

#### `vk-speed` again: not measured

`tools\perf\regression_gate.ps1 -Base master -Skip 'sw-output,vk-output,sw-speed,sw-dll-speed'`, 16:47 to 16:52, exit
1, results in `%TEMP%\opencode\gate\core-section-vk`. `vk-speed`: NOT MEASURED, A vs A paired spread 11.63 % > 3 %.

| case | `total` spread | `cpu` spread |
|---|---|---|
| `gh` 1x | 11.63 % [-5.97..5.67] | 1.67 % [-0.77..0.90] |
| `gh` 4x | 1.43 % | 1.79 % |

Again `total` was bimodal at 1x (7.863 and 7.941 ms in two runs, 8.242 to 8.391 ms in six) while `cpu` stayed at
5.012 to 5.068 ms. None of the runs started above 2.9 % load.

What differs between `total` and `cpu` is the host's wait for the GPU and its readback copy. Task Manager was open
throughout both attempts, and it polls the GPU's counters; that is the likely cause. It was not shown, because
Task Manager was not closed with the machine otherwise unchanged.

#### `vk-speed` again: pass

The same command after a reboot, with Task Manager closed, 18:55 to 19:51 (56 min), exit 3 (`GATE: INCOMPLETE
(skipped: sw-output, vk-output, sw-speed, sw-dll-speed)`), results in `%TEMP%\opencode\gate\core-section-vk2`.
`vk-speed`: pass (12 cases, none SLOWER by 2 % or more in total or cpu).

What ran: `gpu_measure.ps1 -SelfCheck` on the six games at 1x and 4x, 6 rounds, 1200 frames after the window's
warmup. Three runs were re-run, each more than 8 % from its cell's median `total` and none busy:

| run | `total` | re-run |
|---|---|---|
| `rally` 1x A, round 2 | 8.742 | 7.788 |
| `pdz` 1x B, round 1 | 8.821 | 8.358 |
| `pdz` 4x A, round 1 | 12.917 | 11.894 |

Every case then had 6 valid pairs. Self-check spreads:

| case | `total` | `cpu` |
|---|---|---|
| `gh` 1x | 1.71 % [-0.90..0.82] | 1.06 % [-0.48..0.58] |
| `gh` 4x | 1.86 % [-1.64..0.21] | 0.59 % [-0.66..-0.07] |

The A and B columns of the table are the median `total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 7.602 | 7.531 | -0.32 [-1.43..3.18] | noise (4/6) | -0.66 [-1.49..-0.11] | faster (6/6) |
| rally 4x | 12.997 | 13.026 | -0.17 [-0.51..0.65] | noise (3/6) | -0.64 [-1.77..0.69] | noise (4/6) |
| vf2 1x | 9.404 | 9.336 | -0.49 [-4.00..0.39] | faster (5/6) | -0.59 [-1.76..-0.06] | faster (6/6) |
| vf2 4x | 23.944 | 23.999 | 0.19 [-0.21..1.63] | noise (4/6) | -0.44 [-0.53..0.47] | faster (5/6) |
| pdz 1x | 8.277 | 8.090 | -1.08 [-5.88..-0.45] | faster (6/6) | -1.05 [-1.38..-0.50] | faster (6/6) |
| pdz 4x | 11.729 | 11.659 | -0.51 [-1.10..2.83] | faster (5/6) | -1.44 [-2.56..-0.38] | faster (6/6) |
| burning 1x | 9.662 | 9.982 | 0.07 [-0.49..6.33] | noise (3/6) | -0.24 [-0.51..0.00] | faster (5/6) |
| burning 4x | 14.598 | 14.674 | 0.03 [-2.55..1.83] | noise (3/6) | -0.10 [-4.58..3.04] | noise (4/6) |
| gh 1x | 7.418 | 7.283 | -0.80 [-3.12..-0.46] | faster (6/6) | -0.91 [-1.23..-0.64] | faster (6/6) |
| gh 4x | 10.741 | 10.734 | -0.01 [-0.66..0.53] | noise (3/6) | -0.43 [-0.94..1.05] | noise (4/6) |
| sfz3 1x | 7.545 | 7.506 | -0.68 [-1.92..0.92] | noise (4/6) | -0.70 [-2.48..0.00] | faster (5/6) |
| sfz3 4x | 11.599 | 11.546 | -0.09 [-0.53..0.19] | noise (4/6) | -0.37 [-1.50..-0.19] | faster (6/6) |

No case is `SLOWER` in either metric.

- `cpu` is `faster` in 9 of 12 cases, by 0.24 to 1.44 %, and `noise` in 3 (medians -0.10 to -0.64 %).
- `total` is `faster` in 4 cases (0.49 to 1.08 %) and `noise` in 8.
- `burning` 1x has medians of 9.662 and 9.982 ms although its paired change is 0.07 %. Its `total` runs again split
  into two groups, and the medians fell in different ones.

#### What the result is

**Why the result combines two runs.** The checks of run 1 that measured something passed, and only `vk-speed` was
missing. The two attempts that followed failed the self-check of the base against itself. `cpu` was steady in both;
`total`, which includes the host's wait for the GPU, was split into two groups. The third attempt was made with Task
Manager closed after a reboot and passed with spreads below 2 %. The builds were the same in all three runs (the
SHA-256 above). The tree is therefore taken as passing all five checks, but as two runs, not one `GATE: PASS`.

**The bench's `SLOWER` cells are the placement, not slower code.**

- The branch changes no source of the emulator, only where the linker puts it.
- The output of both builds is identical frame for frame and state for state (`sw-output`).
- The bench is `SLOWER` by 0.38 to 0.97 % in the p50 of 4 cells, with the SH-2 stage `SLOWER` by 0.88 to 1.37 % in all
  6.
- Phase 2 of the investigation had predicted a slower bench: its build with a single section for the core, in the
  bench, was `SLOWER` against `master` in 5 of 6 p50 cells (2026-12-16, `.superpowers/sdd/2026-12-16-sw-slowdown/`,
  not in git).
- Ruling R17 accepts it.
- What software users run is the DLL, and there `sw-dll-speed` shows `noise` in 2 games and `faster` in 1 (-1.22 %).

**What the run cannot tell.** In this build the core's hot code (`.text$a0`) is at the same offsets in the bench and
the DLL, yet the two disagree in sign. So the difference lies outside the hot code's offsets: in the rest of the core
(`.text$a1`), the C runtime, the data, or the code each binary links in itself. Which of these it is, this run cannot
say.

**The noise of `sw-dll-speed`.** Its self-check passed here (2.55 %). Before this run, during the branch's work and in
phase 2's runs by the same method, it failed in 5 of 10 attempts (spreads 3.06 to 3.96 %, each from one outlying run;
the passing spreads were 1.5 to 2.6 %). With this run it is 5 of 11. That is about as often as the Vulkan self-check
failed in phase 2, and more often than the bench's. Expect it to end `NOT MEASURED` in a fair share of gate runs on a
machine like this one. The limit was not changed.

**Not covered:**

- The Linux, Android and macOS builds keep their layout, and nothing was timed on them. The codegen difference of the
  Linux `.so` under GCC LTO that phase 1 found, in a few SH-2 functions, remains open.
- One CPU (Ryzen 7 5700G), one GPU and driver.
- The layout is new against `master`: every hot function is at a new offset. It was measured once, in this run. It
  stays put when code is added ahead of the core.

#### Tests

On the tree's build (the same binaries as the gate's tree, SHA-256 above; the later commits change only scripts and
docs), 2026-12-16, before the gate:

- `ctest --test-dir build -E vkhost --output-on-failure` with `BRIMIR_REQUIRE_VULKAN=1`, on a non-LTO tests build:
  `100% tests passed out of 7`. The 7 are `brimir_tests`, `brimir_tests_jit_ir`, `brimir_tests_gpu_vdp1`,
  `brimir_tests_gpu_vdp1_upscaled`, the two `stv_db` entries and the new `code_layout`.
- `brimir_tests "[gpu][vdp2][scene]"` with `BRIMIR_REQUIRE_VULKAN=1`: `test cases: 139 | 133 passed | 6 failed as
  expected` (the baseline).
- `ctest -R vkhost_vulkan` with `BRIMIR_REQUIRE_VULKAN=1`: passed (367.8 s).
- `code_layout` fails on a build with `-DBRIMIR_CORE_CODE_SECTION=OFF` (".text does not start with .text$a0 ...").
- `Invoke-Pester tools/perf/tests` (Pester 3.4.0): `Passed: 144 Failed: 0`.

The result of CI on the pushed branch is not part of this entry.

### 2026-12-17, `feature/opengl-renderer` after the core code section (`7c47fea`) against `master` (`57c14d6`)

`7c47fea` merges `master` `57c14d6` into the branch. That brings in the core code section and the `sw-dll-speed`
check, from the entry above. `57c14d6` is that `master`. The branch's diff against it is the OpenGL renderer (stage
2, with stage 2a's changes to the shared GPU layer), with no change under `src/core`.

Result: all five checks passed, but **in two runs of the same tree, not one**.

- Run 1 passed four checks. Its `vk-speed` failed in one case, `rally` 1x `total` +2.58 %.
- A second run of `vk-speed` alone passed.
- So no single `gate.md` says `GATE: PASS`. Run 1 ends `GATE: FAIL`. The `vk-speed` run ends `GATE: INCOMPLETE`,
  because it skipped the other four checks.

Findings:

- The output is identical on both renderers.
- **The branch's software slowdown is gone** (ruling R14, below). The bench (`sw-speed`) is `noise` or `faster` in
  all 6 p50 cells. The DLL's software renderer (`sw-dll-speed`) is `noise` in all 3 games.
- **Residual: on Vulkan, `cpu` is `SLOWER` in `rally` in both runs**, at 1x and 4x, by 0.63 to 1.29 %. That is
  below the limit, so it is listed and explained, not investigated (plan 2a's ruling R9). See "What the result is"
  below.

Both runs compared the same two builds (the runs' `gate.md` and `provenance.json`; SHA-256 in full):

- base, commit `57c14d6da42f949bc1f853229fd3f19a1017d6d4`, `git status --porcelain` at build: clean (reused in both
  runs):
  `brimir_bench.exe` `9F330397C96AFFEF1D0A7DE44F43312D1899E163B2697B98E7319B062EC2D5CA`,
  `brimir_libretro.dll` `6CDD1F6D9B23281AF6195159DA557130FF9D50626A745DABE59A094BE52AD74C`,
  `brimir_vkhost.exe` `888AFF0C29DF605E18632A90A148F2CB8AE6AB1B537F82C69B81D8A337A21C19`
- tree, commit `7c47fea2de7527e985b5a1bb7b34f01e88217c0a`, `git status --porcelain` at build: DIRTY:
  `?? ocr_result.json` (the untracked file of the stage 2c entry, which no build file names):
  `brimir_bench.exe` `B08A93CA04A39D75C5EE1B26EE46009B0D0A9ADC814B86115A9BA418A277FFD5`,
  `brimir_libretro.dll` `4E88F18D4ACA9E3AEF62CAC1B76A5FC6CB47BA40C5866C40A8EE05B17476B323`,
  `brimir_vkhost.exe` `62907705C5E22B46EC2BB6AA20D9E45003B3580FB20078770823D825F3BDF344`

Sizes, base against tree:

| binary | base | tree |
|---|---|---|
| `brimir_bench.exe` | 4472832 | 4475392 |
| `brimir_libretro.dll` | 6041600 | 6726656 |
| `brimir_vkhost.exe` | 745984 | 815616 |

Machine, from the runs' `provenance.json`: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver
32.0.32029.2010), Balanced power plan; every timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority.
No timed run of either run started above the 5 % load limit, and no run was rejected or re-run.

- The highest load sampled before a run was 4.7 %.
- The longest wait for a quiet machine was 3 s.

#### Run 1: `GATE: FAIL`, `rally` 1x `total`

`tools\perf\regression_gate.ps1 -Base master`, 2026-12-16 22:48 to 2026-12-17 00:29 local time (101 min), exit 1,
results in `%TEMP%\opencode\gate\branch-after-section`.

| step | time |
|---|---|
| base build | reused |
| tree build (`build-lto`) | 2 min |
| `sw-output` | 1.8 min |
| `vk-output` | 19.6 min |
| `sw-speed` | 16.3 min |
| `sw-dll-speed` | 7 min |
| `vk-speed` | 54 min |

From its `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- sw-dll-speed: pass (3 cases, none SLOWER by 2 % or more in total or cpu)
- vk-speed: FAIL (rally 1 total 2.58 %; gpu_measure.ps1 exit 1: FAILED: SLOWER by 2 % or more: rally 1x
  (logs\vk-speed.log))

**Output.** `sw-output` is `prove.ps1 -States` on the 9 windows x 2 modes. `vk-output` is `gpu_hash_runs.ps1 -Games`
on each build, the 51 cases of the audit above. On these cases the branch changed no output.

**Software renderer, the bench** (`sw-speed`):

- What ran: `measure.ps1 -SelfCheck -SelfCheckWindows gh` on `gh`, `vf2` and `sfz3`, threaded and unthreaded, 6
  rounds, 1200 frames after the window's warmup. 72 runs, none rejected or re-run.
- Self-check (the base against itself on `gh`, 4 rounds, limit 3 %), spread of the paired p50 ratios: `gh` `thr`
  0.64 % [-0.27..0.37], `gh` `unthr` 0.28 % [-0.10..0.18].
- The A and B columns are the median p50 ms/frame of `brimir_bench`.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.120 | 5.112 | -0.27 [-0.72..0.12] | noise (4/6) | -0.31 [-0.62..0.00] faster (5/6) | 0.12 [-1.42..0.58] noise (4/6) |
| gh | unthr | 6.786 | 6.768 | -0.27 [-1.34..0.24] | noise (3/6) | -0.87 [-1.52..0.10] faster (5/6) | 0.06 [-1.64..1.44] noise (3/6) |
| vf2 | thr | 6.841 | 6.830 | -0.17 [-0.79..0.89] | faster (5/6) | -0.46 [-0.76..0.66] faster (5/6) | 0.07 [-1.95..2.19] noise (3/6) |
| vf2 | unthr | 16.037 | 15.923 | -0.56 [-1.41..-0.24] | faster (6/6) | -0.73 [-0.94..-0.05] faster (6/6) | -0.36 [-0.98..-0.13] faster (6/6) |
| sfz3 | thr | 4.861 | 4.875 | 0.27 [-0.16..0.97] | noise (4/6) | 0.29 [-0.35..0.85] noise (4/6) | 0.16 [-1.01..1.21] noise (4/6) |
| sfz3 | unthr | 7.379 | 7.387 | 0.26 [-0.12..1.76] | noise (4/6) | 0.06 [-0.58..1.28] noise (4/6) | 0.33 [-0.10..1.96] SLOWER (5/6) |

No p50 cell is `SLOWER`: 4 are `noise` and 2 `faster`, with medians from -0.56 to +0.27 %. The SH-2 stage is `faster`
in 4 cells and `noise` in 2. In stage 2c it was `SLOWER` in all 6, at 1.34 to 2.45 %.

**Software renderer through the DLL** (`sw-dll-speed`):

- What ran: `gpu_measure.ps1 -Api software -SelfCheck` on `gh`, `vf2` and `sfz3` at 1x, 6 rounds, 1200 frames after
  the window's warmup. 44 runs, none rejected or re-run, 6 valid pairs in every case.
- Self-check (`gh` 1x, 4 rounds, limit 3 %): spread 0.95 % [0.08..1.03].
- `total` and `cpu` are the same figure on the software renderer; the A and B columns are the median ms/frame.

| case | A | B | change % [min..max] | verdict |
|---|---|---|---|---|
| gh 1x | 4.930 | 4.923 | -0.20 [-1.32..1.52] | noise (4/6) |
| vf2 1x | 7.142 | 7.158 | 0.16 [-0.36..1.35] | noise (3/6) |
| sfz3 1x | 4.946 | 4.947 | -0.44 [-1.53..0.77] | noise (4/6) |

**Vulkan renderer** (`vk-speed`):

- What ran: `gpu_measure.ps1 -SelfCheck` on `rally`, `vf2`, `pdz`, `burning`, `gh` and `sfz3` at 1x and 4x, 6
  rounds, 1200 frames after the window's warmup. 144 runs used, none rejected or re-run, 6 valid pairs in every case.
- Self-check (`gh`, 4 rounds, limit 3 %), spreads:

| case | `total` | `cpu` |
|---|---|---|
| `gh` 1x | 0.53 % [-0.51..0.03] | 0.46 % [-0.32..0.14] |
| `gh` 4x | 0.63 % [-0.57..0.06] | 1.77 % [-1.01..0.76] |

The A and B columns of the table are the median `total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 7.653 | 7.988 | 2.58 [-6.97..9.77] | SLOWER (5/6), FAIL | 1.10 [0.58..1.24] | SLOWER (6/6) |
| rally 4x | 12.883 | 12.954 | 0.59 [0.39..0.84] | SLOWER (6/6) | 1.29 [0.46..1.75] | SLOWER (6/6) |
| vf2 1x | 9.718 | 9.632 | 0.33 [-2.19..1.95] | noise (4/6) | 0.36 [-0.46..1.60] | SLOWER (5/6) |
| vf2 4x | 23.593 | 23.590 | 0.01 [-1.86..0.29] | noise (3/6) | 0.15 [-5.29..0.38] | noise (4/6) |
| pdz 1x | 8.363 | 8.420 | -0.78 [-1.26..3.07] | noise (4/6) | -1.26 [-1.63..-0.83] | faster (6/6) |
| pdz 4x | 11.523 | 11.475 | -0.57 [-0.91..-0.16] | faster (6/6) | -0.99 [-1.40..-0.27] | faster (6/6) |
| burning 1x | 9.763 | 9.672 | -0.35 [-3.18..2.98] | noise (4/6) | -0.22 [-0.57..0.05] | faster (5/6) |
| burning 4x | 14.382 | 14.346 | -0.27 [-0.47..0.33] | faster (5/6) | -0.22 [-0.67..0.24] | noise (4/6) |
| gh 1x | 7.597 | 7.344 | -2.44 [-3.88..0.18] | faster (5/6) | -0.22 [-0.60..2.04] | noise (4/6) |
| gh 4x | 10.359 | 10.369 | 0.19 [-0.24..1.17] | noise (4/6) | 0.07 [-0.62..1.24] | noise (3/6) |
| sfz3 1x | 7.616 | 7.724 | -0.37 [-0.61..3.05] | faster (5/6) | -0.31 [-0.43..0.37] | noise (4/6) |
| sfz3 4x | 11.206 | 11.220 | 0.14 [-0.02..1.39] | SLOWER (5/6) | 0.80 [0.18..3.66] | SLOWER (6/6) |

**The failing case, `rally` 1x `total`.** Its range is -6.97 to +9.77 %, because the runs' `total` fell into two
groups, about 7.6 and about 8.1 ms:

| round | A `total` | B `total` | A `cpu` | B `cpu` |
|---|---|---|---|---|
| 1 | 8.094 | 8.173 | 5.282 | 5.333 |
| 2 | 7.631 | 7.689 | 5.290 | 5.343 |
| 3 | 7.655 | 8.004 | 5.295 | 5.358 |
| 4 | 7.651 | 7.971 | 5.340 | 5.371 |
| 5 | 7.524 | 8.259 | 5.311 | 5.377 |
| 6 | 8.120 | 7.554 | 5.294 | 5.359 |

- B was in the high group in 4 of 6 rounds (1, 3, 4, 5), and A in 2 (1, 6). Three rounds paired a high B with a
  low A.
- The six paired changes are -6.97, +0.76, +0.98, +4.18, +4.56 and +9.77 %. Their median, +2.58 %, is the mean of
  +0.98 and +4.18.
- `cpu` has no such groups: 5.28 to 5.38 ms, B above A in every round by 31 to 66 µs (+1.10 %).
- The extra `total` is the host's wait for the GPU and its readback, which is not the core's code. It is the same
  two-group pattern as the core code section's unmeasured self-checks in the entry above.
- The self-check of this run was tight (spreads 0.46 to 1.77 %), so the machine was not noisy in general.
- `vk-speed` was run again.

#### `vk-speed` again: pass

`tools\perf\regression_gate.ps1 -Base master -Skip 'sw-output,vk-output,sw-speed,sw-dll-speed'`, 2026-12-17 00:30 to
01:24 (55 min), exit 3 (`GATE: INCOMPLETE (skipped: sw-output, vk-output, sw-speed, sw-dll-speed)`), results in
`%TEMP%\opencode\gate\branch-after-section-vk`.

- The builds were the same: the base was reused, and the tree's build was up to date (0 min) with the same SHA-256.
- `vk-speed`: pass (12 cases, none SLOWER by 2 % or more in total or cpu).
- 144 runs used, none rejected or re-run.

Self-check spreads:

| case | `total` | `cpu` |
|---|---|---|
| `gh` 1x | 0.84 % [-0.57..0.27] | 0.82 % [-0.32..0.50] |
| `gh` 4x | 0.51 % [-0.44..0.07] | 1.22 % [-1.09..0.13] |

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 7.814 | 7.844 | 0.46 [-0.09..0.95] | SLOWER (5/6) | 0.87 [0.51..1.22] | SLOWER (6/6) |
| rally 4x | 12.906 | 12.948 | 0.33 [-0.02..0.43] | SLOWER (5/6) | 0.63 [0.25..1.61] | SLOWER (6/6) |
| vf2 1x | 9.414 | 9.456 | 0.55 [-0.27..0.89] | SLOWER (5/6) | 0.33 [-0.46..1.05] | noise (4/6) |
| vf2 4x | 23.816 | 23.828 | -0.03 [-0.80..3.35] | noise (3/6) | -0.07 [-0.74..7.48] | noise (3/6) |
| pdz 1x | 8.541 | 8.481 | -0.78 [-1.09..-0.51] | faster (6/6) | -1.11 [-1.49..-1.00] | faster (6/6) |
| pdz 4x | 11.939 | 11.897 | -0.65 [-1.06..-0.10] | faster (6/6) | -0.99 [-2.13..0.47] | faster (5/6) |
| burning 1x | 9.831 | 9.884 | 0.11 [-0.49..1.09] | noise (4/6) | 0.33 [-0.41..1.18] | noise (4/6) |
| burning 4x | 14.476 | 14.536 | 0.08 [-0.22..1.62] | noise (3/6) | 0.13 [-0.37..0.91] | noise (3/6) |
| gh 1x | 7.538 | 7.519 | -0.44 [-0.87..0.69] | noise (4/6) | -0.26 [-0.48..-0.06] | faster (6/6) |
| gh 4x | 10.904 | 10.873 | -0.04 [-0.84..0.77] | noise (3/6) | 0.08 [-0.96..0.90] | noise (3/6) |
| sfz3 1x | 7.662 | 7.676 | -0.05 [-0.29..0.64] | noise (3/6) | -0.20 [-0.37..-0.04] | faster (6/6) |
| sfz3 4x | 11.719 | 11.731 | 0.11 [-0.45..0.77] | noise (3/6) | -0.06 [-1.09..0.88] | noise (4/6) |

- `rally` 1x `total` is +0.46 % here, with every run in the low group.
- `cpu` is `SLOWER` in `rally` only: 1x +0.87 % and 4x +0.63 %, 6/6 each.
- `cpu` is `faster` in 4 cases (`pdz` 1x and 4x, `gh` 1x, `sfz3` 1x) and `noise` in 6.
- `total` is `SLOWER` in `rally` 1x and 4x and in `vf2` 1x (0.33 to 0.55 %), `faster` in `pdz` 1x and 4x, and
  `noise` in 7.

#### What the result is

**Why the result combines two runs.**

- Run 1's checks passed except `vk-speed`, and that failed in one case, `rally` 1x `total`.
- That case is the median of a two-group `total`. In the same case `cpu` was +1.10 %, below the limit.
- The `vk-speed` run that followed, on the same builds, passed every case.
- The tree is therefore taken as passing all five checks, but as two runs, not one `GATE: PASS`.

**R14: the branch's software slowdown is gone.**

- **Stage 2c's exit** (the entry "2026-12-15, `feature/opengl-renderer` stage 2c" above), the branch against
  `master` `549cfd8`:
  - the bench was `SLOWER` in all 6 p50 cells, by 0.28 to 1.95 %, and in all 6 SH-2 cells, by 1.34 to 2.45 %;
  - the 2026-12-16 investigation (`.superpowers/sdd/2026-12-16-sw-slowdown/`, not in git) measured the DLL's
    software renderer `SLOWER` by 1.09 to 2.61 %.
- **The investigation's cause:** where the linker placed the unchanged core. The OpenGL code linked into
  `brimir_bridge` moved the core's code behind it.
- **Now**, after `master`'s core code section:
  - the bench is `noise` or `faster` in every p50 cell (-0.56 to +0.27 %), and in every SH-2 cell;
  - the DLL's software renderer is `noise` in all 3 games (-0.44 to +0.16 %).
- **The hot code sits where `master` has it.** From the `/MAP` files of the gate's two builds:
  - all 2833 `brimir-core` functions of `.text$a0` are at identical offsets in the base and the tree, in both the
    bench and the DLL;
  - `.text$a0` is `0x21F300` bytes in all four binaries.
- The R14 open item of stage 2c is closed. A note was added there.

**Residual: a consistent Vulkan `cpu` slowdown in `rally`, below the limit.**

| run | `rally` 1x `cpu` | `rally` 4x `cpu` | paired difference, median |
|---|---|---|---|
| 1 | +1.10 % [0.58..1.24], 6/6 | +1.29 % [0.46..1.75], 6/6 | 58 and 78 µs per frame |
| 2 | +0.87 % [0.51..1.22], 6/6 | +0.63 % [0.25..1.61], 6/6 | 46 and 38 µs per frame |

Other `SLOWER` cells appeared in one run and not in the other: `vf2` 1x `cpu` in run 1 and `total` in run 2, and
`sfz3` 4x in run 1 only.

Decision: listed and explained, not investigated. Plan 2a's ruling R9: a consistent slowdown below 2 % is listed and
explained.

**The explanation, which is not proven:** the Vulkan renderer's own code moved, the emulator's did not.

- The emulator's hot code is at `master`'s offsets (above).
- The Vulkan renderer's code is not, by the gate's `brimir_libretro.map` files:

| code | functions in both builds | at the same offset | commonest shifts |
|---|---|---|---|
| `brimir-gpu` | 289 | 0 | `+0x6A00` (106), `+0x69F0` (44), `+0x12710` (34) |
| `brimir-gpu-common` | 239 | 0 | `+0x11D00` (32), `+0x11C30` (27), `+0x12970` (18) |
| `brimir-vdp1-front` | 115 | 0 | `+0x6A00` (63), `+0x220` (13), `+0x12710` (12) |
| `brimir-vdp2-front` | 59 | 0 | `+0x6A90` (47), `+0x200` (6), `+0x220` (4) |

- Every one of these functions moved.
  - The shifts run from 0x200 bytes to about 94 KB, and one `brimir-gpu` function moved down by `0x60280`.
  - Most shifts are 27 to 74 KB, and many are not a multiple of 64 bytes.
- The new code in `.text$mn` is `brimir-gl` and the libretro OpenGL output, which the linker interleaves with the
  renderer's code. The DLL is 685056 bytes larger.
- The renderer's code runs in every Vulkan frame. The branch also changed some of it against `master` (stage 2a's
  shared layer: `git diff --stat 57c14d6 7c47fea -- src/gpu/vdp src/gpu/common src/gpu/frame_presenter.cpp` lists 9
  files). By the stage 2a and 2c entries, what that adds per frame is at most one `vkGetFenceStatus` per outstanding
  context and some tens of instructions. That is nanoseconds, against 38 to 78 µs here.
- What was not done:
  - no build with `brimir-gpu` at `master`'s offsets was measured;
  - why `rally` is affected and the other five games are not was not looked into.
- The effect could also come from the C runtime or the data, which moved as well.

**Option for stage 3:** give `brimir-gpu` (and the VDP fronts) a fixed section, as the core has. For example a
`.text$a2` after the core, so that `brimir-gl` and later code cannot move it. Not done here.

**Not covered:**

- The OpenGL renderer: no gate check times it ("Stage 2 OpenGL speed" below).
- The Linux, Android and macOS builds: nothing was timed on them.
- One CPU (Ryzen 7 5700G), one GPU and driver.

#### Tests

On `7c47fea`, 2026-12-16, before the gate, on the non-LTO builds:

- `ctest --test-dir build -E vkhost --output-on-failure` with `BRIMIR_REQUIRE_VULKAN=1`: `100% tests passed out of
  8`. They include `brimir_tests_gl_vdp2_scenes` and `code_layout`.
- `ctest --test-dir build-novk -E vkhost --output-on-failure` (OpenGL only) with `BRIMIR_REQUIRE_GL=1`: `100% tests
  passed out of 6`.
- `ctest -R vkhost_vulkan` with `BRIMIR_REQUIRE_VULKAN=1`: passed (366 s).
- `ctest -R vkhost_opengl` with `BRIMIR_REQUIRE_GL=1`: passed in `build` (58 s) and in `build-novk` (52 s).
- `brimir_tests "[gpu][vdp2][scene]"`:
  - with `BRIMIR_REQUIRE_VULKAN=1`: `test cases: 139 | 133 passed | 6 failed as expected`;
  - with `BRIMIR_SCENE_API=gl`: `139 | 108 passed | 25 skipped | 6 failed as expected`.
- `Invoke-Pester tools/perf/tests`: `Passed: 161 Failed: 0`.
- WSL GCC 14, OpenGL only: `ctest -R vkhost_opengl` with `LIBGL_ALWAYS_SOFTWARE=1`: passed.

CI run 49943104734 on `7c47fea` was green. The result of CI on the commit of this entry is not part of it.

### 2026-12-17, `perf/gpu-code-section` (`264f0dd`) against `master` (`57c14d6`)

The branch gives the code of `brimir-vdp2-front`, `brimir-vdp1-front` and `brimir-gpu-common` (`.text$b0`) and of
`brimir-gpu` (`.text$b1`) a fixed place right after the core's with MSVC (`README.md`, "Code layout"). It changes no
source of the emulator or the renderers. `57c14d6` is `master` at the branch point.

Result: `GATE: PASS`, all five checks in one run.

- The output is identical on both renderers.
- No case is `SLOWER` by 2 % or more. Three cells are `SLOWER` below 2 %, one in each timed check; they are listed
  and discussed below.
- The GPU driver is 32.0.32031.5009. It is newer than in the entries above (32.0.32029.2010), so this run's
  ms/frame are not comparable one to one with theirs (stage 3 decision 19).

`tools\perf\regression_gate.ps1 -Base master`, 10:27 to 12:08 local time (101 min), exit 0, results in
`%TEMP%\opencode\gate\20261217-102703`. The machine was quiet: InventorySvc stopped, Task Manager, Spotify, Edge and
WhatsApp closed. The builds (from the run's `gate.md` and `provenance.json`; SHA-256 in full):

- base, commit `57c14d6da42f949bc1f853229fd3f19a1017d6d4`, `git status --porcelain` at build: clean:
  `brimir_bench.exe` `9F330397C96AFFEF1D0A7DE44F43312D1899E163B2697B98E7319B062EC2D5CA`,
  `brimir_libretro.dll` `6CDD1F6D9B23281AF6195159DA557130FF9D50626A745DABE59A094BE52AD74C`,
  `brimir_vkhost.exe` `888AFF0C29DF605E18632A90A148F2CB8AE6AB1B537F82C69B81D8A337A21C19`
- tree, commit `264f0dd490a18f6c42ce9d8edb3967f7121e6ad1`, `git status --porcelain` at build: clean:
  `brimir_bench.exe` `BE3E12380C5990FB6DCA996791FD71889F0DD42623899DB454A8DBB08FD432A4`,
  `brimir_libretro.dll` `3B929826DA5CDC1C742A03752A6662819E266F52E9070CF62A2F02BF866DCEB1`,
  `brimir_vkhost.exe` `002E7E58C614C996F3711F51BDA38FB369F986995D44F1E8051FFB005F4F078A`

Machine: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver 32.0.32031.5009), Balanced power plan; every
timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority. No used run started above the 5 % load limit.

From the run's `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- sw-dll-speed: pass (3 cases, none SLOWER by 2 % or more in total or cpu)
- vk-speed: pass (12 cases, none SLOWER by 2 % or more in total or cpu)

**Output.** `sw-output` is `prove.ps1 -States` on the 9 windows x 2 modes, and `vk-output` is `gpu_hash_runs.ps1
-Games` on each build, the 51 cases of the audit above. On these cases the branch changed no output.

**Software renderer, the bench** (`sw-speed`, 16 min):

- What ran: `measure.ps1 -SelfCheck -SelfCheckWindows gh` on `gh`, `vf2` and `sfz3`, threaded and unthreaded, 6
  rounds, 1200 frames after the window's warmup. One run was rejected and re-run, in the self-check
  (`selfcheck-gh-unthr-A-r1`, 7.41 ms).
- Self-check (the base against itself on `gh`, 4 rounds, limit 3 %), median [min..max] of the paired p50 ratios: `gh`
  `thr` 0.08 % [-0.31..0.16], `gh` `unthr` -0.18 % [-0.29..0.15].
- The A and B columns are the median p50 ms/frame of `brimir_bench`.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.13 | 5.11 | -0.30 [-1.29..0.49] | noise (4/6) | -0.53 [-2.17..0.03] faster | 0.06 [-0.86..1.05] noise |
| gh | unthr | 6.77 | 6.77 | 0.01 [-0.16..0.24] | noise (3/6) | -0.23 [-0.49..0.00] faster | 0.22 [-0.38..0.44] SLOWER |
| vf2 | thr | 6.81 | 6.81 | 0.03 [-0.22..0.47] | noise (3/6) | -0.01 [-0.18..0.56] noise | -0.12 [-0.25..1.03] noise |
| vf2 | unthr | 15.91 | 16.01 | 0.53 [0.25..0.82] | SLOWER (6/6) | 0.05 [-0.27..0.54] noise | 0.64 [0.26..1.30] SLOWER |
| sfz3 | thr | 4.86 | 4.84 | -0.40 [-0.53..-0.06] | faster (6/6) | -0.54 [-1.02..-0.35] faster | -0.10 [-0.32..0.70] noise |
| sfz3 | unthr | 7.38 | 7.38 | 0.07 [-0.31..0.27] | noise (4/6) | -0.29 [-0.76..0.12] noise | 0.23 [-0.05..0.70] noise |

**Software renderer through the DLL** (`sw-dll-speed`, 7 min):

- What ran: `gpu_measure.ps1 -Api software -SelfCheck` on `gh`, `vf2` and `sfz3` at 1x, 6 rounds, 1200 frames after
  the window's warmup. None rejected or re-run, 6 valid pairs in every case.
- Self-check (`gh` 1x, 4 rounds, limit 3 %): 0.70 % [-0.31..1.70].
- `total` and `cpu` are the same figure on the software renderer; the A and B columns are the median ms/frame.

| case | A | B | change % [min..max] | verdict |
|---|---|---|---|---|
| gh 1x | 4.86 | 4.90 | 0.84 [-0.10..1.37] | SLOWER (5/6) |
| vf2 1x | 7.21 | 7.22 | -0.03 [-1.54..0.67] | noise (3/6) |
| sfz3 1x | 4.92 | 4.89 | -0.26 [-0.71..-0.04] | faster (6/6) |

**Vulkan** (`vk-speed`, 55 min):

- What ran: `gpu_measure.ps1 -SelfCheck` on the six games at 1x and 4x, 6 rounds, 1200 frames after the window's
  warmup. None rejected or re-run, 6 valid pairs in every case.
- Self-check (`gh`, 4 rounds, limit 3 %): 1x `total` -0.06 % [-0.56..0.92], `cpu` -0.16 % [-0.54..0.24]; 4x `total`
  0.27 % [-0.12..0.31], `cpu` 0.05 % [-0.59..1.24].
- The A and B columns of the table are the median `total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 7.85 | 7.85 | -0.20 [-0.52..0.33] | noise (3/6) | -0.03 [-0.61..0.34] | noise (3/6) |
| rally 4x | 13.02 | 13.03 | 0.24 [-0.31..0.52] | noise (4/6) | 0.12 [-0.54..0.23] | noise (4/6) |
| vf2 1x | 9.57 | 9.55 | -0.08 [-0.52..0.62] | noise (3/6) | 0.15 [-0.62..0.24] | noise (4/6) |
| vf2 4x | 24.01 | 24.01 | -0.06 [-0.41..0.31] | noise (4/6) | -0.02 [-0.49..0.42] | noise (3/6) |
| pdz 1x | 8.49 | 8.49 | -0.14 [-0.79..0.81] | noise (3/6) | 0.02 [-0.45..0.22] | noise (3/6) |
| pdz 4x | 12.39 | 12.35 | -0.39 [-0.71..0.89] | noise (4/6) | -0.14 [-0.58..0.81] | noise (3/6) |
| burning 1x | 9.93 | 9.92 | -0.04 [-0.85..0.20] | noise (4/6) | 0.07 [-0.19..0.29] | noise (3/6) |
| burning 4x | 14.53 | 14.52 | -0.11 [-0.93..0.30] | noise (4/6) | 0.04 [-0.21..0.16] | noise (3/6) |
| gh 1x | 7.51 | 7.53 | -0.26 [-0.92..0.84] | noise (4/6) | 0.42 [-0.22..0.87] | noise (4/6) |
| gh 4x | 11.47 | 11.50 | 0.31 [-0.28..0.64] | noise (4/6) | 0.06 [-0.59..0.46] | noise (3/6) |
| sfz3 1x | 7.67 | 7.67 | -0.01 [-0.50..0.35] | noise (3/6) | 0.03 [-0.29..0.26] | noise (3/6) |
| sfz3 4x | 12.20 | 12.23 | 0.10 [-0.04..0.74] | SLOWER (5/6) | 0.14 [-0.42..0.87] | noise (3/6) |

`cpu` is `noise` in all 12 cases, `total` in 11. On `master` the fixed place neither gains nor loses on Vulkan. The
rally `cpu` residual of the OpenGL branch (+0.63..+1.29 %) comes from code the branch adds ahead of the GPU libraries,
which `master` does not have; the branch's own gate checks it.

#### What the result is

**The three `SLOWER` cells below 2 %.**

- bench `vf2` `unthr` p50 +0.53 % (6/6), the "other" stage +0.64 %, SH-2 `noise`;
- DLL software `gh` 1x +0.84 % (5/6; its range starts at -0.10 %);
- Vulkan `sfz3` 4x `total` +0.10 % (5/6; `cpu` `noise`).

The branch changes no executed instruction, only addresses: the output is identical frame for frame and state for
state. In the DLL the core's `.text$a0` and `.text$a1` are at the same offsets as on `master` (the Task 1 report:
`0x0`/`0x21f300` and `0x21f300`/`0x7c990` in both); the new sections sit between `.text$a1` and `.text$di`, so
everything from `.text$di` on (the C runtime, `brimir-jit`, the bridge, the libretro API) is 202 KB later than on
`master` (`.text$di` at `0x2ce510` against `0x29bc90`). In the bench only one `brimir-gpu-common` function moved. So
these cells are placement, by ruling R17's reading. Which address change causes which cell, this run cannot say; one
run cannot tell a small real cost from noise. The bench's `vf2` `unthr` was also `SLOWER` in the 2026-12-16 entry
above (+0.39 %, 5/6), against a different base.

**Not covered:**

- The Linux, Android and macOS builds keep their layout, and nothing was timed on them.
- One CPU (Ryzen 7 5700G), one GPU and driver.
- The OpenGL branch: the branch's own gate after the merge (plan 3-pre, Task 2, Step 5) checks the rally residual.

#### Tests

On the tree's build, 2026-12-17, before the gate (the Task 1 report; the tested build was `7785fad`, and `264f0dd`
changes a header comment and the check script only):

- `ctest --test-dir build -E vkhost --output-on-failure` with `BRIMIR_REQUIRE_VULKAN=1`, non-LTO tests build: all 7
  passed, `code_layout` included.
- `code_layout` passes on `264f0dd` in the LTO, the non-LTO and a `-DBRIMIR_VULKAN=OFF` build; it failed on the
  sources before the change (".text does not continue with .text$b0"), with `-DBRIMIR_CORE_CODE_SECTION=OFF`, and with
  `gpu_vulkan.h` emptied ("no .text$b1 after .text$b0").
- `brimir_tests "[gpu][vdp2][scene]"` with `BRIMIR_REQUIRE_VULKAN=1`: `test cases: 139 | 133 passed | 6 failed as
  expected` (the baseline).
- `ctest -R vkhost_vulkan` with `BRIMIR_REQUIRE_VULKAN=1`: passed (374.2 s).
- CI on `264f0dd`: run 50046470927, all 9 jobs passed.

### 2026-12-17, `feature/opengl-renderer` after the GPU code sections (`875ac8c`) against `master` (`2832f88`)

The branch after merging `master` `2832f88` (the GPU code sections, the entry above) and extending `code_layout` for
OpenGL builds (`875ac8c`). This run is stage 3's speed reference (stage 3 decision 19): the GPU driver is
32.0.32031.5009, as in the entry above.

Result: **`GATE: FAIL`**. `sw-dll-speed` and `vk-speed` failed, on `sfz3` alone. A re-timing of `sfz3` with the same
two builds after the gate did not reproduce it (below). The maintainer ruled to record both and go on, with `sfz3`
to watch in the next gates.

- The output is identical on both renderers.
- The rally `cpu` residual of the entry "after the core code section" (+0.63..+1.29 %) is gone: rally `cpu` is
  `noise` at 1x and 4x.
- `sfz3` was `SLOWER` by more than 2 % in the gate, in both checks through the DLL, in 6 of 6 rounds each.

`tools\perf\regression_gate.ps1 -Base master` from `D:\projects\Brimir`, 17:59 to 19:42 local time (104 min), exit 1,
results in `%TEMP%\opencode\gate\20261217-175919`. The machine was quiet: InventorySvc stopped, Task Manager,
Spotify, Edge and WhatsApp closed, WSL not running. The builds (SHA-256 in full):

- base, commit `2832f88f2f9f995f11ab27d04e69c45b36b5e78c`, `git status --porcelain` at build: clean:
  `brimir_bench.exe` `939CF69BE720E4793974B6B787775BEAADC2B46640508ADFB1B4F9D8EAFCF45D`,
  `brimir_libretro.dll` `EBF3DECECBD33F3BDE304AC4A4BAF9D0CE605D6D9FD6C52B3C9B9BFD744E8862`,
  `brimir_vkhost.exe` `EF3895FC7C3FF9296B72D76F282EE2D2C81421FBCC9C5725420A17E7B55539F3`
- tree, commit `875ac8c0220191c65ac0a88936e0a14e99e95cce`, `git status --porcelain` at build: `?? ocr_result.json`
  (an untracked file outside the build):
  `brimir_bench.exe` `A8DE478324862AE3F1D85EBA8BF10710AF3D733391BBDA9D8B12F430BAD9A558`,
  `brimir_libretro.dll` `57694B1492C781AEAB588F2BE68677DC32BC35D5FF82FB845D15DAB0172CE546`,
  `brimir_vkhost.exe` `2A417D9FBD584E0AFFA95BBC84A0B2EF1E0451E8C348DE84E4F380D869CB4084`

Machine: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver 32.0.32031.5009), Balanced power plan; every
timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority. No used run started above the 5 % load limit.

From the run's `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- sw-dll-speed: FAIL (sfz3 1 total 3.52 %; sfz3 1 cpu 3.52 %; gpu_measure.ps1 exit 1: FAILED: SLOWER by 2 % or more:
  sfz3 1x (logs\sw-dll-speed.log))
- vk-speed: FAIL (sfz3 1 total 3.74 %; sfz3 1 cpu 3.21 %; sfz3 4 cpu 3.15 %; gpu_measure.ps1 exit 1: FAILED: SLOWER by
  2 % or more: sfz3 1x, sfz3 4x (logs\vk-speed.log))

**Software renderer, the bench** (`sw-speed`, 16 min, none rejected). Self-check (`gh`, 4 rounds): `thr` 0.04 %
[-0.33..0.29], `unthr` -0.20 % [-0.25..0.27]. The A and B columns are the median p50 ms/frame.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.11 | 5.11 | -0.04 [-0.41..0.12] | noise (4/6) | -0.26 [-0.74..-0.06] faster | 0.32 [-0.46..0.58] noise |
| gh | unthr | 6.75 | 6.76 | 0.10 [-0.32..0.53] | SLOWER (5/6) | -0.28 [-0.88..0.03] faster | 0.41 [0.12..0.62] SLOWER |
| vf2 | thr | 6.81 | 6.82 | 0.07 [-2.68..0.81] | noise (3/6) | 0.08 [-0.76..0.20] noise | 0.07 [-6.58..1.70] noise |
| vf2 | unthr | 15.90 | 15.92 | 0.19 [-0.23..0.57] | noise (4/6) | -0.24 [-0.87..1.33] noise | 0.13 [0.02..0.70] SLOWER |
| sfz3 | thr | 4.86 | 4.85 | -0.22 [-1.71..0.33] | noise (4/6) | -0.09 [-1.99..0.44] noise | -0.60 [-1.01..0.00] faster |
| sfz3 | unthr | 7.40 | 7.38 | -0.33 [-3.03..0.27] | noise (4/6) | -0.12 [-0.37..0.34] noise | -0.29 [-5.05..0.39] noise |

**Software renderer through the DLL** (`sw-dll-speed`, 7 min; one run rejected and re-run, `gh` 1x B round 6, 5.34
ms). Self-check (`gh` 1x, 4 rounds): 0.19 % [-0.43..1.28].

| case | A | B | change % [min..max] | verdict |
|---|---|---|---|---|
| gh 1x | 4.87 | 4.89 | 0.66 [0.00..1.63] | SLOWER (5/6) |
| vf2 1x | 7.17 | 7.21 | 0.38 [-0.04..1.06] | SLOWER (5/6) |
| sfz3 1x | 4.94 | 5.11 | 3.52 [2.57..4.29] | SLOWER (6/6), FAIL |

**Vulkan** (`vk-speed`, 56 min; 5 runs rejected and re-run, each more than 8 % from its cell's median: `gh` 4x A
rounds 1 and 2, `gh` 4x B rounds 1 and 2, `sfz3` 4x A round 1). Self-check (`gh`, 4 rounds): 1x `total` -0.01 %
[-0.84..0.28], `cpu` 0.41 % [-2.09..0.44]; 4x `total` 0.08 % [-0.31..0.17], `cpu` 0.47 % [-0.22..0.61]. The A and B
columns are the median `total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 7.80 | 7.70 | -0.41 [-2.88..0.23] | faster (5/6) | -0.01 [-1.01..0.28] | noise (3/6) |
| rally 4x | 12.93 | 12.92 | 0.18 [-0.41..0.59] | noise (4/6) | 0.10 [-0.82..1.24] | noise (3/6) |
| vf2 1x | 9.60 | 9.66 | 0.62 [-0.35..1.61] | SLOWER (5/6) | 0.74 [-0.45..1.85] | SLOWER (5/6) |
| vf2 4x | 23.85 | 23.87 | 0.12 [-0.28..0.29] | SLOWER (5/6) | 0.51 [-0.25..0.76] | SLOWER (5/6) |
| pdz 1x | 8.46 | 8.40 | -0.32 [-3.13..2.38] | noise (4/6) | -0.16 [-0.97..0.51] | noise (4/6) |
| pdz 4x | 11.84 | 11.88 | 0.27 [-0.48..0.70] | SLOWER (5/6) | 0.20 [-0.58..1.23] | noise (3/6) |
| burning 1x | 9.86 | 9.89 | 0.01 [-2.05..1.19] | noise (3/6) | 0.79 [0.57..0.89] | SLOWER (6/6) |
| burning 4x | 14.33 | 14.40 | 0.52 [-0.81..1.56] | noise (4/6) | 0.51 [-0.74..1.17] | SLOWER (5/6) |
| gh 1x | 7.46 | 7.46 | 0.20 [-0.45..6.22] | noise (4/6) | 0.36 [-0.56..12.85] | noise (4/6) |
| gh 4x | 10.51 | 10.52 | 0.01 [-1.16..0.38] | noise (3/6) | -0.05 [-2.07..0.52] | noise (3/6) |
| sfz3 1x | 7.46 | 7.74 | 3.74 [2.05..5.05] | SLOWER (6/6), FAIL | 3.21 [2.91..3.74] | SLOWER (6/6), FAIL |
| sfz3 4x | 11.32 | 11.53 | 1.79 [1.22..9.95] | SLOWER (6/6) | 3.15 [2.59..3.50] | SLOWER (6/6), FAIL |

#### The re-timing of `sfz3`

After the gate, 20:39 to 20:46, the same two builds (the SHA-256 above, unchanged), the machine still quiet:
`gpu_measure.ps1 -A <base bin> -B <tree bin>` with `-Api software -Games sfz3,gh` and then with `-Games sfz3 -Scales 1`
(Vulkan), 6 rounds, 1200 frames, no self-check, none rejected; results in `%TEMP%\opencode\sfz3-inv`.

| case | A | B | change % [min..max] | verdict |
|---|---|---|---|---|
| software sfz3 1x | 4.91 | 4.94 | -0.04 [-0.27..3.09] | noise (3/6) |
| software gh 1x | 4.95 | 4.92 | -0.53 [-2.99..0.98] | noise (4/6) |
| Vulkan sfz3 1x `total` | 7.53 | 7.49 | -0.76 [-2.90..2.80] | faster (5/6) |
| Vulkan sfz3 1x `cpu` | | | -0.23 [-1.05..1.04] | faster (5/6) |

#### What the result is

- **`sfz3`: not reproduced.** The same binaries gave `SLOWER` by 3.2 to 3.7 % (6/6) in the gate and `noise` or
  `faster` an hour after it. What made the gate's `sfz3` runs of B slower is not known. It held through two
  consecutive checks (18:40 to 19:42), on both renderers, and spared the other games of the same runs. The
  re-timing had no self-check and only one pass per renderer, so it shows the slowdown does not occur reliably, not
  that it can never occur.
- **What was ruled out:** the SH-2 JIT (off by default in the DLL), the 4 MB cartridge of `sfz3` (the bench inserts it
  too, through `CoreWrapper::LoadGame`), and the C runtime's `memcpy`, `memmove`, `memset` and `memcmp`, which are at
  the same offsets in both DLLs as in the clean gate "after the core code section" (`0x3DB020` on `master`, `0x3ED3C0`
  on the branch). In the DLL `.text$a0` is `0x21F300` bytes in both; the branch's `.text$a1` is `0x130` bytes larger
  (as at the last merge), so everything after it moves.
- **The rally residual is gone:** rally `cpu` -0.01 % (1x) and 0.10 % (4x), `noise`. The GPU libraries' code no longer
  moves when the OpenGL code grows, as 3-pre intended.
- **`SLOWER` below 2 %:** Vulkan `vf2` (`cpu` +0.51 and +0.74 %), `burning` (`cpu` +0.79 and +0.51 %), `pdz` 4x
  (`total` +0.27 %); DLL software `gh` (+0.66 %) and `vf2` (+0.38 %); bench `gh` `unthr` (+0.10 %). Their cause is not
  shown; the output is identical, and the branch's code after `.text$a1` sits at other addresses than `master`'s.
- **Watch:** `sfz3` in the next gates of stage 3. A repeat there, against this reference, is the case to profile.

#### Tests

The merge `0f1c571` and `875ac8c`, before the gate, non-LTO builds:

- `ctest --test-dir build -E vkhost --output-on-failure` with `BRIMIR_REQUIRE_VULKAN=1`: 8 of 8 passed.
- `ctest --test-dir build-novk -E vkhost --output-on-failure` with `BRIMIR_REQUIRE_GL=1`: 6 of 6 passed.
- `ctest -R vkhost_vulkan` with `BRIMIR_REQUIRE_VULKAN=1`: passed (358 s).
- `ctest -R vkhost_opengl` with `BRIMIR_REQUIRE_GL=1`: passed in `build` (59 s) and `build-novk` (54 s).
- `brimir_tests "[gpu][vdp2][scene]"`: with `BRIMIR_REQUIRE_VULKAN=1` `139 | 133 passed | 6 failed as expected`; with
  `BRIMIR_SCENE_API=gl` `139 | 108 passed | 25 skipped | 6 failed as expected`.
- `Invoke-Pester tools/perf/tests`: `Passed: 161 Failed: 0`.
- WSL GCC 14, OpenGL only: `ctest -R vkhost_opengl` with `LIBGL_ALWAYS_SOFTWARE=1`: passed (73 s).
- `code_layout` passes in `build`, `build-novk` and the LTO build; the OpenGL library's code is in `.text$mn` in every
  map.

CI run 50110558765 on `875ac8c` was green (the macOS job re-run once: no runner).

### 2026-12-19, `feature/opengl-renderer` stage 3b (`b4d68c3`) against `master` (`2832f88`)

Stage 3b of the OpenGL renderer: with `brimir_renderer = opengl` VDP1 runs on the GPU in a frontend. The branch's
diff against `master` is the OpenGL renderer (stages 2 and 3); its changes since the entry "after the GPU code
sections" are in `src/gpu/gl`, `src/libretro`, `src/gpu/common` (the VDP1 statistics lines, now formatted by one
function for both APIs) and `tools/vkhost`; nothing under `src/core`, `src/bridge`, `src/gpu/vdp*` or the Vulkan back
halves. `2832f88` is `master`, the same base as that entry. The GPU driver is 32.0.32031.5009, stage 3's reference
(decision 19).

Result: **`GATE: PASS`** at the default parameters, in the second of two runs. Run 1 ended `GATE: FAIL` only because
the Vulkan timing was not measured (its self-check failed while Windows Update's installer service was active).

- The output is identical on both renderers, in both runs.
- **`sfz3` did not repeat** the slowdown of the 2026-12-17 reference (3.2 to 3.7 %, 6/6, in both checks through the
  DLL): `sw-dll-speed` `noise` in both runs (0.08 and -0.01 %), Vulkan 1x `cpu` 0.33 % `SLOWER` (5/6) and `total`
  `noise`, 4x `noise`. It was not profiled.
- Below the limit, consistent slowdowns of 0.1 to 1.0 % in a few cells (listed under "What the result is").

`tools\perf\regression_gate.ps1 -Base master` from `D:\projects\Brimir` with
`BRIMIR_PERF_RECORDS=D:\projects\Brimir\docs\superpowers\records\2026-11-11-perf-recon`. The machine was quiet:
InventorySvc and CompatTelRunner stopped; Spotify, Edge, WhatsApp, Task Manager, RetroArch and WSL closed (an idle
SpotifyLauncher and WhatsApp.Root left, using no CPU); the maintainer not using the PC. Both runs compared the same
two builds (SHA-256 in full):

- base, commit `2832f88f2f9f995f11ab27d04e69c45b36b5e78c`, `git status --porcelain` at build: clean (the build of the
  2026-12-17 entry, reused):
  `brimir_bench.exe` `939CF69BE720E4793974B6B787775BEAADC2B46640508ADFB1B4F9D8EAFCF45D`,
  `brimir_libretro.dll` `EBF3DECECBD33F3BDE304AC4A4BAF9D0CE605D6D9FD6C52B3C9B9BFD744E8862`,
  `brimir_vkhost.exe` `EF3895FC7C3FF9296B72D76F282EE2D2C81421FBCC9C5725420A17E7B55539F3`
- tree, commit `b4d68c3eee5e146e0b20b4788126ca5c8379d6ab`, `git status --porcelain` at build: `?? ocr_result.json`
  (an untracked file outside the build; the build of "Stage 3 OpenGL speed" below, reused):
  `brimir_bench.exe` `F00C6C4D45AE40892172DCBB8559A5891FB6919D379B319ED48CDEF598D54A7F`,
  `brimir_libretro.dll` `4DD6FDBF7BC4DF4E87F699A2D558FFCCAEFBBB230BFCBFBE8D186CAAA6E79F66`,
  `brimir_vkhost.exe` `371756B9085FB29034C5B4DC06A08E953EC73C4C3F48B226DD05D141BD786616`

Machine: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver 32.0.32031.5009), Balanced power plan; every
timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority.

#### Run 1: `GATE: FAIL`, the Vulkan timing not measured

13:32 to 14:24 local time (52 min), exit 1, results in `%TEMP%\opencode\gate\20261219-133255`. From its `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- sw-dll-speed: pass (3 cases, none SLOWER by 2 % or more in total or cpu)
- vk-speed: NOT MEASURED (the self-check failed; gpu_measure.ps1 exit 3: SELF-CHECK FAILED: A vs A paired spread
  6.58 % > 3 % (total or cpu): the machine is too noisy to measure (logs\vk-speed.log))

The self-check of `vk-speed` (the base against itself on `gh`, 4 rounds) had `gh` 1x `cpu` spread 6.58 % and `total`
4.81 %, from one run (round 2, A at 5.393 ms `cpu` against 5.054 to 5.137 for the other seven), and `gh` 4x `cpu`
3.33 %, with one run of round 2 that waited 39 s for a quiet machine. No run started above the 5 % load limit. In
those minutes (14:21 to 14:22) the System log shows the Windows Modules Installer service (Windows Update) switched
to automatic start and back twice. A check that was not measured is not a pass; no limit was changed, and the gate
was run again. Its other timing checks: `sw-speed` `SLOWER` below 2 % in `gh` `thr` (p50 0.26 %, 6/6) and
`vf2` `thr` (0.46 %, 6/6), the rest `noise` or `faster`; `sw-dll-speed` `noise` in all three games (`gh` -0.03 %,
`vf2` 0.59 %, `sfz3` 0.08 %).

#### Run 2: `GATE: PASS`

14:25 to 16:09 (104 min), exit 0, results in `%TEMP%\opencode\gate\20261219-142524`. From its `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- sw-dll-speed: pass (3 cases, none SLOWER by 2 % or more in total or cpu)
- vk-speed: pass (12 cases, none SLOWER by 2 % or more in total or cpu)

`GATE: PASS`. Its `gate.md` names no parameter that is not at its default. The builds were reused (seconds),
`sw-output` 2 min, `vk-output` 20 min, `sw-speed` 17 min, `sw-dll-speed` 7 min, `vk-speed` 58 min. No used run
started above the 5 % load limit; the highest load sampled before a run was 3.8 %, the longest wait for a quiet
machine 3 s.

**Software renderer, the bench** (`sw-speed`; one run rejected and re-run, `vf2` `unthr` B round 5, 19.64 ms).
Self-check (`gh`, 4 rounds): `thr` 0.04 % [-0.12..0.41], `unthr` 0.13 % [-0.18..1.21]. The A and B columns are the
median p50 ms/frame.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.15 | 5.17 | 0.40 [0.29..1.87] | SLOWER (6/6) | 0.15 [-0.09..2.95] SLOWER | 0.49 [0.12..5.29] SLOWER |
| gh | unthr | 6.82 | 6.82 | -0.03 [-0.21..0.35] | noise (3/6) | -0.39 [-0.77..0.32] faster | 0.16 [0.00..0.41] SLOWER |
| vf2 | thr | 6.86 | 6.88 | 0.20 [-0.49..0.57] | SLOWER (5/6) | 0.38 [0.00..1.19] SLOWER | -0.03 [-1.01..0.99] noise |
| vf2 | unthr | 16.08 | 16.10 | 0.12 [-0.25..1.32] | noise (4/6) | 0.16 [-2.39..1.50] noise | 0.17 [-0.10..1.52] noise |
| sfz3 | thr | 4.89 | 4.90 | 0.29 [-0.41..0.47] | SLOWER (5/6) | 0.41 [-0.29..0.70] SLOWER | -0.09 [-0.88..0.25] noise |
| sfz3 | unthr | 7.45 | 7.46 | 0.10 [-0.73..0.31] | noise (3/6) | 0.18 [-1.44..0.33] noise | 0.20 [-1.48..0.38] noise |

**Software renderer through the DLL** (`sw-dll-speed`; none rejected). Self-check (`gh` 1x, 4 rounds): 0.79 %
[-1.33..1.11].

| case | A | B | change % [min..max] | verdict |
|---|---|---|---|---|
| gh 1x | 4.91 | 4.95 | 1.00 [-0.55..1.91] | SLOWER (5/6) |
| vf2 1x | 7.21 | 7.26 | 0.60 [-0.01..1.32] | SLOWER (5/6) |
| sfz3 1x | 4.96 | 4.99 | -0.01 [-0.76..1.84] | noise (3/6) |

**Vulkan** (`vk-speed`; none rejected). Self-check (`gh`, 4 rounds): 1x `total` 0.24 % [-0.43..0.55], `cpu` -0.13 %
[-0.24..0.91]; 4x `total` 0.11 % [-0.32..1.08], `cpu` -0.11 % [-0.50..2.45]. The A and B columns are the median
`total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 9.36 | 9.37 | 0.20 [-0.18..1.27] | SLOWER (5/6) | -0.12 [-0.48..1.23] | noise (4/6) |
| rally 4x | 13.27 | 13.28 | 0.19 [-0.10..0.51] | SLOWER (5/6) | 0.21 [-0.24..0.90] | noise (4/6) |
| vf2 1x | 11.18 | 11.25 | 0.55 [-0.65..1.54] | noise (4/6) | 0.49 [-0.52..1.61] | SLOWER (5/6) |
| vf2 4x | 24.03 | 24.08 | 0.21 [0.02..0.60] | SLOWER (6/6) | 0.51 [0.20..1.39] | SLOWER (6/6) |
| pdz 1x | 9.94 | 10.00 | 0.24 [-0.04..0.98] | SLOWER (5/6) | 0.15 [-0.50..1.45] | noise (4/6) |
| pdz 4x | 12.61 | 12.64 | 0.32 [-0.89..0.79] | noise (3/6) | -0.11 [-2.64..0.80] | noise (4/6) |
| burning 1x | 11.41 | 11.45 | 0.37 [-0.05..0.97] | SLOWER (5/6) | -0.01 [-0.09..0.85] | noise (3/6) |
| burning 4x | 14.91 | 15.02 | 0.38 [-0.85..1.99] | noise (4/6) | 0.29 [-0.02..0.46] | SLOWER (5/6) |
| gh 1x | 9.00 | 8.98 | 0.12 [-0.21..0.40] | noise (3/6) | -0.02 [-0.16..0.44] | noise (3/6) |
| gh 4x | 11.45 | 11.46 | -0.00 [-1.41..0.79] | noise (3/6) | 0.05 [-1.10..0.96] | noise (3/6) |
| sfz3 1x | 9.18 | 9.17 | 0.10 [-0.16..0.46] | noise (4/6) | 0.33 [-0.15..1.08] | SLOWER (5/6) |
| sfz3 4x | 12.12 | 12.12 | -0.11 [-0.93..0.59] | noise (4/6) | 0.17 [-0.44..0.69] | noise (4/6) |

The base binary's Vulkan `total` is 1.5 to 1.7 ms (1x) and 0.2 to 0.9 ms (4x) above the 2026-12-17 entry's (`gh` 1x
A 9.00 against 7.46 ms): the drift of the Vulkan host's wait for the GPU also seen in "Stage 3 OpenGL speed" below,
where `cpu` held. A and B are compared within one table only.

#### What the result is

- **`sfz3`: not repeated.** Against the 2026-12-17 reference, both checks through the DLL are within the noise or
  below 0.4 % in both runs (above). The watch of that entry is answered for this gate; nothing was profiled.
- **`SLOWER` below 2 %** (plan 2a ruling R9: listed and explained):
  - Vulkan: `vf2` `cpu` +0.49 % (1x) and +0.51 % (4x), and `burning` 4x `cpu` +0.29 %, as in the 2026-12-17 entry
    (`vf2` +0.74 and +0.51 %, `burning` +0.79 and +0.51 %); `sfz3` 1x `cpu` +0.33 %; `total` +0.19 to +0.37 % in
    `rally`, `vf2` 4x, `pdz` 1x and `burning` 1x, with `cpu` `noise` in all of those but `vf2` 4x.
  - Software through the DLL: `gh` +1.00 % and `vf2` +0.60 % (5/6 each); in run 1 the same binaries gave `noise`
    (-0.03 and 0.59 %), so only `vf2`'s size repeats. The 2026-12-17 entry had `gh` +0.66 and `vf2` +0.38 %.
  - The bench: p50 `gh` `thr` +0.40 %, `vf2` `thr` +0.20 %, `sfz3` `thr` +0.29 %; in run 1 `gh` `thr` +0.26 % and
    `vf2` `thr` +0.46 %, `sfz3` `thr` `noise`.
  - What is known of their cause: the output is identical. Of the code a software or Vulkan frame runs, the branch
    changes `libretro.cpp` (the renderer selection, beside the OpenGL paths), `libretro_vulkan.cpp` and
    `vulkan_vdp_renderer.cpp`; stage 3b's own changes there are the shared VDP1 statistics formatter (called at a
    detach, not per frame) and the moved `vdp1_mode_requested()`. The core's code sits at its fixed place; the code
    after `.text$a1` (the C runtime, the frontend) sits at other addresses than `master`'s because the branch's DLL
    carries the OpenGL renderer. The same cells (Vulkan `vf2` and `burning` `cpu`, DLL `gh` and `vf2`) leaned the
    same way, by similar sizes, in the previous gate of this branch. A placement effect fits that; it is not shown,
    and part of it could be real.

#### Tests

On `b4d68c3`, 2026-12-19, after the gate (the dev builds up to date before the timed runs):

- `ctest --test-dir build --output-on-failure` with `BRIMIR_REQUIRE_VULKAN=1` and `BRIMIR_REQUIRE_GL=1`: `100% tests
  passed out of 12` (`brimir_vkhost_vulkan` 392 s, `brimir_vkhost_opengl` 74 s; 1753 s in all).
- `ctest --test-dir build-novk --output-on-failure` with `BRIMIR_REQUIRE_GL=1`: `100% tests passed out of 9`
  (`brimir_vkhost_opengl` 63 s).
- WSL GCC 14, OpenGL only (`~/brimir-gl-build`, Mesa 25.2.8 llvmpipe): `ctest -R "gl|vkhost_opengl"` with
  `BRIMIR_REQUIRE_GL=1 LIBGL_ALWAYS_SOFTWARE=1`: `100% tests passed, 0 tests failed out of 4` (`brimir_vkhost_opengl`
  115 s).

CI run 50504234088 on `b4d68c3` was green (10 jobs, first try).

### 2026-12-21, `feature/opengl-renderer` stage 4a (`6e60137`) against `master` (`2832f88`)

Stage 4a of the OpenGL renderer: Internal Resolution 2x to 4x on OpenGL (VDP2 at the internal resolution, the frame
output at N x and its live changes). Its 14 commits (`a392052..6e60137`, 45 files) change `src/gpu/gl`,
`src/libretro`, `tools/vkhost` and `tests`, and outside the build `.github/workflows/ci.yml`, `README.md`,
`tools/README.md` and `tools/android/TEST-GUIDE.md`; nothing under `src/core`, `src/bridge`, `src/gpu/common`,
`src/gpu/vdp*`, the shaders or the Vulkan back halves. `2832f88` is `master`, the base of the two entries above. The
GPU driver is 32.0.32031.5009, stage 3's reference (decision 19).

Result: **`GATE: PASS`, composed from runs on identical binaries** (ruling R-4a-3, below). No single run passed
every check: run 1, at the defaults, ended `GATE: FAIL` (`sw-dll-speed` failed on `sfz3` alone, `vk-speed` was not
measured); the two timing checks it did not pass were run again, alone and at their defaults, and passed.

- The output is identical on both renderers (run 1).
- **`sfz3` through the DLL** failed in run 1 (+3.90 %, 6/6) and was 3.54 % *faster* (6/6) in run C, with the same
  files. The base DLL is the one of the 2026-12-17 and 2026-12-19 entries; in run C it was the slow one. This answers
  the 2026-12-17 entry's watch: the slowdown is not the branch's code (see "The `sfz3` evidence").
- Below the limit, consistent slowdowns of 0.1 to 1.4 % in a few Vulkan and bench cells (listed under "What the
  result is").

`tools\perf\regression_gate.ps1 -Base master` from `D:\projects\Brimir`, five runs, results under
`%TEMP%\opencode\gate\` (logs also in `%TEMP%\opencode\4a-t11`). Every run compared the same two builds (SHA-256 in
full; each run's `gate.md` and `provenance.json` give the same):

- base, commit `2832f88f2f9f995f11ab27d04e69c45b36b5e78c`, `git status --porcelain` at build: clean (the build of the
  2026-12-17 entry, reused from `%TEMP%\opencode\perf-base-2832f88\build-lto`):
  `brimir_bench.exe` `939CF69BE720E4793974B6B787775BEAADC2B46640508ADFB1B4F9D8EAFCF45D`,
  `brimir_libretro.dll` `EBF3DECECBD33F3BDE304AC4A4BAF9D0CE605D6D9FD6C52B3C9B9BFD744E8862`,
  `brimir_vkhost.exe` `EF3895FC7C3FF9296B72D76F282EE2D2C81421FBCC9C5725420A17E7B55539F3`
- tree, commit `6e60137bc02c9cbb7398c0f179b6c203060b6655`, `git status --porcelain` at build: `?? ocr_result.json`
  (an untracked file outside the build; built by run 1 in `D:\projects\Brimir\build-lto`, reused by the others):
  `brimir_bench.exe` `97CD025A26F74BD482CB376626B8AA4345AD29356298361109C9EFC7512366E7`,
  `brimir_libretro.dll` `6E7161EC97A26DC0DEE48C85571AD824D38C9EA89D100BAF86B059AB24DED399`,
  `brimir_vkhost.exe` `1CD6EDA4B564B1E529086065F6ADA8BC3BBAE18AC40083124D2D287A63D347B9`

Machine: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver 32.0.32031.5009), Balanced power plan; every
timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority. No used run started above the 5 % load limit.
InventorySvc was found running at the time of run 1; the maintainer stopped it again (confirmed `Stopped`) before run
B, and the machine was idle on inspection then.

| run | results | time (local) | parameters | sw-output | vk-output | sw-speed | sw-dll-speed | vk-speed | gate |
|---|---|---|---|---|---|---|---|---|---|
| 1 | `20261220-222713` | 12-20 22:27 to 23:20 | defaults | pass | pass | pass | FAIL (`sfz3` +3.90 %) | NOT MEASURED (4.39 %) | FAIL |
| A | `20261220-232249` | 12-20 23:22 to 23:31 | `-Skip sw-output,vk-output,sw-speed -VkGames sfz3,gh -VkScales 1` | skipped | skipped | skipped | NOT MEASURED (3.10 %) | pass, reduced | FAIL |
| B | `20261221-042945` | 12-21 04:29 to 04:31 | `sw-dll-speed` only, defaults | skipped | skipped | skipped | NOT MEASURED (3.29 %) | skipped | FAIL |
| C | `20261221-043142` | 12-21 04:31 to 04:38 | `sw-dll-speed` only, defaults | skipped | skipped | skipped | pass | skipped | INCOMPLETE |
| D | `20261221-043920` | 12-21 04:39 to 05:36 | `vk-speed` only, defaults | skipped | skipped | skipped | skipped | pass | INCOMPLETE |

The percentages in brackets are the self-check's A vs A paired spread (the limit is 3 %).

#### Run 1: `GATE: FAIL`, `sfz3` through the DLL

22:27 to 23:20 local time (54 min by its `gate.md`), exit 1. From its `gate.md`:

- sw-output: pass (18 window x mode pairs identical)
- vk-output: pass (51 cases identical)
- sw-speed: pass (6 cases, none SLOWER by 2 % or more in p50)
- sw-dll-speed: FAIL (sfz3 1 total 3.9 %; sfz3 1 cpu 3.9 %; gpu_measure.ps1 exit 1: FAILED: SLOWER by 2 % or more:
  sfz3 1x (logs\sw-dll-speed.log))
- vk-speed: NOT MEASURED (the self-check failed; gpu_measure.ps1 exit 3: SELF-CHECK FAILED: A vs A paired spread
  4.39 % > 3 % (total or cpu): the machine is too noisy to measure (logs\vk-speed.log))

**Software renderer, the bench** (`sw-speed`, 17 min; one run rejected and re-run, `gh` `thr` B round 1, 5.75 ms).
Self-check (`gh`, 4 rounds): `thr` 0.18 % [-0.20..0.83], `unthr` 0.46 % [-0.79..0.59]. The A and B columns are the
median p50 ms/frame.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.12 | 5.14 | 0.29 [-0.18..0.74] | noise (4/6) | -0.02 [-0.53..0.47] noise | 1.07 [0.46..1.28] SLOWER |
| gh | unthr | 6.80 | 6.78 | -0.20 [-0.28..0.55] | faster (5/6) | -0.36 [-0.45..0.78] faster | -0.07 [-0.20..0.18] noise |
| vf2 | thr | 6.85 | 6.84 | -0.20 [-0.67..0.20] | noise (4/6) | -0.76 [-1.41..-0.61] faster | -0.21 [-1.16..0.85] noise |
| vf2 | unthr | 15.98 | 15.95 | 0.09 [-0.76..0.18] | noise (4/6) | -0.07 [-1.21..0.65] noise | 0.10 [-0.45..0.54] noise |
| sfz3 | thr | 4.87 | 4.88 | 0.09 [-0.35..0.84] | SLOWER (5/6) | 0.07 [-0.46..0.85] noise | -0.06 [-0.32..1.21] noise |
| sfz3 | unthr | 7.40 | 7.42 | 0.14 [-0.08..0.77] | SLOWER (5/6) | 0.06 [-0.15..1.07] noise | 0.27 [0.02..0.82] SLOWER |

**Software renderer through the DLL** (`sw-dll-speed`, 7 min; none rejected). Self-check (`gh` 1x, 4 rounds): 0.78 %
[-1.05..1.58], spread 2.64 %.

| case | A | B | change % [min..max] | verdict |
|---|---|---|---|---|
| gh 1x | 4.93 | 4.90 | -0.73 [-1.99..0.88] | noise (4/6) |
| vf2 1x | 7.22 | 7.21 | -0.22 [-0.75..0.21] | noise (4/6) |
| sfz3 1x | 4.94 | 5.12 | 3.90 [2.89..4.37] | SLOWER (6/6), FAIL |

`sfz3`'s runs (ms/frame, rounds 1 to 6): A 4.916 4.913 4.915 4.977 4.969 4.992; B 5.104 5.110 5.105 5.121 5.186
5.188. Every B above every A.

**Vulkan** (`vk-speed`): not measured. The self-check's `gh` 1x `cpu` spread was 4.39 % [-0.52..3.87] and `total`
3.42 %, from one run (round 2, B at 5.183 ms `cpu` against 4.972 to 5.001 for the other seven); `gh` 4x passed
(spread at most 1.55 %).

#### Runs A and B: `sw-dll-speed` not measured

Run A (23:22 to 23:31, 9 min, exit 1) timed `sw-dll-speed` and a reduced `vk-speed` (`sfz3` and `gh` at 1x). The
`sw-dll-speed` self-check failed (spread 3.10 %, `gh` 1x [-1.54..1.56], no single outlier). The reduced `vk-speed`
passed (self-check `total` 0.39 % [0.08..0.86], `cpu` -0.46 % [-0.71..-0.12]); it is not the bar (its `gate.md` marks
it `reduced`), and it is recorded for `sfz3`:

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| sfz3 1x | 8.83 | 8.66 | -2.01 [-2.19..-1.43] | faster (6/6) | -3.28 [-3.69..-3.11] | faster (6/6) |
| gh 1x | 8.51 | 8.49 | -0.21 [-0.91..0.52] | noise (4/6) | -0.06 [-0.56..0.12] | noise (3/6) |

Run B (2026-12-21, 04:29 to 04:31, exit 1), after InventorySvc was stopped: `sw-dll-speed` alone, the self-check
failed again (spread 3.29 %, `gh` 1x [-1.46..1.83]; round 1's B at 5.017 ms against 4.865 to 4.943 for the other
seven). A check that was not measured is not a pass; no limit was changed, and the check was run again.

#### Run C: `sw-dll-speed` pass

04:31 to 04:38 (7 min), exit 3 (`GATE: INCOMPLETE`, the other checks skipped), at the defaults. From its `gate.md`:
`sw-dll-speed: pass (3 cases, none SLOWER by 2 % or more in total or cpu)`. None rejected. Self-check (`gh` 1x, 4
rounds): -0.78 % [-1.74..1.25], spread 2.99 %, just inside the limit.

| case | A | B | change % [min..max] | verdict |
|---|---|---|---|---|
| gh 1x | 4.92 | 4.90 | -0.43 [-0.89..0.90] | noise (4/6) |
| vf2 1x | 7.21 | 7.21 | -0.06 [-0.72..0.67] | faster (5/6) |
| sfz3 1x | 5.15 | 4.98 | -3.54 [-3.68..-2.47] | faster (6/6) |

`sfz3`'s runs (ms/frame, rounds 1 to 6): A 5.137 5.169 5.170 5.107 5.099 5.185; B 4.979 4.987 4.986 4.919 4.973
4.998. Every A above every B: run 1 mirrored.

#### Run D: `vk-speed` pass

04:39 to 05:36 (57 min), exit 3 (`GATE: INCOMPLETE`, the other checks skipped), at the defaults. From its `gate.md`:
`vk-speed: pass (12 cases, none SLOWER by 2 % or more in total or cpu)`. 8 runs rejected and re-run, each more than 8
% from its cell's median (`rally` 1x A and B rounds 1 and 2, `gh` 4x A and B rounds 1 and 2, all faster than the
rest). Self-check (`gh`, 4 rounds): 1x `total` 1.39 % [-0.62..2.38], `cpu` -0.16 % [-0.18..0.28]; 4x `total` -0.12 %
[-0.20..0.97], `cpu` -0.37 % [-0.49..1.39]. The A and B columns are the median `total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 8.39 | 8.38 | -0.04 [-0.60..0.59] | noise (4/6) | 0.60 [0.47..0.78] | SLOWER (6/6) |
| rally 4x | 12.89 | 12.90 | 0.15 [-0.51..0.34] | SLOWER (5/6) | 0.11 [-0.54..0.69] | noise (3/6) |
| vf2 1x | 10.24 | 10.22 | 0.08 [-0.96..2.04] | noise (3/6) | -0.38 [-0.79..0.06] | faster (5/6) |
| vf2 4x | 23.48 | 23.44 | -0.11 [-0.39..0.24] | noise (3/6) | -0.27 [-0.78..0.52] | noise (3/6) |
| pdz 1x | 9.00 | 8.98 | 0.13 [-0.67..0.48] | noise (4/6) | -0.29 [-0.85..0.47] | noise (4/6) |
| pdz 4x | 12.22 | 12.28 | 0.31 [0.14..0.96] | SLOWER (6/6) | 0.05 [-0.59..0.70] | noise (4/6) |
| burning 1x | 10.19 | 10.36 | 1.11 [0.02..1.73] | SLOWER (6/6) | 1.08 [0.57..2.49] | SLOWER (6/6) |
| burning 4x | 14.42 | 14.51 | 0.59 [0.26..1.44] | SLOWER (6/6) | 1.35 [1.08..1.47] | SLOWER (6/6) |
| gh 1x | 7.90 | 7.88 | 0.03 [-4.21..3.22] | noise (3/6) | 0.24 [-0.32..0.32] | SLOWER (5/6) |
| gh 4x | 11.27 | 11.27 | -0.07 [-0.42..0.39] | noise (3/6) | 0.21 [-0.73..1.09] | noise (3/6) |
| sfz3 1x | 8.27 | 8.03 | -2.61 [-9.79..-1.01] | faster (6/6) | -3.91 [-4.34..-3.30] | faster (6/6) |
| sfz3 4x | 12.14 | 11.96 | -1.39 [-2.71..-0.87] | faster (6/6) | -3.30 [-7.35..-2.09] | faster (6/6) |

#### Ruling R-4a-3: the gate composed from runs on identical binaries

The controller's ruling: the stage 4a gate is recorded as **`PASS`**, composed from `sw-output`, `vk-output` and
`sw-speed` of run 1, `sw-dll-speed` of run C and `vk-speed` of run D. Why:

- The checks are independent of each other, and the binaries are byte-identical throughout (the SHA-256 above, the
  same in every run's `gate.md`); each check composed here ran at its defaults and passed whole.
- Run 1's `sfz3` failure is shown not to belong to the code: with the same files, `sfz3` through the DLL is bimodal
  per session, and the sign of the change flips between sessions (below).
- This matches the 2026-12-17 entry (+3.52 %, not reproduced an hour later with the same binaries) and stage 3b's
  `noise`. The bench, which links the same core without the DLL, never shows it.

#### The `sfz3` evidence

`sfz3` 1x through the DLL, the software renderer, in every gate against the base DLL `EBF3DECE...` (median ms/frame):

| when | tree | A | B | change % [min..max] | verdict |
|---|---|---|---|---|---|
| 2026-12-17 gate | `875ac8c` | 4.94 | 5.11 | 3.52 [2.57..4.29] | SLOWER (6/6), FAIL |
| 2026-12-17 re-timing | `875ac8c` | 4.91 | 4.94 | -0.04 [-0.27..3.09] | noise (3/6) |
| 2026-12-19 run 2 | `b4d68c3` | 4.96 | 4.99 | -0.01 [-0.76..1.84] | noise (3/6) |
| 2026-12-20 run 1 | `6e60137` | 4.94 | 5.12 | 3.90 [2.89..4.37] | SLOWER (6/6), FAIL |
| 2026-12-21 run C | `6e60137` | 5.15 | 4.98 | -3.54 [-3.68..-2.47] | faster (6/6) |

- A session's runs of one DLL sit at about 4.94 or at about 5.13 ms, not between: in run 1 A 4.91 to 4.99 and B 5.10
  to 5.19; in run C A 5.10 to 5.19 and B 4.92 to 5.00. Both DLLs have been seen in both modes: the base DLL was fast
  in every earlier session above and slow in run C.
- `gh` and `vf2` of the same runs do not move with it (within 0.8 % in both runs).
- Through Vulkan `sfz3` `cpu` flips too, by a similar size: +3.21 % (1x) and +3.15 % (4x) in the 2026-12-17 gate,
  -3.28 % (run A), -3.91 % and -3.30 % (run D) here; `noise` or below 0.4 % in between.
- The likely mechanism, a hypothesis not tested: the DLL's load address under ASLR, which Windows keeps for an image
  while its section stays cached, so every run of a session loads the DLL at the same address, and a new session may
  draw another one. Nothing was profiled.

#### What the result is

- **`sfz3`: not the code.** The watch of the 2026-12-17 entry is answered: the slowdown repeated (run 1) and then
  reversed (run C) with the same binaries.
- **`SLOWER` below 2 %** (plan 2a ruling R9: listed and explained), in the checks composed:
  - Vulkan (run D): `burning` 1x `total` +1.11 % and `cpu` +1.08 %, 4x `total` +0.59 % and `cpu` +1.35 % (6/6 each);
    `rally` 1x `cpu` +0.60 % (6/6); `pdz` 4x `total` +0.31 % (6/6); `rally` 4x `total` +0.15 % and `gh` 1x `cpu`
    +0.24 % (5/6). `burning` `cpu` leaned the same way in the two gates before (+0.79 and +0.51 % on 2026-12-17, 4x
    +0.29 % on 2026-12-19), smaller there; `vf2` `cpu`, which leaned with it, is `faster` or `noise` here.
  - Software through the DLL (run C): none.
  - The bench (run 1): p50 `sfz3` `thr` +0.09 % and `unthr` +0.14 % (5/6); `gh` `thr` other +1.07 % (6/6) with its
    p50 `noise`.
  - What is known of their cause: the output is identical. Stage 4a's changes that a software or Vulkan run passes
    through are in `libretro.cpp` (the option routing and the internal resolution's log line, at content load and at
    an option change, not per frame); the rest is OpenGL-only code, and `tools/vkhost`'s changes are on its OpenGL
    side and in the compares. The core's code sits at its fixed place: in the DLL `.text$a0` is `0x21F300` bytes in
    both; the branch's `.text$a1` is `0x130` bytes larger (as since the 2026-12-17 entry), so the code after
    `.text$a1` (the GPU sections, the C runtime, the frontend) sits at other addresses than `master`'s (`memcpy` at
    `0x3FA3E0` against `0x3DB020`), and the branch's DLL carries the OpenGL renderer. A placement effect fits that; it
    is not shown, and part of it could be real.

#### Follow-up for stage 4

- Investigate the `sfz3` bimodality through the DLL (both renderers): confirm or rule out the load address.
- Decide whether `sw-dll-speed` (and `vk-speed`) need a guard against it, for example re-running a `sfz3` failure
  once, as the self-check is, or alternating copies of each DLL per round so that one session covers more than one
  load address.
- Settled in stage 4b: the gate re-measures a lone game's slowdown on fresh copies at varied bases, by the median and,
  after the stage 4b review, the lower quartiles (`tools/perf/README.md`).
- Stage 4b's re-measure (`sfz3` 1x) showed the flip on one side only: A slow in 5 of 11 runs, B in none, 4 of A's 5
  slow runs with 3 spacers; the load-address hypothesis is weakened (the stage 4b gate entry, "The re-measure of
  `sfz3`"). The mechanism stays an investigation item.

#### Tests

2026-12-20, before the gate (logs in `%TEMP%\opencode\4a-t11`):

- `ctest --test-dir build`: `100% tests passed out of 13` (`brimir_vkhost_vulkan` 362 s, `brimir_vkhost_opengl`
  153 s, `code_layout` passed; 2014 s in all).
- `ctest --test-dir build-novk`: `100% tests passed out of 10` (`brimir_vkhost_opengl` 138 s, `code_layout` passed).
- WSL, OpenGL only (`~/brimir-gl-build`): `100% tests passed, 0 tests failed out of 5` (the four GL suites and
  `brimir_vkhost_opengl`, 368 s).
- The Pester tests of `tools/perf`: `Passed: 164 Failed: 0`.

CI on `6e60137` was green, first try: run 50693372318 (`CI`, 10 jobs) and run 50693372361 (`libretro buildbot`, 5
jobs).

### 2026-12-22, `feature/opengl-renderer` stage 4b (`632b917`) against `master` (`2832f88`)

Stage 4b of the OpenGL renderer: VDP1 upscaling on OpenGL (the VDP1 back half at N x, VDP2's N x sprite layers, the
renderer's hooks, the shared N x statistics line, GL timestamps for `--probe`), and the gate's guard against the
`sfz3` flip (R-4b-2). Its 21 commits (`ddad30c..632b917`, 54 files) change `src/gpu/gl`, `src/libretro`,
`tools/vkhost`, `tools/perf` and `tests`, and outside the build `.github/workflows/ci.yml`, `README.md` and
`tools/README.md`. Code a Vulkan or software run passes through: `src/gpu/vdp1/vdp1_nx_path.hpp` (plan 4b decision
2: `OverwriteKey` and `ClassifyNx` moved out of `vdp1_vulkan_backend.*` as `inline` functions; `ClassifyNx` stays in
`.text$b1`, which `code_layout` checks), `gpu/common/vdp1_sync_summary.*` and `libretro_vulkan.cpp` (the shared N x
statistics line, Vulkan's text byte for byte, logged once per run) and `libretro.cpp` (the probe switch, at load).
Nothing under
`src/core`, `src/bridge`, the shaders, `gpu_vdp_renderer_core.*`, `vdp2_vulkan_backend.*` or `vulkan_vdp_renderer.*`.
This one gate also covers Task 2's move (ruling R-4b-1). The GPU driver is 32.0.32031.5009, stage 3's reference.

Result: **`GATE: PASS`** in one run at the defaults, exit 0, with the guard's re-measure of `vk-speed`'s `sfz3`.

- The output is identical on both renderers.
- **`vk-speed`:** `sfz3` 1x `cpu` +2.02 % (6/6) in the first measurement, a `FAIL` by 0.02 %; the gate re-measured
  `sfz3` alone on fresh copies with varied core bases (4 distinct per side in each case, so the re-measure decides,
  R-4b-2 as narrowed): `cpu` -1.26 % at 1x and -0.49 % at 4x, `pass`. See "The re-measure of `sfz3`".
- Below the limit, consistent slowdowns of 0.1 to 1.6 % in a few Vulkan, DLL and bench cells (listed under "What the
  result is"); `burning`, watched since 4a (+1.35 % `cpu` at 4x), is +0.14 % (1x, 5/6) and +0.22 % (4x, 6/6).

`tools\perf\regression_gate.ps1 -Base master` from `D:\projects\Brimir` with `BRIMIR_PERF_RECORDS` set to the recon
records, 2026-12-22 20:04 to 22:00 (116 min), results in `%TEMP%\opencode\gate\20261222-200424` (logs also in
`%TEMP%\opencode\4b-t13`). The two builds (SHA-256 in full; `gate.md` and `provenance.json` give the same):

- base, commit `2832f88f2f9f995f11ab27d04e69c45b36b5e78c`, `git status --porcelain` at build: clean (the build of the
  2026-12-17 entry, reused from `%TEMP%\opencode\perf-base-2832f88\build-lto`):
  `brimir_bench.exe` `939CF69BE720E4793974B6B787775BEAADC2B46640508ADFB1B4F9D8EAFCF45D`,
  `brimir_libretro.dll` `EBF3DECECBD33F3BDE304AC4A4BAF9D0CE605D6D9FD6C52B3C9B9BFD744E8862`,
  `brimir_vkhost.exe` `EF3895FC7C3FF9296B72D76F282EE2D2C81421FBCC9C5725420A17E7B55539F3`
- tree, commit `632b917ff31adc1622845faaacbac153f4c48a40`, `git status --porcelain` at build: `?? ocr_result.json`
  (an untracked file outside the build; built by `baseline.ps1 -Tree .` at 18:47 in `D:\projects\Brimir\build-lto`,
  before the speed record below, and found up to date by the gate):
  `brimir_bench.exe` `A7203D7AD879119586F94F3689883D619CC7B6A6228A2EF925EF815A4A7F3BEC`,
  `brimir_libretro.dll` `8790E7F922ADF7421074F0185478A90DF75FE97A2873190DC7771575661CA681`,
  `brimir_vkhost.exe` `ADD67810A28D86320B418A12CEB2BF23B2151DC086D80019A45F71A24D3F7F21`

Machine: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver 32.0.32031.5009), Balanced power plan; every
timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority. The machine was quiet (plan 4b Global
Constraints; InventorySvc stopped, checked; six idle `msedgewebview2` processes and the `wslservice` service left),
the maintainer not using the PC. No run rejected or re-run in any check, and no used run started above the 5 % load
limit. The gate ran after the stage 4 speed record below (the same tree build), alone.

| check | time | result |
|---|---|---|
| sw-output | 1.8 min | pass (18 window x mode pairs identical) |
| vk-output | 20 min | pass (51 cases identical) |
| sw-speed | 16.5 min | pass (6 cases, none `SLOWER` by 2 % or more in p50) |
| sw-dll-speed | 7.1 min | pass (3 cases, none `SLOWER` by 2 % or more in total or cpu) |
| vk-speed | 55.6 min, re-measure 14.5 min | pass (`sfz3` 1x cpu +2.02 %; re-measured: pass) |

**Software renderer, the bench** (`sw-speed`). Self-check (`gh`, 4 rounds): `thr` -0.22 % [-0.35..-0.15], `unthr`
0.07 % [-0.12..2.79]. The A and B columns are the median p50 ms/frame.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.17 | 5.19 | 0.36 [0.10..0.52] | SLOWER (6/6) | 0.05 [-0.06..0.25] noise | 0.72 [0.46..1.15] SLOWER |
| gh | unthr | 6.85 | 6.86 | 0.20 [-0.39..0.56] | noise (3/6) | -0.10 [-0.96..0.36] noise | 0.41 [-0.09..0.79] SLOWER |
| vf2 | thr | 6.88 | 6.91 | 0.32 [-0.14..0.94] | SLOWER (5/6) | 0.40 [-0.43..0.58] SLOWER | 0.36 [-0.31..2.52] SLOWER |
| vf2 | unthr | 16.18 | 16.25 | 0.61 [-0.22..0.80] | SLOWER (5/6) | 0.13 [-0.75..1.29] noise | 0.71 [-0.12..1.55] SLOWER |
| sfz3 | thr | 4.93 | 4.93 | 0.11 [-0.12..0.28] | noise (4/6) | 0.03 [-0.09..0.35] noise | 0.25 [-0.50..0.69] SLOWER |
| sfz3 | unthr | 7.50 | 7.48 | -0.28 [-0.70..0.11] | faster (5/6) | -0.42 [-1.20..-0.12] faster | -0.08 [-0.98..0.41] noise |

**Software renderer through the DLL** (`sw-dll-speed`). Self-check (`gh` 1x, 4 rounds): 0.34 % [-0.47..1.63].

| case | A | B | change % [min..max] | verdict |
|---|---|---|---|---|
| gh 1x | 4.93 | 4.96 | 0.48 [-0.82..1.56] | noise (4/6) |
| vf2 1x | 7.28 | 7.28 | 0.08 [-0.85..1.21] | noise (4/6) |
| sfz3 1x | 5.01 | 5.08 | 1.44 [-3.59..1.65] | SLOWER (5/6) |

`sfz3`'s runs (ms/frame, rounds 1 to 6): A 5.045 5.019 4.982 4.983 5.270 5.007; B 5.122 5.099 5.064 5.050 5.081
5.072 (B's core at `0x7ffa97750000` in every run; the base build's host does not log its base). One A run (round 5)
sits 5 % above the others: the flip's slow mode, which gives the -3.59 % round.

**Vulkan** (`vk-speed`, first measurement). Self-check (`gh`, 4 rounds): 1x `total` -0.05 % [-0.31..0.34], `cpu`
-0.19 % [-0.67..-0.14]; 4x `total` 0.20 % [-0.25..0.85], `cpu` 0.68 % [-0.38..2.24]. The A and B columns are the
median `total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 8.01 | 7.77 | -3.11 [-9.43..7.92] | noise (3/6) | 0.16 [-2.54..0.67] | noise (4/6) |
| rally 4x | 13.29 | 13.27 | 0.04 [-0.51..0.42] | noise (3/6) | 0.01 [-0.53..2.81] | noise (3/6) |
| vf2 1x | 9.40 | 9.46 | 0.14 [-0.82..0.85] | noise (3/6) | 0.26 [-0.29..3.67] | noise (3/6) |
| vf2 4x | 24.40 | 24.43 | 0.06 [-0.07..0.23] | SLOWER (5/6) | 0.23 [0.01..0.60] | SLOWER (6/6) |
| pdz 1x | 8.11 | 8.15 | 0.23 [-0.02..2.59] | noise (4/6) | 0.37 [0.02..3.43] | SLOWER (6/6) |
| pdz 4x | 11.75 | 11.76 | 0.05 [-0.44..0.16] | noise (4/6) | 0.24 [-0.83..0.33] | noise (4/6) |
| burning 1x | 9.53 | 9.54 | 0.04 [-0.62..0.49] | noise (3/6) | 0.14 [-0.67..0.64] | SLOWER (5/6) |
| burning 4x | 14.73 | 14.74 | 0.22 [-0.12..0.45] | SLOWER (5/6) | 0.22 [0.10..0.51] | SLOWER (6/6) |
| gh 1x | 7.16 | 7.20 | 0.56 [0.15..0.84] | SLOWER (6/6) | 0.97 [0.31..1.19] | SLOWER (6/6) |
| gh 4x | 10.75 | 10.77 | 0.11 [-0.21..0.52] | SLOWER (5/6) | 0.36 [-0.22..1.09] | noise (4/6) |
| sfz3 1x | 7.29 | 7.41 | 1.58 [0.85..4.24] | SLOWER (6/6) | 2.02 [1.33..6.20] | SLOWER (6/6), FAIL |
| sfz3 4x | 11.58 | 11.66 | 0.73 [-0.11..1.01] | SLOWER (5/6) | 1.30 [0.90..2.15] | SLOWER (6/6) |

`sfz3` 1x `cpu` (ms/frame, rounds 1 to 6): A 5.186 5.190 5.176 5.170 5.205 5.180; B 5.306 5.512 5.290 5.265 5.274
5.270. B's core was at `0x7ffa97750000` (rounds 1 and 3), `0x7ffa85a90000` (round 2, the 6.20 % round) and
`0x7ffa97110000` (rounds 4 to 6): in this check the tree's DLL loaded at six bases over its 72 runs, so the base was not
fixed per session here.

#### The re-measure of `sfz3`

Every failing row was `sfz3`'s and every case was measured, so the gate re-ran `gpu_measure.ps1` for `sfz3` alone
(`-Scales 1,4 -Rounds 11 -FreshCopies`, no self-check; spacer seed 853967668), 21:45 to 22:00. Each run had its own
copy of its build, with 0 to 3 spacer images mapped first. The verdict is by the median alone.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| sfz3 1x | 7.38 | 7.31 | -0.95 [-3.22..0.65] | faster (7/11) | -1.26 [-4.17..0.62] | faster (6/11) |
| sfz3 4x | 11.62 | 11.60 | -0.14 [-1.59..0.24] | faster (8/11) | -0.49 [-3.30..0.96] | faster (9/11) |

Core bases of the used runs (the same in both cases): A 4 distinct (`0x7ffa95a90000`, `0x7ffa962f0000`,
`0x7ffa96b50000`, `0x7ffa973b0000`), B 4 distinct (`0x7ffa86760000`, `0x7ffa95b10000`, `0x7ffa96610000`,
`0x7ffa97110000`): at least 3 on each side in each case, so the re-measure decides (R-4b-2 as narrowed by plan 4b
Task 1's review) and `vk-speed` is `pass`.

`sfz3` 1x `cpu` in the re-measure (ms/frame, rounds 1 to 11, the spacer count in brackets): A 5.385 (3) 5.380 (3)
5.258 (0) 5.184 (1) 5.193 (1) 5.375 (3) 5.193 (0) 5.175 (0) 5.175 (2) 5.397 (3) 5.398 (0); B 5.169 5.180 5.192 5.188
5.208 5.187 5.218 5.207 5.189 5.206 5.173. This time the base build showed the two modes (about 5.18 and 5.38 ms,
3.9 % apart): slow in all four runs at `0x7ffa95a90000` and in one of four at `0x7ffa973b0000` (5.398, against 5.175
to 5.258 in the other three there); the tree's build stayed in the fast one at all four of its bases. In the first
measurement the tree's B runs were 5.27 to 5.31 ms at `0x7ffa97110000` and `0x7ffa97750000`, and in the re-measure 5.17
to 5.22 at `0x7ffa97110000`: the same base, two speeds. So the base alone does not set the mode; that fits the
page-driven model of the flip (plan 4b decision 1, Task 1's ruling), not the load-address one of R-4a-3.

**The `vk-speed` PASS stands under the stricter rule** (added after the stage 4b final review, I1: a re-measure now
overturns a failure only when the lower quartiles pass too; `tools/perf/README.md`). The flip struck A only here (slow
in 5 of 11 1x runs, B in none; 4 of A's 5 slow runs had 3 spacers), which pulled 1x's `cpu` median to -1.26 %. From
the recorded runs (the re-measure's `gpu_measure.csv`, computed with the gate's functions): B's lower quartile over
A's is 0.999 at 1x `cpu` (A 5.1885, B 5.1835 ms; -0.10 %), -0.05 % at 1x `total`, -0.18 % at 4x `cpu` and -0.01 % at
4x `total`, all below 2 %; and in the six rounds where A was in the fast mode (A at or below 5.26 ms) the median of
1x's `cpu` B/A is 1.0028 (+0.28 %). So the first measurement's +2.02 % is not the code. With every B run 3 % slower
the 1x `cpu` median would be +1.71 % (a pass by the median alone) and its lower quartiles +2.9 % (a failure).

#### What the result is

- **`sfz3`: not the code**, by the guard: the first measurement's +2.02 % is the flip; on fresh copies with varied
  bases the tree is 1.26 % faster at 1x and 0.49 % at 4x.
- **`SLOWER` below 2 %** (plan 2a ruling R9: listed and explained):
  - Vulkan (first measurement): `gh` 1x `total` +0.56 % and `cpu` +0.97 % (6/6); `sfz3` 1x `total` +1.58 % (6/6) and
    4x `total` +0.73 % (5/6), `cpu` +1.30 % (6/6), re-measured -0.95, -0.14 and -0.49 %; `pdz` 1x `cpu` +0.37 % (6/6);
    `vf2` 4x `total` +0.06 % (5/6) and `cpu` +0.23 % (6/6); `burning` 1x `cpu` +0.14 % (5/6), 4x `total` +0.22 % (5/6)
    and `cpu` +0.22 % (6/6); `gh` 4x `total` +0.11 % (5/6).
  - **`burning`** (watched, R-4b-1): its `cpu` was +1.08 % (1x) and +1.35 % (4x) in the 4a gate, +0.79 / +0.51 % on
    2026-12-17; here +0.14 % and +0.22 %, the smallest since the core code sections. Task 2's move of `ClassifyNx` did
    not move it up; no attribution run was needed (no check failed after the guard).
  - Software through the DLL: `sfz3` +1.44 % (5/6), with one A run in the flip's slow mode (above).
  - The bench: p50 `gh` `thr` +0.36 % (6/6), `vf2` `thr` +0.32 % and `unthr` +0.61 % (5/6); in the split `gh` `thr`
    other +0.72 % (6/6), `vf2` `thr` SH-2 +0.40 % (5/6). As in the 4a entry these sit within 1 % and the bench has
    shown such leans in every gate (4a: `gh` `thr` other +1.07 %).
  - What is known of their cause: the output is identical. Stage 4b's changes that a software or Vulkan run passes
    through are the header move (decision 2; `ClassifyNx` still in `.text$b1`, `code_layout` checks it), the shared N
    x statistics line (logged once at the end of a run, not per frame) and the probe switch at load; the rest is
    OpenGL-only code in `.text$mn`, behind the Vulkan code. The branch's DLL carries the larger OpenGL renderer, so the
    code after the fixed sections (the C runtime, the frontend) sits at other addresses than `master`'s, as in the 4a
    entry. A placement effect fits; it is not shown, and part of it could be real.

#### Tests

2026-12-22, after the gate and the speed record (logs in `%TEMP%\opencode\4b-t13`):

- `ctest --test-dir build` with `BRIMIR_REQUIRE_VULKAN=1` and `BRIMIR_REQUIRE_GL=1`: `100% tests passed out of 14`
  (`brimir_vkhost_vulkan` 363 s, `brimir_vkhost_opengl` 196 s, `brimir_tests_gl_vdp1_upscaled` 227 s, `code_layout`
  passed; 2442 s in all).
- `ctest --test-dir build-novk` with `BRIMIR_REQUIRE_GL=1`: `100% tests passed out of 11` (`brimir_vkhost_opengl`
  179 s, `code_layout` passed; 1687 s).
- WSL, OpenGL only (`~/brimir-gl-build`, rebuilt first), `ctest -R "gl|vkhost_opengl"` with `BRIMIR_REQUIRE_GL=1
  LIBGL_ALWAYS_SOFTWARE=1`: `100% tests passed, 0 tests failed out of 6` (the five GL suites and
  `brimir_vkhost_opengl`, 553 s; 1201 s in all).
- The Pester tests of `tools/perf`: `Passed: 214 Failed: 0`.

CI on `632b917` was green: run 51152183679 (`CI`, 13 jobs) on its third attempt; the first two were cancelled only
because `build-macos-arm64` got no runner.

### 2026-12-24, `feature/opengl-renderer` stage 4c, the release (`abaab81`) against `master` (`2832f88`)

Stage 4c of the OpenGL renderer: the release. Its 12 commits (`31e0c43..abaab81`, 19 files) make the texts a user sees
true in every build (the option texts, the note that Internal Resolution does nothing, the software renderer's device
report), and the rest is documentation, tests and the CI files. The sources they change are `src/libretro/options.cpp`,
`libretro.cpp`, `libretro_gl.*` and `device_report.hpp` (comments only); under `src/gpu` only `gl/README.md`, and
nothing under `src/core`, `src/bridge` or the shaders. What a Vulkan or software run passes through, none of it per
frame:

- `options.cpp`: the texts of two options, composed from macros per build. With both APIs built, as here, they are the
  same strings as before.
- `libretro.cpp`, `note_internal_resolution`: which renderer the "frames stay native" note names. It is reached at
  load, at `context_reset` and at a change of the option, with Internal Resolution above 1x and native frames.
- `libretro.cpp`, `retro_load_game`: with the software renderer, one more environment query at load
  (`GET_PREFERRED_HW_RENDER`), for the device report line.

The GPU driver is 32.0.32031.5009, stage 3's reference.

Result: **`GATE: PASS`** in run 2, whole and at the defaults, exit 0, with no re-measure. Run 1, the same command on
the same binaries, ended `GATE: FAIL`: one check, `sw-dll-speed`, was `NOT MEASURED`.

- The output is identical on both renderers, in both runs.
- Below the limit, consistent slowdowns of 0.1 to 0.8 % in a few Vulkan and bench cells, and up to 1.2 % in the bench's
  SH-2/other split (listed under "What the result is"); `burning` 4x `cpu` is +0.77 % (6/6) in run 1 and +0.30 %
  (`noise`) in run 2.
- **The gate does not test the OpenGL renderer.** One test of that renderer failed once on this commit, in
  `build-novk`, and the cause is unexplained ("Tests", below). This `PASS` says nothing about it.

`tools\perf\regression_gate.ps1 -Base master` from `D:\projects\Brimir` with `BRIMIR_PERF_RECORDS` set to the recon
records, twice, results in `%TEMP%\opencode\gate\4c-abaab81` and `4c-abaab81-run2`. Both runs compared the same two
builds (SHA-256 in full; each run's `gate.md` and `provenance.json` files give the same):

- base, commit `2832f88f2f9f995f11ab27d04e69c45b36b5e78c`, `git status --porcelain` at build: clean (the build of the
  2026-12-17 entry, reused from `%TEMP%\opencode\perf-base-2832f88\build-lto`):
  `brimir_bench.exe` `939CF69BE720E4793974B6B787775BEAADC2B46640508ADFB1B4F9D8EAFCF45D`,
  `brimir_libretro.dll` `EBF3DECECBD33F3BDE304AC4A4BAF9D0CE605D6D9FD6C52B3C9B9BFD744E8862`,
  `brimir_vkhost.exe` `EF3895FC7C3FF9296B72D76F282EE2D2C81421FBCC9C5725420A17E7B55539F3`
- tree, commit `abaab8144faf3ede8d9bfaf97eb0cc7d5935da85`, `git status --porcelain` at build: `?? ocr_result.json`
  (an untracked file outside the build; built by run 1 at 22:46 in `D:\projects\Brimir\build-lto`, found up to date by
  run 2):
  `brimir_bench.exe` `16C1CE3757BE13F31E396E0333FC811409F727345D9887FF3E6A1957727298AB`,
  `brimir_libretro.dll` `8A2FF9EC90A9B307C50F6293B600F0884850271E3536EA946E5E4AF699D601D1`,
  `brimir_vkhost.exe` `A3F50615F478310F1D7E4506DD574F797E4502D605E60C49D5B1019ECBEBA19A`

Machine: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (driver 32.0.32031.5009), Balanced power plan; every
timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority. No used run started above the 5 % load limit.
The quiet machine (plan 4c Global Constraints): checked before run 1, InventorySvc `Stopped` and no Spotify, Edge,
WhatsApp, Task Manager, RetroArch or WSL running; InventorySvc was `Stopped` again at the end of each run. The
maintainer may still have been at the PC in run 1's first ten minutes; nothing is timed in them (the build, `sw-output`
and part of `vk-output`; `sw-speed` started at 23:08).

| check | run 1: 12-23 22:44 to 12-24 00:23 (99 min), exit 1 | run 2: 12-24 00:24 to 02:10 (106 min), exit 0 |
|---|---|---|
| sw-output | pass (18 window x mode pairs identical), 1.8 min | pass (18 pairs identical), 1.7 min |
| vk-output | pass (51 cases identical), 21 min | pass (51 cases identical), 21 min |
| sw-speed | pass (6 cases, none `SLOWER` by 2 % or more in p50), 16.6 min | pass (6 cases, the same), 16.3 min |
| sw-dll-speed | NOT MEASURED (self-check spread 5.01 %, limit 3 %), 1.4 min | pass (3 cases, none `SLOWER` by 2 % or more in total or cpu), 7.0 min |
| vk-speed | pass (12 cases, none `SLOWER` by 2 % or more in total or cpu), 56.4 min | pass (12 cases, the same), 59.8 min |
| gate | FAIL | PASS |

#### Run 1: `GATE: FAIL`, `sw-dll-speed` not measured

`sw-dll-speed` ended at its self-check, `master`'s build against itself on `gh` 1x (4 rounds): 1.01 % [0.51..5.52],
spread 5.01 % against the limit of 3 %. One of the 8 runs did it: round 2's B took 5.218 ms/frame, the other seven
4.868 to 4.945; it started at 0.7 % load. So the branch was never compared in that check, and its result is neither a
pass nor a slowdown. By `tools/perf/README.md` ("run the gate again") the whole gate was run again, with no limit
changed. The four other checks passed.

**Software renderer, the bench** (`sw-speed`; one run rejected and re-run, `gh` `unthr` B round 3, 7.598 ms, then
6.779). Self-check (`gh`, 4 rounds): `thr` -0.06 % [-0.10..0.08], `unthr` -0.03 % [-0.37..0.45]. The A and B columns are
the median p50 ms/frame.

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.19 | 5.15 | -0.71 [-2.32..-0.11] | faster (6/6) | -1.44 [-3.71..-1.24] faster | 0.47 [-0.58..1.08] SLOWER |
| gh | unthr | 6.83 | 6.82 | -0.42 [-1.23..0.82] | noise (4/6) | -2.02 [-2.43..-0.55] faster | 0.63 [-0.55..1.77] SLOWER |
| vf2 | thr | 6.82 | 6.84 | 0.30 [-0.44..0.65] | SLOWER (5/6) | 0.28 [-0.53..0.66] SLOWER | 0.74 [0.00..1.43] SLOWER |
| vf2 | unthr | 15.90 | 15.92 | 0.20 [-0.33..0.94] | noise (4/6) | -0.45 [-0.62..0.87] faster | 0.29 [-0.34..1.06] noise |
| sfz3 | thr | 4.87 | 4.88 | 0.02 [-0.33..0.45] | noise (3/6) | -0.01 [-0.29..0.35] noise | 0.29 [-1.13..0.83] SLOWER |
| sfz3 | unthr | 7.43 | 7.42 | -0.17 [-1.20..0.41] | faster (5/6) | -0.41 [-1.56..0.27] faster | 0.08 [-0.21..0.37] noise |

**Vulkan** (`vk-speed`; none rejected). Self-check (`gh`, 4 rounds): 1x `total` 0.14 % [-0.56..0.46], `cpu` 0.22 %
[-1.66..0.74]; 4x `total` -0.30 % [-0.71..-0.08], `cpu` -0.60 % [-0.66..1.01]. The A and B columns are the median
`total`.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 8.78 | 8.72 | -0.35 [-0.92..0.44] | faster (5/6) | -0.17 [-0.94..0.51] | noise (4/6) |
| rally 4x | 13.01 | 13.03 | 0.00 [-0.28..0.61] | noise (3/6) | 0.33 [-0.56..0.88] | noise (4/6) |
| vf2 1x | 10.54 | 10.56 | 0.09 [-0.66..1.18] | noise (4/6) | 0.26 [-0.37..0.95] | noise (4/6) |
| vf2 4x | 23.63 | 23.67 | 0.20 [-0.45..0.40] | SLOWER (5/6) | 0.42 [-0.80..0.92] | SLOWER (5/6) |
| pdz 1x | 9.35 | 9.33 | 0.36 [-0.84..0.65] | noise (4/6) | -0.22 [-0.39..1.35] | faster (5/6) |
| pdz 4x | 12.47 | 12.51 | 0.46 [-0.22..4.43] | noise (4/6) | 0.50 [-0.52..5.38] | SLOWER (5/6) |
| burning 1x | 10.71 | 10.70 | -0.23 [-1.40..0.58] | noise (3/6) | 0.23 [-1.14..0.33] | noise (4/6) |
| burning 4x | 14.53 | 14.66 | 0.57 [0.17..1.85] | SLOWER (6/6) | 0.77 [0.27..2.05] | SLOWER (6/6) |
| gh 1x | 8.43 | 8.44 | 0.24 [-0.23..0.48] | SLOWER (5/6) | 0.34 [-0.54..1.34] | SLOWER (5/6) |
| gh 4x | 11.39 | 11.37 | -0.25 [-0.71..0.52] | noise (4/6) | -0.22 [-0.82..1.49] | noise (4/6) |
| sfz3 1x | 8.52 | 8.50 | -0.30 [-0.47..0.98] | faster (5/6) | -0.10 [-0.57..0.37] | noise (4/6) |
| sfz3 4x | 12.32 | 12.34 | 0.09 [-0.21..0.37] | noise (4/6) | 0.09 [-0.98..0.89] | noise (3/6) |

#### Run 2: `GATE: PASS`

All five checks at the defaults, no check re-measured.

**Software renderer, the bench** (`sw-speed`; none rejected). Self-check (`gh`, 4 rounds): `thr` 0.14 % [-0.15..0.29],
`unthr` -0.05 % [-0.18..0.19].

| window | mode | A p50 | B p50 | p50 change % [min..max] | p50 verdict | SH-2 change % [min..max] | other change % [min..max] |
|---|---|---|---|---|---|---|---|
| gh | thr | 5.17 | 5.14 | -0.60 [-0.79..-0.19] | faster (6/6) | -1.47 [-1.71..-1.11] faster | 0.87 [0.23..1.05] SLOWER |
| gh | unthr | 6.82 | 6.79 | -0.40 [-0.82..-0.01] | faster (6/6) | -1.69 [-2.12..-1.22] faster | 0.59 [0.32..0.95] SLOWER |
| vf2 | thr | 6.81 | 6.85 | 0.42 [0.12..1.42] | SLOWER (6/6) | 0.08 [-0.63..0.46] noise | 1.23 [0.43..3.40] SLOWER |
| vf2 | unthr | 15.90 | 15.93 | 0.10 [-0.13..0.75] | SLOWER (5/6) | -0.08 [-0.62..0.38] noise | 0.07 [-0.03..0.81] SLOWER |
| sfz3 | thr | 4.88 | 4.88 | 0.04 [-0.35..0.93] | noise (3/6) | -0.00 [-0.64..1.03] noise | 0.45 [-0.06..0.89] noise |
| sfz3 | unthr | 7.41 | 7.40 | -0.24 [-0.43..0.24] | noise (4/6) | -0.21 [-0.61..0.92] noise | 0.06 [-0.22..0.41] noise |

**Software renderer through the DLL** (`sw-dll-speed`; none rejected). Self-check (`gh` 1x, 4 rounds): 0.56 %
[-0.06..1.48], spread 1.54 %.

| case | A | B | change % [min..max] | verdict |
|---|---|---|---|---|
| gh 1x | 4.93 | 4.91 | -0.74 [-1.44..-0.04] | faster (6/6) |
| vf2 1x | 7.17 | 7.17 | 0.03 [-0.63..0.62] | noise (3/6) |
| sfz3 1x | 4.96 | 4.95 | -0.36 [-1.84..1.55] | noise (4/6) |

`sfz3`'s runs (ms/frame, rounds 1 to 6): A 4.902 4.999 4.905 4.958 4.977 4.967; B 4.963 4.907 4.981 4.930 4.969
4.916: the two builds overlap, and no run is in the flip's slow mode (about 5.13 ms; the 4a entry, "The `sfz3`
evidence").

**Vulkan** (`vk-speed`). Self-check (`gh`, 4 rounds): 1x `total` -0.09 % [-0.70..0.93], `cpu` 0.08 % [-0.58..0.84]; 4x
`total` 0.07 % [-0.09..0.39], `cpu` 0.05 % [-0.53..1.12]. 13 runs rejected and re-run, each more than 8 % *faster* than
its cell's median: `rally` 1x round 3 (A twice, B), round 6 of `pdz`, `burning`, `gh` and `sfz3` at 1x (A and B each),
`sfz3` 1x A round 2 and `sfz3` 4x B round 2.

| case | A total | B total | total change % [min..max] | total verdict | cpu change % [min..max] | cpu verdict |
|---|---|---|---|---|---|---|
| rally 1x | 8.83 | 8.82 | 0.08 [-0.45..0.27] | noise (3/6) | -0.04 [-0.45..0.34] | noise (3/6) |
| rally 4x | 13.13 | 13.14 | 0.08 [-0.15..0.45] | noise (4/6) | 0.08 [-0.74..0.76] | noise (3/6) |
| vf2 1x | 10.52 | 10.55 | 0.30 [-0.41..1.17] | noise (4/6) | -0.01 [-0.49..1.29] | noise (3/6) |
| vf2 4x | 23.87 | 23.91 | 0.09 [-1.29..1.59] | noise (4/6) | 0.22 [0.06..0.53] | SLOWER (6/6) |
| pdz 1x | 9.39 | 9.43 | 0.27 [-0.44..0.97] | noise (4/6) | 0.21 [0.00..0.77] | SLOWER (5/6) |
| pdz 4x | 12.45 | 12.45 | 0.02 [-0.53..0.26] | noise (3/6) | 0.22 [-1.36..0.88] | noise (4/6) |
| burning 1x | 10.97 | 11.00 | 0.24 [-0.68..4.81] | noise (4/6) | 0.12 [-2.30..0.95] | noise (3/6) |
| burning 4x | 14.69 | 14.77 | 0.07 [-0.99..1.59] | noise (3/6) | 0.30 [-4.14..1.04] | noise (3/6) |
| gh 1x | 8.55 | 8.52 | -0.33 [-0.83..2.07] | noise (4/6) | -0.19 [-0.61..0.84] | noise (4/6) |
| gh 4x | 11.39 | 11.38 | 0.02 [-0.68..1.56] | noise (4/6) | -0.55 [-1.28..0.04] | noise (4/6) |
| sfz3 1x | 8.69 | 8.64 | 0.07 [-2.04..0.70] | noise (3/6) | -0.15 [-0.47..4.50] | noise (4/6) |
| sfz3 4x | 12.32 | 12.40 | 0.08 [-0.57..9.62] | noise (3/6) | -0.28 [-3.62..0.17] | noise (4/6) |

Some cells have a wide range, each from one round (ms/frame, A then B):

- `sfz3` 4x, round 2: `total` 11.395 and 12.491 (+9.62 %), `cpu` 5.912 and 5.698 (-3.62 %). Here a first run is paired
  with a re-run: B's first run (11.252) was rejected, and A's, 7.5 % below its median, stayed just inside the 8 % limit.
- `sfz3` 1x, round 2: `cpu` 5.151 (a re-run) and 5.383 (+4.50 %), `total` 8.872 and 8.691 (-2.04 %).
- `burning`, round 3: 1x `total` 10.983 and 11.511 (+4.81 %), `cpu` 7.865 and 7.684 (-2.30 %); 4x `cpu` 8.737 and
  8.375 (-4.14 %). Both builds' `cpu` was above every other round's there.

What disturbed those rounds is not known. The tree's core loaded at two bases in this check (`0x7ffa95e50000`, then
`0x7ffa8ccd0000` from `burning` 4x round 3 on) and at one in run 1 (`0x7ffa95e50000`); the base build's host does not
log its base.

#### What the result is

- **`SLOWER` below 2 %** (plan 2a ruling R9: listed and explained):
  - Vulkan, run 1: `burning` 4x `total` +0.57 % and `cpu` +0.77 % (6/6 each); at 5/6 `vf2` 4x `total` +0.20 % and `cpu`
    +0.42 %, `pdz` 4x `cpu` +0.50 %, `gh` 1x `total` +0.24 % and `cpu` +0.34 %.
  - Vulkan, run 2: `vf2` 4x `cpu` +0.22 % (6/6) and `pdz` 1x `cpu` +0.21 % (5/6). `vf2` 4x `cpu` is the only Vulkan
    figure that is `SLOWER` in both runs (4b: +0.23 %, 6/6).
  - Software through the DLL (run 2 only): none.
  - The bench, p50: `vf2` `thr` +0.30 % (5/6) and +0.42 % (6/6) in runs 1 and 2 (4b: +0.32 %), `vf2` `unthr` +0.10 %
    (5/6) in run 2. In the split, `SLOWER` in both runs: other of `gh` `thr` (+0.47, +0.87 %), `gh` `unthr` (+0.63,
    +0.59 %) and `vf2` `thr` (+0.74, +1.23 %); in run 1 also `vf2` `thr` SH-2 +0.28 % and `sfz3` `thr` other +0.29 %, in
    run 2 `vf2` `unthr` other +0.07 %. `gh`'s SH-2 time is 1.4 to 2.0 % `faster` in both.
- **`burning`** (watched since 4a) against 4b's gate:

  | cell | 4b (`632b917`) | run 1 | run 2 |
  |---|---|---|---|
  | 1x total | 0.04, noise (3/6) | -0.23, noise (3/6) | 0.24, noise (4/6) |
  | 1x cpu | 0.14, SLOWER (5/6) | 0.23, noise (4/6) | 0.12, noise (3/6) |
  | 4x total | 0.22, SLOWER (5/6) | 0.57, SLOWER (6/6) | 0.07, noise (3/6) |
  | 4x cpu | 0.22, SLOWER (6/6) | 0.77, SLOWER (6/6) | 0.30, noise (3/6) |

  4x `cpu` is above 4b's +0.22 % in both runs, clearly in run 1; run 2, on the same binaries, does not repeat it as a
  consistent slowdown. No check failed on it, so no attribution run was made (plan 4c decision 7).
- What is known of the cause: the output is identical, and none of stage 4c's changes runs per frame. The code after
  the fixed sections (the C runtime, the frontend, the OpenGL renderer) sits at other addresses than `master`'s, as in
  the 4a and 4b entries. A placement effect fits; it is not shown, and part of it could be real.
- **`code_layout` on `build-lto`** (4b's final review, M6): after run 2, `tests\code_layout_check.cmake` on the gated
  binaries, with `VULKAN` and `OPENGL` on, exited 0: "The emulator's code is at the start of .text in both binaries".
  In the core `.text$a0` (2172 KB), `.text$a1` (498 KB), `.text$b0` (122 KB) and `.text$b1` (88 KB) come first, in that
  order, and `ClassifyNx` is at `0x2c9730`, in `.text$b1`, which the script checks.

#### Tests

2026-12-23, on `abaab81`, before the gate (logs in the plan's evidence folder, not in git). **One failure, in
`build-novk`:**

- `ctest --test-dir build` with `BRIMIR_REQUIRE_VULKAN=1` and `BRIMIR_REQUIRE_GL=1`: `100% tests passed out of 15`
  (`brimir_vkhost_vulkan` 370 s, `brimir_vkhost_opengl` 207 s, `code_layout` passed; 2600 s in all).
- `ctest --test-dir build-novk` with `BRIMIR_REQUIRE_GL=1`: **11 of 12**, `92% tests passed, 1 tests failed out of 12`,
  exit 8 (`brimir_tests` failed; `brimir_vkhost_opengl` 190 s, `code_layout` passed; 1804 s). See below.
- WSL, OpenGL only (`~/brimir-gl-build`, rebuilt first), the whole `ctest` with `BRIMIR_REQUIRE_GL=1
  LIBGL_ALWAYS_SOFTWARE=1`: `100% tests passed, 0 tests failed out of 11` (`brimir_vkhost_opengl` 576 s; 2086 s).
- The Pester tests of `tools/perf`: `Passed: 224 Failed: 0`.

**The `build-novk` failure: unexplained.**

- *What failed:* in `brimir_tests` (1500 test cases, this one failed), `GL VDP1 back half: Record at N x draws the
  surface as the N x reference`, `tests/unit/test_gl_vdp1_backend.cpp:1415`, `CHECK( CompareNxSurface(gl, vdp1, *want)
  == "" )`: the 4x VDP1 surface read back from the GPU was not the CPU reference's. On the RX 9060 XT, `n` 4, with the
  overwrite path on, input `apex: pmod 00C6, tvmr 0, tvmd 8000, fbcr 0000, deinterlace 0, transparent meshes 0,
  textured 0`.
- *What the message says:* `slice 1 index 1035712 (native word 64732, sub 0) differs`. The comparison stops at the first
  difference, so neither the wrong value nor the number of wrong words is known.
- *Where the word is:* the input draws in slice 0 only, and slice 0 compared equal. The wrong word is in slice 1, which
  the input does not draw: its content comes from the upload of the initial framebuffer and the rebuild at 4x. The
  native framebuffer, compared next, was right.
- *Attempts to repeat it, same day, same machine and commit: 0 mismatches,* but they cover less than their counts
  suggest:
  - The unchanged test ran 21 times: alone once, in 19 repeats of the `[gl]` tests of `build-novk`'s `brimir_tests`, and
    in one repeat of that whole program with the failing run's seed. Of all the attempts only these re-create the N x
    buffers at changing scales (2x, 3x, then 4x) and compare through the test's own `SurfaceFromBytes` and `CompareNx`.
  - A diagnostic build looped the upload, rebuild, draw and read of the failing input alone: 44,120 OpenGL runs on the
    overwrite path, 22,906 on the ordered path and 17,443 Vulkan runs; and the CPU reference alone, 8,098 runs. In the
    test the failing input is the fifth at 4x, after four other apex scenes, so these runs do not bound that sequence.
  - The same build looped the test's 12 apex inputs in the test's order, the only loop that repeats it: 2,859 OpenGL
    runs, about 238 passes, a 95 % bound of about 1.3 % per pass.
  - Every loop stays at 4x and compares raw bytes, not through the test's functions.
  - A stray write by an earlier test is almost untested: the loops ran without the other tests, the 19 repeats ran the
    `[gl]` tests only, and just the one whole repeat has the failing run's full history.
- *By reading:* no race and no missing barrier was found in the two shaders or in the OpenGL calls on that path. Stage
  4c changed neither the renderer (`src/gpu`) nor this test.
- *The cause is not known.* A hardware error, a driver fault and a stray write in the test process by an earlier test
  all remain possible, and the evidence does not separate them. A defect of ours is not ruled out.
- *The decision:* the maintainer decided on 2026-12-23 to go on to the gate with the failure recorded as unexplained,
  without a sanitizer run, a memory test or a change to the test first. If it is a rare defect of ours, the release has
  it.

CI on `abaab81` was green: run 51437481811 (`CI`, 11 jobs; `build-macos-arm64` skipped, as the maintainer has macOS
builds off). `libretro buildbot` did not run on it (no file of its paths changed); its last run on the branch,
51427062992 on `32b200b`, was green.

After the gated commit only texts changed, in this entry's commit and the final review's fix wave. `git diff --stat
abaab81..2b1a6ac` (the merge into `master`) names `CMakeLists.txt`, where the change is one comment (where `BRIMIR_VULKAN` is on by default), and
otherwise documentation: this file, `README.md`, `CONTRIBUTING.md`, `THIRD_PARTY_NOTICES.txt`,
`resources/info/brimir_libretro.info`, `src/gpu/gl/README.md` and `tools/perf/README.md`.

### 2026-12-25, `feature/subpixel-corners` VDP1 crack fill (`ad439c8`, `5686114`) against `master` (`ddd3200`)

The option `brimir_vdp1_crack_fill`, off in every run here. What a run with it off passes through: one small addition
per VDP1 command in the front half (the part of the picture the system clips allow) and a check at each framebuffer
swap. No shader of the base changed.

Result: **no complete `GATE: PASS` in one run; every check passed on one of two builds that differ only in the writer
of the VDP1 op dump file.**

- Run 1, `ad439c8`, whole and at the defaults, 104 min: `GATE: FAIL`. The three speed checks and `sw-output` passed;
  `vk-output` differed in 2 of 51 cases, `bios_2x_dump` and `vf2_state_1x_dump`. Their frames were identical; the dump
  files were equal but for the format number and one empty list (4 zero bytes) per op list, compared byte by byte.
- `5686114`: op dumps without crack fills keep their format.
- Run 2, `5686114`, `-Skip 'sw-speed,sw-dll-speed,vk-speed'`, 25 min: `sw-output` and `vk-output` pass (18 pairs and
  51 cases identical), `GATE: INCOMPLETE` because of the skipped checks. The speed was not measured again on this
  commit: the changed code runs only when a dump is asked for.

An earlier run on `8fa1008` is not counted: the worktree lacked a BIOS file, so three checks did not run.

SHA-256 (first 16 digits): base bench `3613EA837824A315`, core `A82CBC686C517BEC`, vkhost `68E4C642219013D7`;
`ad439c8` bench `446974746BD54FD5`, core `23C1143F4DFC728E`, vkhost `D475880F291CF58D`;
`5686114` bench `2B5838F27DDFC86D`, core `A02642656172A0B1`, vkhost `58370F1716EEDCFD`.

Machine: as the entry before (driver 32.0.32031.5009). InventorySvc `Stopped` before and after run 1; WhatsApp had a
process open. No used run started above the 5 % load limit; none was rejected.

| check (run 1) | result | largest change |
|---|---|---|
| sw-speed | pass, 6 cases | `sfz3` unthr +0.40 % (4/6, noise) |
| sw-dll-speed | pass, 3 cases | `sfz3` +1.18 % (5/6, `SLOWER`, below the 2 % limit; this case moves by about +-3.7 % between sessions with identical builds) |
| vk-speed | pass, 12 cases | total: `sfz3` 4x +0.20 % (4/6, noise); cpu: `pdz` 4x +0.39 % (5/6, `SLOWER`) |

The gate does not test the OpenGL renderer, nor the option on.

### 2026-12-25, `feature/subpixel-corners` VDP1 exact corners (`43784c6`) against `master` (`ddd3200`)

The option `brimir_vdp1_exact_corners` with its vertex tracker, and crack fill (the entry above); both off in every
run here.

Result: **no complete `GATE: PASS` in one run on the final commit; every check passed on it, over three runs of the same
binaries.** `d8192b9`, the commit before the code move below, has a whole pass.

- `d8192b9`, whole and at the defaults, 119 min: `GATE: PASS`. But Vulkan `cpu` was higher in all 12 cases, by 0.5 to
  1.9 %: below the limit, and consistent.
- *The cause:* code placement. The tracker's code was in `.text$a0` and moved the hot code behind it. `c58b4e0` puts it
  into `.text$c0` (README, "Code layout") and takes the tracker's calls out of the DMA loops that run without it.
- *What is left:* Vulkan `cpu` -0.27 to +0.85 % (`sfz3` apart, below), higher in 8 of the other 10 cases, by 0.05 ms per
  frame at most. The maintainer accepted a remainder of this size on 2026-12-25.
- `43784c6`, run 1 (52 min) and run 2 (50 min), whole and at the defaults: `GATE: FAIL` both times, because `vk-speed`
  was not measured: its self-check (base against base) had a `cpu` spread of 5.81 and 3.60 %, from one slow run of 8 at
  4x each time. The other four checks passed in both runs.
- Run 3, `vk-speed` alone: the self-check failed again (8.12 %).
- Run 4, `vk-speed` alone (`-Skip 'sw-output,vk-output,sw-speed,sw-dll-speed'`), the display kept on, 56 min: pass, so
  `GATE: INCOMPLETE`. Self-check spread 1.01 % or less in `cpu`.
- *The failed self-checks:* in runs 2 and 3 the slow run is the one in which the display went off (30 min without
  input) or on again (System log, Kernel-Power event 566). Run 1's slow run has no such event and is unexplained.

SHA-256 (first 16 digits): base bench `3613EA837824A315`, core `A82CBC686C517BEC`, vkhost `68E4C642219013D7`;
`d8192b9` bench `FDFCE74A69A6A423`, core `F4F963085BFBC239`, vkhost `EB466109BF8B8DDD`;
`43784c6` bench `61CCD29D2B66D869`, core `71041EBC14F1A1C4`, vkhost `2E52D9B545C3AA48`.

Machine: as the entry before. InventorySvc `Stopped` before and after each run on `43784c6`; no driver or hardware error
events.

| check (`43784c6`) | result | changes |
|---|---|---|
| sw-output, vk-output (runs 1 and 2) | pass | 18 pairs and 51 cases identical |
| sw-speed (runs 1 and 2) | pass, 6 cases | -0.26 to +0.65 % (`vf2` thr, 6/6) and -0.03 to +0.48 % (`gh` unthr, 6/6) |
| sw-dll-speed (runs 1 and 2) | pass, 3 cases | -0.72 to +0.58 %; -0.11 to +0.25 % and `sfz3` -4.75 % |
| vk-speed (run 4) | pass, 12 cases | cpu: `rally` 1x +0.85 % (5/6); total: `gh` 1x +0.72 % (6/6) |

`sfz3` was faster by 3.0 to 3.2 % in Vulkan `cpu` (6/6), and by 4.75 % in one of the two `sw-dll-speed` runs. Nothing in
the branch explains a gain; this case has moved by about +-3.7 % between identical builds before.

After the gated commit only documentation and the two options' names and descriptions ("Experimental") changed, with
their unit tests. The gate does not test the OpenGL renderer, nor the options on: those were compared separately on
`43784c6` (eight games, 2x to 4x and with `--rollback`: OpenGL equal to Vulkan, the save states equal to those with the
options off).

## Stage 2 OpenGL speed

The speed measurement that ends stage 2 (design question 1 of the OpenGL renderer: full speed, 60/50 fps, on the
maintainer's RX 9060 XT for the yardstick games, Vulkan alongside for reference). Stage 2's OpenGL renderer draws VDP2
on the GPU and VDP1 in software (threaded), at 1x only; the Vulkan renderer draws both on the GPU (`--gpu-vdp1`, its
default). This is a record, not a gate: nothing here passes or fails.

### 2026-12-14, `feature/opengl-renderer` stage 2c (`a51f262`)

One Release+LTO build (`baseline.ps1 -Commit a51f262`, clean tree), both APIs in the same binaries:
`brimir_vkhost.exe` `19EFF0E232BF463AE0C03AE2D912C42E938004ADDCB690992DDDFF54524C976B`,
`brimir_libretro.dll` `8D850501429E754BD6B28E9FB2AA8EC7F3B82FB91B54403B6143976BA8C41152`.

Machine: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (Windows driver 32.0.32029.2010; OpenGL
`4.3.0 Core Profile Context 26.11.2.261114`), Balanced power plan; every timed run pinned to CPUs 2,4,6,8,10,12,14
(`0x5554`) at High priority. Nothing else was started during the runs (WSL shut down; Spotify, the terminal and the
Radeon software were open). No used run started above the 5 % load limit; the longest wait for a quiet machine was
50 s (one run).

Method: `gpu_measure.ps1 -A <bin> -B <bin> -Api <A's>,<B's> -Scales 1` (the `-Api` option of this commit; A and B
the same binaries). The six games `rally`, `vf2`, `pdz`, `burning`, `gh` and `sfz3`, in game from the recon states
(`states\<game>.state`, the window's warmup, then 1200 frames), at 1x; 6 paired rounds (A,B / B,A alternating), 72
runs per session. Vulkan runs are `--vulkan --gpu-vdp1 --no-validation`, OpenGL runs `--opengl --no-validation` (a
context without the debug flag, as a frontend's). Every used run was valid: exit 0, and its log showed the whole run
on its GPU renderer (Vulkan: VDP1 on the GPU at 1x; OpenGL: the VDP2 renderer on the compute frame output, every frame
a hardware frame at 1x). The frames themselves were checked separately: `--compare opengl` against software, every
recorded frame equal on these six games from boot (1200 frames after a warmup of 600: from 10 s after power-on for
20 s) and from these states (600 frames after the window's warmup of 120 frames, 1000 for `rally`: from 2 s after
the state for 10 s, `rally` from 17 s after it); the warmup frames were run but not compared.

Two sessions, the roles swapped:

- Session 1, 18:57 to 19:23, `-Api vulkan,opengl -SelfCheck`: exit 0. Self-check (Vulkan against itself on `gh`, 4
  rounds): `total` -0.41 % [-1.64..0.13], `cpu` -0.25 % [-1.46..0.08]. No run rejected.
- Session 2, 19:31 to 19:59, `-Api opengl,vulkan` (no self-check): exit 1, which only means the B side (Vulkan) is
  slower than A (OpenGL) by the gate's rule. One run rejected and re-run (`rally` OpenGL round 1, 7.32 ms against a
  cell median near 6.1, after a 37 s wait for a quiet machine).
- Two OpenGL self-checks in between (`-Api opengl,vulkan -SelfCheck`, 19:25 and 19:28, OpenGL against itself on `gh`,
  4 rounds): both stopped at the self-check with a spread above the 3 % limit, `total` 4.81 % and 3.08 %, `cpu` 3.99 %
  and 2.78 %. The 8 OpenGL `gh` runs of each lay between 5.74 and 5.96 ms `total` (5.05 to 5.23 `cpu`): OpenGL varies
  run to run by about +-2 %, twice as much as Vulkan's self-check. So a difference of up to about 4 % between the two
  APIs in one session is within the noise. Between the sessions Vulkan's median `total` rose by 3.9 to 12.0 %
  (`sfz3` 7.560 -> 8.469 ms, +12.0 %; `gh` 7.489 -> 8.302, +10.9 %; `rally` +9.0, `vf2` +8.0, `pdz` +7.1, `burning`
  +3.9 %) while its `cpu` moved by -2.8 to +1.8 %, and OpenGL's `total` by 0 to +3.0 % (below).

`total` is the host's ms/frame including its readback of every frame, `cpu` without the readback (means over the
1200 frames). The readback is timed around the host's whole read of the frame, so it holds the wait for the frame's
GPU work as well as the copy. Each cell is the median of the 6 runs with [min..max] over them, in ms per frame.

| game | session | Vulkan total | OpenGL total | Vulkan cpu | OpenGL cpu |
|---|---|---|---|---|---|
| rally | 1 | 7.95 [7.47..8.11] | 5.96 [5.92..6.11] | 5.67 [5.49..5.69] | 5.34 [5.30..5.44] |
| rally | 2 | 8.66 [8.36..8.92] | 6.08 [5.99..6.12] | 5.54 [5.49..5.67] | 5.40 [5.33..5.42] |
| vf2 | 1 | 9.84 [9.36..10.22] | 7.96 [7.87..8.19] | 6.88 [6.86..7.50] | 6.53 [6.43..6.72] |
| vf2 | 2 | 10.63 [10.20..10.74] | 7.96 [7.86..8.10] | 6.96 [6.87..7.08] | 6.45 [6.43..6.61] |
| pdz | 1 | 8.63 [8.13..9.20] | 6.71 [6.66..6.83] | 6.29 [6.14..6.61] | 6.10 [6.06..6.18] |
| pdz | 2 | 9.24 [8.92..9.48] | 6.92 [6.87..7.10] | 6.12 [6.09..6.29] | 6.15 [6.13..6.29] |
| burning | 1 | 9.97 [9.57..10.68] | 8.01 [7.82..8.14] | 7.62 [7.54..7.78] | 7.31 [7.18..7.41] |
| burning | 2 | 10.36 [10.13..10.38] | 8.11 [7.95..8.19] | 7.71 [7.53..7.73] | 7.30 [7.18..7.36] |
| gh | 1 | 7.49 [7.31..7.91] | 5.75 [5.64..5.92] | 5.13 [5.12..5.33] | 5.13 [5.07..5.29] |
| gh | 2 | 8.30 [8.02..8.44] | 5.78 [5.76..5.94] | 5.14 [5.10..5.23] | 5.08 [5.07..5.20] |
| sfz3 | 1 | 7.56 [7.48..8.12] | 5.90 [5.84..6.12] | 5.29 [5.27..5.40] | 5.18 [5.17..5.42] |
| sfz3 | 2 | 8.47 [8.39..9.02] | 6.07 [5.94..6.22] | 5.38 [5.25..5.70] | 5.23 [5.12..5.33] |

Paired, OpenGL against Vulkan: per round the ratio OpenGL/Vulkan - 1, the median over the 6 rounds with [min..max]
over them. Session 1 is `gpu_measure.md`'s B/A; session 2's is computed from its `gpu_measure.csv` (A/B per round,
the runs it used), because there B is Vulkan.

| game | total, session 1 | total, session 2 | cpu, session 1 | cpu, session 2 |
|---|---|---|---|---|
| rally | -24.8 % [-25.4..-20.6] | -29.6 % [-31.8..-28.4] | -5.1 % [-6.4..-3.6] | -3.3 % [-4.9..-1.6] |
| vf2 | -18.4 % [-21.7..-15.8] | -25.0 % [-25.8..-22.0] | -6.2 % [-11.9..-2.2] | -6.7 % [-8.9..-5.3] |
| pdz | -22.2 % [-25.8..-18.0] | -25.3 % [-26.7..-22.9] | -3.0 % [-6.5..-1.1] | +0.4 % [-1.6..1.3] |
| burning | -18.9 % [-23.8..-18.3] | -21.3 % [-22.1..-21.0] | -4.2 % [-6.2..-2.7] | -4.9 % [-6.0..-4.3] |
| gh | -23.2 % [-27.0..-20.5] | -30.0 % [-31.5..-28.1] | -0.9 % [-3.6..3.2] | -1.4 % [-2.8..1.4] |
| sfz3 | -22.5 % [-26.4..-18.5] | -28.4 % [-32.3..-26.5] | -1.9 % [-3.0..2.4] | -2.5 % [-7.7..-0.3] |

What this says, and what it does not:

- **Full speed.** At 60 Hz a frame has 16.7 ms (20 ms at 50 Hz). The slowest OpenGL runs took 8.19 ms `total`
  (`vf2` and `burning`), about half the budget; the slowest Vulkan run 10.74 ms (`vf2`). Both renderers run all six
  games at full speed at 1x on this machine, with room to spare.
- **`cpu` (the core's own frame time, without the host's readback)** is within a few per cent between the APIs:
  OpenGL -6.7 to +0.4 % against Vulkan in the paired medians. Single rounds fall on either side in `gh` (both
  sessions), `sfz3` (session 1) and `pdz` (session 2). Given OpenGL's run-to-run spread of about 4 % (its
  self-checks), only `vf2` and `burning` are lower by more than that in both sessions (`rally` by 3 to 5 %), and by
  little. The work differs too: OpenGL draws VDP1 in software on the emulator's threads, so its VDP1 cost is in
  `cpu`; Vulkan draws VDP1 on the GPU, mostly outside `cpu`.
- **`total` is not a renderer comparison.** `total` - `cpu` is the host's readback: the wait for the frame's GPU work
  plus the copy (the Vulkan host waits for the frame's fence and copies from a mapped buffer, the OpenGL host calls
  `glReadPixels` on the frontend's framebuffer, which waits for the GL work before it reads). It is 0.6 to 1.5 ms on
  OpenGL and 2.3 to 3.7 ms on Vulkan. The GPU work it waits for differs: VDP1 runs on the GPU only on Vulkan, VDP2 on
  both. So the 18 to 30 % gap fits Vulkan's extra GPU work as well as the two hosts' different copies; the two parts
  were not measured separately. A frontend does neither readback. Vulkan's `total` also rose between the sessions by
  up to 12.0 % (`sfz3`; `gh` 10.9 %) while its `cpu` held within 3 %, which fits variation on the GPU side (the wait),
  not in the core's CPU work.
- 4x was not measured: stage 2's OpenGL renderer has no internal resolution above 1x (stage 4).

### Compile time of `context_reset` (`GlOutput`'s log line)

The core logs `OpenGL programs compiled in T ms (frame output and blit F ms, VDP2 renderer V ms)` once per
`context_reset`; that pair is the only breakdown the log has. Runs: `brimir_vkhost --bios mpr-17933.bin --opengl
--no-validation --frames 5`, the build above, 2026-12-14.

On both drivers below: a driver may finish compiling a program at its first use (the first draw or dispatch) instead
of at link time. That part is not in this line, and the first frame's time was not measured separately, so the
figures may be low.

- **AMD RX 9060 XT** (driver above). The driver's OpenGL shader cache (`%LOCALAPPDATA%\AMD\OglCache`) keeps one file
  per executable path (a host at a new path wrote a new `14A59E09E0147056...parc` and ran cold). Cold = that file
  deleted before the run (the other applications' files left alone); warm = the cache that cold run wrote. 3 cycles
  of one cold and three warm runs:
  - cold: 1264, 1236, 1269 ms (frame output and blit 105 to 109 ms, VDP2 renderer 1127 to 1160 ms); with the debug
    flag (no `--no-validation`), 2 cycles: 1227 and 1360 ms. The first run at the new path: 1400 ms.
  - warm: 131 to 148 ms over 9 runs (66 to 83 and 65 to 69 ms); with the debug flag 130 to 142 ms.
  - Cold is above 1 s: the VDP2 renderer's programs take about 1.15 s of it. The driver caches per executable path
    (the frontend's) and per set of programs, so a user pays it on the frontend's first `context_reset` with the
    core, again after a core update that changes the programs (they are compiled again; not measured), and after a
    driver update or cache eviction; later starts are warm. Stage 2c ruling: the cold compile is accepted for stage
    2; a `glGetProgramBinary` cache is an open item for stage 4.
  - The "5.18 s cold" of stage 2a above is another measurement: stage 2a's test that compiles all 31 programs of the
    renderer, not `context_reset` of the core, so the two are not comparable.
- **llvmpipe** (WSL Ubuntu 24.04, Mesa 25.2.8, LLVM 20.1.2, 256 bits; the OpenGL-only GCC 14 build of the same
  commit). Cold = an empty Mesa shader cache directory of its own (`MESA_SHADER_CACHE_DIR`), warm = what that cold run
  wrote; 3 cycles of one cold and three warm runs, and 3 runs with `MESA_SHADER_CACHE_DISABLE=true`:
  - cold: 334, 309, 312 ms (frame output and blit 8 to 11 ms, VDP2 renderer 301 to 323 ms); cache disabled: 314,
    324, 308 ms.
  - warm: 32 to 38 ms over 9 runs (6 to 7 and 26 to 32 ms).

## Stage 3 OpenGL speed

The speed measurement of stage 3 (plan 3b Task 7): the OpenGL renderer now draws VDP1 on the GPU as well as VDP2, at
1x, as the Vulkan renderer does (`--gpu-vdp1`, its default). Both sides run VDP1 and VDP2 on the GPU, so `cpu` is like
for like. This is a record, not a gate: nothing here passes or fails.

### 2026-12-19, `feature/opengl-renderer` stage 3b (`b4d68c3`)

One Release+LTO build (`baseline.ps1 -Tree .` on `b4d68c3`, `git status --porcelain`: `?? ocr_result.json` only; the
build the gate below reused), both APIs in the same binaries:
`brimir_vkhost.exe` `371756B9085FB29034C5B4DC06A08E953EC73C4C3F48B226DD05D141BD786616`,
`brimir_libretro.dll` `4DD6FDBF7BC4DF4E87F699A2D558FFCCAEFBBB230BFCBFBE8D186CAAA6E79F66`.

Machine: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (Windows driver 32.0.32031.5009, stage 3 decision
19; OpenGL `4.3.0 Core Profile Context 26.12.1.261207`), Balanced power plan; every timed run pinned to CPUs
2,4,6,8,10,12,14 (`0x5554`) at High priority. The machine was quiet (plan 3b Global Constraints): InventorySvc and
CompatTelRunner stopped; Spotify, Edge, WhatsApp, Task Manager, RetroArch and WSL closed (an idle SpotifyLauncher and
WhatsApp.Root were left, using no CPU); the maintainer not using the PC. No used run started above the 5 % load
limit; the longest wait for a quiet machine was 2 s.

Method: as stage 2 below (`gpu_measure.ps1 -A <bin> -B <bin> -Api <A's>,<B's> -Scales 1`, the six games in game from
the recon states, the window's warmup then 1200 frames, 6 paired rounds). Vulkan runs are `--vulkan --gpu-vdp1
--no-validation`, OpenGL runs `--opengl --no-validation` (VDP1 on the GPU is the core's default on both). Every used
run was valid: on OpenGL its log shows one `OpenGL VDP1 renderer active (VDP1 on the GPU)` and one VDP1 statistics
line, every frame a hardware frame at 1x (`Get-PerfGlFallback`). The test host wraps every GL call the core makes
(it counts them and checks the context: one `IsCurrent()` per call, about 5 to 10 microseconds per frame on this
machine, plan 3b Task 4), so the OpenGL `cpu` holds that cost and a frontend's would not; no run without the wrapper
was made.

- Session 1, 12:29 to 12:51, `-Api vulkan,opengl -SelfCheck`: exit 0. Self-check (Vulkan against itself on `gh`, 4
  rounds): `total` -0.22 % [-0.42..0.70], `cpu` -0.27 % [-0.44..0.26]. 16 Vulkan runs rejected and re-run, each more
  than 8 % from its cell's median `total`: `rally` rounds 5 and 6, `vf2` and `pdz` round 6 (three re-runs each, all
  again above 8 %, so the last try is used), `gh` rounds 3 and 5, `sfz3` rounds 1 and 3 (one re-run each); see the
  drift below. An earlier try of this session
  (12:27) stopped at its self-check: `total` spread 3.36 % (B 7.61 to 7.71 ms against A 7.37 to 7.42), `cpu` 1.31 %.
- Session 2, 12:51 to 13:09, `-Api opengl,vulkan -SelfCheck`: exit 1, which only means the B side (Vulkan) is slower
  than A (OpenGL) by the gate's rule. Self-check (OpenGL against itself on `gh`, 4 rounds): `total` 0.28 %
  [0.07..1.66], `cpu` 0.31 % [0.18..0.63]: a spread of 1.59 and 0.45 %, against stage 2's 3.1 to 4.8 %. No run
  rejected.

Each cell is the median of the 6 runs with [min..max], in ms per frame:

| game | session | Vulkan total | OpenGL total | Vulkan cpu | OpenGL cpu |
|---|---|---|---|---|---|
| rally | 1 | 8.19 [7.72..9.26] | 6.20 [6.17..6.30] | 5.38 [5.35..5.40] | 5.34 [5.33..5.38] |
| rally | 2 | 9.28 [8.88..9.47] | 6.30 [6.29..6.33] | 5.39 [5.37..5.41] | 5.34 [5.33..5.37] |
| vf2 | 1 | 10.28 [9.63..11.09] | 8.44 [8.34..8.67] | 6.77 [6.71..6.81] | 6.74 [6.71..6.78] |
| vf2 | 2 | 11.25 [10.74..11.45] | 8.47 [8.44..8.55] | 6.79 [6.76..6.81] | 6.75 [6.70..6.81] |
| pdz | 1 | 8.98 [8.32..9.86] | 6.68 [6.60..6.96] | 6.00 [5.99..6.01] | 5.94 [5.91..6.17] |
| pdz | 2 | 9.89 [9.58..10.14] | 6.78 [6.72..6.80] | 6.04 [6.02..6.07] | 5.98 [5.92..6.00] |
| burning | 1 | 10.24 [9.75..10.68] | 8.29 [8.15..8.35] | 7.45 [7.39..7.47] | 7.50 [7.43..7.52] |
| burning | 2 | 11.00 [10.92..11.14] | 8.33 [8.31..8.53] | 7.44 [7.41..7.48] | 7.49 [7.47..7.69] |
| gh | 1 | 8.79 [7.67..8.94] | 5.85 [5.76..5.92] | 5.06 [5.05..5.07] | 4.96 [4.92..4.97] |
| gh | 2 | 8.94 [8.65..9.07] | 5.90 [5.90..5.94] | 5.08 [5.06..5.10] | 4.96 [4.95..4.99] |
| sfz3 | 1 | 9.01 [8.30..9.31] | 6.08 [5.98..6.15] | 5.20 [5.19..5.24] | 5.11 [5.09..5.12] |
| sfz3 | 2 | 9.11 [8.76..9.26] | 6.17 [6.15..6.19] | 5.24 [5.22..5.25] | 5.12 [5.10..5.15] |

Paired, OpenGL against Vulkan (per round OpenGL/Vulkan - 1, the median over the 6 rounds with [min..max]; session 1
is `gpu_measure.md`'s B/A, session 2's is computed from its `gpu_measure.csv`):

| game | total, session 1 | total, session 2 | cpu, session 1 | cpu, session 2 |
|---|---|---|---|---|
| rally | -24.5 % [-31.9..-19.7] | -32.2 % [-33.5..-28.7] | -0.4 % [-1.0..-0.2] | -0.7 % [-1.2..-0.3] |
| vf2 | -16.8 % [-24.4..-12.4] | -24.3 % [-26.0..-21.3] | -0.4 % [-0.8..+1.0] | -0.8 % [-1.3..+0.7] |
| pdz | -24.2 % [-31.5..-20.6] | -31.4 % [-33.7..-29.2] | -1.0 % [-1.3..+2.7] | -1.0 % [-2.1..-0.7] |
| burning | -19.4 % [-21.8..-15.5] | -24.2 % [-25.4..-22.6] | +0.5 % [+0.0..+1.3] | +0.8 % [-0.1..+3.3] |
| gh | -33.0 % [-35.2..-24.1] | -34.0 % [-34.9..-31.8] | -1.9 % [-2.9..-1.6] | -2.3 % [-2.8..-1.7] |
| sfz3 | -32.7 % [-33.9..-27.3] | -32.5 % [-33.1..-29.7] | -1.8 % [-2.5..-1.6] | -2.3 % [-2.7..-1.3] |

What this says, and what it does not:

- **Full speed.** At 60 Hz a frame has 16.7 ms (20 ms at 50 Hz). The slowest OpenGL run took 8.67 ms `total` (`vf2`),
  about half the budget; the slowest used Vulkan run 11.45 ms (`vf2`). Both renderers run all six games at full speed
  at 1x with VDP1 on the GPU on this machine (without run-ahead; with it, below).
- **`cpu` is now like for like** and within 2.3 % between the APIs in the paired medians: OpenGL is -2.3 to +0.8 %
  against Vulkan, the same sign and about the same size in both sessions. `gh` and `sfz3` are 1.8 to 2.3 % lower on
  OpenGL, `burning` 0.5 to 0.8 % higher, the other three within 1 %. With both self-checks below 1.7 % spread, these
  are small but consistent differences; their cause (the two back halves' recording and submit, the two hosts'
  per-call work, among them the wrapper above) was not looked for. Against stage 2's record, OpenGL's `cpu` is 0 to
  3.3 % lower in `rally`, `pdz`, `gh` and `sfz3` and 2.6 to 4.7 % higher in `burning` and `vf2`; Vulkan's, whose
  work did not change, is 1 to 5 % lower in every game. The builds, the driver and the dates differ, so that
  comparison says little.
- **`total` is not a renderer comparison** (as in stage 2: the hosts' readbacks differ). `total` - `cpu` is 0.7 to
  1.7 ms on OpenGL and 2.8 to 4.5 ms on Vulkan. Vulkan's `total` rose through the sessions while its `cpu` held
  within 1 %: in session 1 from round 1 to round 6 by 9 to 21 % (`rally` 7.75 -> 9.40 ms; the re-runs of the last
  rounds stayed high), and session 2 started at that level. OpenGL's `total` moved by at most 1.6 % between the
  sessions. The cause is on the Vulkan host's wait for the GPU, as in stage 2, and was not looked for; a frontend does
  not make that readback.
- 4x was not measured: the OpenGL renderer has no internal resolution above 1x (stage 4).

### Run-ahead (one frame, single instance)

RetroArch's run-ahead of one frame without a second instance is, per shown frame, a hidden frame, `retro_serialize`,
the shown frame and `retro_unserialize`: the host's `--rollback`. On OpenGL the save waits for the frame's VDP1
readback fence and maps it (stage 3 decision 25), on Vulkan it waits for its fence; the software renderer has neither.
In RetroArch on a busy machine (plan 3b Task 9) Rally's attract mode with run-ahead ran at 52.5 fps on OpenGL, 54.6 on
Vulkan and 59.3 in software. Measured here on the quiet machine, 13:09 to 13:31, with the build above: `rally` and
`burning` from the recon states, the arguments of `gpu_measure.ps1` (1200 frames after the window's warmup, which runs
the same way) with and without `--rollback`, on OpenGL, Vulkan and software (no `--vulkan` or `--opengl`), 4 rounds,
the order of the APIs rotated each round, one discarded run per API, the same pinning and quiet-machine wait (a scratch
script, not in git). All 48 runs were valid (the checks of `gpu_measure.ps1`); none was rejected or re-run.

Median ms per shown frame, [min..max] over the 4 runs; the last three columns are from the host's and the core's
summary lines (medians over the runs: the mean `retro_serialize` time, the mean `retro_unserialize` time, and the
core's mean fence wait per save with the largest single wait in all 4 runs):

| game | API | total | cpu | with `--rollback`: total | cpu | save | load | fence wait per save |
|---|---|---|---|---|---|---|---|---|
| rally | OpenGL | 6.34 [6.30..6.38] | 5.38 [5.34..5.41] | 20.07 [19.96..20.14] | 18.93 [18.84..19.00] | 6.15 ms | 1.53 ms | 0.83 ms (max 14.3) |
| rally | Vulkan | 9.08 [9.00..9.16] | 5.39 [5.37..5.43] | 22.63 [22.55..22.88] | 18.61 [18.57..18.66] | 5.76 ms | 1.56 ms | 0.55 ms (max 3.2) |
| rally | software | 5.16 [5.05..5.22] | = total | 16.81 [16.77..16.88] | = total | 5.24 ms | 1.05 ms | - |
| burning | OpenGL | 8.34 [8.30..8.54] | 7.50 [7.47..7.70] | 24.31 [24.27..24.48] | 23.33 [23.32..23.49] | 6.48 ms | 1.43 ms | 1.17 ms (max 2.9) |
| burning | Vulkan | 11.35 [11.12..11.65] | 7.46 [7.45..7.49] | 27.13 [27.00..27.36] | 23.05 [23.00..23.20] | 6.30 ms | 1.49 ms | 0.91 ms (max 2.6) |
| burning | software | 7.18 [7.12..7.32] | = total | 21.83 [21.79..21.86] | = total | 6.20 ms | 1.08 ms | - |

- **Run-ahead costs every renderer three to three and a half plain frames** here: a second emulated frame, and a
  save of 5.2 to 6.5 ms that the software renderer pays as well (the core's own state, not the GPU).
- **OpenGL against Vulkan:** with `--rollback` OpenGL's `cpu` is 0.3 ms (1.2 to 1.7 %) above Vulkan's, against
  equal `cpu` without it. The save is 0.2 to 0.4 ms longer on OpenGL (its fence wait 0.26 to 0.28 ms longer per save,
  and the map); a load is no slower. So the per-frame save costs OpenGL a little more than Vulkan, by about 2 % of
  the frame.
- **Full speed with run-ahead:** not on this machine, for either GPU renderer. `rally` takes 18.9 ms (`cpu`) to
  20.1 ms (`total`) per frame on OpenGL and 18.6 ms `cpu` on Vulkan, above 16.7 ms; software is at 16.8 ms. `burning`
  is above 20 ms on all three. These figures match Task 9's RetroArch rates (OpenGL 52.5 fps is 19.0 ms, Vulkan 54.6
  is 18.3, software 59.3 is 16.9). Without run-ahead every game has half its budget to spare (above).
- Every OpenGL `rally` run had a save that waited 13.4 to 14.3 ms for its fence (the largest wait of the run; on
  Vulkan 2.7 to 3.2 ms, and in `burning` 2.1 to 2.9 ms on both). Where in the run it falls was not looked up; it is
  in the means above (once in 2200 saves).

### Compile time of `context_reset` with VDP1 on the GPU

With VDP1 on the GPU the line is `OpenGL programs compiled in T ms (frame output and blit F ms, VDP2 renderer V ms,
VDP1 renderer W ms)` (plan 3b decision 8). Runs: `brimir_vkhost --bios mpr-17933.bin --opengl --no-validation
--frames 5`, the build above copied to a new directory, 2026-12-19 13:32. The caveat of stage 2 holds: a program the
driver finishes at its first use is not in this line.

- **AMD RX 9060 XT** (driver above). The first run at the new path wrote a new cache file in
  `%LOCALAPPDATA%\AMD\OglCache`; cold = that one file deleted before the run (the other applications' files left
  alone), warm = the cache that cold run wrote. 3 cycles of one cold and three warm runs:
  - cold: 1679, 1682, 1677 ms (frame output and blit 98 to 100 ms, VDP2 renderer 1041 to 1042 ms, VDP1 renderer 537
    to 541 ms); the first run at the new path: 1682 ms.
  - warm: 154 to 161 ms over 9 runs (frame output and blit 60 to 63 ms, VDP2 renderer 63 to 65 ms, VDP1 renderer 30
    to 33 ms).
  - Cold is above 1.5 s: the VDP1 renderer adds about 0.54 s to stage 2's 1.25 s (on the earlier driver). Reported for
    stage 4's program-binary cache decision (stage 2c ruling R9). RetroArch's VDP1 figure (793 ms cold, 34 to 41 ms
    warm, plan 3b Task 9) was taken there with another cache state.
- **llvmpipe** (WSL Ubuntu 24.04, Mesa 25.2.8, LLVM 20.1.2, 256 bits; the OpenGL-only GCC 14 build of the same
  commit, `~/brimir-gl-build`, not LTO; after the timed runs):
  - without a cache: 3 cycles of one run with an empty private `MESA_SHADER_CACHE_DIR` and three more with the same
    directory. That directory was on the Windows drive (`/mnt/c`), where Mesa wrote its index but no entry, so all 12
    runs compiled every program: 498 to 551 ms (frame output and blit 11 to 15 ms, VDP2 renderer 368 to 413 ms, VDP1
    renderer 120 to 139 ms); with `MESA_SHADER_CACHE_DISABLE=true`: 477, 507, 479 ms.
  - warm, WSL's default cache (`~/.cache/mesa_shader_cache`, which earlier runs of this branch had filled): 146 and
    145 ms, then 84, 90 and 88 ms (VDP2 renderer 69 to 126 ms, VDP1 renderer 9 to 17 ms).

## Stage 4 OpenGL speed

The speed record of stage 4 (spec decision D14, plan 4b Task 13): the OpenGL renderer draws VDP2 and VDP1 on the GPU
at 1x to 4x, with VDP1 upscaling on (the core's default), as the Vulkan renderer does. D14's bar: full speed at a scale
means two means under 16.7 ms on every game, OpenGL's `cpu` (`gpu_measure.ps1`) and OpenGL's `frame_gpu_us` (GL
timestamps, `gpu_probe.ps1`); p99 is reported, not held to the bar; either mean at or above 16.7 ms stops for the
maintainer. `total` is recorded with its readback caveat, Vulkan's `vdp1_gpu_us` and `all_total` beside OpenGL's GPU
figures with theirs (plan 4b open question 2, ruling R-4b-3).

### 2026-12-22, `feature/opengl-renderer` stage 4b (`632b917`)

One Release+LTO build (`baseline.ps1 -Tree .` on `632b917`, `git status --porcelain`: `?? ocr_result.json` only; the
build the stage 4b gate above reused), both APIs in the same binaries:
`brimir_vkhost.exe` `ADD67810A28D86320B418A12CEB2BF23B2151DC086D80019A45F71A24D3F7F21`,
`brimir_libretro.dll` `8790E7F922ADF7421074F0185478A90DF75FE97A2873190DC7771575661CA681`.

Machine: Ryzen 7 5700G (8 cores, 16 logical), Radeon RX 9060 XT (Windows driver 32.0.32031.5009, stage 3 decision
19), Balanced power plan; every timed run pinned to CPUs 2,4,6,8,10,12,14 (`0x5554`) at High priority. The machine was
quiet (plan 4b Global Constraints): InventorySvc stopped; Spotify, Edge, WhatsApp, Task Manager, RetroArch and WSL
closed (six idle `msedgewebview2` processes and the `wslservice` service were left); the maintainer not using the PC.
No used run started above the 5 % load limit.

- **`cpu` and `total`:** `gpu_measure.ps1 -A <bin> -B <bin> -Api vulkan,opengl -Scales 1,4` (no self-check), 18:49 to
  19:39 (50 min), exit 1, which only means OpenGL is slower than Vulkan by the gate's rule in a case (`rally` 4x and
  `vf2` 4x `total`, `vf2` 4x `cpu`): a comparison of two renderers, not a regression verdict. No run rejected. The six
  games from the recon states (the window's warmup, then 1200 frames), 6 paired rounds.
- **GPU times:** `gpu_probe.ps1 -Bin <bin> -Api vulkan,opengl -Scales 1,2,3,4 -Passes`, 19:39 to 20:04 (24.1 min for
  48 cases, 74 runs with the warm-ups; the README's estimate was 20 min), exit 0, no run rejected. One `--probe` run per
  API x game x scale, a second `--probe-passes` run per Vulkan case; 1200 frames each. Every OpenGL log shows the N x
  sprite surface at the case's scale, frames at that scale and no "upscaling off" line.

**`cpu`, the bar's CPU side** (`gpu_measure.ps1`; the median of the 6 runs' means with [min..max], ms per frame):

| game | scale | Vulkan cpu | OpenGL cpu | OpenGL/Vulkan cpu, paired | Vulkan total | OpenGL total |
|---|---|---|---|---|---|---|
| rally | 1x | 5.38 [5.36..5.40] | 5.34 [5.32..5.37] | -0.58 % [-1.11..-0.13] | 7.40 [7.16..7.51] | 6.18 [6.15..6.36] |
| rally | 4x | 6.18 [6.14..6.20] | 6.14 [6.12..6.18] | -0.41 % [-1.29..0.05] | 13.10 [12.87..13.24] | 13.49 [13.15..13.85] |
| vf2 | 1x | 6.76 [6.76..6.81] | 6.71 [6.68..6.73] | -0.82 % [-1.81..-0.37] | 9.33 [9.22..9.45] | 8.39 [8.31..8.45] |
| vf2 | 4x | 8.98 [8.92..9.03] | 9.20 [9.15..9.47] | +2.75 % [1.85..5.12] | 24.26 [23.96..24.35] | 25.69 [25.48..26.14] |
| pdz | 1x | 6.04 [5.99..6.09] | 5.93 [5.91..6.34] | -1.39 % [-2.84..5.07] | 8.12 [7.92..8.16] | 6.63 [6.59..7.06] |
| pdz | 4x | 6.65 [6.62..6.70] | 6.56 [6.54..6.59] | -1.25 % [-2.08..-0.66] | 11.69 [11.51..11.79] | 11.61 [11.46..11.69] |
| burning | 1x | 7.40 [7.38..7.54] | 7.44 [7.40..7.49] | +0.39 % [-1.15..1.20] | 9.38 [9.19..9.62] | 8.18 [8.10..8.23] |
| burning | 4x | 8.32 [8.28..8.40] | 8.43 [8.40..8.47] | +1.40 % [0.82..1.63] | 14.64 [14.36..14.75] | 14.37 [14.11..14.74] |
| gh | 1x | 5.06 [5.04..5.09] | 4.97 [4.94..5.08] | -1.95 % [-2.35..0.63] | 7.11 [6.96..7.20] | 5.84 [5.79..5.98] |
| gh | 4x | 5.53 [5.49..5.57] | 5.49 [5.44..5.52] | -0.72 % [-1.91..0.04] | 10.76 [10.58..10.78] | 10.71 [10.54..10.77] |
| sfz3 | 1x | 5.25 [5.23..5.28] | 5.18 [5.16..5.19] | -1.58 % [-1.65..-0.92] | 7.31 [7.18..7.41] | 6.10 [6.05..6.12] |
| sfz3 | 4x | 5.84 [5.82..5.87] | 5.85 [5.82..5.86] | -0.05 % [-0.27..0.46] | 11.65 [11.45..11.67] | 11.78 [11.54..11.81] |

**GPU times, the bar's GPU side** (`gpu_probe.ps1`; mean and p99 over the 1200 frames of one run, microseconds; `cpu`
is the probe run's own, ms per frame, the probe on, context only). OpenGL's `frame_gpu_us` is the GPU wall time from
before a shown frame's record to after its draw: VDP2, the VDP1 work recorded with it and the frame output, and any
time the GPU sat idle inside the span while the CPU recorded. It is the GPU time of the shown frame's record and draw
(an upper bound for that work); VDP1 work recorded in sync submits is in `vdp1_gpu_us` (the stage 4b final review,
I3: `burning` made 434 sync submits over 1320 frames, outside the span). `vdp1_gpu_us` covers every VDP1 record call,
sync submits included, so `frame_gpu_us + vdp1_gpu_us` (counting the VDP1 work of the shown frame's record twice) is
a conservative bound for the frame's GPU time: its column, in ms, is computed from the two means. Vulkan has no
whole-frame figure: its `vdp1_gpu_us` is VDP1 alone and `all_total` every VDP1 and VDP2 pass with a timestamp after
each, no frame output pass.

| game | scale | OpenGL frame_gpu_us mean | p99 | OpenGL vdp1_gpu_us mean | p99 | OpenGL frame_gpu_us + vdp1_gpu_us mean, ms | Vulkan vdp1_gpu_us mean | p99 | Vulkan all_total mean | p99 | OpenGL cpu | Vulkan cpu |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| rally | 1x | 531.4 | 1377.0 | 392.4 | 1226.1 | 0.92 | 467.3 | 1609.4 | 582.4 | 1744.8 | 5.375 | 5.486 |
| rally | 2x | 1423.7 | 4151.3 | 1121.6 | 3799.8 | 2.55 | 1267.0 | 4758.0 | 1527.5 | 5192.2 | 5.665 | 5.717 |
| rally | 3x | 2399.1 | 6825.5 | 1822.0 | 6246.7 | 4.22 | 1870.2 | 6381.1 | 2366.5 | 6860.7 | 5.946 | 5.973 |
| rally | 4x | 4851.5 | 15233.1 | 3734.4 | 13713.4 | 8.59 | 3216.8 | 11192.8 | 4110.0 | 12163.2 | 6.202 | 6.233 |
| vf2 | 1x | 864.1 | 1104.7 | 541.6 | 783.9 | 1.41 | 537.3 | 807.3 | 784.5 | 1106.4 | 6.783 | 6.834 |
| vf2 | 2x | 2690.9 | 4194.9 | 1359.8 | 2445.5 | 4.05 | 1201.8 | 1854.7 | 2212.2 | 2854.1 | 7.548 | 7.521 |
| vf2 | 3x | 5312.0 | 7855.2 | 2456.8 | 4515.2 | 7.77 | 1993.1 | 3423.4 | 4039.9 | 5804.1 | 8.333 | 8.238 |
| vf2 | 4x | 8493.6 | 14378.3 | 3647.9 | 8414.7 | 12.14 | 3045.5 | 6289.4 | 6493.6 | 9790.2 | 9.265 | 9.072 |
| pdz | 1x | 381.9 | 761.6 | 242.6 | 613.3 | 0.62 | 232.3 | 607.5 | 331.3 | 713.7 | 5.991 | 6.065 |
| pdz | 2x | 975.0 | 2254.3 | 672.5 | 1931.7 | 1.65 | 658.3 | 1915.3 | 917.5 | 2190.4 | 6.224 | 6.243 |
| pdz | 3x | 1491.5 | 3247.9 | 906.8 | 2598.4 | 2.40 | 885.1 | 2674.1 | 1393.0 | 3198.3 | 6.396 | 6.450 |
| pdz | 4x | 2552.4 | 5422.9 | 1401.9 | 3836.7 | 3.95 | 1155.3 | 3356.5 | 2067.7 | 4320.1 | 6.662 | 6.696 |
| burning | 1x | 381.5 | 1308.7 | 286.0 | 1143.2 | 0.67 | 289.2 | 1195.7 | 411.9 | 1306.2 | 7.481 | 7.599 |
| burning | 2x | 1049.0 | 4181.4 | 829.9 | 3788.2 | 1.88 | 844.9 | 3865.0 | 1123.4 | 4115.8 | 7.836 | 7.846 |
| burning | 3x | 1795.2 | 8046.5 | 1322.2 | 7456.8 | 3.12 | 1341.5 | 7409.7 | 1855.4 | 7865.4 | 8.165 | 8.066 |
| burning | 4x | 3451.5 | 12638.1 | 2502.4 | 11584.7 | 5.95 | 2512.8 | 11706.1 | 3415.8 | 12635.1 | 8.598 | 8.373 |
| gh | 1x | 578.3 | 736.7 | 449.2 | 619.8 | 1.03 | 426.3 | 606.0 | 511.6 | 704.2 | 5.089 | 5.120 |
| gh | 2x | 1601.4 | 2171.8 | 1356.6 | 1929.2 | 2.96 | 1325.1 | 1915.9 | 1533.7 | 2130.0 | 5.167 | 5.210 |
| gh | 3x | 2194.5 | 2571.8 | 1716.1 | 2092.8 | 3.91 | 1654.5 | 2013.8 | 2059.0 | 2427.5 | 5.354 | 5.379 |
| gh | 4x | 2920.9 | 3411.3 | 2167.3 | 2654.5 | 5.09 | 2119.1 | 2580.0 | 2771.3 | 3239.4 | 5.536 | 5.584 |
| sfz3 | 1x | 574.3 | 630.2 | 384.8 | 440.1 | 0.96 | 365.2 | 405.7 | 513.7 | 568.7 | 5.225 | 5.332 |
| sfz3 | 2x | 1532.7 | 1624.4 | 1151.2 | 1292.5 | 2.68 | 1125.1 | 1236.2 | 1486.5 | 1612.8 | 5.465 | 5.481 |
| sfz3 | 3x | 2295.5 | 2415.8 | 1585.6 | 1761.2 | 3.88 | 1537.4 | 1711.1 | 2163.5 | 2298.5 | 5.658 | 5.667 |
| sfz3 | 4x | 3336.1 | 3508.7 | 2097.9 | 2357.5 | 5.43 | 2044.2 | 2287.0 | 3128.4 | 3310.5 | 5.906 | 5.903 |

What this says, and what it does not:

- **The bar: full speed at 1x to 4x on all six games.** OpenGL's largest `cpu` mean is 9.20 ms (`vf2` 4x; its slowest
  run 9.47), its largest `frame_gpu_us` mean 8.49 ms (`vf2` 4x), both about half of 16.7 ms. No mean is near the bar.
  The bar holds on the conservative sum `frame_gpu_us + vdp1_gpu_us` too: its largest is 12.14 ms (`vf2` 4x), then
  `rally` 4x 8.59 and `vf2` 3x 7.77 ms, every other case below 6 ms.
- **p99, reported:** OpenGL's largest `frame_gpu_us` p99 is 15.2 ms (`rally` 4x, max 19.1 ms in one frame), then
  `vf2` 4x 14.4 and `burning` 4x 12.6 ms. These tails follow VDP1's own: OpenGL's `vdp1_gpu_us` p99 is 13.7 ms in
  `rally` 4x and Vulkan's 11.2 ms (`burning` 4x 11.6 and 11.7 ms, the two APIs alike), so they are the games' heavy
  VDP1 frames at 4x, not idle time in the span. The 4.9 ms p99 of Task 10's smoke (`gh`, a busy machine, 120 frames)
  is not seen here: `gh` 0.74 ms at 1x and 3.41 ms at 4x.
- **`cpu`, OpenGL against Vulkan:** within 2 % in every case but `vf2` 4x, where OpenGL is 2.75 % higher (6/6); with
  `burning` +0.4 to +1.4 % this repeats stage 3's pattern at 1x (`burning` higher on OpenGL, `gh` and `sfz3` lower).
  The rest are -2.0 to -0.05 %.
- **`total` is not a renderer comparison** (the hosts' readbacks differ: stage 2 and 3 above). At 4x `total` holds the
  copy of a frame up to 2816 pixels wide: `vf2` 4x is 24.3 ms on Vulkan and 25.7 ms on OpenGL, above 16.7 ms on both,
  which a frontend does not pay (D14). At 1x OpenGL's `total` is 9.9 to 17.5 % below Vulkan's, as before; at 4x the
  two are within 0.6 % except `rally` (+2.2 % OpenGL), `vf2` (+6.2 %) and `sfz3` (+1.1 %), `burning` -2.1 %.
- **OpenGL's GPU time against Vulkan's (one run each, so a rough comparison):** OpenGL's `vdp1_gpu_us` is within 6 %
  of Vulkan's in most cases; lower in `rally` at 1x and 2x (-16 and -11 %); higher at 4x in `rally` (+16 %), `vf2`
  (+20 %) and `pdz` (+21 %), and in `vf2` at 2x and 3x (+13 and +23 %). `frame_gpu_us` against Vulkan's `all_total`
  (other spans: the frame output pass and the idle time on GL, a timestamp after each pass on Vulkan): -9 to +15 % in
  most cases, +18 to +31 % in `rally` 4x, `pdz` 4x and `vf2` at 2x-4x (the hi-res game). Where OpenGL's extra GPU
  time at high scales lies (VDP1's N x passes, VDP2's, the frame output) was not looked for; it is well inside the
  budget.

### Compile time of `context_reset` with VDP1 upscaling

At an internal resolution above 1x with VDP1 upscaling on, the VDP1 back half compiles its 11 N x programs at the
first N > 1 (plan 4b decision 4) and logs `OpenGL VDP1: the 11 VDP1 upscaling programs compiled in N ms`; they are in
the VDP1 renderer's share of `OpenGL programs compiled in T ms (...)`. At 1x they are not compiled. Runs:
`brimir_vkhost --bios mpr-17933.bin --opengl --internal-resolution 2 --frames 10 --no-validation`, the build above
copied to a new directory, 2026-12-22 18:47 (before the timed runs). The caveat of stage 2 holds: a program the driver
finishes at its first use is not in these lines.

- **AMD RX 9060 XT** (driver above). The first run at the new path wrote a new cache file in
  `%LOCALAPPDATA%\AMD\OglCache` (`28F768165A713B37...parc`); cold = that one file deleted before the run (the other
  applications' files left alone), warm = the cache that cold run wrote. 3 cycles of one cold and three warm runs:
  - cold: 5045, 4855, 4865 ms (frame output and blit 97 to 99 ms, VDP2 renderer 1157 to 1192 ms, VDP1 renderer 3588
    to 3756 ms), of which the 11 N x programs 3205, 3041, 3055 ms; the first run at the new path: 5027 ms (N x
    3024 ms). With the debug flag (no `--no-validation`), one cycle: cold 4892 ms (N x 3025 ms).
  - warm: 316 to 370 ms over 9 runs (frame output and blit 61 to 64 ms, VDP2 renderer 65 to 83 ms, VDP1 renderer 188
    to 234 ms), of which the N x programs 157 to 190 ms; with the debug flag 364 to 371 ms (N x 204 to 212 ms).
  - **The N x programs take about 3.0 to 3.2 s cold, above D6's 1.5 s line**, so a first start with upscaling on now
    takes about 4.9 to 5.0 s of compiling on this driver (stage 3's 1.68 s plus the N x programs). Reported for the
    program-binary cache decision (D6: declined in stage 4, recorded here). The driver caches per executable path and
    set of programs, so a user pays it once per frontend, core update or driver update, as stage 2c's ruling says.
    Warm, the N x programs add about 160 ms. Plan 4b Task 3's 165 ms on AMD matches the warm figure (its cache state
    was not recorded).
- **llvmpipe** (WSL Ubuntu 24.04, Mesa 25.2.8, LLVM 20.1.2, 256 bits; the OpenGL-only GCC 14 build of the same
  commit, `~/brimir-gl-build`, Release, not LTO; 2026-12-22 23:31, after every Windows run and test had ended; the
  same arguments with `LIBGL_ALWAYS_SOFTWARE=1`):
  - with `MESA_SHADER_CACHE_DISABLE=true`: 1311, 1164, 1162 ms (VDP2 renderer 377 to 461 ms, VDP1 renderer 777 to
    843 ms), of which the N x programs 739, 676, 675 ms.
  - cold, an empty private `MESA_SHADER_CACHE_DIR` under `/tmp` (not `/mnt/c`, stage 3's lesson): 1201, 1236, 1272 ms
    (N x 696, 726, 720 ms) in 3 cycles.
  - warm, the same directory, three runs after each cold one: 146 to 238 ms over 9 runs (VDP2 renderer 102 to 184
    ms, VDP1 renderer 38 to 49 ms), of which the N x programs 29 to 37 ms.
  - The N x programs add about 0.7 s cold to stage 3's 0.5 s here; plan 4b Task 3's 756 ms cold and 32 ms warm agree.
