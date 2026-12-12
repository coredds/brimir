# Regression gate of the GPU renderers

This file records the checks that a change to the GPU renderers leaves the output and the speed as they were, and the
result of each run. It starts with the audit of the shared-layer refactor; the scripts are described in `README.md`
(`baseline.ps1`, `prove.ps1`, `measure.ps1`) and `gpu_hash_runs.md` (`gpu_hash_runs.ps1`).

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

The new cases are deterministic: two runs on post were identical (51 cases, 0 differences) before the three runs.
Compared with `git diff --no-index --stat <a> <b>`:

| pair | cases | differences |
|---|---|---|
| pre / post | 51 | 0 |
| post / master | 51 | 0 |

The two VDP1 op dumps (`vdp1ops_150.bin`, `vdp1ops_300.bin`: the op lists and the FBRAM slices before and after them)
are byte-identical on the three builds as well.

Software renderer, `prove.ps1 -Base <a> -New <b> -States`: 9 windows x 2 modes (18 pairs), every frame hash and audio
hash on all 18, and the state hash after every frame on the 9 unthreaded runs.

| pair | pairs | result |
|---|---|---|
| pre / post | 18 | identical (exit 0) |
| post / master | 18 | identical (exit 0) |

The three benches differ (SHA-256 `1A1E98E16FFDBCAF`, `A4273ED8D04773DD`, `5D3BD7D14E5412DC`), so neither run was a
self-compare.

Result: on these cases the refactor changed no output, and neither did the commits on master after it.
