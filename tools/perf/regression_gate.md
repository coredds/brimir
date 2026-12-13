# Regression gate of the GPU renderers

This file records the checks that a change to the GPU renderers leaves the output and the speed as they were, and the
result of each run. It starts with the audit of the shared-layer refactor; the scripts are described in `README.md`
(`baseline.ps1`, `prove.ps1`, `measure.ps1`, `gpu_measure.ps1`, `regression_gate.ps1`) and `gpu_hash_runs.md`
(`gpu_hash_runs.ps1`).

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

Result: `GATE: PASS` at the default parameters, in the second of two runs. The first ended with `GATE: FAIL` because
its Vulkan timing was not measured. The output is identical on both renderers. One finding is below the limit: on the
Vulkan renderer `cpu` is 0.82 to 1.38 % slower in all 12 cases. The cause is the position of unchanged code in
`brimir_libretro.dll`, not the code the branch changed ("The Vulkan slowdown and its cause" below), and the slowdown
is accepted.

Both runs compared the same two builds (the runs' `gate.md` and `provenance.json`; SHA-256 in full):

- base, commit `d5a6a9acef722e436114819602a95b950c70791b`, `git status --porcelain` at build: clean (the master build
  of the audit above):
  `brimir_bench.exe` `5D3BD7D14E5412DC271D46D6544960E447A533D3E3380156B7B5E37E2FFFF3B2`,
  `brimir_libretro.dll` `FC55EFF047528CBA8B4D18E46C59C6EC44757BFCD644E9370821D5DBACA39EFD`,
  `brimir_vkhost.exe` `0D8DC9B0163179BF59EC1F4E78F1DA7453E9805B252BC50C62275ADDCD1D21B4`
- tree, commit `274c4e3191e44bc3b0e26e2baa7756d926efa428`, `git status --porcelain` at build: `?? ocr_result.json`
  (one untracked file in the repository root, which no build file names; no change to a tracked file):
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
of 6 rounds (the 3.59 % is round 6, B at 16.516 ms against 15.948 to 16.063 for its other five runs). Run 2 measured
the same cell with the same binaries as `noise` (0.03 %, 3 of 6 rounds).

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

#### The Vulkan slowdown and its cause

Looked for on 2026-12-13 after run 2 (08:07 to 10:38), with `baseline.ps1 -Commit` builds of single commits of the
branch and scratch builds of `274c4e3` with one change each. The timing runs below are `gpu_measure.ps1 -A <d5a6a9a>
-B <build> -Games 'gh,burning' -Scales 1 -Rounds 8 -SelfCheck -SelfCheckGames gh` unless stated: `gh` and `burning`
at 1x, 8 paired rounds, 32 runs, none rejected or re-run in any of them. The builds, logs and scripts are under
`%TEMP%\opencode\gpu-gate\slow`, not in git.

Result: the slowdown is not the cost of the branch's logic. Commit `a30cda6` (the attach loop moved into the shared
core) changed the size of two functions that run at attach and detach only and are linked ahead of the emulator in
`brimir_libretro.dll`. The emulator's code behind them, with the same functions of the same sizes, sits 48 bytes
lower since then, and at that position it runs about 1 % slower on this machine.

Which commits are slower than `master` (A is `d5a6a9a`; "code" is the offset of the emulator's code in the DLL
against its offset in `d5a6a9a`'s; the self-check is the base against itself on `gh` 1x, spread of `cpu`):

| B | code | gh cpu % [min..max] | gh total % | burning cpu % [min..max] | burning total % | self-check |
|---|---|---|---|---|---|---|
| `69e2e25`, the sync result | 0 | 0.05 [-0.34..3.83] noise (5/8) | 0.13 noise (5/8) | 0.18 [-0.31..0.65] noise (6/8) | 0.25 SLOWER (8/8) | 0.89 % |
| `2adc531`, adds the fence poll | 0 | -0.04 [-1.36..1.46] noise (4/8) | 0.03 noise (4/8) | 0.03 [-3.32..0.98] noise (4/8) | 0.25 noise (6/8) | 0.70 % |
| `e315aa5`, the parent of `a30cda6` | 0 | -0.09 [-0.45..0.15] noise (4/8) | -0.02 noise (4/8) | -0.04 [-0.58..0.19] noise (6/8) | -0.31 noise (6/8) | 0.60 % |
| `a30cda6`, the attach loop | -48 | 0.96 [0.17..1.17] SLOWER (8/8) | 0.69 SLOWER (7/8) | 1.28 [1.10..1.43] SLOWER (8/8) | 1.01 SLOWER (8/8) | 1.82 % |
| `274c4e3`, the head (run 2 above, 6 rounds) | -48 | 1.01 [0.56..2.06] SLOWER (6/6) | 0.80 SLOWER (5/6) | 1.33 [1.11..1.71] SLOWER (6/6) | 0.80 SLOWER (6/6) | 0.88 % |

The slowdown appears with `a30cda6`, whose changes run at attach and detach only. In run 2 the logs of the A and the
B run of a case differ in the times only (compared on `gh` 1x, round 1: the same counts of submits, readback slices
and merges).

Scratch builds of `274c4e3`:

| A | B | code of B | gh cpu % [min..max] | gh total % | burning cpu % [min..max] | burning total % | self-check |
|---|---|---|---|---|---|---|---|
| `d5a6a9a` | the fence poll at the record call removed | -48 | 1.25 [-0.43..3.60] noise (6/8) | 0.73 noise (6/8) | 1.25 [0.85..4.44] SLOWER (8/8) | 0.74 SLOWER (8/8) | 2.54 % |
| `d5a6a9a` | 48 bytes of padding | 0 | 0.04 [-0.11..0.49] noise (5/8) | 0.17 SLOWER (7/8) | 0.13 [-2.83..0.26] noise (5/8) | -0.17 noise (5/8) | 0.28 % |
| `274c4e3` | 48 bytes of padding | 0 | -1.06 [-1.47..3.47] faster (7/8) | -0.46 faster (7/8) | -1.03 [-2.42..-0.51] faster (8/8) | -0.79 faster (7/8) | 0.56 % |

The evidence:

- The fence poll is not the cause. The branch added one `vkGetFenceStatus` to every `retro_run` (the core asks
  whether a context's earlier work has completed before it records into the context again). A build that times that
  call measured a mean of 0.664 microseconds (`gh`) and 0.747 (`burning`) over 1317 calls in 1320 `retro_run`, the
  longest 4.7 and 8.3: under a microsecond per frame, against a `cpu` difference of 50.5 (`gh` 1x) and 97.5
  (`burning` 1x) microseconds per frame in run 2. The commit that added the poll shows no slowdown (`2adc531` above),
  and `274c4e3` without the poll is still slower (first row of the scratch builds; `gh` has the same median as
  `burning` there, but in 6 of 8 rounds only).
- The time is lost in the emulation, not at the renderer's work. In the logs of run 2, 68 to 90 % of the `cpu`
  difference of each of the 12 cases (medians of the paired differences) lies between the start of `retro_run` and
  the game's first input request, which comes from inside the emulated frame, before the renderer records and
  submits; the time of the readback merges differs by at most 4.9 microseconds per `retro_run`.
- The software renderer through the same DLL is slower by the same amount. `brimir_vkhost` without `--vulkan`
  (its log says `renderer software`, so none of the branch's changed code runs), `d5a6a9a` against `a30cda6`, 8
  rounds with the method of `gpu_measure.ps1` but no re-runs of outliers (a scratch script): `gh` `cpu` 1.05 %
  [0.39..2.45] `SLOWER` (8/8), `burning` 1.40 % [1.01..6.72] `SLOWER` (8/8); self-check spread 0.83 %. The gate's
  `sw-speed` did not see this because it times `brimir_bench.exe`: in the bench of `d5a6a9a`, `e315aa5`, `a30cda6`
  and `274c4e3` the emulator's code is at one and the same offset.
- What moved. From the linker maps of `e315aa5` and `a30cda6` (rebuilt with `/MAP`; the `.text` sections of the
  rebuilds are byte-identical to those of the measured DLLs, 4078796 and 4079324 bytes): two functions ahead of the
  emulator changed size, `VulkanOutput::Impl::DetachRendererIdle` from 5632 to 5568 bytes and the call thunk of a
  lambda in `CoreWrapper::InstallVulkanRenderer` from 208 to 224, 48 bytes less in all. The 3822 functions and
  labels linked behind them, at `.text` offsets 0x057210 to 0x316300 (2857388 bytes: `sh2.cpp` 1025,
  `vdp_renderer_sw.cpp` 926, `scsp.cpp` 124, `vdp.cpp` 112, `saturn.cpp` 93, `scu.cpp` 90 and others), each moved by
  -48 bytes and none changed size. The two measured DLLs compared byte for byte over that range with the 48 bytes
  taken into account: 27941 of 2879744 bytes differ, in 20182 runs of 1 to 3 bytes. Runs that short are what a move
  leaves in 4-byte displacements and addresses; the differing bytes were not disassembled, so a changed instruction
  among them is not excluded. The first 40 bytes of twelve large functions of that range were then searched in
  every build's DLL: they are at the offset of `d5a6a9a` in `69e2e25`, `2adc531` and `e315aa5`, and 48 bytes lower
  in `a30cda6`, `274c4e3` and the build without the poll.
- Moving the code back removes the slowdown. `274c4e3` with 48 one-byte `nop` instructions at the start of
  `DetachRendererIdle` (executed once per detach, never in a frame) has the emulator's code at the offset of
  `d5a6a9a` again, with every change of the branch, the poll included, still in it. Against `d5a6a9a` its `cpu` is
  `noise` (0.04 and 0.13 %), and it is 1.06 and 1.03 % faster than `274c4e3` (the last two rows of the scratch
  builds).
- Other amounts of padding give other speeds. Five builds of `274c4e3` that differ only in the number of `nop`
  instructions, each against `d5a6a9a` in the same rounds, software renderer through the DLL (8 rounds, 96 runs,
  none failed or started busy; self-check spread 2.4 %):

  | padding | code | gh cpu % [min..max] | burning cpu % [min..max] |
  |---|---|---|---|
  | none (`274c4e3`) | -48 | 1.64 [-0.56..4.19] noise (6/8) | 0.92 [0.01..6.98] SLOWER (8/8) |
  | 48 bytes | 0 | 0.17 [-1.11..0.62] noise (4/8) | 0.18 [-0.79..1.09] noise (6/8) |
  | 64 bytes | +16 | 1.51 [-0.95..4.46] SLOWER (7/8) | 1.27 [0.18..1.83] SLOWER (8/8) |
  | 112 bytes | +48 | 0.72 [-0.76..2.90] noise (5/8) | 2.48 [1.36..3.73] SLOWER (8/8) |
  | 128 bytes | +64 | -0.11 [-1.30..0.22] noise (5/8) | 0.59 [-0.07..6.67] SLOWER (7/8) |

Decision: the slowdown is accepted and recorded here. No padding is committed: it would hold only until the next
change in the size of code linked ahead of the emulator. The next such change may move the emulator's code again, to
a faster or to a slower position: in the table above the medians of the same source against `master` go from -0.11 %
(`noise`) to 2.48 % slower (`burning`, 8 of 8 rounds) with nothing changed but the padding, and 2.48 % is above the
gate's limit of 2 %.

Not known, or not measured:

- Which code is sensitive to its position, and why. The whole emulator moved together; the function or loop that
  loses the time was not found, nor the mechanism in the processor. In the five placements the two that are a
  multiple of 64 bytes from `master`'s (0 and +64) are the fast ones, which fits a dependence on the position within
  64-byte lines; five points do not prove it.
- A residue with the code back at `master`'s offset. In the software runs of the padding table, the time before the
  first input request is still 0.31 % (`gh`) and 0.40 % (`burning`) slower with 48 bytes of padding, in 8 of 8 rounds
  each (`cpu`: `noise`), and 0.22 % (5/8) and 0.56 % (8/8) with 128 bytes. On Vulkan the padded build's `gh` `total`
  is 0.17 % `SLOWER` (7/8) with `cpu` at `noise`. Between `e315aa5` and `a30cda6` two other groups of functions moved
  (680 by -2496 bytes, 2647 by +560); where they are in the padded builds was not checked. `69e2e25` showed `burning`
  `total` 0.25 % `SLOWER` (8/8) once, which the two later commits, which contain its changes, did not repeat.
- Scope. Only `gh` and `burning` at 1x were measured again; the other four games and 4x have run 2 only. One CPU
  (Ryzen 7 5700G), one GPU and driver: on another processor the effect of the position may differ or vanish, and
  `vkGetFenceStatus` may cost more on another driver. Each DLL ran with the `brimir_vkhost.exe` of its own build.
- The noise of these runs. `gh` is `noise` at 6 of 8 rounds in two of the slow builds (the build without the poll,
  and `274c4e3` in the padding table), with medians like the others (1.25 and 1.64 %). The self-check of the
  `a30cda6` run passed (spread 1.82 %), but its paired `cpu` ratio was positive in 4 of 4 rounds (median 1.45 %),
  although both sides were the same build. The first self-check of two runs failed (spread 4.76 % for `69e2e25`,
  4.88 % for the padded build against `d5a6a9a`); both were repeated ten minutes later and passed.

A known limit of the gate follows from this. `sw-speed` times `brimir_bench.exe`, so it cannot see an effect of the
code's position in `brimir_libretro.dll`, the binary a frontend loads; `vk-speed` runs the DLL and did see it. The
gate has no check that tells such an effect from a slower renderer: here the two were told apart by timing the two
DLLs on the software renderer through `brimir_vkhost`, and by locating the emulator's code in each DLL.

#### Tests

On `274c4e3`, 2026-12-13, after run 2:

- `ctest --test-dir build --output-on-failure` with `BRIMIR_REQUIRE_VULKAN=1`, on the dev build (up to date before
  the run: `ninja: no work to do`), 10:41 to 11:04, exit 0: `100% tests passed out of 7` (as the redirected log has
  the line), `Total Test time (real) = 1398.31 sec`.
- The build without Vulkan (`build-novk`, `BRIMIR_VULKAN=OFF`, targets `brimir_tests` and `brimir_libretro`)
  succeeds, and its `brimir_tests.exe "[gpu-common]"` ends with `All tests passed (2172 assertions in 56 test cases)`.
- `Invoke-Pester tools/perf/tests` (Pester 3.4.0): `Passed: 128 Failed: 0 Skipped: 0 Pending: 0 Inconclusive: 0`.

CI had not run on the branch when this entry was written.
