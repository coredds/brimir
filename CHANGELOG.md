# Changelog

All notable changes to the Brimir project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

---

## [Unreleased]

### Added
- **Threaded Sound (SCSP)** (core option in Audio, off by default) - runs the sound processor on a CPU core of its own.
  On a slow handheld (Anbernic RG35XX SP, SH-2 JIT on) a frame took 20 to 34 % less time in Sega Rally, Burning Rangers,
  Panzer Dragoon II Zwei, Guardian Heroes and Street Fighter Zero 3, and about the same in Virtua Fighter 2 and Fighters
  Megamix. The picture, the sound and the save states are the same with it.

### Fixed
- **Short hitches with the SH-2 JIT on ARM64** (experimental, off by default) - code that the game starts to run is no
  longer compiled all at once, and until it is compiled it runs at nearly the speed it has with the JIT off. On the slow
  cores of a Retroid Pocket 6, after loading a state into a fresh session, the frame that suffered most took 13 to 36 ms
  longer than with the JIT off in the seven games measured; now it takes at most 14 ms longer, and in Guardian Heroes and
  Street Fighter Zero 3 no frame takes longer. The average speed is about the same.

### Changed
- **Faster SH-2 JIT on ARM64** (experimental, off by default) - less work around the compiled code each time the two
  CPUs take turns. On an Anbernic RG35XX SP (with Threaded Sound on) a frame takes about 10 % less time in Sega Rally, 8 %
  in Guardian Heroes, 6 % in Burning Rangers and about 2 % in Virtua Fighter 2, Panzer Dragoon II Zwei and Fighters
  Megamix. Street Fighter Zero 3 is about as fast as before.
- **Faster background drawing** (software renderer) - scrolling backgrounds in 16 and 256 colours are decoded eight dots
  at a time. On an Anbernic RG35XX SP (SH-2 JIT and Threaded Sound on) a frame takes about 9 % less time in Virtua
  Fighter 2 and in the BIOS menu, 7 % in Fighters Megamix, 6 % in Street Fighter Zero 3 and 3 % in Burning Rangers and
  Panzer Dragoon II Zwei. Guardian Heroes is as fast as before; Sega Rally takes 1 to 2 % longer. On a PC, Virtua
  Fighter 2 takes about 10 % less time and Sega Rally about 2 % longer. The picture is the same.

## [0.19.0] - 2026-12-28

### Added
- **2x internal resolution on Android** (Vulkan renderer; 1x stays the default) - tested on one device, a Retroid Pocket 6
  (Snapdragon 8 Gen 2, Adreno 740): eight games and the BIOS menu draw the same frames as on a PC at 2x, 600 each, in
  about 4 to 12 ms per frame on its fast cores. It may not work on every GPU: an older version froze a Samsung Galaxy A56
  at 2x, and it was not tried there again. Save first, and go back to 1x if the device freezes. Reports are welcome.

### Fixed
- **Missing dots in upscaled sprites and polygons on Adreno GPUs** - at 2x about every third dot of a rectangle's row was
  lost on the Retroid Pocket 6, because its driver compiled the shader wrongly.

### Changed
- **Faster GPU rendering** (Vulkan and OpenGL renderers) - rarely used code has shaders of its own, transparent meshes are
  drawn only where there are any, and the work is handed to the GPU in bigger groups. On the Retroid Pocket 6 the GPU
  time of a frame at 1x fell on average from 7.2 to 3.0 ms in Virtua Fighter 2, 6.7 to 2.8 ms in Fighters Megamix and 3.5
  to 1.4 ms in Sega Rally; at 2x from 28.7 to 7.4, 22.6 to 6.0 and 13.8 to 4.4 ms (2x was not offered before). On a
  Radeon RX 9060 XT at 4x the five games measured take 42-60 % less GPU time with Vulkan and 40-57 % less with OpenGL,
  and Burning Rangers' slowest 1% of frames went from about 10 to 3.6 ms with Vulkan. The picture is the same.
- The core has more shaders to compile when a game starts with the Vulkan or OpenGL renderer, which can take a little
  longer the first time.
- macOS builds (Apple Silicon) are on again; 0.16.0 to 0.18.0 have no macOS core.
- Save states and saves are unchanged from 0.18.0 (format 14): states load in either version. Netplay peers should use
  the same Brimir version.

## [0.18.0] - 2026-12-26

### Added
- **SH-2 JIT on ARM64** (core option "SH-2 JIT (Experimental)", off by default; Android and Linux) - runs the Saturn's
  two main CPUs as native ARM code, with exactly the same results as the interpreter. On a Retroid Pocket 6 a whole
  frame with the Vulkan renderer took 14-22 % less time on the fast cores and 19-26 % less on the slow ones, in the
  seven games measured. It can be switched while playing. The longest frames get longer when much new code runs at once
  (up to about 15 ms of CPU time on the fast cores and 60 ms on the slow ones). Games that need SH-2 cache emulation,
  such as Astal, keep using the interpreter, and VDP1 Exact Corners has no effect with the JIT. RetroArch's log says
  when it goes on or off. Tried in RetroArch on the Retroid Pocket 6; the Linux ARM64 build was not run on a device.
  The x86-64 JIT is unchanged.
- **The disc is read ahead of the game** - a thread keeps the next 1.7 to 3.4 s of the disc read and decompressed, in
  about 1.2 MB of memory, and fetches the start of a music track or file while the emulated drive is still seeking. The
  emulated CPUs no longer wait for the storage then, which could make the sound stutter (for example when a race and its
  music start in Sega Rally) if the disc was not in memory. The emulation is the same. Every disc format; always on.

### Fixed
- **Android says "RetroArch isn't responding" while a game loads** - with Preload Disc to RAM on (the default), the core
  copied the whole disc into memory before the game started: about 5 s for a 455 MB disc on the Retroid Pocket 6's SD
  card, the time after which Android shows that message if a button was pressed. The copy now runs in the background
  while the game starts, on every system and for every disc format: discs of 407 to 487 MB on that card start in 0.7 s
  instead of 5.4 to 6.0 s. The copy steps aside whenever the game reads the disc.
- **Preload Disc to RAM = OFF was ignored** when a game started: the disc was copied all the same, and the setting was
  used only for discs changed while playing. It is used for every disc now, and the log says what is done.

### Changed
- **Preload Disc to RAM** copies a disc only if it is no bigger than an eighth of the device's memory (roughly 450 MB
  on a 4 GB device, 230 MB on a 2 GB one), so that devices with little memory do not run out of it. Bigger discs are read from the file,
  with the read-ahead.
- Save states and saves are unchanged from 0.17.1 (format 14): states load in either version. Netplay peers should use
  the same Brimir version.
- There is no macOS core in this release: macOS builds are paused.

## [0.17.1] - 2026-12-26

### Fixed
- **Vulkan on Adreno GPUs: missing sprites and wrong blends** - on a Retroid Pocket 6 (Snapdragon 8 Gen 2, Adreno 740)
  games such as Sega Rally and Fighters Megamix lost sprites, because the GPU's driver compiled the step that puts the
  layers in order wrongly. The step is now written the way the software renderer does it, and 600 frames in each of
  nine scenes are identical to the software renderer's on that device. Other Adreno GPUs may have been affected; only
  this one was tried.
- **Vulkan on Adreno GPUs: VDP1 pipelines** - some of the pipelines that draw polygons and sprites did not build with
  that driver.

### Changed
- **Faster VDP2 backgrounds** (Vulkan and OpenGL renderers) - each kind of background layer has its own shader, and
  only the layers on screen are drawn. On the Retroid Pocket 6 at 1x the GPU time of a whole frame fell from 19.8 to
  7.3 ms in Virtua Fighter 2 (with deinterlacing), 16.6 to 6.7 ms in Fighters Megamix, 6.2 to 4.0 ms in Sega Rally and
  6.0 to 3.1 ms in Panzer Dragoon Zwei. On a Radeon RX 9060 XT at 4x the backgrounds take 19-44 % less GPU time in the
  three games measured (Vulkan). The picture is the same.
- Save states and saves are unchanged from 0.17.0 (format 14): states load in either version. Netplay peers should use
  the same Brimir version.
- There is no macOS core in this release: macOS builds are paused.

## [0.17.0] - 2026-12-26

### Added
- **VDP1 Crack Fill** (core option, experimental and off by default; Vulkan and OpenGL renderers at 2x-4x with VDP1
  Upscaling) - closes the thin see-through gaps between polygons that show at higher internal resolutions, such as the
  slits in Sega Rally's distant road. Games round polygon corners to whole Saturn pixels, so surfaces that meet at 1x
  can leave a gap thinner than one pixel at 2x-4x; the fill colours it from the nearer of the two polygons beside it.
  The game's own transparency (mesh, transparent texels) and gaps a Saturn pixel wide or more are left alone. It
  applies at once and does not change save states. It adds 16, 36 or 64 MiB of GPU memory at 2x, 3x or 4x, and 0.3-0.9
  ms of GPU time per frame at 4x in the five games measured (Radeon RX 9060 XT).
- **VDP1 Exact Corners** (core option, experimental and off by default, "Heavy"; Vulkan and OpenGL renderers at 2x-4x
  with VDP1 Upscaling) - polygons are drawn with the corners the game calculated instead of the whole Saturn pixels it
  rounded them to, so 3D shakes less and distant objects are clearer. The core follows both SH-2s and their DMA for
  it, which takes CPU time: 7 % more per frame in Sega Rally, 18 % in Virtua Fighter 2 and 22 % in Fighters Megamix
  (0.3, 1.2 and 1.6 ms on a Ryzen 7 5700G). The emulation and the save states stay the same. It recovers 99 % or more
  of the rounded corners in the five games measured. It works best with VDP1 Crack Fill: exact corners alone show
  about 30 % more of the thin gaps than whole ones, and the fill closes nearly all of them. It has no effect with SH-2
  JIT, and corners calculated on the SCU DSP stay as they are. The vertex tracker is a port of rmccune83's work for
  Mednafen.
- **ST-V ROM sets in `.7z` files** - a MAME set packed as `.7z` loads as a `.zip` does (issue #13): recognised by its
  contents, every file checked by its CRC-32, and a clone's parent may be a `.zip` or a `.7z`. Archives made with LZMA
  or LZMA2 (7-Zip's default) or stored work, solid ones too; encrypted ones and other methods are refused with a
  message. Saturn discs in archives stay unsupported. Update `brimir_libretro.info` with the core: RetroArch's file
  browser shows `.7z` files for it only then.

### Changed
- Save states and saves are unchanged from 0.16.0 (format 14): states load in either version. Netplay peers should use
  the same Brimir version.
- With VDP1 Crack Fill and VDP1 Exact Corners off, the picture is the same as in 0.16.0. A frame took at most 0.05 ms
  (0.85 %) more CPU time in the games measured (`tools/perf/regression_gate.md`).
- There is no macOS core in this release: macOS builds are paused.

## [0.16.0] - 2026-12-24

### Added
- **OpenGL renderer** - for RetroArch's `glcore` video driver (its `gl` driver is accepted too; Windows x64 and
  Linux builds): Renderer = `OpenGL` draws VDP2 (backgrounds) and VDP1 (polygons and sprites) on the GPU, as the
  Vulkan renderer does, with Internal Resolution 1x-4x and VDP1 Upscaling applied at once. At 1x every frame was
  identical to the software renderer's in tests of the BIOS menu and six games; at 2x-4x, with VDP1 Upscaling on
  and off, the six games' frames from saved states were identical to the Vulkan renderer's. Save states, rewind and
  run-ahead work, and a state saved at any internal resolution loads in every renderer: a save waits for the GPU's
  VDP1 framebuffers; a save made while the core's OpenGL context is not current (not seen in RetroArch's usual
  setups) fails, with a log line, rather than hold older framebuffers. A GPU wait that fails or takes 10 s drops
  the OpenGL renderer for the software one (logged). It needs OpenGL 4.3; if the video driver gives the core OpenGL
  3.3 to 4.2 instead, it shows the software renderer's frames through OpenGL, and with any other video driver it
  runs the software renderer (it never switches drivers). The first start at 2x-4x with VDP1 Upscaling after
  installing or updating the core or the GPU driver compiles shaders for about 5 s on the test GPU. The core links
  no OpenGL library. Tested on one GPU, an AMD Radeon RX 9060 XT, on Windows and under WSLg, and on Mesa's llvmpipe
  in CI and under WSL; not tested on NVIDIA or Intel GPUs (README, OpenGL renderer, What was tested).

### Changed
- Save states and saves are unchanged from 0.15.0 (format 14): states load in either version. Netplay peers should use
  the same Brimir version.
- **Internal Resolution and VDP1 Upscaling** - the options' labels no longer end in "(Vulkan)": both GPU renderers
  use them. Their keys are unchanged, so saved settings stay. Their texts name the renderers the build has (Vulkan
  only on Android).
- **Device report on an OpenGL video driver** - with the software renderer on RetroArch's `glcore` or `gl` driver the
  `Device report:` log line names OpenGL (`OpenGL "none" (renderer needs 4.3)`), not Vulkan. With RetroArch's Allow
  Driver Switching off, RetroArch does not tell the core its video driver, and the line keeps its Vulkan form.
- **No macOS core in this release** - macOS builds are paused; the last macOS core is 0.15.0's.
- **Ten more tested ST-V games** (23 in all): Dynamite Deka (`dnmtdeka`), Final Fight Revenge 990714 V1.000
  (`ffrevng10`), Cotton Boomerang (`cottonbm`), Groove on Fight (`groovef`), Terra Diver (`sokyugrt`), Winter Heat
  (`winterht`), Virtua Fighter Kids (`vfkids`), Suiko Enbu (`suikoenb`), Elan Doree (`elandore`) and Zen Nippon
  Pro-Wres Featuring Virtua (`znpwfv`) no longer show the untested notice. Each passed a 9000-frame run with input,
  was played in RetroArch and has a boot test; they are listed in the generator's hand table (`kTestedSets`), their
  entries still generated from MAME's driver. Known difference: Groove on Fight, Terra Diver and Suiko Enbu start with
  two credits without a coin (MAME: none). The BIOS's VBlank coin poll reads the sound RAM byte the game has just
  cleared at the handover, which comes at another point of the frame because Brimir's boot is shorter (the CD block
  stays mapped, a ruling kept); details in `src/bridge/stv/STATUS.md`.
- Internal: a regression gate for renderer branches, `tools/perf/regression_gate.ps1`. It builds a base commit and the
  working tree and checks that the tree's software and Vulkan renderers draw the same frames as the base's and are not
  consistently slower by 2 % or more; a branch that changes a renderer must pass it before it merges
  (`tools/perf/README.md`, "The bar for a renderer branch"). The GPU renderers' shared layer (`src/gpu/common/`) also
  got the interface an OpenGL renderer needs: a sync submit reports whether its work was issued and has completed, the
  layer itself waits for a context's earlier GPU work before it reuses the context or leaves GPU VDP1 mode, attaching
  (with the step down in internal resolution when the GPU is short of memory) and detaching moved into it, and the
  duties of a second graphics API's renderer are written down in `gpu_vdp_renderer_core.hpp`. No change in what the
  renderers draw: frames, save states and options are the same.
- **Windows: steadier emulation speed** - the emulator's code has a fixed place in the core, so its speed no longer
  shifts when other code changes (the same code had run 1 to 2.7 % faster or slower depending on where it landed).
  Measured on one PC against the build before this change: with the Vulkan renderer the core needs a little less CPU time per frame
  (up to about 1.4 %, faster in 9 of 12 cases, slower in none); with the software renderer it is the same or a little
  faster (one game of three 1.2 % faster). No change in output. Linux and Android cores are built as before.
  The Vulkan renderer's code too has a fixed place now, right after the emulator's.
  Internal: the regression gate also times the software renderer through the core, as RetroArch runs it
  (`sw-dll-speed`). `brimir_vkhost --opengl` runs the OpenGL host checks and compares OpenGL with Vulkan
  (`--compare opengl-vulkan`), and the gate re-measures a lone game's slowdown once on fresh copies of both builds
  (median and lower quartiles; `tools/perf/README.md`).
- **Vulkan, after a lost device** - when the core then leaves GPU VDP1 mode, the VDP1 framebuffers stay as of the last
  readback the GPU completed (it used to merge readbacks the GPU may not have written). The one intended difference of
  the work above on Vulkan.

### Fixed
- **PAL games crashed RetroArch on its Vulkan driver** - a European (PAL) game closed RetroArch right after loading
  when its video driver was Vulkan, with the software renderer as with Vulkan. On other drivers RetroArch treated PAL
  games as 59.94 fps games. PAL games now start at 50 fps on every driver; NTSC games are unchanged (59.94 fps).
- **ST-V PDR2** - the SMPC's port 2 idle input pins read with bit 7 low, as in MAME (`0x7E | DO`, was `0xFE | DO`); no visible change in the tested games.

### Known issues
- At 2x-4x with VDP1 Upscaling on, small gaps can show between polygons with both GPU renderers (for example thin slits
  in Sega Rally's distant road). The game gives the VDP1 whole-pixel corners, so polygons that touch at 1x may not at
  4x. VDP1 Upscaling = Disabled avoids it.

## [0.15.0] - 2026-12-11
### Added
- **SH-2 underclocking** (issue #12) - the SH-2 clock option, renamed "SH-2 CPU Clock" (key `brimir_sh2_overclock`
  unchanged), now also offers 50%, 60%, 70%, 80% and 90%. Underclocking lowers the load on the device in games with
  time to spare; demanding scenes slow down in game, and the gain is smaller with the SH-2 JIT. Below 100% the VDP1
  keeps its stock speed (drawing and VBlank erase), so graphics are not cut short. 100% and overclocked output is
  unchanged. Checked in RetroArch with Sonic R at 50%.
- **Every MAME ST-V set loads, untested** - besides the thirteen tested games (unchanged: same entries, boot, frames,
  save states and `.srm`), the other 106 sets of MAME's ST-V driver can be tried; 104 load and Sport Fishing 2's two are
  refused. On load the core shows once on screen and logs: "Untested ST-V game: <title>. It may not run correctly.", with "MAME also lists it as not working."
  and "Needs <hardware>, which Brimir does not emulate." when they apply. Sport Fishing 2 (`sfish2`, `sfish2j`) is
  refused: "ST-V set <set> (<title>) cannot be loaded: it needs the ST-V CD drive and its own BIOS, which Brimir does
  not emulate". Untested games may stop at a black screen; please report what you see (README, ST-V arcade games;
  `src/bridge/stv/STATUS.md`, Untested games). A sweep of the developer's 101 MAME ST-V zips (`COMPATIBILITY.md`,
  ST-V) found no crash or freeze: 61 reach a moving picture, 18 a still one, 19 a black screen, 3 are refused; Virtua
  Fighter Remix was also played in RetroArch.
- **ST-V split sets** - a clone's zip that lacks files takes them from its parent's zip in the same folder, named
  `<parent>.zip` in lowercase (the exact name on case-sensitive file systems, Linux and Android); only files with the
  expected CRC-32 are used. MAME's non-merged sets work as before.
- **Clearer refusals for zips** - a zip is checked in this order: a complete set loads; an incomplete one gives "ST-V
  set <set> is incomplete: missing <files>" (files missing from the zip and from the parent's zip); a zip holding a
  Saturn disc image gives "Zip files are only supported for ST-V games; unzip Saturn discs or convert them to CHD"; any
  other zip gives "<zip file name> is not a known ST-V game (MAME set)" (before, every zip that was not one of the
  thirteen sets, complete or incomplete, got the Saturn disc message).
- **`tools/stv_db_gen`** generates the ST-V game table (`src/bridge/stv/stv_game_db_generated.cpp`) from MAME's driver,
  vendored at a pinned commit in `vendor/mame/` (LGPL-2.1+, `THIRD_PARTY_NOTICES.txt`); the ctest entry
  `stv_db_generated_current` checks the table is current. **`tools/stv_sweep.ps1`** runs every ST-V zip of a folder
  through `brimir_vkhost` and writes the results table (`COMPATIBILITY.md`, ST-V). `brimir_vkhost` logs every frontend
  message (`vkhost: message (<n> frames): <text>`) and their count at unload.

### Changed
- Save states and saves are unchanged from 0.14.0 (format 14): states load in either version. Netplay peers should use
  the same Brimir version.
- `brimir_state_diff` also reports the scheduler, SCU, SMPC, CD block and Brimir sections, the SCU DMA channels and DSP
  DMA registers, and where the SCSP differs (sound RAM offsets, CD-DA buffer, M68K, slots, DSP).
- `deploy-retroarch.ps1` writes `core_info.refresh` into RetroArch's `info/` folder after copying the `.info`, so
  RetroArch rebuilds its core info cache on the next start.
- Internal: the Vulkan renderer's API-neutral parts (VDP1 framebuffer shadow and readback rules, front halves, upscaling
  bookkeeping, output sizing) moved into a shared layer (`src/gpu/common/`), the groundwork for an OpenGL renderer. No
  change for users: frames, save states and options are the same.

### Documented
- **Updating by hand: RetroArch keeps the old `.info`** - RetroArch caches each core's info (`info/core_info.cache`)
  and reuses it without checking the `.info` file, so copying a new `brimir_libretro.info` over an old one changes
  nothing. With a cache from before ST-V support (0.10.0), Load Content never offers Brimir for an ST-V `.zip`, although
  the game runs from History. After updating, create an empty `core_info.refresh` in `info/` (or delete
  `core_info.cache`) with RetroArch closed (README, Manual Install; `tools/android/ANDROID-INSTALL.txt`).
- The Windows core of libretro's buildbot (MinGW GCC 16, LTO) runs Sonic R differently from Brimir's own cores and is
  not always repeatable with threaded VDP rendering; cause open (README, Netplay; `tools/libretro-ci/README.md`).

## [0.14.0] - 2026-12-08

### Added
- **Input Read Timing** option (Input), **on by default** - `When the Game Reads` takes the controllers' state at the
  game's first controller read in the frame instead of before the frame, so the input is a few milliseconds fresher
  (4 to 7 ms on the developer's PC in the four games measured, more on slower machines). The emulation is unchanged:
  with the same input, frames and save states are identical to `Frame Start` (0.13's behaviour), also with both
  run-ahead modes and every controller type (`brimir_vkhost`); rewind, run-ahead and the three polling behaviours were
  tried in RetroArch, and netplay stayed in step between two local instances. Needs RetroArch's Polling Behavior at
  Late (the default) or Normal. Light guns and ST-V games keep Frame Start (all thirteen ST-V games: the same frames
  as 0.13.0). A frontend that saved the option's value before (a development build) keeps it. Save states and saves
  are unchanged from 0.13.0 (format 14).
- `brimir_vkhost --press F BUTTON HOLD` (input lag measurements) and an input summary: polls per `retro_run` (any
  other count than one is reported as a problem), input calls outside `retro_run`, and when in the run the core first
  asks for input.

### Fixed
- `brimir_vkhost`: frame lines could be split by the developer log of a test-build core (its own C runtime since
  0.12.1), so the run-ahead and VDP threading checks miscounted frames; the host flushes each line and a developer-log
  core's stdout is unbuffered.

## [0.13.0] - 2026-12-07

### Fixed
- **Game fixes from upstream Ymir** (by StrikerX3; Ymir `87997587` to `0159aa26`, synced 2026-12-07). Upstream's
  reports; none of these games was tried here (they are not in the developer's collection):
  - 27 Japanese releases that stayed on a black screen at startup boot: Yuukyuu Gensoukyoku, its 2nd Album, Ensemble,
    Ensemble 2 and demo, Yuukyuu no Kobako Official Collection, Another Memories, Device Reign, Eternal Melody, Game de
    Seishun, Ginga Eiyuu Densetsu Plus, Highschool Terra Story, Ishin no Arashi, Kamen Rider - Sakusen File 1,
    Murakoshi Seikai no Bakuchou Nihon Rettou, Photo Genic, Roommate - Ryouko in Summer Vacation, SD Gundam G Century
    S, Shutsudou! Miniskirt Police, Super Tempo, Tennis Arena, Tilk - Aoi Umi kara Kita Shoujo, Zero4 Champ DooZy-J
    Type-R, and the Machi, Magical Drop III and Ninja Jajamaru-kun demos (also on Flash SegaSaturn Vol. 17). The game
    database flags them: their master CPU now waits briefly when it first starts the second CPU, as the real bus does.
  - Die Hard Trilogy (Japan, Europe, USA) boots (SH-2 cache emulation forced for it).
  - NHL 98 responds to the controls, and Zoku Hatsukoi Monogatari boots: controller reads asked for "as late as
    possible" are now answered just before the vertical blank.
  - Dark Seed II's sprites (VDP1 drawing restarted while it draws no longer adds a delay) and Dungeons and Dragons
    Collection's occasionally glitched sprites (the game database slows its VDP1).
  - The CD block reports Busy after Play Disc and Initialize CD System, and no longer after End Data Transfer.
- **SCSP Step Granularity** - changing it during play no longer holds the sound processor back by a few slots per
  change (upstream's fix; well under a sample either way).

### Changed
- **Save-state format 14** - states also record the controller read window and the CPU wait above. States from
  0.12.1 and earlier still load (Saturn and ST-V); 0.12.1 cannot load format 14 states. Emulation changed (CD block
  and controller timings), so a game can play out differently from an older state, and netplay peers must use the
  same Brimir version.

## [0.12.1] - 2026-12-07

### Added
- **libretro buildbot jobs** - `.gitlab-ci.yml` builds the core on libretro's GitLab (git.libretro.com) for Windows
  x64 (MinGW GCC 16), Linux x64 and arm64 (GCC 14), macOS arm64 and Android arm64-v8a, with libretro's CMake
  templates; it is ready for libretro to mirror the repository. `.github/workflows/libretro-buildbot.yml` runs those
  jobs from that file in libretro's build images and checks each core (`tools/libretro-ci/README.md`). The MinGW
  core renders 3,000 frames of Sega Rally Championship identically to the MSVC core, and the MinGW test suite passes.

### Changed
- **Linux: the core needs only the system's C library** - the C++ and GCC runtimes are linked in and the libretro
  API is the only export, as on Android. The core no longer needs a libstdc++ as new as its compiler's (0.12.0 needed
  GCC 13's), and the copies of zlib, zstd and the other libraries inside it can no longer be swapped for the
  frontend's. Brimir's Linux releases are built against an old glibc: the x64 core loads on glibc 2.27 or later
  (Ubuntu 18.04, Debian 10), the arm64 core on glibc 2.28 or later (Raspberry Pi OS and Debian 11 or later). 0.12.0
  needed glibc 2.38 (Ubuntu 23.10; not Debian 12 or Raspberry Pi OS).
- **Windows: no Visual C++ Redistributable needed** - the C and C++ runtimes are linked into the DLL, which now imports
  only Windows system DLLs (0.12.0 needed the Visual C++ 2015-2022 Redistributable and failed to load without it).
  Same frames and speed. MinGW builds also link their runtime in.
- **Core info file** - adds `corename = "Brimir"` and uses libretro's system ID for the Saturn (`sega_saturn`), for
  libretro's core info repository.
- **CMake 3.25 or later** builds the core (it was 3.28; checked with 3.25.2). With CMake 3.28 or later nothing changes.
- **macOS: the libretro API is the only export**, as on Linux and Android (0.12.0 exported about 2,600 symbols).

### Fixed
- **Windows builds made with MinGW and LTO (libretro's buildbot) booted some games late** - Sega Rally Championship
  (USA) and Daytona USA Ultimate stayed on a black screen for about 9 seconds before the BIOS animation. Ymir's
  memory access helpers broke C++'s aliasing rules, which GCC 16's link-time optimization took advantage of; with GCC
  and Clang they now copy with `memcpy` (MSVC, which does not optimize on those rules, keeps its faster access). The
  MinGW core now renders 3,000 frames of Sega Rally identically to the MSVC core, and speed is unchanged. Brimir's own
  releases (MSVC on Windows, GCC 14 on Linux) were not affected.
- **macOS: the core is `brimir_libretro.dylib`** - 0.12.0 and earlier named it `brimir_libretro.so`, and RetroArch for
  macOS lists cores by their `.dylib` extension, so it likely did not show the core. Not tested on a Mac.
- **Windows cross-compiles** - four Ymir files included `<Windows.h>`, which a MinGW cross-compiler on Linux (libretro's
  buildbot) does not have; they include `<windows.h>`.
- **Core info file: BIOS checksums** - the notes gave `sega_101.bin` the MD5 of `sega_100a.bin`, and `sega_100.bin` one
  that matches neither file; they now give the MD5s of `sega_101.bin` (JP v1.01), `sega_100.bin` (JP v1.00) and
  `mpr-17933.bin` (US/EU), as Beetle Saturn's info file does. `tests/fixtures/README.md` had the same checksums and
  called the two Japanese BIOS files US and European.

## [0.12.0] - 2026-12-04

### Added
- **Widescreen Hack** (issue #11) - a Video option, off by default, that turns on anamorphic 16:9 for the 36 releases
  that have a widescreen code in "Saturn Widescreen Codes & Patches" on SegaXtreme (codes by Esppiral, paul_met and
  privateye): Sega Rally Championship, Panzer Dragoon, Last Bronx, Virtual-On, Quake, Sega Touring Car Championship,
  Virtua Fighter Kids, Wipeout XL / 2097 and more (README, Widescreen). The picture is shown at 16:9 while a hack
  applies. Sega Rally Championship, Last Bronx and Panzer Dragoon (USA) were tested in Brimir; their codes write only
  over the game's own values and are undone when the option is turned off. The others are applied as published.
- **Aspect Ratio** option (Video): Auto (16:9 while the Widescreen Hack applies), 4:3 or 16:9 (for disc images patched
  for widescreen).
- `brimir_bench --widescreen`, and a `game started after frame <k>` line for every run with a disc.

### Changed
- **Cheats wait until the game has started** - with a game disc, Action Replay codes start applying when the BIOS has
  started the game (its license screen), as with a real Action Replay. Applied from the first frame, codes landed in
  the memory of the BIOS boot animation: Sega Rally Championship's widescreen code kept the game from booting. A reset
  waits again. Without a disc and for ST-V games nothing changes.
- **Save-state format version 13** - states record whether the game had started and the Widescreen Hack setting.
  Version 12 and older states still load, Saturn and ST-V (0.10 and 0.11 ST-V states are version 12).

### Fixed
- **Crashes and memory corruption found by an automated code review** - each fix but the Windows one has a unit test that failed before it; none was seen in a game here. Upstream Ymir has the same code (checked against `1526ade4`); details in `src/core/BRIMIR_FORK.md`.
  - Disc images: a CUE, CHD, MDS or CCD file with a track number outside 1-99 (or a few related bad values) wrote past the track list while loading; such images are now rejected. A WAVE file in a CUE sheet with a huge chunk size hung loading, and one with an odd-sized chunk (such as a `LIST` chunk) was rejected.
  - CD block: asking for the file list of a directory with 199 or more entries, or with two files or fewer, wrote past the transfer buffer. Get Sector Number had no partition check. Directory paths with an invalid parent number read past the directory list.
  - Low-level CD block: after switching to it (every low-level session), 8-bit accesses to its registers still went to the high-level CD block's handlers with the wrong object, which could corrupt memory.
  - Sound CPU: a 68000 `DIVS` of 0x80000000 by -1 crashed the emulator on x86.
  - Save states: a crafted state could make the SCU DSP read and write past its data RAM.
  - Windows 8/8.1 and the first Windows 10 releases: starting the core crashed when it named the VDP and SCSP threads (the fix is a null check for a function those versions lack).
  - A stick deadzone of 100 % or more (not reachable from the core options, which stop at 30 %) divided by zero.
  - CD block: ending a get-then-delete transfer after Reset Selector had emptied its partition corrupted memory;
    asking for the subcode after a seek past the end of the disc read past the track list.
  - Disc images: a CCD or MDS image with no data or audio track crashed the core; a sector size between the supported
    ones (a CUE `MODE1/2345` track, say) wrote past the sector buffer on every read.
  - Save states: one with a zero timing factor or a repeated scheduler event is refused.
  - Low-level CD block: the SH-1's serial overrun flag started undefined and survived resets; its timer registers
    took 8-bit writes in the wrong half.
- **Behaviour fixes from the same review** - not verified in a game:
  - Read File with an offset now reads to the end of the file; it stopped as many sectors early as the offset.
  - 32-bit reads and writes of the internal backup RAM and backup memory cartridges reached the wrong bytes, which could corrupt saves.
  - 16-bit writes to the SCU interrupt status register cleared every A-Bus interrupt status bit.
  - Get Sector Number during a get-then-delete transfer reported a wrong count for other partitions.
  - Shin Kaitei Gunkan, Lunar - Silver Star Story and Dark Savior (game database: relaxed VDP2 bitmap access): tile
    layers also got VRAM access they should not have; the relaxed access now applies to bitmap layers only, as
    intended. Lunar renders its intro and menus identically.

## [0.11.1] - 2026-11-27

### Added
- **Compatibility list** - `COMPATIBILITY.md` lists 46 Saturn titles (48 discs) from the developer's collection, run unattended for 10,800 frames (3 minutes) each with a scripted controller and screenshots checked by eye: all 46 work at the level each row states (44 discs reach gameplay or the attract mode, two reach their opening movie or narration, two are a disc 2 started on its own and show the screen it should). The collection is small and not a sample of the library. It also records the first sweep's findings (the Albert Odyssey slowdown, fixed, and a VBLANK regression that existed only on master between 0.11.0 and this release) and how to reproduce the run.
- **Sweep tooling** - `tools/compat_sweep.ps1` runs `brimir_bench` over a folder of CHD games (one process per game, BIOS and cartridge chosen as the core does, scratch copies of the BIOS folder, a log-flood guard) and writes screenshots, contact sheets, `results.json` and `index.md`, and can compare two sweeps. `brimir_bench` gained `--screenshot-every N <dir>`, `--input-script <spec>` (Control Pad presses such as `start:120/600,a:30/900`), `--sweep-summary <file>` and the core's own BIOS selection when `--game` is given with `--system-dir` and no `--bios`. See `tools/README.md`.

### Changed
- **SH-2 JIT option text** - the option's description now says that the JIT is slower than the interpreter in most games (on x86-64 too) and can stutter, and to leave it off for play; it stays experimental and off by default. ROADMAP and README say the same.

### Fixed
- **Albert Odyssey - Legend of Eldean slowed to a crawl** - the developer log is now off in release cores. It was on in every build and printed to stdout, which RetroArch's log does not capture, but formatting each line cost time: Albert Odyssey sends the VDP1 an invalid command thousands of times per frame and fell to about 4 fps from about frame 2,400 of the scripted run. It now runs all 10,800 frames of the compatibility sweep at about 290 fps (3.4 ms per frame; 62 ms per frame with the log on), with the same frames. Any game that hit a logged condition benefits. The log stays on in builds with `BRIMIR_BUILD_TESTS=ON`; developers can set `-DBrimir_ENABLE_DEVLOG=ON`.
- **Three game fixes from upstream Ymir** (by StrikerX3; Ymir `71f2968d`, `91358dc5`, `783035ee`, synced 2026-11-26 and 2026-11-27):
  - Clockwork Knight 2 no longer freezes before its FMVs: while the display is off, the game reads the screen status as vertical blank (upstream's fix, `71f2968d`; not verified in-game here). (Upstream's corrected version; the first version of the change existed on master only, between 0.11.0 and this release; see `COMPATIBILITY.md`.)
  - Astal's final boss fight no longer loses graphics (upstream's fix; not verified in-game here: the fight was not reached).
  - Shining the Holy Ark's Aborigine Forest no longer slows down (upstream's fix; not verified in-game here).

  The two VDP1 fixes stop sprites, polygons and lines drawn partly outside the screen from keeping the VDP1 busy for the part that is clipped away. Brimir times the VDP1 commands from its own record of the clipping area, so the timing is the same with the software and the Vulkan renderer and with threaded VDP1. **Verified locally:** unit tests for each fix; Astal from boot and from a gameplay state runs deterministically (lockstep). Speed, measured on gameplay states (3 runs per batch): Virtua Fighter 2 about +0.8 to +1.9 % per frame across batches, Astal within noise; the cause is likely the per-line clipped timing of polygons, not established.

## [0.11.0] - 2026-11-25

### Added
- **Five more ST-V games** - Shienryu (`shienryu`), Final Fight Revenge (`ffreveng`), Steep Slope Sliders (`sss`), DaeJeon! SanJeon SuJeon (`sanjeon`) and Decathlete (`decathlt`, V1.001) join the eight of 0.10.0, thirteen in all. Each was run on Brimir from boot through the attract mode, a coin, Start and a minute of scripted play, and compared with MAME 0.289; Decathlete, which MAME does not run (its title comes up with wrong colours), was compared with libretro-stv instead. Final Fight Revenge and Steep Slope Sliders use the 315-5881 chip (the uncompressed and the compressed path, both with the same values as MAME's, in every round and over a whole 7344-long block); Final Fight Revenge reads buttons 1-5 only (button 6 does nothing in its input test, in MAME too); Steep Slope Sliders is a one-player game (player 2's coin gives a credit, Start does nothing, as in MAME); SanJeon's cartridge is scrambled and is descrambled at load as MAME's `init_sanjeon` does. Known differences from MAME (Steep Slope Sliders' hazy scenery, one Final Fight Revenge stage's health bars, SanJeon's attract cuts up to about 100 frames early) are in `src/bridge/stv/STATUS.md`.
- **ST-V: the 315-5838 compression chip** - Decathlete unpacks its graphics through it. It is written from MAME's `315-5838_317-0229_comp.cpp` (BSD-3-Clause, credited in `THIRD_PARTY_NOTICES.txt` and the README); where MAME does not run the game, the cartridge connection follows libretro-stv's behaviour (no code taken from it). Its data stream is identical to libretro-stv's over 1800 frames (209,536 words), and a state saved inside one of its blocks continues identically in a fresh core. Brimir finishes each block inside one frame where libretro-stv spreads it over several.
- **Screen Rotation: Auto** - `brimir_rotation` has a new value `auto` (the new default): the rotation follows the game, so a vertical ST-V game (Shienryu) is turned upright by itself and Saturn games are never rotated. `None`, `90°`, `180°` and `270°` keep their meaning and override the game for any content, so a saved `brimir_rotation = 0` still means "no rotation". Switching content in one session (an ST-V game, then a Saturn game) follows the new content. **If you ran 0.10.0, your saved setting is "None"** (the 0.10.0 default): choose Auto in Core Options > Video Settings > Screen Rotation (TATE), or Shienryu comes up on its side.
- **On-screen hint for vertical games** - when a vertical ST-V game (Shienryu) loads while Screen Rotation is set to a value other than Auto that does not turn it upright (for example the None that 0.10.0 saved), the core shows for about 5 seconds: Vertical game: set Screen Rotation to Auto (Quick Menu > Core Options > Video Settings) to show it upright. Once per load; nothing under Auto, for Saturn content, for an upright game or when the chosen rotation is the game's own. Display only.
- **ST-V: default EEPROM images** - a set's own default EEPROM (`eeprom-shienryu.bin`, `sss.nv`, read from the ROM zip as MAME does) starts the cabinet: Shienryu's sets it up for the vertical monitor, so the BIOS's own screens come up upright too, and Steep Slope Sliders' for one player (a blank EEPROM makes the BIOS refuse that cartridge). Other sets start blank, as before.
- **ST-V: the SMPC's battery settings are saved** - the five bytes of SMPC memory MAME keeps for the ST-V driver (`smem.nv`, default all zero) are now saved with the cabinet's `<set>.srm`, which grows from 32,896 to 32,901 bytes. A 0.10.0 `.srm` (32,896 bytes) still loads, with the settings at their default, and is saved in the new size; a `.srm` of any other size is refused as before. The clock is not kept, as in MAME, and ST-V sessions still never touch the Saturn settings and clock files.

### Changed
- **ST-V save states have a versioned block** - the ST-V block of a state is now version 2 (it holds the 315-5838's state). A 0.10.0 ST-V state (version 1) still loads, with the chip at its reset value; Saturn states are unchanged byte for byte.
- **Core info file** - `brimir_libretro.info` lists the thirteen games and the `.srm` and rotation notes.
- **CD block in ST-V mode: decided, kept** - ST-V mode keeps the Saturn's CD block mapped, as before. The BIOS's CD-block check therefore passes at once and games boot slightly earlier than on real hardware (Die Hard Arcade 23 frames ahead of MAME, measured). Unmapping it was considered and not done: with Brimir's timing every boot would take 44-111 frames longer, ending after MAME's, and the real wait length is unknown. Documented as a known difference in `src/bridge/stv/STATUS.md` and `ROADMAP.md`.

### Fixed
- **Aspect ratio of rotated pictures** - with an effective rotation of 90 or 270 (the option or, under Auto, the game) the core now reports 3:4 to the frontend instead of a fixed 4:3, so a turned picture is no longer squeezed; the geometry is updated when the rotation changes (option change, or content loaded afterwards). Display only: emulation and save states are unchanged.
- **Documentation: Die Hard Arcade's attract timing** - the 0.10.0 note that its intro runs "about 340 frames" off MAME's, with one more caption, was a misreading of two snapshots taken 23 frames apart. Die Hard Arcade boots 23 frames ahead of MAME (measured from the FBI screen on; the attract mode is frame for frame the same afterwards), because Brimir keeps the Saturn's CD block mapped in ST-V mode, so the BIOS's check for it passes at once where MAME's times out after about 32 frames. The other games run the same BIOS check and should boot about as far ahead, but only Steep Slope Sliders was measured besides (28 frames, at its chip's first access); the rest were not measured one by one. The README and `src/bridge/stv/STATUS.md` say so; no emulation changed.

## [0.10.0] - 2026-11-23

### Added
- **ST-V arcade games** - Brimir loads eight Sega ST-V games from their MAME ROM sets (`.zip`) and plays them with the software and the Vulkan renderer: Baku Baku Animal (`bakubaku`), Columns '97 (`colmns97`), Puyo Puyo Sun (`puyosun`), Die Hard Arcade (`diehard`), Golden Axe: The Duel (`gaxeduel`), Cotton 2 (`cotton2`), Guardian Force (`grdforce`) and Radiant Silvergun (`rsgun`, with its 315-5881 protection chip). Each was run from boot through the attract mode, a coin, Start, a second player's coin and a minute of scripted play for both players, and compared with MAME 0.289 (credit counts within a few frames, screens by eye, the 315-5881 accesses of Radiant Silvergun exactly). The sets are recognised by name and file list (never by the extension alone); MAME's non-merged sets and split sets with the parent's files work, and a set with files missing is refused with a message naming them. The ST-V BIOS goes in RetroArch's system folder (MAME's names: `epr-20091.ic8` Japan, `epr-17952a.ic8` USA, `epr-17954a.ic8` Europe, and the other names listed in the README); the core takes the one for the game's regions, so no Saturn BIOS is needed. The cabinet is on the RetroPad of ports 1 and 2: Select is the coin, L3 is Service, R3 is Test, B/A/Y are buttons 1-3 and X, L, R the extra buttons of Golden Axe: The Duel (X is also Radiant Silvergun's fourth button, which the game does not read). The cabinet's settings and the high scores are saved to `<set>.srm`. Known differences from MAME (attract-mode timing off by some frames, the SMPC's battery settings not saved) are in `src/bridge/stv/STATUS.md`. Only these eight games are supported. **Checked:** all eight reach their attract mode in RetroArch 1.22.2 on Windows with both renderers; coin, Start and play work through RetroArch's input (Baku Baku Animal, both renderers); on Baku Baku Animal, save and load state, run-ahead in all three modes (single instance, second instance with the software renderer, and second instance with the Vulkan renderer, where RetroArch falls back to one instance) and `<set>.srm` (32,896 bytes) kept across restarts; on Android, Baku Baku Animal reaches its attract mode in the x86_64 emulator with the software and the Vulkan renderer (about 105 MB PSS), the arm64 and x86_64 cores pass the ELF checks and the `[stv]` tests pass in the emulator. **Not tested:** rewind and netplay with ST-V games, a physical Android device, and the other seven games with save states and run-ahead. ST-V code is inactive unless an ST-V game is loaded: Saturn emulation and save states are unchanged from 0.9.0, except that archived discs no longer load, and Saturn is not slower than 0.9.0 (six games, Release + LTO MSVC, three runs each against a fresh 0.9.0 build with the same settings: measured 3-6 % faster, cause not identified). The hooks in `src/core/` are marked `// Brimir:` and listed in `src/core/BRIMIR_FORK.md`. Within a region the core prefers the BIOS dumps it was verified with (README lists verified and accepted-but-unverified names). A damaged, truncated or zip64 `.zip` is refused as unreadable (not tried as a disc), ROM data is checked against the archive's CRC-32, load errors of zips are shown on screen, the disc controls are refused while an ST-V game runs, and non-ASCII zip names and system folders work on Windows. The 315-5881 and 93C46 code is derived from MAME's (BSD-3-Clause; notices in the source files and the README's credits).

### Changed
- **Zipped Saturn disc images no longer load** - the core now lists `zip` among its supported extensions and reads a `.zip` only as an ST-V ROM set; a zip that is not one is refused with the message "Zip files are only supported for ST-V games; unzip Saturn discs or convert them to CHD". Unzip the disc image and load its `.cue`, or convert it to CHD. The core also asks the frontend not to extract archives (`block_extract`, as arcade cores do; without it RetroArch could not load an ST-V zip at all), so RetroArch no longer unpacks a disc image from a `.7z` (or `.zip`) for the core either. **A Saturn disc image inside a `.7z` no longer loads**: extract it first, or use CHD (libretro offers no per-file-type setting, so ST-V in RetroArch and archived Saturn discs cannot both work).
- **Every download carries `LICENSE` and `THIRD_PARTY_NOTICES.txt`** - the Windows, Linux, macOS and Android packages now include the GPL-3.0 text and the licence notices of the code in the core (Ymir, the MAME-derived ST-V code, fmt, libchdr with zlib/Zstandard/LZMA/dr_flac, LZ4, xxHash, dr_mp3, stb_vorbis, asmjit, volk, the Vulkan headers and others).
- **Core info file lists ST-V** - `brimir_libretro.info` now has `database = "Sega - Saturn|Sega - ST-V"` and the display name "Sega - Saturn/ST-V (Brimir)"; the three ST-V BIOS dumps (`epr-20091.ic8`, `epr-17952a.ic8`, `epr-17954a.ic8`) are listed as optional firmware, and the notes describe the ST-V games and the `.zip` rule.

## [0.9.0] - 2026-11-17

### Added
- **Android (arm64) core** - `brimir_libretro_android.so` for RetroArch on 64-bit Android 8.0 and newer, released as `brimir-<tag>-android-arm64.zip` (the core, `brimir_libretro.info` and `ANDROID-INSTALL.txt`, with a separate symbols zip for crash reports). It is built with the Android NDK (static C++ runtime, 16 KB page alignment, the Vulkan renderer compiled in); the SH-2 interpreter runs (the JIT is x86-64 only). You install it in RetroArch through Load Core > Install or Restore a Core, from the folder RetroArch shows. On the A56 RetroArch hid the games, or said no core was available for `.chd`, until both of these were set: Settings > Directory > Core Info pointing to a folder that holds `brimir_libretro.info` (that folder then replaces RetroArch's own info files for every core), and the file browser's filter turned off (the config key is `menu_navigation_browser_filter_supported_extensions_enable`; the menu label "Filter Unknown Extensions" is from RetroArch's source and was not checked on a phone). An official fix (Brimir's `.info` in libretro's core info files) is planned. Tested on a Samsung Galaxy A56 (Exynos 1580, Xclipse 540 GPU, Android 17) with the Play Store RetroArch 1.22.2 and the libretro site's 1.22.2 APK: the BIOS menu and games run; the Vulkan renderer ran at full speed at 1x in the games tried (the developer's observation, no frame rate recorded), the software renderer had poor performance; and on the x86_64 Android emulator (Android 14 and 15). **Not tested: Android 8-13, Mali and Adreno phones, phones with 16 KB memory pages, and app kill or swipe-away** (the saves advice comes from RetroArch's source and Brimir's tests); the A56's Vulkan `Device report:` line was not read. Reports are welcome. Steps and folders for both RetroArch builds: `tools/android/ANDROID-INSTALL.txt` and `tools/android/TEST-GUIDE.md`.
- **No internal resolution above 1x on Android yet** - on the Android build the Internal Resolution (Vulkan) option lists only 1x. RetroArch itself resets an older 2x-4x setting to 1x (it is not in the option list on Android); the core's own cap, with one log line per content load ("Internal resolution 2x is not available on Android (it can freeze some phone GPUs); using 1x"), only applies to frontends that still pass such a value and to hand-edited options. On the Galaxy A56, 2x froze the phone: a GPU job of the VDP1 upscaling never finished on the Xclipse 540 (the phone's display composer then aborted and Android restarted). It is not a load problem (heavier frames finish) and the cause, Brimir's shader or the phone's GPU driver, is being investigated. Other platforms are unchanged (1x-4x).
- **Device report in the log** - once per content load Brimir writes a line such as `Device report: renderer software; GPU "none"; Vulkan API none (renderer needs 1.2); host threads 8; fallback "none"` (the Galaxy A56 with RetroArch's gl driver) into RetroArch's log (renderer in use, GPU, Vulkan version, CPU threads, and the reason when the Vulkan renderer fell back to software), and a `Brimir <version> initializing...` line at start. Useful for reports from phones.

### Fixed
- **Threaded VDP1 drawing used the interlace mode from the wrong moment** - with threaded VDP2 (the default), VDP1 drawing, framebuffer erase and CPU framebuffer writes read the screen mode (TVMD: double-density interlace, erase width) from the VDP2 render thread's lagging copy of the registers, so around a switch into or out of double-density interlace they could use the old or the new mode depending on thread timing: sprites drawn at the wrong vertical scale or into the wrong field for a frame or two, mostly on slow or busy machines (few or loaded CPU cores). Each command, erase and framebuffer write now uses the mode the emulation thread had when it was issued, which is what the unthreaded renderer already used. Unthreaded output is unchanged (frames, audio and save states identical to 0.8.1 on all 18 test windows and modes). Threaded drawing no longer depends on thread timing for the interlace mode; other known upstream threaded-VDP races are not fixed. Upstream Ymir has the same code; the fix is Brimir's (`src/core/BRIMIR_FORK.md`). Found by the Android emulator's unit tests.
- **Blank Saturn save memory** - a session without a game (Load Core > Start Core) saved a 32 KiB all-zero `Brimir.srm`, and an all-zero `<game>.srm` made the game report unformatted memory every time (reproduced with Radiant Silvergun (Japan) and an all-zero save file). Without a game the core no longer offers save RAM, so no `Brimir.srm` is written (an existing one is left alone; you can delete it), and an all-zero `<game>.srm` is replaced by a formatted one at the first frame (log line "all-zero backup RAM image ... replaced with a formatted one"). Any other save file is used as it is. A core instance that was reused for another session can no longer write into the previous game's `.srm`.
- **In-game saves reach RetroArch's periodic autosave** - the core's save RAM buffer was refreshed only when RetroArch asked for it (at load and at exit), so RetroArch's SaveRAM autosave (every 10 s) never saw a save made during play: only Close Content or a normal quit wrote it, and an app kill, a crash or Android closing RetroArch lost the session's saves. The buffer now follows the game about once a second (every 60 frames), so an in-game save is on disk within about 10-15 s of play. Loading a save state restores the state's backup RAM, which now reaches the `.srm` within about 11 s of play instead of at close (RetroArch's "Block SRAM overwrite" has no lasting effect with Brimir: the core keeps running on the state's backup RAM). On Android, still use Close Content or Quit before leaving RetroArch: swiping it away saves only what the autosave already wrote. Frames, audio and save states are unchanged.
- **Odd paths and disc swaps can no longer crash the frontend** - an unusable temporary folder or a save folder that cannot be written no longer stops a game from loading (the reason is logged and the save is skipped), a `content://` address (not a file path) gets a clear message, and a failed disc swap or an exception in the disk-control and save-state callbacks is logged and answered with a failure instead of crossing into RetroArch. On Windows, game, disc-track and save paths with non-ASCII characters are read as UTF-8, as RetroArch gives them. Not yet converted on Windows: BIOS and ROM lookup in a non-ASCII system folder, M3U entries and disc-swap paths.

### Changed
- **Windows: cartridge saves in a non-ASCII save folder** - when the save folder's path has non-ASCII characters, the cartridge save files (`.bcr`, `.cart`) now go to the real folder. Earlier versions wrote them to a folder with a garbled name next to it (if it could be created), so the old files look lost: move them from there to the real save folder.

## [0.8.1] - 2026-11-15

### Fixed
- **Black screen with run-ahead "Use Second Instance" and the Vulkan renderer** - with `brimir_renderer` = `vulkan`, run-ahead set to "Use Second Instance" gave sound but a black picture. RetroArch shows the second instance's frames, and a second copy of the core cannot get the Vulkan context the first one holds, so it never drew anything. The core now declines to start a second copy while another copy holds the hardware context. RetroArch then shows "Failed to create second instance. Run-Ahead will now use only one instance." (once per content load) and runs run-ahead on one instance, with the picture. This applies when the Vulkan renderer is in use (`brimir_renderer` = `vulkan` on RetroArch's `vulkan` video driver); otherwise the core runs the software renderer and the second instance works as before. Nothing emulated changes: frames, audio and save states are identical to 0.8.0.

## [0.8.0] - 2026-11-14

### Performance
- **Faster software rendering and SH-2 emulation, with identical output.** Measured against 0.7.2 with the same benchmark on the 9 test windows (BIOS menu, Sega Rally, Virtua Fighter 2, Burning Rangers, Panzer Dragoon II Zwei, Fighters Megamix, Guardian Heroes, Street Fighter Zero 3, Astal). Builds were Release + LTO with MSVC, as released, on the development PC (Ryzen 7 5700G, 8-core Zen 3, Windows 11). The GCC and Clang builds were measured to move in the same direction when the inlining change was made, but they were not measured again at the end of the round. The median frame time is 20-64 % shorter with threaded VDP (the default) and 29-61 % shorter without it, on every window. Examples with threaded VDP: Virtua Fighter 2 18.4 -> 6.7 ms, Fighters Megamix 17.6 -> 6.9 ms, Street Fighter Zero 3 11.1 -> 4.8 ms, Sega Rally 7.0 -> 5.0 ms, Astal 9.0 -> 7.3 ms. With the Vulkan renderer at 1x, frames are 7-9 % shorter. A run-ahead frame (single instance) is 23-27 % shorter with threaded VDP and 30-39 % shorter without it (Guardian Heroes, Burning Rangers). Per area, each measured against the build before it:
  - **VDP2 backgrounds**: normal scroll backgrounds are drawn per run of dots inside one character cell, not dot by dot. This cut frame time by 9.7-41 % without threaded VDP (Fighters Megamix -41 %, Virtua Fighter 2 -39 %, Street Fighter Zero 3 -35 %).
  - **Sprite layer**: 8-dot blocks with no sprite data are filled in one step. This cut frame time by 4-8 % without threaded VDP on the sprite-heavy windows.
  - **Layer compose**: layer sorting and the per-layer flag gathers are vectorised with SSE2 on x86-64 and NEON on ARM. This cut frame time by 11-19 % without threaded VDP on Virtua Fighter 2, Fighters Megamix, Street Fighter Zero 3 and the BIOS menu.
  - **SH-2 interpreter**: the hot path is inlined, memory access has a fast path for RAM and ROM pages, and the MSVC code layout is leaner. The SH-2 time is 20-25 % shorter (Astal 7 %, which uses cache emulation).
  - **Inlining**: the core's forced-inline hints (`FORCE_INLINE`) are now active. They did nothing in earlier Brimir builds. Frame time is up to 12 % shorter with MSVC, 6-10 % with GCC and 4-11 % with Clang. In threaded mode, the hand-off between the deinterlacer threads now spins briefly before blocking, only on CPUs with 4 or more hardware threads. This changes timing only, not output. How long it spins depends on the CPU's pause instruction (the spin is counted in checks, not in time); a time-based limit is a possible follow-up.
  - **Run-ahead**: loading the state that was just saved reuses the decoded state instead of decoding it again, and LZ4 compression keeps its work buffer between saves. The save + load round trip is 16-19 % shorter (load 2.0-2.7 -> 0.9-1.1 ms). This helps single-instance run-ahead and loading the last saved state. Rewind, netplay and older states use the normal load path.
  - **Threaded VDP1**: the VDP1 render thread's progress counter now has its own cache line, away from the fields the emulation thread writes for every VDP1 write. This means less emulation-thread time (SH-2 stage -1 to -10 % on Fighters Megamix, Burning Rangers and Sega Rally with threaded VDP on); frame time is about 3 % shorter on Fighters Megamix, and the other measured gains could not be separated from code-layout effects.
- **Tried and dropped** (no measurable gain): SCSP DSP program pre-decoding and an idle-slot fast path (1.6 % at most, combined), lazy SH-2 timer catch-up (1 % at most), batching VDP1 VRAM writes into ranges (no gain once the counter had its own cache line), 128-byte alignment of the VDP1 thread fields (slower) and a per-line sprite type decode. The x64 SH-2 JIT and MSVC PGO were measured before this work and left out: the JIT was 0-20 % slower than the interpreter and PGO gained about 1 %. The JIT is unchanged and stays experimental.
- **No output change.** Frames, audio, save-state bytes and cycle counts are byte-identical to 0.7.2. This was checked after every change and again for the whole set:
  - per-frame frame, audio and save-state hashes on all 9 windows, with and without threaded VDP
  - the libretro core's frames and save states with plain runs, a save/load every frame and run-ahead, with the software and Vulkan renderers
  - the aarch64 build (under qemu), whose frames, audio and states match the x86-64 0.7.2 build
  - the 40-run software-vs-Vulkan comparison, which is still identical
  - the JIT lockstep check
  - the save-state rejection tests (a wrong or corrupt state is still refused, and the running game is left untouched)

  Save states from 0.7.2 and older load as before.

## [0.7.2] - 2026-11-10

### Changed
- **Upstream Ymir sync** - every upstream Ymir core change up to `ff935379` (2026-11-07) is reviewed and the relevant fixes are taken. Every upstream commit touching the core since Brimir's 2026-06-23 sync point was reviewed: 533 commits (532 in range plus one older one), 4 taken, 92 already in Brimir, 2 where Brimir's version is kept (`1d6ece6` Virtua Gun jitter, which Brimir keeps deterministic and held in save states, and `a8a17ee` VBlank erase time, which Brimir keeps scaling with the SH-2 overclock) and 435 skipped (mostly Ymir's GPU renderers and host CD drive support, which Brimir doesn't use). The full list with the reason for each is in `src/core/UPSTREAM_SYNC_2026-11.md`. No save-state format change: states from 0.7.1 and older load as before, and frames match 0.7.1 frame for frame for the BIOS and the ten test games with default options, and with CD Block LLE for the BIOS and five games (Sega Rally, Virtua Fighter 2, Daytona, Fighters Megamix, Guardian Heroes).

### Fixed
- **CD Block LLE: resuming paused CD audio** - with `brimir_cdblock_lle` on, resuming a paused CD audio track restarted it from the track's pregap instead of continuing where it was paused (Ymir `0a9a0e2`, ported by hand to Brimir's CD drive; an index the track doesn't have now also seeks to the requested position instead of reading past the index list).
- **State of the other CD Block mode** - loading a high-level CD Block state into a low-level session (or the reverse) switched the mode but left the CD Block's and CD drive's event settings at the old mode, so after a later hard reset neither CD Block's drive events ran (Ymir `1ff3415`); no effect seen in normal libretro use (RetroArch's reset is a soft reset).
- **Disc file lookup offset** - looking up the file at a disc position was 150 sectors off (Ymir `e2c87ed`); only the debug log and the test probes use it.
- **VDP state copy** - copying the VDP2 memory returned a copy instead of a reference, copying VRAM and CRAM a second time on each threaded-VDP2 state load and reset (Ymir `ff93537`); no output change.

## [0.7.1] - 2026-11-10

### Added
- **Controller deadzones and mouse sensitivity** - new core options (Input category, applied at once): `brimir_analog_deadzone` ("Analog Stick Deadzone", 0-30 % in 5 % steps, default 15 %) for the sticks of the 3D Control Pad, Arcade Racer and Mission Stick (a round deadzone, the rest of the range stretched to the full range, so no jump at its edge; the Mission Stick throttle has none), `brimir_trigger_deadzone` ("Trigger Deadzone", 0-30 %, default 15 %) for the 3D Control Pad's analog L/R, and `brimir_mouse_sensitivity` ("Mouse Sensitivity", 5-200 %, default 100 %). The 15 % defaults (Beetle Saturn's) change the 3D Control Pad, Arcade Racer and Mission Stick output compared with 0.7.0 (a small centre deadzone); set them to 0 % to get 0.7.0's mapping exactly. The Control Pad (the default device) is unaffected. Netplay peers need the same input options (deadzones, mouse sensitivity).

### Fixed
- **Shuttle Mouse movement like Beetle Saturn** - the mouse movement now builds up between the game's reads, and each read takes what has built up, as in Mednafen/Beetle Saturn: a game reading the mouse twice in a frame no longer gets the movement twice, and one that skips a frame loses none. A read beyond the mouse's range (-256..255 per axis) reports the limit with the overflow bit set and drops the excess; only a fraction of a count is kept for the next read (so a low sensitivity loses no slow movement). A direct read held past its last nibble repeats it instead of starting a new read. The movement built up is in save states (format version 12), so run-ahead and netplay stay exact; older states load with none built up.
- **BIOS Auto picks the disc's region** - with `brimir_bios = auto` the core reads the disc's area codes before choosing the BIOS, on every content load: a disc for Japan/Asia only (`J`, `JT`, `T`, `K`) gets a Japanese BIOS, every other disc (including multi-region ones such as `JTU`/`JTUE`) a US/EU one; when no BIOS of that region is in the system directory, any available one is used, and with no content the order stays as before (Japanese first). BIOS files are identified by their hash, so the Japanese dumps named `sega_101.bin`/`sega_100.bin` (Mednafen's names) are not taken for a US/EU BIOS. The clock and settings file follows the BIOS loaded, as before: US/EU discs now use the `brimir_saturn_rtc_us_eu.smpc` settings file, and a language set in the Japanese BIOS isn't carried over. For an explicit BIOS choice the file chosen is unchanged, but the region order now follows the loaded BIOS too (see the next entry).
- **Region autodetection prefers the BIOS's region** - a multi-region disc now runs in the loaded BIOS's region instead of the first area code the disc lists: Sega Rally Championship (USA, `TU`) ran as Asia NTSC and Panzer Dragoon II Zwei (USA, `JTU`) as Japan. With a Japanese BIOS the order is Japan, Asia NTSC, North America, Europe; with a US/EU BIOS it is Ymir's default, North America, Japan, Europe, Asia NTSC, so a disc runs as PAL (50 Hz) only when it lists neither North America nor Japan (a `JE` disc runs as Japan). This applies to explicit BIOS choices too: an explicit US BIOS with Panzer Dragoon II Zwei (`JTU`) now runs as North America instead of Japan. Save states from 0.7.0 still load, but see the upgrade notes below for the ones of non-Japanese discs.
- **BIOS option labels** - `sega_101.bin` and `sega_100.bin` are listed as JP v1.01 and JP v1.00 (they are Japanese dumps); option values unchanged.
- **BIOS settings in save states** - save states now hold the BIOS settings (the language and the other settings the Saturn keeps with its clock), so a state loaded by a netplay peer, on another machine or with another BIOS runs as it was saved. They apply to the session only: the settings in the `brimir_saturn_rtc_*.smpc` file change only when the game or the BIOS writes them (the BIOS settings screen), never from a loaded state. The clock behaves as before. The save-state format is version 12; older states still load and keep the session's settings. A hard reset keeps a loaded state's settings for the rest of the session. A settings change made in a frame that run-ahead or netplay later rolls back, or that rewind goes back past, still reaches the settings file (as in 0.7.0; it takes the BIOS settings screen during netplay or rewind).
- **CD Block LLE with run-ahead, rewind and netplay** - with `brimir_cdblock_lle` on and a real CD Block ROM, loading a state did not restore the SH-1's serial transmit-end flag (the link to the CD drive), so run-ahead drifted from the plain run after a few seconds (the BIOS menu from frame 285 with the v1.06 ROM) and a state loaded on another machine ran differently. Fixed in the Ymir layer (logged in `src/core/BRIMIR_FORK.md`; upstream Ymir has the same code); states are unchanged. Validated with `cdb106.bin` (v1.06) and `cdb105.bin` (v1.05): the BIOS menu, Sega Rally Championship, Virtua Fighter 2 (Japanese BIOS), Burning Rangers, Guardian Heroes and Panzer Dragoon II Zwei boot to their intros and attract modes, run identically with run-ahead and from a state in a fresh instance, and a high-level state loads into a low-level session (switching it to high-level); a low-level state is refused by a high-level session or one with the other ROM. Low-level boots take about 0.2-2.5 s longer than high-level ones (11-152 frames) in these games; host time per frame is about the same. Other games are untested.
- **Save state warnings logged once** - the warning for a state saved with other accuracy settings (SH-2 cache emulation, SCSP step granularity) is logged once per content instead of at every load (run-ahead loads a state every frame).
- **Virtua Gun jitter from old states** - a state saved by Brimir 0.6.x or earlier (format versions before 10, which hold no gun jitter) now restarts Death Crimson's gun jitter from its seed, so loading it continues the same way every time and on every machine; before, the jitter carried on from the session.

### Upgrading from 0.7.0

- States saved by 0.7.0 for non-Japanese discs were made with the Japanese BIOS (0.7.0's Auto); they load with the US/EU BIOS now, but if one misbehaves, set BIOS Selection to the Japanese BIOS to continue it. In-game saves (`.srm`) are unaffected. In Host RTC mode the new `_us_eu` settings file means the BIOS setup screen appears once.

## [0.7.0] - 2026-11-07

### Added
- **RTC Mode option and deterministic save states** - new core option `brimir_rtc_mode` (`virtual` by default, or `host`; applies on content load). Virtual runs the Saturn's clock with emulated time only, seeded from the computer's local time on the first run and kept in the per-region RTC file afterwards; a first boot with no RTC file no longer shows the BIOS language and clock setup screen. With the clock and the save-state fixes below, a save state followed by a load continues exactly like the uninterrupted run (checked over 3,600 frames on the BIOS menu and four games, software and Vulkan renderers, with a one-frame run-ahead rollback and two-instance runs), so the core now declares `savestate_features = "deterministic"` and RetroArch allows run-ahead and netplay. At 2x internal resolution with VDP1 upscaling, the upscaled sprite detail of a few frames after a load can differ (GPU output only; the states are identical). The BIOS language and settings are not in save states (each machine keeps its own RTC file), so netplay peers should use the same ones, and the same cheats (not in save states either).
- **RetroAchievements and RetroArch cheats see Beetle Saturn's memory layout** - the work RAM the frontend reads and writes (`RETRO_MEMORY_SYSTEM_RAM` and the memory map) is now one 2 MiB block laid out as in Beetle Saturn, which Saturn achievement sets and RetroArch `.cht` files were made with: Work RAM Low then Work RAM High, the two bytes of every 16-bit word swapped. Before, `RETRO_MEMORY_SYSTEM_RAM` was Work RAM Low alone in the Saturn's byte order, so those addresses read the wrong bytes. Writes by RetroArch's cheats or memory editor reach the emulated RAM before the next frame; a state load or reset drops writes not yet applied. The core declares achievement support. The memory map no longer lists a save RAM block (RetroArch saves the `.srm` through `RETRO_MEMORY_SAVE_RAM`, unchanged). Cost: about 0.18 ms per frame on a Ryzen 7 5700G (Windows).
- **Action Replay cheats** - the Saturn cheat files from RetroArch's database (Quick Menu > Cheats > Load Cheat File) now work: Pro Action Replay codes with 16-bit writes (`1AAAAAAA VVVV`), 8-bit writes (`3AAAAAAA 00VV`) and "if equal" conditionals (`DAAAAAAA VVVV`, applies the next code of the same cheat), in all the forms the files use (`16033c7400c0`, `1601dba4 0900`, `D6033C60+270F`, several codes joined with `+`) and as users type them, with spaces only between codes (`1601dba4 0900 16033c5e 270f`). Master codes (`F...`, `B...`) are accepted and need nothing here; a plain address without a type digit (a few database files) is a 16-bit write, with a log line. A cheat with a placeholder value (`00??`, meant to be edited first) or a typo is ignored as a whole, with a warning in the log, and the file's other cheats still work (no database cheat has such a code beside writes that would otherwise apply). Cheats write work RAM once per frame before the frame runs, including run-ahead's hidden frames, so they keep save states, rewind, run-ahead and netplay deterministic; disabling a cheat stops its writes. All 192 Saturn files of the database parse (1,698 codes). RetroArch-handled entries (address and value fields, cheat search results) keep working through the memory map; RetroArch writes them between frames, so run-ahead's replayed frames do not see them (as with Beetle Saturn). With SH-2 cache emulation on, a CPU can briefly keep a cached value a cheat changed in RAM. The core info file now says `cheats = "true"`.
- **ROM and backup memory cartridges, Cartridge option** - The King of Fighters '95 and Ultraman: Hikari no Kyojin Densetsu get their ROM cartridge from the dump in the system folder (`mpr-18811-mx.ic1`, `mpr-19367-mx.ic1`, the Beetle and Kronos names); a missing dump, or one of the wrong size or of the other game, is reported on screen and in the log and the game starts without the cartridge. The games that save to a backup memory cartridge (Dezaemon 2, Sega Ages: Galaxy Force II) get a 4 Mbit one, saved to `<game>.bcr` in the save folder in the same layout as Beetle Saturn's (512 KiB of data bytes, no conversion), so a Beetle `.bcr` loads unchanged. The backup cartridge file is written every 5 seconds or so while the game changes it, and at unload; a failed write is logged with the file it left the data in (`<file>.tmp`), and the periodic save then waits until the game changes the cartridge again (no retry stalls while playing; unload always tries). RAM cartridge files (`<game>.cart`, volatile memory on the real hardware) are still written at unload only. New core option `brimir_cartridge` ("Cartridge": Auto by default, which is the game database's choice as before plus these cartridges; None, 1 MB RAM, 4 MB RAM, Backup Memory, KoF95 ROM, Ultraman ROM), applied when content is loaded. Save states hold the backup cartridge's contents (run-ahead and netplay stay exact when a game writes it) and no longer the ROM (the content's dump; states of ROM cartridge sessions now load). The save-state format is version 8; older states still load. Unloading content now removes its cartridge, so content loaded next in the same session gets its own.
- **Accuracy options** - three new core options for Ymir's accuracy features. `brimir_sh2_cache` ("SH-2 Cache Emulation", off by default, applies when content is loaded) emulates the SH-2 caches; the games Ymir's database marks as needing them (Astal, Dark Savior, Waku Waku 7 and others) keep them on either way, and the SH-2 JIT is not used while they are on (logged). `brimir_cdblock_lle` ("CD Block Low-Level Emulation", off by default, applies when content is loaded) runs the CD Block's SH-1 firmware; it needs the CD Block ROM (64 KiB) in the system folder as `cdb106.bin`, `cdb105.bin` or `cdb104.bin` (MAME names the v1.05 dump `cdb105.bin`); without it the CD Block stays high-level, with an on-screen message and a log line. A save state records the CD Block mode: a high-level state switches a low-level session to high-level, a low-level state loads only with the option on and the same ROM (otherwise it is refused with the reason in the log). `brimir_scsp_granularity` ("SCSP Step Granularity", 0-5, Ymir's default 0, applies immediately) steps the sound processor in finer slices. Save states stay deterministic with each option (run-ahead and netplay). SH-2 cache emulation and the step granularity are settings, not emulation state: save states record the saving session's values (format version 11) and a state saved with other values loads, keeps the session's own and logs a warning, so netplay peers should use the same options. An unrecognised CD Block ROM (used anyway) and a high-level state switching a low-level session are shown on screen. Threaded SCSP is not offered: Ymir does not implement it.
- **All Saturn controllers** - both ports offer the Control Pad (default, mapped exactly as before; a v0.6.x configuration's "RetroPad w/ Analog" is the Control Pad), 3D Control Pad (Select switches analog and digital mode), Arcade Racer, Mission Stick (three-axis), Shuttle Mouse, Virtua Gun and None, chosen in RetroArch's Device Type menu, with input descriptors per device. The analog devices follow Beetle Saturn's mapping (L2/R2 for analog L/R, shift paddles or Mission Stick L/R). The Virtua Gun maps the light gun's screen position to the Saturn's resolution, overscan crop and rotation included; new core option `brimir_gun_crosshair` ("Gun Crosshair": Cross by default, Dot, Off; live) draws a red (port 1) or blue (port 2) crosshair on the shown frame only, with the software and the Vulkan renderer. A device change applies between frames, and a state saved with one device loads with another. Save states hold what the peripherals keep between reads (handshake position, analog mode, latched reload) and the core's input state per port (format version 9), so run-ahead and netplay stay exact with every device. Not offered: the six-axis and dual Mission Sticks, Twin-Stick, Stunner and multitap.

### Fixed
- **Save states continue exactly like the uninterrupted run** - loading a state could change what happened next (seen in Virtua Fighter 2, Sega Rally, Burning Rangers, Guardian Heroes and Daytona USA CE; this breaks rewind and run-ahead, and netplay needs it): interlaced games flipped the video field on load, the latched H counter was converted twice, a screen mode change waiting for the next frame was applied at once, the VDP1 command list return address and loop detection, the SCSP DSP program length and, in double-density interlace, the other field's VDP1 framebuffer were not saved, and with threaded VDP1 rendering (the default) a load could catch the render thread still drawing the previous frame or lose what it had drawn so far; the SCSP slots' modulation inputs and the internal backup RAM were not saved either, and loading a state re-wrote the SMPC controller port registers (every boot sequence diverged). Save states now also hold the internal backup RAM, so loading a state restores it (as in Mednafen/Beetle Saturn); loading a version 6 state (which has none) leaves it as it is. The save-state format is now version 7; states from earlier versions still load (as before). Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **Virtua Gun jitter** - Death Crimson's gun jitter came from the C library's random numbers, outside save states, so run-ahead, netplay and two instances latched different shots; it now comes from a generator kept in save states (format version 10), with the same 0-3 pixel rule. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **Uninitialized SCU DSP and SCSP fields** - five fields Ymir's reset left uninitialized (SCU DSP DMA address and program index, SCSP envelope level, attack flag and final level) held whatever the memory held: states saved before a game wrote them differed between instances, and a save after a load differed from the loaded state (seen on macOS). They now start at 0, and the DSP DMA program index is saved in states (no format change). Logged in `src/core/BRIMIR_FORK.md`.
- **Save-state format** - with the entries above, Brimir's state format is version 11 (7: SCSP slots and internal backup RAM, 8: cartridges, 9: controller state, 10: Virtua Gun jitter, 11: accuracy settings). States from every version since 4, including the v0.6.x states, still load, with one exception: Dezaemon 2 and Sega Ages: Galaxy Force II now get a backup memory cartridge under Cartridge = Auto, so their v0.6.x states (saved without one) are refused, with a message naming the workaround (Cartridge = None, then reload the content). In Virtual RTC mode a v0.6.x state (saved on the computer's clock, so it holds no emulated time) keeps the session's clock; other states set the clock to theirs, so loading an older state or rewinding moves the clock back, and it continues (and is saved) from there. Loading a state also restores the internal backup RAM and a backup memory cartridge, as in Beetle Saturn: in-game saves made after the state was saved are rolled back.
- **Stray `brimir_saturn_rtc_none.smpc`** - closing RetroArch (or anything that unloads the core) wrote the clock a second time, into `brimir_saturn_rtc_none.smpc` in the system directory, after the BIOS was gone (v0.6.x did the same). The clock is now saved only to the file of the BIOS region loaded with the content; a leftover `_none` file can be deleted.

## [0.6.1] - 2026-11-04

### Fixed
- **Close Content crash with the Vulkan renderer** - RetroArch crashed (access violation) on Quick Menu > Close Content when the core used the Vulkan renderer. The core offered RetroArch a `destroy_device` callback, and RetroArch calls it after it has already unloaded the core, when the menu restarts the video driver. The core no longer offers it (it had nothing to free). `brimir_vkhost` now fails any core that offers it.

## [0.6.0] - 2026-11-03

### Added
- **Vulkan renderer (optional)** - core option `brimir_renderer` = `vulkan` (applies on content load; needs RetroArch's `vulkan` video driver and a Vulkan 1.2 GPU) draws VDP1 (polygons and sprites) and VDP2 (backgrounds) with compute shaders on the GPU. At native resolution every frame and every save state is identical to the software renderer (40 compare runs of 3,600 frames over the BIOS menu and ten games, with overscan, rotation, weave, hidden frames and state round trips: 38 at native resolution comparing every pixel and 2 at 2x comparing the sample points, every 60th state compared byte for byte in all 40), and a state saved with one renderer loads in the other. `brimir_internal_resolution` (1x-4x, live) renders backgrounds and, with `brimir_vdp1_upscaling` (Enabled by default, live), polygons and sprites at N times the resolution: sharper 3D edges, rotated and zoomed backgrounds and distant textures, while native framebuffer memory, save states and CPU reads stay exactly as at 1x; run-ahead and netplay, which load a state every frame, keep the upscaled detail. Normal and scaled sprites match the 1x image at its sample points; rotated and distorted sprites (for example in Astal) may differ at their edges. On the test GPU (Radeon RX 9060 XT) VDP1 upscaling adds at most 0.43 ms per frame at 2x (Fighters Megamix, against 2x without it), so 2x with upscaling costs up to 0.87 ms more than native (Megamix 8.89 to 9.76 ms per frame); at 4x VDP1 averages at most about 3.3 ms of GPU time per 60 Hz frame in gameplay (target 4 ms); the core uses about 140 MiB of GPU memory at 1x and 460-530 MiB at 4x. It falls back to software without the Vulkan driver or on an older GPU, and lowers the internal resolution (VDP1 upscaling first) when GPU memory runs short. Built on 64-bit Windows, Linux and macOS (MoltenVK; untested on real Macs); `-DBRIMIR_VULKAN=OFF` builds the core without it. Known issues: Daytona USA CE's SEGA logo and attract-mode restart stutter at 4x (and are slow at 1x too: deep VDP1 overdraw); Burning Rangers' slowest 1% of frames at 4x take 10-11 ms of VDP1 GPU time, close to the 12 ms budget. See the README's "Vulkan renderer" section.
- **`brimir_vkhost`** - a headless libretro Vulkan frontend for tests (`tools/README.md`): software-vs-Vulkan frame and save-state compares (`--compare`, `--compare-state`), sample-point hashes and sharpness at N x, a fixed RTC date (`--fixed-date`), live option changes, run-ahead (a second instance, or one instance rolling back each frame), threaded-frontend image reads and fault injection (allocation, submit and image failures). `brimir_state_diff` compares two save states section by section. Their checks run in CTest (`brimir_vkhost_vulkan`, which needs a BIOS image in `tests/fixtures` and is skipped without one, so CI does not run it). CI runs the `[gpu]` unit tests on lavapipe (Mesa's software Vulkan) with the validation layer.
- **SH-2 JIT foundation (experimental, off by default)** - `brimir_sh2_jit` core option. The forked SH-2 hands execution to a new `brimir-jit` library: IR front end for a first instruction subset, per-CPU block cache with check-on-entry invalidation, and an IR-interpreter backend, with interpreter fallback for everything else. Differential tests compare every supported instruction, delay-slot combination, bus-wait retry and random programs against the interpreter for exact state and cycle counts. Not faster yet; see `design/sh2-jit.md`.
- **`brimir_bench`** - headless frame benchmark reporting ms/frame and the SH-2 share of emulation time; `--sh2-jit` runs it with the JIT and prints executor stats.
- **Benchmark hosts** - `tools/bench/` scripts for dedicated Linux devices (ARM boards, handhelds): `setup_host.sh` (tools, `performance` governor), `run_bench.sh` (the baseline method with throttling detection per run, medians) and `run_lockstep.sh`. `brimir_bench --no-cd-preload` reads the disc image from the file instead of preloading it, for lockstep on low-RAM hosts. First ARM baseline: `design/sh2-baseline-rpi3.md` (Raspberry Pi 3).
- **SH-2 profiling** - `SH2_Master` and `SH2_Slave` profiler entries with the host time spent in each SH-2 per frame.
- **SH-2 JIT lockstep validation** - compiled blocks now stop at exactly the interpreter's instruction boundaries (cycle budget and interrupts checked before every instruction), so a JIT core and an interpreter core stay identical except the deviations listed in design/sh2-jit.md section 6.5. `brimir_bench --lockstep N` and new lockstep tests compare both cores after every frame: audio samples, both SH-2s (including cache arrays, timers, DMA and the pending interrupt), work RAM, the internal backup RAM and any backup memory cartridge, the save state of every other subsystem (scheduler, SCU, SMPC, VDP, SCSP, CD block) and the output frame.
- **SH-2 JIT milestone 1 complete** - the JIT compiled every SH-2 instruction except multiply/MAC, divide step, `TAS`, `TRAPA`/`RTE`/`SLEEP`, the memory forms of `LDC`/`LDS`/`STC`/`STS` and illegal opcodes (the full-coverage entry below closes that gap). Lockstep compares the whole system (see the lockstep entry above) and CI covers interrupts with a synthetic workload. The BIOS menu and six games (Virtua Fighter 2, Panzer Dragoon II Zwei, Sega Rally Championship, Burning Rangers, Guardian Heroes, Street Fighter Zero 3) ran 36,000 frames each in lockstep with the interpreter with no divergence; results in `design/sh2-validation.md`. Still an IR interpreter backend, about 2x slower than the interpreter; stays off by default.
- **SH-2 JIT full instruction coverage** - the JIT now also compiles multiplies (`MUL.L`, `MULS.W`, `MULU.W`, `DMULS.L`, `DMULU.L`), `MAC.W`/`MAC.L`, the divide step (`DIV0S`, `DIV0U`, `DIV1`), `TAS.B` and the memory forms of `LDC`/`LDS`/`STC`/`STS`. Only `TRAPA`, `RTE`, `SLEEP` and illegal opcodes still use the interpreter fallback. The random-program fuzz test now covers `MAC.W`/`MAC.L` and the memory-form system-register loads. Lockstep against the interpreter stayed identical on Sega Rally Championship, Burning Rangers, Virtua Fighter 2 and Panzer Dragoon II Zwei (36,000 frames each) and on the BIOS menu, Guardian Heroes and Street Fighter Zero 3 (1,800 frames each); results in `design/sh2-validation.md`.
- **SH-2 JIT x64 backend (milestone 2B)** - x86-64 builds now compile JIT blocks to native code with a vendored asmjit (`vendor/asmjit`, zlib license; CMake option `BRIMIR_JIT_X64`), with an inline fast path for RAM loads and stores; other builds keep the IR interpreter backend. `brimir_bench --jit-backend ir|x64` selects the backend. Lockstep against the interpreter stayed identical on the BIOS menu and six games (36,000 frames each), and differential/fuzz tests compare the x64 backend with the IR interpreter. The 2x speed target was missed: the x64 backend takes 1.7–2.2x the interpreter's SH-2 time (1.3–1.7x faster than the IR backend) and stalls while compiling new code; see `design/sh2-x64-performance.md`. The JIT stays off by default; optimizations follow in milestone 2C.
- **SH-2 JIT x64 performance (milestone 2C)** - known pipeline refills and delay slots are inline stores, x64 blocks chain to each other through a link table and validate their own code, an IR pass folds per-instruction timing bookkeeping (both backends), guest registers stay in host registers inside blocks, and blocks are compiled natively only on their 8th run, with a native-code cap of 128 MB per CPU and IR-only eviction at the IR cap. The x64 backend now runs at about the interpreter's speed (interpreter / x64 SH-2 time 0.91–1.25 on six games, from 0.45–0.59) and the compile stalls of the measured scenes are gone (max frame 10–17 ms, 27–29 ms in Street Fighter Zero 3, from up to 264 ms). Lockstep stayed identical on the BIOS menu and six games (36,000 frames each on x64, 1,800 on the IR backend). The 2x target is still missed, so the JIT stays off by default; see `design/sh2-x64-performance.md`. Known issues: a title that keeps reloading its code (Burning Rangers) recompiles it each time and fills the native-code cap about once a minute on average, more often during its code-reload phases (10 flushes on the master and 9 on the slave in a 36,000-frame, ~10-minute run; each a full flush, then a recompile burst), so over a long session it runs at about half the interpreter's SH-2 speed (interpreter / x64 SH-2 time ~0.55) with frequent 50–170 ms frames; Street Fighter Zero 3 reaches the cap after about 14 minutes. Loading a save state (including RetroArch run-ahead and rewind) flushes the JIT cache, so native code is recompiled after each load; whether that flush is still required is a follow-up.
- **SH-2 JIT per-instruction cost (milestone 2D track B)** - x64 blocks check the cycle budget once per run of instructions when that is provably exact (guarded runs, two code copies), emit the `DIV1` step inline, read on-chip registers through a direct `onChipRead` callback that skips the generic read callback's size and partition dispatch (the call still leaves generated code, and FTCSR reads still advance the FRT), resolve the bus page of constant addresses and literal-pool loads at compile time, and compile a block natively on its 16th run instead of the 8th (fewer compiles for code that keeps changing). The SH-2 host-time accounting that `brimir_bench` and the profiler use is cheaper too (`rdtsc` or the AArch64 counter instead of two `steady_clock` reads per `Advance`; about 0.6 ms/frame less overhead). Interpreter / x64 SH-2 time is now 0.97-1.31 on the six reference games (from 0.92-1.27 at the start of the milestone), the x64 SH-2 time is 3-6% lower, and a long Burning Rangers session (frames 2,400-36,000) runs at 0.74 of the interpreter's SH-2 speed (from 0.55) with 130 ms worst frames (from 173 ms). Lockstep stayed identical on the BIOS menu and six games (36,000 frames each on x64, 1,800 on x64 and the IR backend), and the test suite passes on Windows x64 and the Raspberry Pi 3. The default-on bar of `design/sh2-jit-m2d.md` (at least 1.5 on every title, no slowdown or frame spikes over a long session) is not met, so the JIT stays off by default; long-session code reuse and eviction (track A) is next. See `design/sh2-x64-performance.md`, "Milestone 2D track B results".
- **SH-2 JIT long sessions (milestone 2D track A)** - the x64 backend frees a stale block's native code at once instead of holding it until a full flush, keeps recently dropped blocks in a bounded per-CPU pool (at most 4 per PC, 32 MB) and takes one back without recompiling when the same opcodes return on the same pages, and no longer flushes all compiled code when a save state is loaded (RetroArch run-ahead and rewind keep their native code; every block is still checked against memory before it runs, and the new `brimir_bench --lockstep N --lockstep-reload K` compares both cores across state loads). A per-PC damping of native compiles at unstable PCs was built and measured, and is left off (`kMaxStaleDampShift` = 0), because it halved the reuse for no measurable gain in SH-2 time. A long Burning Rangers session (frames 2,400-36,000) no longer reaches the 128 MB native-code cap (0 flushes against 7; peak native code 74 / 6.6 MB per CPU instead of 128 / 128), compiles 77% fewer blocks natively (42,871 against 183,302; 24 s of compiling instead of 72 s), and runs at 0.88 of the interpreter's SH-2 speed (from 0.74) with a worst frame of 92 ms (from 130 ms; the interpreter's is 17 ms). The six reference games are unchanged (interpreter / x64 SH-2 time 0.94-1.27 in the same session). Lockstep stayed identical on the BIOS menu and six games (36,000 frames each on x64, 1,800 on the IR backend, 3,600 across state loads on both), and the test suite passes on Windows x64 and the Raspberry Pi 3. The default-on bar of `design/sh2-jit-m2d.md` (at least 1.5 on every title, no slowdown or frame spikes over a long session) is not met, so the JIT stays off by default; a per-block profile of the generated code is the recommended next step. See `design/sh2-x64-performance.md`, "Milestone 2D track A results".

- **SH-2 JIT compile thread and decoded-block reuse (milestone 2E)** - new core option `brimir_sh2_jit_compile_thread` (`auto` by default, or `disabled`): on x86-64 hosts with at least 4 threads the x64 backend's native compiles run on one extra thread shared by both SH-2 CPUs (the emulation thread still decodes blocks and emits the code; the thread runs asmjit's passes; results are installed at a point where no block runs, and a flush, reset, state load, dropped block or executor teardown discards the compiles in flight). Dropped IR-only blocks whose code comes back are taken back instead of decoded again (both backends), and the IR cap frees the least recently used IR blocks first. The `SH-2 JIT` and compile-thread option texts now state what was measured. CI gets a ThreadSanitizer job that runs the JIT tests (races with one side in upstream's threaded VDP renderers are suppressed, see `tests/tsan_suppressions.txt`), and `brimir_bench` reports frames over 16.7 ms, the worker's time and the reuse counters (`--jit-sync-compile` turns the thread off). Interpreter / x64 SH-2 time is 0.96-1.28 on the six reference games (above 1.0 on five): Street Fighter Zero 3's compile bursts are gone (0.94 to 1.03, no frame over 16.7 ms, worst frame 14.8 ms against 24.2 ms), and a long Burning Rangers session (frames 2,400-36,000) runs at 0.97 of the interpreter's SH-2 speed (from 0.88; worst frame 48 ms against 92 ms, 306,000 front-end builds against 1,150,000), but it still has 571 frames over 16.7 ms against 1 for the interpreter, Sega Rally is at 0.96, and three games have a longer average frame than the interpreter, so the bar of `design/sh2-jit-m2e.md` is not met and the JIT stays off by default. Lockstep stayed identical on the BIOS menu and six games (36,000 frames each on x64, 1,800 on the IR backend, 3,600 across state loads on both, 1,800 with synchronous compiles), and the test suite passes on Windows x64, Linux x64 (with ThreadSanitizer) and the Raspberry Pi 3. A per-block profile of the generated code (`design/sh2-x64-performance.md`, "2E generated-code profile") found that the dispatch between SH-2 time slices is 27-37% of the executor time and ranks the next changes (a separate plan). See `design/sh2-x64-performance.md`, "Milestone 2E results".
- **SH-2 JIT dispatch (milestone 2E track F)** - the x64 backend resumes a scheduler slice at the PC where the previous one stopped (at the cycle limit or in the middle of a block) without a block cache lookup, while nothing in the cache has changed and after the same interrupt, delay-slot and fetch-buffer checks as before, and chain entry and exit are cheaper (the exception of a throwing callback is held in the backend, and the executor calls the x64 backend directly). Compiling `RTE` was tried and dropped: it removed 62% of Sega Rally's slave's interpreted instructions and gave no gain in SH-2 time. `brimir_bench` prints `resumes` and `runs` per CPU and takes `--no-threaded-vdp` (VDP1 and VDP2 rendered on the emulation thread). Interpreter / x64 SH-2 time is now 1.06-1.39 on the six reference games (all above 1.0; Sega Rally was 0.96 and Burning Rangers 1.01) and 1.05 on the long Burning Rangers session (from 0.97). The bar of `design/sh2-jit-m2e.md` is still not met, by its smoothness condition: the long session has 358 frames over 16.7 ms against 0 for the interpreter, and with threaded VDP (the default) the average frame is longer than the interpreter's on Sega Rally (+5.5%), Street Fighter Zero 3 (+2.9%) and the long session (+3.9%). Most of that is the emulation thread waiting for the VDP2 render thread (measured on Sega Rally and Panzer Dragoon II Zwei: about two thirds of the rise), and with threaded VDP off the average frame is shorter on every game; the long session's slow frames are bursts of new code. The JIT stays off by default. Lockstep stayed identical on the BIOS menu and six games (36,000 frames each on x64, 1,800 on the IR backend, 3,600 across state loads on both, 1,800 with synchronous compiles), and the test suite passes on Windows x64, Linux x64 (with ThreadSanitizer), macOS ARM64 and the Raspberry Pi 3. See `design/sh2-x64-performance.md`, "Track F results".

### Fixed
- **Software renderer fixes found by the Vulkan renderer's validation** - comparing the two renderers frame by frame and state by state found the threaded VDP2 save-state, reset and synchronization bugs, the uninitialised VDP state, the VDP1 line freeze and lost lines, the 16-colour background save states, and the rotated hi-res sprite, transparent mesh, mosaic line colour and colour gradation bugs below. They are fixed in the software renderer itself, so it stays the reference the GPU renderer is checked against.
- **Threaded VDP2 save states** - with threaded VDP2 rendering, some background scroll state drifted while the display was off, so save states could differ from unthreaded rendering (seen in Street Fighter Zero 3). Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **Threaded VDP2 after a reset** - after a soft reset the threaded VDP2 renderer could draw a black background, e.g. at Daytona USA's boot. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **Threaded rendering synchronization on Linux** - waiting on the renderer threads lacked a memory-ordering step (upstream Ymir has the same code), a data race that could in theory show stale state on ARM64. Logged in `src/core/BRIMIR_FORK.md`.
- **Uninitialised VDP state** - some VDP state started with undefined values, which could make rendering or save states differ between runs. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **VDP1 line freeze** - a VDP1 line with certain coordinates could freeze the emulator. Such lines are now drawn like any other. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **VDP1 polygons and sprites no longer lose lines** - rows after a transparent row (clipping mode 1) or an end-code row, and parts of rotated, bowtie or partly off-screen quads, were skipped by an early-exit optimisation; quads now stop only when no remaining line can reach the screen. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **Deinterlacing option** - turning Deinterlacing off had no effect unless Deinterlacing Mode was also set to None. Both options now decide together (on only when Deinterlacing is ON and the mode is not None), in either order, at load and when changed in the menu. Bob, Weave, Blend and Current still behave the same, and the option text now says so.
- **Save states and 16-colour backgrounds** - saving a state dropped part of the palette number of the background characters the VDP2 was about to draw, so on 16-colour backgrounds with a delayed character fetch the first character of the next line could show the wrong colours after loading, and a loaded state did not continue exactly like an uninterrupted run. The full palette number is now saved (save-state format version 5; version 4 states are converted when loaded). Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **Save-state contents** - one VDP2 fetcher value was never initialized, so a state saved before the first line was drawn could contain random bytes. It now starts at the value each line sets. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **VDP2 vertical cell scroll** - with vertical cell scroll enabled but no VRAM cycle slot reading its table, the read delay and repeat settings kept their values from an earlier setup or from before a state load. They are now cleared when no slot sets them. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **RBG mosaic line colour** - with horizontal mosaic on an RBG, the repeated pixels kept a line colour left over from an earlier line or frame, so a line colour screen inserted over them could show the wrong colour. They now use the line colour of the mosaic's first pixel. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **Rotated sprites in hi-res** - with VDP1 framebuffer rotation and 8-bit sprite pixels in a 640 or 704 wide mode, the sprite layer read rotation coordinates past the end of an array and showed the wrong pixels. It now maps two output pixels to each coordinate, like the 16-bit path. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **Transparent mesh colour calculation** - transparent meshes used the wrong pixel to decide colour calculation in the sprite "colour MSB" mode. They now use the mesh pixel's own MSB. Logged in `src/core/BRIMIR_FORK.md`.
- **Transparent meshes in interlaced modes** - with deinterlacing on, transparent meshes were missing on every other line in interlaced single-density modes. They now show on every line. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **VDP2 color gradation** - the software renderer applied color gradation one pixel pair off at the edges of partly covered screens: where the gradation screen became one of the top two layers, its first two pixels were left ungraded. It now uses the mask of the pixel it writes. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code).
- **CHD memory use** - the CHD reader kept every decompressed hunk it had read, so memory grew with the disc data read during a session, toward the whole decompressed image (674 MB for Virtua Fighter 2), on top of the preloaded image when `brimir_cd_preload` is enabled. It now keeps the 64 most recently used hunks (about 1.25 MB). Over 5 emulated minutes of attract mode without preload, peak memory fell from 61 MB (still growing) to 24 MB (flat) in Virtua Fighter 2 and from 55 to 25 MB in Burning Rangers; the old cache had no limit, so longer sessions and gameplay that reads more of the disc would have grown it further. No emulation change. Logged in `src/core/BRIMIR_FORK.md` (upstream Ymir has the same code). Note that `brimir_cd_preload` (enabled by default) holds the whole CHD in memory, about 360–490 MB for these titles, which is the larger cost on 1 GB devices.
- **Backup RAM** - the internal backup RAM now always exists: a formatted in-memory image is created at initialization and replaced with a fresh one on every game load. Previously it was a copy-on-write memory-mapped scratch file in the temp directory: if mapping failed, later SRAM accesses dereferenced a null image (crash), a failure on a later load left the previous game's backup RAM in place, and an unusable temp directory aborted the whole game load. Saves are unaffected: they were and remain the libretro `.srm` buffer. BIOS-only (no content) boots now see a formatted backup RAM like a real console instead of an absent one.
- **Libretro thread safety** - every entry point now acquires the core lock before checking the core instance, closing a race with `retro_deinit`. `retro_get_region` and the memory data/size queries are now locked as well.
- **Geometry** - the last-reported frame size is reset on content load/unload, so a new game at the same resolution as the previous one still gets `SET_GEOMETRY` on its first frame.
- **Game loading** - `LoadGame` reports a specific error for an uninitialized core, empty path and missing file instead of "(no error message)". Loading with neither a system nor a save directory no longer aborts on `create_directories("")` (libstdc++ throws).
- **Backup RAM scratch image** - the temporary `.bup` is keyed by file name plus a hash of the absolute path, so different games with the same file name no longer share backup RAM.
- **RTC persistence** - SMPC data is written to a temporary file and renamed into place, so a failed write can no longer truncate the existing file.
- **CD block (HLE)** - disc playback reads into its own buffer instead of sharing a scratch buffer; upstream reports this fixes crashes on replays in Virtual On - Cyber Troopers (Ymir `9da025da`). Play Disc with an FAD start and an end parameter of 0 now plays to the end of the disc; upstream reports this fixes Gunbird's song not resuming after a pause (Ymir `f3eb28ff`). A 32-bit read from `0x5890000` takes one transfer word from the read FIFO instead of two (Ymir `838b7d3e`). Calculate Actual Size reports the wait status when asked for more sectors than the partition holds, treats offset/count `0xFFFF` as the last sector/the rest of the partition (an empty partition or an out-of-range offset no longer indexes past the partition), and raises ESEL only on success; Get Actual Size raises only CMOK (Ymir `1eacc2b8`, `2798c50c`). Calculated sector sizes follow the requested get length (Ymir `87897f8f`), and the transfer length of extended Mode 2 Form 2 reads is counted in the right unit (the unit fix of Ymir `a8856768`; its read FIFO is in the entry below).
- **SMPC** - command response delay is 200 cycles for most commands (reset commands unchanged); upstream reports this lets Destruction Derby (Europe), Fighting Vipers (Japan) (Rev A), Fist (Japan) and Idol Mahjong - Final Romance R (Japan) and its Kisekae Discs go further (Ymir `839aef3b`); INTBACK keeps a longer 1000-cycle delay (needed for Assault Rigs to boot, per upstream; Ymir `775ba762`); the reserved SR bits (P1MDn/P2MDn) of INTBACK status reports are all set (Ymir `b3e6fc64`).
- **SCU** - DMA writes to the VDP1 registers (`0x5D00000-0x5D7FFFF`) are ignored; upstream reports this fixes GunBlaze-S not booting (Ymir `d400f3d2`).
- **VDP2** - 8-bit register reads and writes work (read-modify-write on the 16-bit register); upstream reports this fixes the crash after defeating the second boss of DoDonPachi (Ymir `acde106c`, `d57f1260`).
- **SCSP** - slot pitch LFO sensitivity (PLFOS) is cleared on reset (Ymir `a1442182`).
- **VDP1 (threaded software renderer)** - the VDP1 render thread now erases the framebuffer with its own latched erase parameters instead of the emulation thread's, and is reset when the console resets (Ymir `ce270c04`, `44bd8ea4`). In every mode (not only threaded), a soft reset (`VDPState::Reset(false)`) now keeps the VDP1 command addresses and VDP1 state, and a hard reset clears them (Ymir `44bd8ea4`).
- **VDP2 (threaded software renderer)** - a resolution change in the middle of a frame is now applied in order with the lines drawn before it, and the normal and rotation background window reads no longer index past the line width (Ymir `5fab3c3d`). Behaviour change from the same commit, in the software renderer in all modes (not only threaded): rotated 16-bit VDP1 framebuffers in VDP2 hi-res modes now use the same horizontal doubling as unrotated ones.
- **VDP1/VDP2 (threaded software renderer)** - VDP1 TVMR changes (framebuffer mode and rotation) reach the VDP2 render thread in order with the lines, so a line is drawn with the TVMR in effect at that line. Upstream reports this fixes a one-frame glitch in Virtua Fighter 2 after character select (Ymir `23b3dedd`); here Virtua Fighter 2 was only smoke-run headless, and the character-select screen was not checked.
- **Disc images** - composite readers (CUE) concatenate a read that spans several files; upstream reports this fixes Cold Case (Homebrew) crashing when starting the game (Ymir `e5e5ae3f`). CHD tracks follow the CHD pregap metadata: a pregap stored in the file (`PGTYPE` starting with `V`) is read from the file, any other pregap is a virtual run of zeros, postgaps are virtual, and the track-start sector scan is gone; sub-views zero-fill the pregap and postgap around the file data (Ymir `64192c4f`). Audio track positions on CHDs with pregaps change as a result: in Sega Rally Championship (US), track 13 now starts 300 frames later than before (FAD `022CBF` instead of `022B93`), which is where the disc metadata puts it; not listened to in-game.
- **CD block (HLE) Busy status** - the status code shows Busy after Pause and after the end of a data transfer, as hardware does (Ymir `08f44301`, `3474b099`, `07de41e8`, `0a9f103e`). Upstream reports these fix Amagi Shien going in-game, Brain Battle Q going in-game, the Langrisser V demo on Flash SegaSaturn Vol. 29 playing in full, Hebereke's Popoitto going in-game, Hissatsu Pachinko Collection getting past the SEGA licensing screen, the FMVs of Legend of K-1 - The Best Collection no longer corrupting, the Magical Drop III intro playing, and WanChai Connection going in-game. None of these games was run here, so none is verified in-game.
- **SCSP** - a rare one-shot PCM bug is handled (Ymir `aae1dbef`).
- **CD block (HLE) read FIFO** - transfers that the guest reads word by word (TOC, Get Sector, File Info, subcode) go through a 6-word FIFO as on hardware (Ymir `a8856768`). End Data Transfer's word count now includes the words already queued in the FIFO, as upstream does; whether hardware reports the same was not checked.
- **Save-state validation** - loading a save state whose CD block read FIFO positions are out of range is rejected instead of reading and writing outside the FIFO. Brimir-side check in the libretro bridge; upstream does not validate these fields.
- **CD block (HLE) partition checks** - Calculate Actual Size and Get Sector Info reject partition 24, which does not exist, instead of reading past the partition table (upstream accepts it because its check is off by one). Brimir-side fix, logged in `src/core/BRIMIR_FORK.md`.
- **VDP1 (threaded software renderer, deinterlace enhancement)** - each VDP1 frame now uses the FBCR double-interlace setting written before it started. The start-of-frame setup read the render threads' register copies from the emulation thread and could change the vertical doubling while the previous frame was still being drawn, in double-density interlace modes with deinterlacing enabled. Brimir-side fix (upstream has the same code), logged in `src/core/BRIMIR_FORK.md`; found by review, no game was observed to show it.
- **Save-state framebuffer index** - a saved VDP1 display framebuffer index outside 0-1 is loaded as a valid index instead of being used to index the framebuffers (an out-of-bounds read on a crafted or corrupted state); any nonzero value loads as display framebuffer 1 (Ymir `9a64f38e`).
- **Save states** - RAM cartridge contents and the SMPC controller report were not stored correctly (only memory addresses were), so loading a state could crash or corrupt memory, and RAM-cart data was lost across save states, rewind and run-ahead. Fixed with a new save-state format (version 4); states from earlier versions are rejected. The state is now serialized field by field in the libretro bridge, and a state whose cartridge image size does not match its cartridge type, whose controller report is longer than the SMPC can produce or whose report position lies past its end is rejected. The save-state size reported to the frontend now includes the cartridge RAM, so it is larger (by 1, 4 or 6 MiB before compression) for games that use a RAM cartridge; it stays constant while a game is loaded.
- **Renderer switch** - a software renderer installed in the middle of a session now rebuilds its CRAM colour cache and enabled-layer state from the current VDP state. Previously an unthreaded software renderer that replaced another one (for example when falling back from an external renderer) drew palette layers black until the game rewrote CRAM. Nothing in the core switches renderers mid-session yet; no change at startup.

### Changed
- **Save states** - states saved by earlier Brimir versions are rejected on load: the save-state layout changed (CD block busy delay and read FIFO, SCSP one-shot flag, and the VDP1 framebuffer layout below; the BRI2 state version is now 5: version 4 introduced the new field-by-field format in Fixed above, and version 5 the full VDP2 palette numbers, also in Fixed above. Version 4 states still load; older ones are rejected), as in v0.4.5. Rewind and run-ahead are unaffected, since their states come from the same build. States in the pre-0.4.6 "BRIM" format (no version word) are no longer loaded: they were accepted whenever their size matched, although the layout had changed since, and could be misread.
- **VDP1 framebuffer layout** - the two VDP1 sprite framebuffers now live in VDP1 memory as FBRAM next to VRAM1 in the save state, the mesh framebuffer is renamed to match, and the framebuffer index is one value shared by the VDP and the renderers (Ymir `2220b167`, `01beeb01`, `4769bb03`, `9a64f38e`; the v0.5.4 skip of these four is now taken, as the save-state version bump they need is part of this release). After a reset the display framebuffer is now 1 and the draw framebuffer 0, as in upstream; no visible change is expected. The renderer's output is unchanged: `brimir_bench --lockstep 3600 --lockstep-reload 300` stayed identical on the BIOS menu and six games.
- **Repository** - copyrighted BIOS images and ROM cartridge dumps are no longer tracked. Fixed `.gitignore` patterns that never matched because of trailing comments (`*.bin`, `*.bup`, `*.smpc`, `system/`, `tests/fixtures/*.bin`) and added ROM cart dumps (`*.ic[0-9]`).
- **Vendored dependencies** - removed unused upstream test suites, benchmarks, examples and fuzzers (~2,500 files).
- **SH-2 fork policy** - the Ymir SH-2 (`src/core/{include,src}/ymir/hw/sh2/`) is now a Brimir-owned fork for the JIT hook; every change and upstream port is logged in `src/core/BRIMIR_FORK.md`. The only other change to the hardware layer is a read-only page-table accessor in `ymir/sys/bus.hpp` for the JIT's inline RAM fast path (also logged there); the rest stays verbatim upstream.
- **Documentation** - README corrected (GPL-3.0 license, accurate feature list and core options, testing section, known limitations); removed references to documents that are not part of the repository.
- **License / core info** - added the GPL-3.0 `LICENSE` file. `brimir_libretro.info` no longer advertises cheat support (stubbed), reports `needs_fullpath = true` and core options v2, and marks every BIOS optional since any one works.
- **Content extensions** - `.bin`, `.img` and `.mdf` are no longer offered as loadable content; Ymir only opens them through their `.cue`/`.ccd`/`.mds` sheet. The core and `.info` extension lists now match.
- **macOS CI and release builds** - the macOS ARM64 jobs in `ci.yml` and `release.yml` run on the `macos-15` runner image instead of `macos-14`, which GitHub deprecated on 2026-07-06 (with brownouts that left jobs queued or failing) and retires on 2026-11-02. The core still targets macOS 14 and later (`CMAKE_OSX_DEPLOYMENT_TARGET=14.0`), as releases did when they were built on `macos-14`. CI now runs on every branch push, not only `master`.

### Removed
- **SH-2 JIT scaffolding** - removed `src/jit/` (~13.6k lines from 2025) together with the `BUILD_JIT_TESTS` / `BRIMIR_ENABLE_JIT_TESTING` CMake options and the `build-all.ps1 -WithJIT` switch. The code no longer compiled against the current Ymir API (removed `brimir/*` headers, three conflicting `SH2SpecDatabase` definitions, undeclared test-generator methods) and the SH2 test hooks it relied on no longer exist. The JIT will be redesigned from scratch; the old code remains in git history.
- **SH-2 micro-benchmark** - removed `tools/benchmark_sh2`, `tools/run_benchmarks.ps1` and the `build-all.ps1 -WithBenchmarks` switch, replaced by `brimir_bench`.

### Technical
- Added `.github/workflows/ci.yml`: builds the core and runs the tests on Windows x64, Linux x64 and macOS ARM64 for pushes to `master` and pull requests. The suite is registered with CTest (`add_test`) so `ctest` now runs it.
- Test suite cleanup: re-enabled and fixed `test_memory_components`, `test_cd_operations`, `test_system_integration`, `test_bios` and `test_bios_integration` (BIOS tests skip when no image is present); deleted 20 files made of placeholder `REQUIRE(true)` assertions or targeting removed APIs. Added `LoadGame` error-reporting regressions. 106 test cases pass.
- October Ymir backports, batch A (CD block HLE, SMPC, SCU, VDP2, SCSP and disc image readers): new unit tests for the CD block, SMPC, SCU, VDP2, SCSP and disc-reader fixes; the CHD loader layout change is covered by the six-CHD boot runs, and the transfer-length unit fix by code review only. The game fixes are the ones Ymir reports (changelog of Ymir 0.4.0); only Virtua Fighter 2 and the six reference CHDs were run here, so the other games are not verified in-game. Validation: the full suite on Windows x64 and Linux x64 (GCC 14), a 1,800-frame boot of the six reference CHDs, and lockstep against the JIT (3,600 frames on the BIOS menu and Virtua Fighter 2, identical).
- GPU stage 0 prerequisites for a future Vulkan renderer (no change for software-renderer users except the entries above): `DirtyBitmap` (Ymir `7c2833fa`, `6a6504d2`, with an include fix, a shift guard and an MSVC workaround, logged in `src/core/BRIMIR_FORK.md`), `VDP2Memory::UnmapCRAMAddress` (`ebc7da8d`, `54c81bb3`), `HardwareVDPRendererBase` and `IVDPRenderer::AsHardwareRenderer` (from `56f76c20`), the VDP1 line stepper sync (`a5482816`, `c6bfbb18`: `DMajor()` for the major-axis delta, `LineStepper` precision parameter; sprite output unchanged, locked by new tests), the FBRAM and framebuffer-index changes above, and an external-renderer hook (`VDP::UseExternalRenderer`, `VDPRendererType::External`; `UseSoftwareRenderer` and `UseNullRenderer` now share its install steps and drain the old renderer's queues first). New tests cover each piece, including a hard reset with threaded VDP1 clearing both framebuffers and the renderer fallback. Validation: the full suite on Windows x64 and Linux x64 (GCC 14), `brimir_bench --lockstep 3600 --lockstep-reload 300` identical on the BIOS menu and the six reference games, and 1,800-frame smoke runs of Virtua Fighter 2 and Sega Rally with threaded VDP on and off within noise of the previous build.

## [0.5.5] - 2026-10-03

### Fixed
- **Crash on Close Content (Windows)** - RetroArch could exit while unloading a game, with an unhandled C++ exception (`0xe06d7363`) right after `[Brimir] Unloading game` ([#7](https://github.com/coredds/brimir/issues/7)). The emulator's internal dev log writes to stdout, which a GUI frontend such as RetroArch on Windows does not provide; once 4 KB of log output had been buffered, the next write failed and the logger threw. During unload nothing caught the exception and the frontend crashed; during gameplay it was swallowed and aborted the current frame. Dev logging no longer throws, and `retro_unload_game` / `retro_deinit` catch any exception and report it in the frontend log instead of letting it reach RetroArch. Saves were never affected: the `.srm` is written before unload.

### Technical
- Added `test_dev_log.cpp`: dev logging must not throw when stdout cannot be written (observed failing before the fix). All 84 active tests and 647,798 assertions pass on Windows x64 (MSVC 2022).
- Hotfix release built from v0.5.4; contains only this fix. Save-state layout is unchanged.

## [0.5.4] - 2026-09-24

### Fixed
- **SMPC** - ignore SSHON when the slave SH-2 is already running instead of resetting it (Ymir `184d2fbc`). Fixes Guardian Heroes getting stuck on level transitions, Gekitotsu Koushien crashing when going in-game, and Madden NFL 97 (Europe), Ten Pin Alley, UEFA Euro 96 - England, and No-appointment Gals Olympos not going in-game.
- **VDP1** - don't clear COPR when a new VDP1 frame begins (Ymir `12ef24fb`). Fixes lockups in Alone in the Dark - One-Eyed Jack's Revenge.
- **VDP1 threaded rendering** - CPU writes to the VDP1 framebuffer are now written back to the main VDP state from the render thread, so they are no longer lost when a pending end-of-draw/swap copy is processed after the write; the render thread also performs framebuffer erases on its own copy and publishes the result (adapted from Ymir `bcb0f526`). Fixes the glitched title screen in Waialae no Kiseki - Extra 36 Holes with `brimir_threaded_vdp1` enabled (the default).
- **VDP2 save states** - VCNT is restored into the counter instead of the latch when loading a state (Ymir `49ee054d`). Affects rewind and run-ahead, which load states continuously.
- **VDP2 mid-frame changes** - line color and back screen colors are fetched every line so table address changes take effect mid-frame; clearing TVMD.DISP mid-frame stops updating the line color/back screen for the rest of the frame; reading EXTEN with external latch disabled now also latches HCNT (Ymir `f9f47595`, `4ec1e59d`, `49df0c2e`).
- **VDP2 RBG** - derive the horizontal double-resolution flag from the active renderer resolution instead of TVMD, fixing out-of-bounds line buffer accesses when the resolution changes mid-frame while drawing a rotation background (Ymir `3d504d53`).
- **Game DB** - force SH-2 cache emulation for Hissatsu! (`T-23402G`, crash at startup) and No-appointment Gals Olympos (`T-4304G`, crash during the spinning animation) (Ymir `62e920af`, `627e016b`).
- Constrain bitmask-enum detection so unrelated C++ types fail constraints cleanly rather than triggering template instantiation errors (Ymir `01a23905`).
- Include `<cassert>` directly in the null-ROM helper header (selected hunk from Ymir `b8110b8b`).

### Changed
- Reject NUL-prefixed and empty CCD input before line parsing during disc-format probing (Ymir `99d3535d`). NUL-prefixed CCD rejection was already supported; this adds an earlier exit.

### Technical
- Added compile-time regression coverage for enum opt-in, non-enum constraint rejection, and unrelated friend operators.
- Verified both header failures before their fixes.
- Added `test_hw_backports.cpp` with regression coverage for SSHON, COPR, VCNT save-state restore, RBG mid-frame resolution changes, threaded VDP1 framebuffer write-back, mid-frame back screen/DISP changes, and the EXTEN HCNT latch; added game DB lookups for the two new entries. Each regression was observed failing before its fix (the per-line back screen test guards the intermediate upstream regression and passes on both sides). All 83 active tests and 647,796 assertions pass on Windows x64 (MSVC 2022) and Linux x64 (GCC 14); both libretro libraries build successfully.
- Save-state layout is unchanged. Upstream's VDP1 framebuffer renames (`2220b167`, `01beeb01`, `9a64f38e`, `4769bb03`) were intentionally not taken, as `4769bb03` changes the save-state layout and `9a64f38e` changes the post-reset display framebuffer index.

---

## [0.5.3] - 2026-09-09

### Fixed
- **Dragon Force II** - force SH-2 cache emulation for product code `GS-9184`, applying Ymir's workaround for black screens when entering 100-versus-100 battles.
- **CD Block (HLE)** - report one-based track numbers after FAD seeks, reset playback position before selecting track metadata and speed, and calculate relative sub-Q time from INDEX 01 with pregap countdown.
- **ARM64 VDP2 blending** - restore the missing NEON byte-duplication step so each pixel's blend ratio applies to all of its color channels.
- **VDP2 color gradation** - correct SSE2 and NEON masked selection to match scalar rendering.
- **Performance profiling** - disabling profiling now stops collection, not just report logging. Reset and live toggles discard stale scopes; nested scopes are measured independently.
- **LTO configuration** - apply IPO to the actual core/object compilation targets and their final consumers, honoring both LTO options and leaving Debug/vendor targets unchanged.

### Changed
- **Mono MP3/OGG loading** - resample before stereo expansion, avoiding duplicate interpolation while preserving decoded PCM and sector padding.
- **Windows x64 rendering** - enable the existing baseline SSE2 paths under MSVC without requiring AVX2 or raising CPU requirements.

### Technical
- Selectively adapted Ymir `ed3231d0`, `6ec6e27f`, and `6ef1ad70`; retained Brimir's disc model, libretro integration, and save-state layout.
- Added game-database, HLE command, compressed-audio PCM, and scalar-reference renderer regression coverage.
- Added profiler lifecycle/concurrency tests and expanded scalar-reference compositor coverage across 320/352/640/704-pixel widths, masks, saturation, shadows, line-color selection, averages, and gradation.
- All 71 active tests pass with 647,107 assertions on Windows x64 (MSVC 2022), Linux x64 (GCC 14), and ARM64 (GCC 13, executed under QEMU), with LTO enabled and disabled. Libretro builds succeed on all three targets. Gradation and ARM64 ratio regressions were reproduced before their fixes.
- Synthetic Windows renderer measurements showed approximately 5-8% lower median render time with SSE2 and identical frame hashes; LTO had no clear additional benefit in those scenes. Disabled profiling performed no allocations in the scope microbenchmark. These are not game-FPS claims; native macOS ARM64 and real-game performance validation remain outstanding.

---

## [0.5.2] - 2026-08-22

### Fixed
- **VDP2 color gradation** — color gradation is now disabled when the color RAM mode is not 0, fixing the fog effect in *Astal*.
- **BIN/CUE loader validation** — malformed CUE sheets with no tracks, no indexes, or missing `INDEX 01` are now rejected early with a clear error message.
- **VDP renderer switch devlog crash** — the raw renderer pointer is now captured before ownership transfer, fixing a use-after-move when devlog is enabled.

### Technical
- 3 upstream Ymir hardware-layer commits backported since v0.5.1 (VDP2, media loader, VDP setup).
- Verified with the active Catch2 suite on Windows x64 (MSVC 2022) and Linux x64 (GCC 14): 218,237 assertions pass.

---

## [0.5.1] - 2026-08-10

### Added
- **Multi-file CUE / compressed audio support** — the BIN/CUE loader now builds a composite reader for any number of `FILE` entries and can decode `MP3` and `OGG` audio tracks to 44.1 kHz stereo PCM, including mono-to-stereo expansion and resampling.
- **New media-loader unit tests** — coverage for sparse WAVE track numbers, WAVE sector alignment, single and multi-file MP3/OGG loads, and invalid WAVE rejection.

### Changed
- **BIN/CUE loader hardening** — empty decoded audio and unsupported/invalid WAVE files are now rejected instead of being appended to the disc image; dead POSTGAP code removed; WAVE data alignment appended after the PCM chunk.

### Technical
- Added CMake interface targets for `dr_libs` and `stb` and linked them to `brimir-core`.
- Verified with the active Catch2 suite on Windows x64 (MSVC 2022): 218,237 assertions pass.

---

## [0.5.0] - 2026-08-01

### Fixed
- **VDP2 EXTEN save-state side effect** — `ReadEXTEN()` is now templated with a `peek` mode; save-state serialization latches the register value without advancing VCNT, preventing unintentional state mutation during saves.
- **SCU 8-bit DSP register writes** — byte writes to the DSP program and data ports (`0x80`–`0x8F`) are now handled correctly instead of being ignored.
- **VDP1 MSB rendering** — force-aligns pixel writes to 16-bit boundaries when MSB is enabled and corrects shadow offsets in 16-bit color mode.
- **VDP1 threading memory ordering** — atomic operations in the threaded software renderer use less strict memory ordering, reducing synchronization overhead while preserving correctness.
- **SMPC persist callback cleanup** — added `ClearPersistDataCallback()` to allow clean shutdown/reset of the SMPC persist callback.
- **CDBlock HLE unimplemented commands** — the HLE CD block now reports current CD status and raises `CMOK` when an unimplemented command is encountered, matching Saturn firmware expectations.

### Changed
- **Virtua Gun stable** — the Virtua Gun peripheral type is no longer gated behind `Ymir_FF_VIRTUA_GUN`; it is unconditionally available in `kTypes`.
- **MSVC build hints** — heavy SH-2 and M68K interpreter helpers now use `FORCE_INLINE_EX`, improving MSVC compile times for release builds.
- **VDP2 interlace performance** — small per-line optimizations in the software renderer: vectorized the final alpha opaquing pass and skip resetting the unused alt-field VRAM fetcher bank when deinterlacing is disabled.

### Technical
- 7 upstream Ymir hardware-layer commits backported since v0.4.9 (VDP2, SCU, VDP1, SMPC, CDBlock, SH2/M68K build).
- Verified with the active Catch2 suite on Windows x64 (MSVC 2022): 218,186 assertions pass.
- Linux x64 and aarch64 cross-compiles were not executed in this environment due to missing toolchains; the ARM NEON intrinsics in the VDP1 renderer were verified to remain intact after the merge.

---

## [0.4.9] - 2026-07-19

### Fixed
- **SRAM save persistence** — the `.srm` buffer is now copied into Ymir's backup RAM on the first emulation frame instead of during the first `GetSRAMData()` call. Previously the copy happened before the frontend had loaded the `.srm`, causing the game to see an empty/formatted backup RAM and eventually overwriting the real save file.
- **SRAM buffer discarded on unload** — `UnloadGame()` no longer clears the in-memory SRAM buffer so the frontend can read the final state for `.srm` serialization after closing content.
- **Save-state trailing bytes** — the `BRI2` save-state header now stores the compressed payload size. Frontends that allocate larger buffers than required can no longer cause `LoadState` to misdecode trailing bytes as LZ4 data.

### Added
- **Threaded VDP core options** — new `brimir_threaded_vdp1` and `brimir_threaded_vdp2` options (default ON) allow toggling threaded rendering for stability testing or debugging save-state race conditions.

### Changed
- **libretro API serialization** — all core API calls that inspect or mutate running state (`retro_run`, serialize/unserialize, reset, load/unload, and disk-control callbacks) now share a recursive mutex, making the core safe against frontends that dispatch these concurrently.
- **Save-state format** — `BRI2` header version bumped to 2 (16 bytes: magic, version, uncompressed size, compressed size). Version 1 states still load, but raw/unknown-magic buffers are now rejected to avoid layout mismatch heap corruption.

### Technical
- Correct core version (`0.4.9`) is now propagated from CMake to both `retro_get_system_info()` and `brimir_libretro.info` via a compile definition.

---

## [0.4.7] - 2026-07-17

### Fixed
- **RetroArch AMD Vulkan crash on NTSC content** — eliminated an unnecessary `SET_SYSTEM_AV_INFO` environment call that could reinitialize the video driver and trigger an AMD Vulkan driver access violation
- **SRAM persistence regression** — the frontend-supplied `.srm` buffer is no longer cleared at game load; it is reset only when a game is unloaded, restoring legacy SRAM behavior

### Added
- **Disc preloading core option** — new `brimir_cd_preload` option (default ON) loads the entire disc image into RAM at game start, removing the brief hitches that occur when streaming CD-DA audio or seeking from compressed CHD files. Disable it on low-memory systems if needed.

## [0.4.6] - 2026-07-17

### Added
- **SMPC per-region persistent storage** — RTC/backup data now persists per loaded Saturn region; filenames are region-qualified (`brimir_saturn_rtc_<jp|us_eu|asia|other>.smpc`) and the legacy `brimir_saturn_rtc.smpc` is migrated automatically
- **Region-free IPL database** — IPL ROM metadata is looked up by ROM content, enabling US, European, and Asian BIOS files without hard-coding the Japanese IPL
- **Europe PAL / Asia NTSC default regions** — system region defaults to PAL for European BIOS and NTSC for Asian BIOS variants
- **Libretro integration hardening** — SRAM managed as the canonical `.srm` buffer, core options apply live from the Quick Menu, real console region drives NTSC/PAL AV timing, and the save-state format is versioned with legacy compatibility

### Changed
- **SH2 interrupt flag register** — micro-optimized interrupt flag reads/writes backported from Ymir upstream
- **VDP2 sprite layer cache** — cached sprite layer attribute reference per command
- **Game DB** — refreshed compatibility and hack entries for 3D Baseball, Resident Evil, Dino Island, and other titles
- **Media** — backported non-ASCII CHD filename crash fix, ISO path-table size guard, CUE track-length and null-byte guards
- **Input** — Virtua Gun jitter support for Death Crimson
- Saturn-native maximum geometry reported to libretro (704×512)
- Performance profiling is now gated behind the `brimir_profiling` core option
- CD read speed option extended to 32x / Max (200x)

### Fixed
- Correct core version reported to libretro — now 0.4.6
- Cross-game SRAM contamination when a stale in-memory buffer was copied into a newly loaded title's backup RAM
- Non-portable `bool` serialization in per-region SMPC RTC save files; now written as `uint8_t`

### Technical
- 3 additional Ymir core commits backported since v0.4.5 (VDP2, SH2, SMPC), plus the bridge-side SMPC callback implementation
- New lock-free SPSC audio ring buffer replaces the raw fixed-size audio buffer
- Save state header is now `BRI2` (versioned, with optional LZ4) while still loading legacy `BRIM` states

## [0.4.5] - 2026-07-04

### Fixed
- **Ymir Hardware Layer Fixes (through 2026-06-26)** — Backported targeted upstream bug fixes on top of the 2026-06-23 sync
  - **SMPC** — Update peripheral PDR1/PDR2 registers when reading and when updating EXLE; fixes many cases of games not recognizing Virtua Gun inputs or missing shots
  - **Input** — 3D Control Pad digital-mode report now matches the Standard Pad (fixes Bug Too!, Black/Matrix); analog-mode report LSBs set to all ones (fixes double inputs in Deep Fear)
  - **VDP1** — Textured sprites with CMDSIZE.H=0 now fetch texels correctly (fixes glitched graphics in Policenauts' shooting range scorecard); FBRAM no longer synced on debug reads (fixes a deadlock when viewing the framebuffer in a memory viewer)
  - **VDP2** — Color calculations now correctly restricted in Hi-Res/exclusive-monitor modes with color RAM modes other than 0, preventing blending on top of palette layers (fixes Dark Savior Sound Test text); VCNT/external-latch coordinate handling overhauled — latches current VCNT on EXTEN reads, fixes the Hi-Res HCNTShift case, and corrects ExternalLatch offsets (fixes several Virtua Gun shot-offset and reload-detection errors, plus Digital Dance Mix Vol. 1 camera angles)
  - **CD Block (HLE)** — Squashed fix chain for Play/Pause/Seek/TOC/Init command handling: extended seek ticks to avoid a race between quick successive Play commands (Digital Dance Mix Vol. 1); reworked resume-from-pause and reset-position logic (fixes music looping/restart issues in Mass Destruction); Get TOC no longer clobbers playback status (fixes music stopping in Mass Destruction); read speed setting is now ignored in favor of the configured speed factor for data tracks (fixes slow FMVs); Mode 2 Form 2 sector buffers are extended when under-sized (fixes FMV/animation corruption); playback now properly resumes after a buffer-full pause (fixes freezes in Mahjong Yon Shimai, Shellshock, Sonic Jam, IRREEL); Seek Disc FAD/track/index edge cases corrected (disc-bounds/leadout clamping, track 0 = first track, out-of-range index handling)

### Technical
- 7 commits, cherry-picked from specific Ymir upstream fixes (not a full verbatim sync) rather than a wholesale hardware-layer sync
- Verified with matching test suites on MSVC (Windows), GCC 13 (Linux x64), and a real aarch64 cross-compile (confirmed NEON codegen unaffected) — all 218,082 test assertions pass on every toolchain
- **Save state compatibility note**: removes the now-unused `VCNTLatched` field from `ymir::savestate::SaveState`; existing save states will be rejected (size mismatch) after this update, same as prior hardware-layer syncs that touched save state layout

## [0.4.1] - 2026-06-04

### Changed
- **Ymir Hardware Layer Sync (2026-06-04)** — Synced hardware layer to latest Ymir upstream
  - **SH2 CPU** — Full rewrite with WB/EX stall emulation, 32-bit instruction fetch, corrected cycle counts for ~10 instructions, renamed `enableCache` → `emulateCache`, decoupled from `Scheduler`/`SystemFeatures`
  - **VDP1** — COPR register fix: separated `currCommandAddress` from `nextCommandAddress` for correct COPR reads mid-command
  - **Saturn system** — Updated SH2 construction to use `BindGlobalCycleCounter()`/`BindEmulateCacheOption()` callbacks; replaced `SystemFeatures` struct with direct bool members
  - **Save state** — Added `fetchedOpcodes`, `forceFetchOpcodes`, `wbReg`, `nextCommandAddress` fields (**not backward-compatible with old saves**)
  - **Infrastructure** — Synced `scheduler.hpp`, `configuration.hpp`, `bus.hpp`, `bit_ops.hpp`, `debug_break.hpp`, `watchpoint_defs.hpp`

### Added
- **Backup RAM utilities** — `backup_ram_utils.hpp/cpp` and `bup_char_table.inc` for Japanese character translation in backup memory
- **CMake options** — Added `Brimir_AVX2`, `Brimir_EXTRA_INLINING`, `Brimir_DISABLE_FORCE_INLINE`, `Brimir_ENABLE_IPO` options
- **Extended AVX2 flags** — Added `-mpopcnt`, `-mlzcnt`, `-mbmi2` for GCC/Clang builds

### Fixed
- **JIT wrapper** — Updated to new SH2 constructor signature (2-param) and `ymir::` namespace
- **`vdp.hpp`** — Synced to provide `GetVerticalPhase()`/`GetHorizontalPhase()` used by updated Saturn frame loop

### Technical
- 29 hardware-layer files synced verbatim from Ymir upstream
- ARM NEON intrinsics in `vdp_renderer_sw.cpp` preserved with `vreinterpretq` casts
- `system_features.hpp` is now an orphan file (no remaining consumers)

## [0.4.4] - 2026-06-23

### Changed
- **Ymir Hardware Layer Sync (2026-06-23)** — Synced hardware layer to latest Ymir upstream
  - **VDP2** — Color gradation effect implemented (fixes Saturn Bomberman Stage 4-4 background); horizontal scroll increment now updated every scanline (fixes Shellshock terrain)
  - **VDP1** — Infinite loop detection optimized with `inInfiniteLoop` flag; jumps to address 0 no longer treated as infinite loops (fixes Akumajou Dracula X); save state FBRAM synchronization fix (fixes rewind flicker / blank sprites); color bank masking moved from per-pixel to per-quad; VDP1Regs reference and double density flag cached per command instead of per pixel
  - **SCSP/M68K** — Threading synchronization redesigned: sample-counter-based sync replaced with unified event queue (Write/Sample/Quit) using `wait_dequeue_bulk` batch processing; fixes rare deadlock, ~10-15% performance improvement
  - **SH2** — Decode macros cleaned up with `#undef` after use (unity build safety)

### Technical
- 9 hardware-layer commits synced from Ymir upstream
- All targets compile cleanly

## [0.4.3] - 2026-06-17

### Changed
- **Ymir Hardware Layer Sync (2026-06-17)** — Synced hardware layer to latest Ymir upstream
  - **VDP1** — 7 accuracy fixes: full 16-bit clipping coordinates (fixes Revolution X), FBRAM read/write synchronization with event-based flush (fixes BlackFire, Burning Rangers, Scorcher), infinite loop detection no longer halts frame drawing (fixes Stellar Assault), Gouraud shading incremented in transparent pixels (fixes Cotton 2), line drawing optimization corrections
  - **CD Block HLE** — Fix "Play Disc" resume-from-pause parameters (fixes Panzer Dragoon II Zwei softlocks)
  - **Backup RAM** — Fix invalid block index infinite loop (`continue` → `break`)
  - **System** — SH-2 overclocking support with GCD clock ratio correction; configurable via `sh2OverclockFactor`
  - **SCSP/M68K** — Threaded SCSP fully implemented (was a TODO stub); SCSP and M68K now run on dedicated thread; write queue with fencing for register/RAM synchronization; thread-safe CDDA and MIDI input

### Technical
- 13 hardware-layer files synced from Ymir upstream
- ARM NEON intrinsics in `vdp_renderer_sw.cpp` preserved
- Build verified: all targets compile cleanly

## [0.4.2] - 2026-06-10

### Changed
- **SH2 decode optimization** — Removed `DecodedArgs` pre-decode table (~256KB saved); instruction handlers now decode opcode arguments directly via `DECODE_NM`/`DECODE_D_S` macros, matching Ymir upstream
- **DIV1 microoptimization** — Applied upstream performance tweaks to DIV1 instruction

### Added
- **Cartridge RAM persistence** — Save/load `.cart` files for all DRAM cartridge types (8 Mbit, 32 Mbit, 48 Mbit) using Ymir's `DumpRAM`/`LoadRAM` API

### Fixed
- **Incomplete sync** — `sh2_decode.{hpp,cpp}` now match Ymir upstream; previous 0.4.1 sync retained stale `DecodedArgs` pre-decoding that was never consumed by the updated handlers
- **Cartridge RAM load order** — Load saved cartridge RAM after hard reset to prevent immediate zeroing

### Technical
- 4 hardware-layer files synced: `sh2.{hpp,cpp}`, `sh2_decode.{hpp,cpp}`
- ARM NEON intrinsics preserved; SH1 decode unchanged
- CI: Windows build switched from VS generator to Ninja
- CI: Node.js 24 opt-in for deprecated GitHub Actions

## [0.3.0] - 2026-02-20

### Changed
- **Ymir Hardware Layer Integration** - Complete adoption of Ymir's hardware emulation layer
  - Replaced custom hardware implementation with Ymir's proven, cycle-accurate emulation
  - Software renderer now uses Ymir's optimized VDP implementation
  - Simplified codebase by removing custom VDP1/VDP2 split architecture
  - Easier upstream synchronization with Ymir project
  
- **API Compatibility Fixes**
  - Fixed `LoadInternalBackupMemoryImage` to include `copyOnWrite` parameter
  - Updated threading configuration to use separate `threadedVDP1` and `threadedVDP2`
  - Changed cartridge access from `GetCartridgeSlot()` to `SCU.GetCartridge()`
  - Removed `SetSH2SyncStep()` (Ymir uses fixed synchronization)

### Removed
- **GPU Rendering** - Removed experimental Vulkan renderer (will be re-architected in future)
  - Removed internal resolution scaling options
  - Removed upscale filter options (Nearest, Bilinear, Sharp Bilinear, FSR)
  - Removed post-processing options (FXAA, RCAS sharpening)
  - Removed color adjustment options (debanding, brightness, gamma)
  - All GPU code preserved in `backup_brimir_hw/` for future re-integration

- **Core Options** - Removed obsolete options
  - Renderer selection (software is now the only mode)
  - All GPU-only video enhancement options
  - SH-2 sync step option (not applicable with Ymir)

### Technical
- Software rendering provides pixel-perfect output matching Ymir
- Full VDP1 and VDP2 support with threaded rendering
- Deinterlacing modes preserved (Bob, Weave, Blend, Current)
- SIMD optimizations maintained for pixel format conversion
- Save states and backup RAM fully compatible

---

## [0.1.3] - 2025-11-29

### Added
- **Mednafen-Style Tile-Row Caching** - Major VDP2 rendering performance optimization
  - Implements tile-row caching to reduce redundant VRAM reads
  - Renders each 8-pixel tile row once and reuses cached data for consecutive pixels
  - Up to 7 out of 8 pixels rendered with zero VRAM access
  - **+90% FPS improvement** in high-resolution modes (31.6 → 60+ FPS @ 704x448i)
  
- **SIMD Window Masking Optimization** - Cross-platform vectorized transparency processing
  - AVX2/SSE2/NEON implementations for window mask application
  - Processes entire scanlines at once instead of per-pixel
  - **+11% FPS improvement** (28.6 → 31.6 FPS)

### Performance
- **High-Resolution Mode Performance** - Now runs at full 60 FPS @ 704x448i
  - **2.4× overall speedup** from v0.1.2 (25 FPS → 60+ FPS)
  - Matches Mednafen Saturn core performance
  - Zero rendering artifacts or accuracy loss
  - Pixel-perfect output verified via regression testing

### Fixed
- **Tile Rendering Byte-Order Issues** - Corrected Palette16/256 pixel extraction
  - Fixed distorted text/graphics in tile-batch renderer
  - Proper individual byte reads instead of bulk reads with bit manipulation
  - Maintains tile-row caching performance while ensuring accuracy

---

## [0.1.2] - 2025-11-27

### Added
- **Input Descriptors** - Full RetroArch controller remapping support
  - Added `RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS` implementation
  - Proper button labels for Saturn controller (A, B, C, X, Y, Z, L, R, Start)
  - Descriptors for both Player 1 and Player 2
  - Fixes `input_descriptors = "true"` claim in `.info` file
  - Enables proper button remapping in RetroArch's controller configuration UI

- **Deinterlacing Support** - New core option for interlaced video modes
  - Added "Deinterlacing" option in Video Settings (enabled by default)
  - Fixes high-resolution interlaced menu rendering (e.g., Panzer Dragoon Zwei)
  - Users can disable for minor performance gain in progressive-only games
  - Added `SetDeinterlacing()` method to CoreWrapper

### Changed
- **Deinterlacing Default** - Now enabled by default (was disabled for performance)
  - Necessary for games with hi-res interlaced menus (704x480 interlaced)
  - Panzer Dragoon Zwei menus now render correctly

### Fixed
- **Interlaced Menu Rendering** - Games using hi-res interlaced modes for menus now display correctly
  - Panzer Dragoon Zwei: 640x224 progressive gameplay + 704x480 interlaced menus both work
  - Other games with similar resolution switching patterns benefit

### Tested Games
- ✅ **Panzer Dragoon Zwei** - Gameplay excellent, hi-res interlaced menus now supported
- ✅ **King of Fighters '96** - Confirmed fully playable with 1MB DRAM expansion
- ✅ **Street Fighter Zero 3** - Confirmed fully playable with 4MB DRAM expansion

### Documentation
- **BIOS Compatibility** - Clarified that Japanese BIOS v1.003 (`sega1003.bin`) is NOT supported
  - Removed from supported BIOS table
  - Added prominent warning in BIOS Requirements section
  - Updated all documentation to recommend JP v1.01 or v1.00 instead
  - Removed from deployment scripts
- **Core Options** - Updated to document deinterlacing setting
- **Game Compatibility** - Updated tested games list with latest test results

---

## [0.1.0] - 2025-11-25

### Added
- **Core Emulation**
  - Full Ymir Sega Saturn emulator integration
  - Support for multiple disc formats: CHD, BIN/CUE, ISO, CCD, MDS, BIN
  - 7 BIOS versions supported with auto-detection (US, EU, JP variants)
  - Backup RAM (SRAM) with persistent storage (`.bup` files)
  - Real-Time Clock (RTC) persistence (`.smpc` files)

- **libretro API**
  - Complete libretro v1 API implementation
  - Video output: RGB565 format with dynamic resolution handling
  - Audio output: 44.1 kHz stereo with ring buffer
  - Controller support: Digital pad for Player 1 & 2
  - Save state support with serialization/deserialization
  - SRAM interface for backup RAM

- **Core Options**
  - BIOS selection (auto-detected from system directory)
  - Console region (Japan, North America, Europe, etc.)
  - Video standard (NTSC, PAL)
  - Threaded VDP rendering (Recommended/Experimental)
  - Audio interpolation (Linear, Nearest)
  - CD read speed multiplier (2x-200x)
  - Autodetect region from disc
  - SH-2 cache emulation
  - VDP2 deinterlacing modes
  - Transparent mesh rendering

- **Performance Optimizations**
  - Threaded VDP rendering for consistent 60 FPS
  - Optimized XBGR8888 → RGB565 pixel conversion
  - SRAM caching (refresh every 300 frames)
  - Audio ring buffer for low-latency streaming
  - Performance profiling support

- **Infrastructure**
  - CMake build system with vcpkg integration
  - Automated build scripts (Windows: PowerShell, Linux: Bash)
  - Automated environment setup (Windows)
  - Unit tests with Catch2
  - Integration tests with optional BIOS support
  - Deployment script for RetroArch (Windows)
  - Comprehensive documentation

- **Documentation**
  - Quick start guide
  - BIOS support guide
  - Architecture documentation
  - Performance optimization details
  - Testing guides and strategy
  - Contribution guidelines
  - Roadmap

### Performance
- Achieved consistent **60 FPS** at all resolutions on modern hardware
- Optimized for both low-resolution (320×224) and high-resolution (704×480) modes
- Zero frame drops during resolution changes

### Tested Games
- **Sega Rally Championship (USA)** - Full compatibility
  - Gameplay: 60 FPS
  - Menus: 60 FPS (704×480 interlaced)
  - Saves: Working
  - Clock: Persists

### Known Limitations
- Only digital pad controllers supported (no analog, mouse, wheel, etc.)
- Multi-disc games not tested
- Backup RAM cartridge not implemented
- CD Block LLE requires external ROM (not included)
- Primary testing on Windows x86-64 (Linux builds successfully but needs testing)

### Upstream
- **Ymir version:** Commit `[insert hash]` from November 2025
- Using Ymir's threaded VDP and deinterlacer
- Memory-mapped backup RAM implementation
- SMPC persistent data support

---

## [Unreleased]

### Added
- **SH-2 JIT on ARM64** (core option "SH-2 JIT (Experimental)", off by default; Android and Linux) - runs the Saturn's
  two main CPUs as native ARM code, with exactly the same results as the interpreter. On a Retroid Pocket 6 those CPUs
  took 34% less time on its slow cores and 41% less on its fast ones (median of eight games). It can be switched while
  playing. Games that need SH-2 cache emulation, such as Astal, keep using the interpreter. The x86-64 JIT is unchanged.

The roadmap has been revised based on a gap analysis against mature RetroArch cores. The guiding constraint is that Ymir's hardware layer stays verbatim upstream — all features are implemented in Brimir's bridge/libretro layers or proposed to Ymir upstream. See [ROADMAP.md](ROADMAP.md) for the full plan.

### Completed (v0.5.0-dev)

#### Audio Volume
- New core option `brimir_audio_volume` (0%–200%, default 100%)
- Fixed-point 16.16 scaling applied per-sample in `OnAudioSample()` with zero overhead at 100%
- Validated: no overflow at 200% volume with full-scale samples

#### Screen Rotation (TATE)
- New core option `brimir_rotation` (None, 90°, 180°, 270°)
- Post-process rotation applied after pixel conversion in `OnFrameComplete()`
- Supports chaining with overscan crop (crop first, then rotate)
- Buffer swap between `m_framebuffer` and `m_displayFramebuffer` avoids third allocation

#### Overscan Crop
- New core option `brimir_overscan` (None, Small ~16px, Medium ~32px, Large ~48px)
- Crops from all four edges before rotation in `OnFrameComplete()`
- Guard prevents crop when remaining area would be < 32px

### Completed — v0.4.1 (2026-06-04)
- System RAM exposure via `RETRO_MEMORY_SYSTEM_RAM` (unblocks RetroAchievements)
- Memory descriptors (SRAM, WRAM Low, WRAM High visible in RetroArch)
- Save state compression (LZ4, enabling rewind + runahead viability)
- Contentless / BIOS menu mode (`supports_no_game = "true"`)
- M3U-less disc swapping (full disk control ext interface, 10 callbacks)
- CD read speed options expanded to 24x, 32x, Max (200x)

### Upcoming — v0.5.0
- Full cheat system (Action Replay / GameShark / RAM search)
- All controller types (3D Control Pad, Arcade Racer, Mission Stick, Virtua Gun, Shuttle Mouse)
- RetroAchievements integration
- VDP layer toggling and debug overlay exposure
- Cartridge RAM persistence
- Frameskip support (Hybrid — needs Ymir config)
- Region patching (PAL→NTSC force)

### Upcoming — v0.5.1
- Internal cheat database (shipped with core)

### Upcoming — v0.6.0 (Hybrid)
- CPU overclocking (SH-2 clock multiplier)

### Upcoming — v0.7.0+ (Upstream / Major Engineering)
- SH-2 JIT compiler (see `src/jit/STATUS.md`)
- Hardware renderer with internal resolution scaling (Vulkan/OGL/D3D)
- Widescreen hacks
- HD texture replacement
- ST-V arcade support

---

## [0.1.1] - 2025-11-25

### Added
- **RAM Expansion Cartridge Support**
  - Automatic detection and insertion of expansion cartridges based on game database
  - 1MB (8 Mbit) DRAM cartridge for SNK fighters (King of Fighters, Real Bout, Metal Slug, etc.)
  - 4MB (32 Mbit) DRAM cartridge for Capcom fighters (X-Men vs. SF, Marvel Super Heroes vs. SF, Street Fighter Zero 3, etc.)
  - 6MB (48 Mbit) DRAM dev cartridge for rare prototypes (Heart of Darkness)
  - Cartridge RAM persistence in `.cart` files (per-game)
  - Cartridge state included in save states
  - Covers 24+ games from the official game database

- **ROM Cartridge Support**
  - Support for King of Fighters '95 and Ultraman ROM cartridges
  - ROM files placed alongside disc images for user convenience
  - Automatic hash validation against known ROM dumps
  - Flexible naming patterns: `{disc}.rom`, `{product_code}.rom`, `rom.rom`, `cartridge.rom`
  - Clear error messages when ROM is missing or invalid

- **Game Database Integration**
  - Automatic application of SH-2 cache emulation for games that require it (Astal, Dark Savior, Soviet Strike)
  - Automatic application of fast bus timings for stability (Marvel Super Heroes vs. SF, X-Men vs. SF)
  - Product code and disc hash matching for game-specific settings

### Changed
- **RTC (Real-Time Clock) storage is now system-wide instead of per-game**
  - The `.smpc` file is now stored as `system/brimir_saturn_rtc.smpc` (shared across all games)
  - Previously stored as `saves/Brimir/{Game Name}.smpc` (per-game)
  - This matches the behavior of the actual Sega Saturn console where the clock is a system setting
  - **Breaking change:** Users will need to reconfigure the clock once after updating

---

## [0.1.0] - 2025-11-25

### Initial Release

**Core Emulation**
- Full Ymir Sega Saturn emulator integration
- Support for multiple disc formats: CHD, BIN/CUE, ISO, CCD, MDS, BIN
- 7 BIOS versions supported with auto-detection (US, EU, JP variants)
- Backup RAM (SRAM) with persistent storage (`.bup` files)

**libretro API**
- Complete libretro v1 API implementation
- Video output: RGB565 format with dynamic resolution handling
- Audio output: 44.1 kHz stereo with ring buffer
- Controller support: Digital pad for Player 1 & 2
- Save state support with serialization/deserialization

**Performance Optimizations**
- Threaded VDP rendering for consistent 60 FPS
- Optimized XBGR8888 → RGB565 pixel conversion
- SRAM caching (refresh every 300 frames)
- Audio ring buffer for low-latency streaming

---

## Version History

### Version Numbering
- **Major**: Breaking changes, major feature additions
- **Minor**: New features, non-breaking changes
- **Patch**: Bug fixes, minor improvements

### Milestones

#### [0.3.0] - 2026-02-20 (Current)
- Ymir hardware layer synced verbatim upstream (v0.3.2-dev)
- Software renderer with SIMD-optimized pixel conversion
- Full VDP1/VDP2 with threaded rendering
- 6 BIOS variants + auto-detection

#### [0.1.1] - 2025-11-25
- Expansion cartridge support (RAM + ROM)
- Game database integration
- System-wide RTC configuration

#### [0.1.0] - 2025-11-25 (Initial Release)
- First feature-complete release
- Full libretro API implementation
- Production-ready core

---

## Development Notes

### Sync with Upstream Ymir
Brimir tracks the Ymir emulator project:
- Check for Ymir updates monthly
- Evaluate impact on integration
- Update submodule and adapt as needed
- Document Ymir version in releases

### Breaking Changes Policy
- Breaking changes increment major version
- Deprecation warnings one version in advance
- Save state migrations provided
- Core option changes documented

### Performance Philosophy
- Target: Maintain 60 FPS on mid-range hardware
- Optimize hot paths (pixel conversion, audio, SRAM)
- Match or exceed standalone Ymir performance
- Profile before optimizing

---

## Template for Future Releases

```markdown
## [X.Y.Z] - YYYY-MM-DD

### Added
- New features

### Changed
- Changes to existing functionality

### Deprecated
- Features to be removed

### Removed
- Removed features

### Fixed
- Bug fixes

### Performance
- Performance improvements

### Security
- Security fixes

### Upstream
- Ymir version: commit hash or tag
- Notable upstream changes
```

---

[0.4.1]: https://github.com/coredds/brimir/compare/v0.3.0...v0.4.1
[0.3.0]: https://github.com/coredds/brimir/compare/v0.1.3...v0.3.0
[0.1.3]: https://github.com/coredds/brimir/compare/v0.1.2...v0.1.3
[0.1.2]: https://github.com/coredds/brimir/compare/v0.1.1...v0.1.2
[0.1.1]: https://github.com/coredds/brimir/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/coredds/brimir/releases/tag/v0.1.0
