# libretro buildbot

libretro's buildbot (buildbot.libretro.com, RetroArch's Online Updater) builds cores on its GitLab server,
git.libretro.com, which mirrors each core's repository and runs the core's `.gitlab-ci.yml`. Brimir's
[`.gitlab-ci.yml`](../../.gitlab-ci.yml) extends libretro's CMake templates
([ci-templates](https://git.libretro.com/libretro-infrastructure/ci-templates)) for Windows x64, Linux x64 and arm64,
and Android arm64-v8a (macOS arm64 is off at present, below). Each template runs `cmake -DCMAKE_BUILD_TYPE=Release
$CORE_ARGS . -B$BUILD_DIR` and `cmake --build $BUILD_DIR --target brimir_libretro`, then takes the core from
`$BUILD_DIR/$EXTRA_PATH` (Brimir puts DLLs in `bin/` and shared libraries in `lib/`).

| Job | Toolchain (libretro image) | Notes |
| --- | --- | --- |
| `libretro-build-windows-x64` | MXE, MinGW-w64 GCC 16 (`libretro-build-mxe-win-cross-cores:gcc16`) | The C++ runtime and winpthreads are linked in (`CMakeLists.txt`, `MINGW`): the DLL imports only Windows DLLs |
| `libretro-build-linux-x64` | GCC 14 on Ubuntu 18.04 (`libretro-build-amd64-ubuntu:backports`) | The default image's GCC 9 cannot build C++20. The C++ runtime is linked in, so the core needs only glibc 2.27 or later |
| `libretro-build-linux-aarch64` | GCC 14 on Ubuntu 24.04 (`libretro-build-aarch64-ubuntu:latest`) | The copy on Docker Hub is older (CMake 3.25, no GCC 14): [`aarch64.Dockerfile`](aarch64.Dockerfile) rebuilds the current toolchain |
| `libretro-build-osx-arm64` | off (2026-12-23): no macOS builds until the maintainer says so; commented out in `.gitlab-ci.yml` | `MACOSX_DEPLOYMENT_TARGET` 14.0 when on |
| `android-arm64-v8a` | NDK 29 (`libretro-build-android:latest`) | API level 26, as Brimir's releases |

On Linux and Android (`src/libretro/libretro_exports.map`) and macOS (`-exported_symbol`) the core exports the libretro API only.

Known difference: the Windows job's core (MinGW GCC 16, LTO) does not run frame for frame like Brimir's MSVC and Linux
cores in Sonic R, and is not always repeatable with threaded VDP rendering (README, "Save states, run-ahead, rewind and
netplay", Netplay). Building it without LTO, or turning both Threaded VDP options off, makes it match; the cause is
open. To reproduce: `brimir_vkhost --fixed-date --hash` from boot against the artifact of the `libretro buildbot`
workflow; `brimir_state_diff` names the first differing state's sections (the SCU DSP's DMA write address, then sound
RAM, around frame 78).

## Checking the jobs on GitHub

[`.github/workflows/libretro-buildbot.yml`](../../.github/workflows/libretro-buildbot.yml) runs the same jobs, in the
same images where libretro publishes them on Docker Hub (`reallibretroretroarch/*`; Windows, Android). The Linux x64
image is not published there and the Linux arm64 copy is out of date: [`backports.Dockerfile`](backports.Dockerfile) and
[`aarch64.Dockerfile`](aarch64.Dockerfile) rebuild their toolchains. The workflow runs on changes to the build files,
weekly and by hand; its macOS entry (a GitHub macOS runner) is off at present (commented out in the matrix).

- [`gitlab_job.py`](gitlab_job.py) `<.gitlab-ci.yml> <job> <dir>` writes the shell script GitLab would run for a job:
  it fetches the included templates from git.libretro.com, merges them and resolves `extends` as GitLab does, and
  expands the variables. `job.sh` is `before_script` and `script`, `after.sh` the `after_script` (GitLab runs it in a
  new shell and ignores its failure), `job.env` the image, runner tags and artifacts.
- [`check_core.sh`](check_core.sh) `<core> <linux|android|windows|macos>` checks a built core: only system libraries
  (no C++ runtime DLL or shared object), exactly the libretro API exported (`tools/android/libretro_exports.txt`),
  Android's 16 KB page alignment, the minimum macOS. On Linux it prints the newest glibc version the core needs.

Locally, with Docker: `python3 tools/libretro-ci/gitlab_job.py .gitlab-ci.yml libretro-build-windows-x64 /tmp/job`,
then run `/tmp/job/job.sh` and `/tmp/job/after.sh` in the job's image from the repository root.

## Getting the core onto the buildbot

1. The jobs pass on GitHub (above).
2. Ask libretro (their Discord, #programming or #infrastructure) to mirror the repository on git.libretro.com. Once
   it is mirrored every push builds, and the cores appear on buildbot.libretro.com and in the Online Updater.
3. Send `resources/info/brimir_libretro.info` to `dist/info/` in
   [libretro-super](https://github.com/libretro/libretro-super) as a pull request (done: libretro-super#2245). RetroArch
   only offers a core for content when it has the core's info file. libretro-core-info no longer takes pull requests:
   its `make update` copies libretro-super's `dist/info`.
