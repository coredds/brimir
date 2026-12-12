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

Vulkan renderer, `gpu_hash_runs.ps1 -Out <dir> -Games -Roms F:\OneDrive\Roms\saturn -Bin <bin>` on each build:
31 cases (13 BIOS + 18 game: `rally`, `vf2`, `pdz`, `burning`, `gh` and `sfz3` at 1x, 2x and 4x), every case exit 0,
each run exit 0. Compared with `git diff --no-index --stat <a> <b>`:

| pair | cases | differences |
|---|---|---|
| pre / post | 31 | 0 |
| post / master | 31 | 0 |

Software renderer, `prove.ps1 -Base <a> -New <b> -States`: 9 windows x 2 modes (18 pairs), every frame hash and audio
hash on all 18, and the state hash after every frame on the 9 unthreaded runs.

| pair | pairs | result |
|---|---|---|
| pre / post | 18 | identical (exit 0) |
| post / master | 18 | identical (exit 0) |

The three benches differ (SHA-256 `1A1E98E16FFDBCAF`, `A4273ED8D04773DD`, `5D3BD7D14E5412DC`), so neither run was a
self-compare.

Result: on these cases the refactor changed no output, and neither did the commits on master after it.
