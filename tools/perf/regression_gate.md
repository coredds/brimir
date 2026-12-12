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
