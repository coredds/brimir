# Brimir

A Sega Saturn and Sega ST-V emulation core for libretro, built on the [Ymir](https://github.com/StrikerX3/ymir) emulator by StrikerX3. It builds for Windows, Linux, macOS (Apple Silicon) and Android.

## Overview

Brimir is a libretro core that wraps Ymir's cycle-accurate hardware layer. It provides accurate Saturn emulation with optimized software rendering, optional Vulkan and OpenGL renderers and full VDP1/VDP2 support, and it also runs ST-V arcade games (23 tested, the rest of MAME's ST-V sets untested).

Compatibility: all 46 Saturn titles in the developer's collection (48 discs) work at the level the list states (2026-11-27 sweep; a small collection, not a percentage of the library). See [COMPATIBILITY.md](COMPATIBILITY.md).

## Why Brimir?

The goal is accuracy close to Beetle Saturn at the speed of Yaba Sanshiro, by letting the GPU do the video work. It is
not there yet on speed, but that is where it is heading.

- **Choose Brimir** if you want Ymir's emulation in RetroArch with GPU rendering and sharper 3D (up to 4x, or 2x on
  Android). At 1x, the picture is identical to the software renderer's.
- **Choose Beetle Saturn** if you want the most proven core and don't need upscaling.
- **Choose Yaba Sanshiro** if your device is too slow for the others.
- **Choose Kronos** if you want upscaling from a long-established core and have a desktop GPU with OpenGL 4.3.
- **Choose Emir** if you want Ymir with software rendering, straight from RetroArch's Core Downloader.

Brimir is young: it has been tested with 46 Saturn games and 23 ST-V games, and on only a few devices.

## What's New in 0.19.0

- **2x resolution on Android** (Vulkan renderer): Core Options > Video > Internal Resolution now offers 2x for sharper 3D; 1x stays the default. It was tested on one device, a Retroid Pocket 6, where all eight games tried need less than the 16.7 ms of a 60 fps frame at 2x. It may not work on every GPU (an older version froze a Galaxy A56), so save first and see [Android (Vulkan)](#android-vulkan). Reports are very welcome.
- **Much less work for the GPU** (Vulkan and OpenGL renderers), with the same picture. On the Retroid Pocket 6 at 1x, Virtua Fighter 2 went from 7.2 to 3.0 ms of GPU time per frame and Sega Rally from 3.5 to 1.4 ms. On a desktop Radeon at 4x, the five games measured take about 40 to 60 % less.
- **The macOS core is back** (Apple Silicon, macOS 14 or later).
- Save states and saves are unchanged from 0.18.0 (format 14). Netplay peers should use the same Brimir version.

New in 0.18.0: games start much faster because the disc is copied into memory in the background, and there is an experimental SH-2 JIT for ARM64 (off by default). If you update by hand from 0.16.0 or older, copy the new `brimir_libretro.info` too (see [Manual Install](#manual-install)).
The history of every release is in [CHANGELOG.md](CHANGELOG.md).

## Features

### Emulation
- **Ymir Hardware Layer**: Cycle-accurate Saturn emulation
- Accurate SH-2 dual-CPU emulation with WB/EX stall timing
- Full VDP1 sprite engine and VDP2 scroll plane graphics
- SCSP (Saturn Custom Sound Processor) audio with configurable interpolation and volume control
- M68000 sound CPU emulation
- SCU DSP and DMA emulation
- CHD and ISO disc format support via libchdr
- Sega ST-V arcade games from MAME ROM sets: 23 tested games, and every other set of MAME's ST-V driver
  loads untested, with a notice (see [ST-V arcade games](#st-v-arcade-games))
- Save states (LZ4-compressed) and backup RAM persistence
- SRAM managed as a single source of truth for libretro `.srm` files
- Per-region persistent SMPC/RTC data
- Auto-detection of console region from disc; real NTSC/PAL timing reported to the frontend
- Configurable CD read speed (2x-32x/Max)
- SH-2 CPU clock control (50%-300%, under- and overclocking)
- Cartridges inserted automatically from the game database, or chosen with the "Cartridge" core option: RAM
  expansion (1MB, 4MB, 6MB), the ROM cartridges of The King of Fighters '95 and Ultraman (dumps `mpr-18811-mx.ic1`
  and `mpr-19367-mx.ic1` in the system folder), and a 4 Mbit backup memory cartridge saved to `<game>.bcr` (Beetle
  Saturn's file layout)
- Ymir's accuracy options as core options: SH-2 cache emulation (always on for the games Ymir's database marks),
  low-level CD Block emulation (needs the CD Block ROM, `cdb106.bin`, `cdb105.bin` or `cdb104.bin`, in the system
  folder; without it the CD Block stays high-level) and SCSP step granularity

### Rendering
- **Software Renderer**: Ymir's software renderer with pixel-perfect accuracy
  - SIMD software rendering: baseline SSE2 on x64, NEON on ARM64, optional AVX2 on compatible x64 CPUs
  - Threaded VDP1 and VDP2 rendering for optimal performance
  - Full resolution output (no overscan cropping by VDP)
- **Vulkan Renderer** (optional, 64-bit desktop and Android builds): VDP1 and VDP2 on the GPU, identical to the
  software renderer at native resolution, with an internal resolution of 2x-4x for sharper 3D (up to 2x on
  Android) (see [Vulkan renderer](#vulkan-renderer))
- **OpenGL Renderer** (optional, Windows x64 and Linux builds): VDP1 and VDP2 on the GPU, identical to the software
  renderer at native resolution, with an internal resolution of 2x-4x (VDP1 too, with VDP1 Upscaling), for
  RetroArch's `glcore` video driver (see [OpenGL renderer](#opengl-renderer))
- **Deinterlacing**: Multiple modes for interlaced video
  - Bob (smooth 60 FPS, no scanlines)
  - Weave (CRT-style scanlines)
  - Blend (field blending)
  - Current (legacy dual-field)
- **Post-Processing**:
  - Configurable overscan cropping (horizontal and vertical)
  - Screen rotation (TATE) for vertical games: Auto follows the game (vertical ST-V games are turned upright, Saturn games are not rotated), or a fixed 90°, 180° or 270°
  - Widescreen Hack: anamorphic 16:9 for the games that have a widescreen code (see [Widescreen](#widescreen)), and an
    Aspect Ratio option for disc images patched for widescreen

### Integration
- Libretro API v2 with live-updatable core options
- Compatible with RetroArch and other libretro frontends; also on Android (arm64), see [Android](#android)
- XRGB8888 pixel format output
- Work RAM exposed in Beetle Saturn's layout (`RETRO_MEMORY_SYSTEM_RAM` and memory map) for RetroAchievements, RetroArch cheat search and memory viewer
- Action Replay cheats (`retro_cheat_set`) for the Saturn cheat files in RetroArch's database
- Deterministic save states (`savestate_features = "deterministic"`): run-ahead, rewind and netplay
- Control Pad, 3D Control Pad, Arcade Racer, Mission Stick, Shuttle Mouse and Virtua Gun on ports 1 and 2
- Real NTSC/PAL region reporting; the region's frame rate (59.94 or 50 fps) reported at load
- Performance profiling option (gated via core option)
- Full controller remapping support

## Performance

The software renderer with threaded VDP (the default) runs the tested Saturn games well inside the 16.7 ms NTSC frame budget on a desktop CPU: on a Ryzen 7 5700G (Release + LTO, MSVC) Virtua Fighter 2 and Fighters Megamix take about 7 ms per frame. Single-instance run-ahead costs one extra emulated frame plus a state save and load per run-ahead frame, so one frame is the practical setting in demanding games. The harness used to measure performance is in `tools/perf/`.

On Android the Vulkan renderer ran at full speed at 1x on a Samsung Galaxy A56 (Exynos 1580), while the software renderer had poor performance there (the developer's observation; no frame times were taken; see [Android](#android)). On a Retroid Pocket 6 (Snapdragon 8 Gen 2), the eight games measured with Vulkan at 1x need less than the 16.7 ms of a 60 fps frame on its fast cores. Use the Vulkan renderer on phones with a Vulkan 1.2 GPU. The SH-2 interpreter (the ARM64 JIT is experimental and off by default) and the deinterlacer in interlaced games are the limits for the software renderer on ARM.

## Known Limitations

- **Interlaced / high-resolution performance** — The software VDP2 renderer can be CPU-bound in interlaced titles such as *Virtua Fighter 2* on slower CPUs. When the core cannot complete a frame within the NTSC/PAL frame budget, RetroArch compensates by stretching or dropping audio, causing music to cut out or slow down while video remains smooth. Deinterlacing Mode = `None` provides the best performance in these titles.
- **ST-V** - Only the 23 games listed under [ST-V arcade games](#st-v-arcade-games) are tested; the other sets
  of MAME's ST-V driver load untested and may stop at a black screen or misbehave, and Sport Fishing 2 is refused.
  For the thirteen checked against MAME: attract-mode timing differs from MAME by some frames: Die Hard Arcade boots 23 frames ahead of MAME (measured; Steep Slope Sliders 28 at its chip's first access, the other games not measured one by one), because Brimir keeps the Saturn's CD block mapped (a decision, kept as a known difference) and the BIOS's check for it passes at once, while MAME's times out; some scene changes drift by a few dozen frames, DaeJeon! SanJeon SuJeon's by up to about 100. Two pictures differ from MAME's because MAME draws them wrong: Steep Slope Sliders' hazy distant scenery and Final Fight Revenge's solid health bars on one stage are correct in Brimir. Decathlete (which MAME does not run) was checked against libretro-stv only. `src/bridge/stv/STATUS.md` has the list.
- **Archived Saturn discs** - Not supported: a `.zip` or `.7z` is read as an ST-V ROM set only, and RetroArch does not unpack archives for the core. Extract the disc image or convert it to CHD.
- **Controllers** - Ports 1 and 2 only (Ymir emulates no multitap). The six-axis Mission Stick, dual Mission Sticks, Twin-Stick and Stunner are not offered.
- **CD Block LLE** — Low-level CD Block emulation is a work in progress in Ymir. With the real ROMs (`cdb106.bin` v1.06, `cdb105.bin` v1.05) the BIOS menu, Sega Rally Championship, Virtua Fighter 2, Burning Rangers, Guardian Heroes and Panzer Dragoon II Zwei boot to their intros and attract modes and run exactly with run-ahead and from a state on another instance; boots take about 0.2-2.5 s longer (11-152 frames) than with the high-level CD Block. Other games are untested.
- **SH-2 JIT** — Experimental and off by default (core option "SH-2 JIT (Experimental)", key `brimir_sh2_jit`). It is validated against the interpreter in lockstep and is not used while SH-2 cache emulation is active. On ARM64 Android and Linux it is a small JIT of its own that makes the SH-2 stage faster: a third less time on the slow cores of a Retroid Pocket 6 and two fifths less on its fast ones (median of eight games). On x86-64 it is another JIT, currently slower than the interpreter in most games (the interpreter got about 25% faster in 0.8.0), and it can stutter while a game loads a lot of new code, so leave it off there; see [design/sh2-jit.md](design/sh2-jit.md) for the details and the next steps.

## Save states, run-ahead, rewind and netplay

A save state followed by a load continues exactly like the run that never stopped, so the core declares
deterministic save states and RetroArch allows run-ahead (one instance or "Use Second Instance") and netplay; rewind is
exact too. This was checked frame by frame on nine games (one-frame run-ahead against a normal run, 900 frames each,
from boot and from a gameplay state, software and Vulkan renderers: every frame and every state identical), and with
run-ahead against a normal run on the BIOS menu with each controller type and each accuracy option (and on four games
with the controllers).

- **Run-ahead "Use Second Instance" works with the software renderer only.** When a GPU renderer is in use
  (`brimir_renderer` = `vulkan` on RetroArch's `vulkan` video driver, or `opengl` on `glcore` or `gl`), RetroArch shows
  "Failed to create second instance. Run-Ahead will now use only one instance." (once per content load) and runs
  run-ahead on one instance, which is exact too. Otherwise the core runs the software renderer and the second instance
  works. Single-instance run-ahead works with every renderer.
- **RTC Mode** (System, applies when content is loaded): `Virtual` (default) runs the Saturn's clock on emulated time,
  so states replay the same date. It starts at your computer's local time and continues from the clock saved in the
  per-region RTC file in the system folder. A first boot with no RTC file skips the BIOS language and clock setup
  screen (English, default settings). `Host` makes the clock follow the computer's. In Virtual mode the clock is part of
  the state: loading a state or rewinding moves it back to the state's time, and the clock continues (and is saved to
  the RTC file) from there.
- **Backup RAM is in save states** (the internal one and a backup memory cartridge), as in Beetle Saturn: loading a
  state also rolls back in-game saves made after it was saved.
- **BIOS settings are in save states** (the language and the other settings the BIOS keeps): loading a state applies
  the state's settings for the session only. The settings saved in the RTC file change only when the BIOS or a game
  writes them (the BIOS settings screen), never from a loaded state. A hard reset keeps a loaded state's settings for
  the rest of the session (reload the content to get your own back). A settings change made in a frame that run-ahead
  or netplay later rolls back, or that rewind goes back past, still reaches the RTC file (it takes the BIOS settings
  screen during netplay or rewind).
- **Compatibility**: states from earlier Brimir releases load (states from very old development builds do not), except the v0.6.x states of Dezaemon 2 and Sega Ages: Galaxy
  Force II (they now get a backup memory cartridge under Cartridge = Auto; set Cartridge to None and reload the content
  to load them).
- **Netplay**: both machines need the same BIOS and content and the same Brimir version (emulation timing changes between versions even when the state format does not, as from 0.11.0 to 0.11.1), and should also use:
  - the same core options, in particular SH-2 Cache Emulation and SCSP Step Granularity, which are not emulation state:
    a state saved with other values loads, keeps the local settings and logs a warning (once per content);
  - the same cheats, enabled alike: cheats are not in save states and write memory every frame;
  - the same time zone (the state holds the clock; the date shown goes through each computer's local time);
  - the same kind of computer: states hold host-order data, so netplay between different CPU architectures is not
    supported;
  - the same build: builds made with different compilers can drift apart. Brimir's own Windows (MSVC) and Linux
    (GCC) cores agree frame for frame, but the Windows core libretro's buildbot builds (MinGW GCC 16 with link-time
    optimization) runs Sonic R differently from frame 1318 of a boot (2026-12-09, 0.14.0), and with Threaded VDP1 or
    VDP2 rendering on it is not always repeatable from boot (4 of 5 runs went one way). With both Threaded VDP options
    off it matches the other builds exactly. The cause is not found yet (ThreadSanitizer, Valgrind and bounds-checked
    arrays on the Linux build show nothing); RetroArch's netplay resynchronizes peers that drift apart.
- **Vulkan and OpenGL at 2x-4x**: with VDP1 upscaling, the upscaled sprite detail of the first few frames after a
  load (1-5 in the tests) can differ from the run that never stopped (GPU output only; the states are identical).

## Cheats

Quick Menu > Cheats > Load Cheat File > `Sega - Saturn`: the Saturn cheat files of RetroArch's database work. Every
code of the 192 files parses.

- Pro Action Replay codes: 16-bit writes `1AAAAAAA VVVV`, 8-bit writes `3AAAAAAA 00VV`, and "if equal" conditionals
  `DAAAAAAA VVVV` (the next code of the same cheat applies only when the 16-bit word equals the value). Codes can be
  written as `16033c7400c0`, `1601dba4 0900`, `D6033C60+270F`, joined with `+`, or typed with spaces only
  (`1601dba4 0900 16033c5e 270f`). Master codes (`F...`, `B...`) are accepted and need nothing here. A plain address
  without a type digit (`06048072 0005`, in a few database files) is a 16-bit write.
- A cheat with a placeholder value (`00??`, to be edited first) or a typo is ignored as a whole, with a warning in the
  log.
- The cheats write work RAM once per frame, before the frame runs, including run-ahead's hidden frames, so they stay
  exact with save states, rewind, run-ahead and netplay. Disabling a cheat stops its writes; cheats are not part of
  save states.
- With a game disc, Action Replay codes start once the BIOS has started the game (at the license screen), as with a
  real Action Replay, which skips the BIOS boot animation: codes written during the animation land in the memory it
  uses and can stop the boot (Sega Rally Championship's widescreen code does). A reset waits again. Without a disc (the
  BIOS menu) and for ST-V games they apply from the first frame. Cheats RetroArch applies itself (below) are not
  delayed.
- Cheats RetroArch applies itself (entries with an address and a value instead of a code, and cheat search results)
  are written by RetroArch between frames, so run-ahead's replayed frames do not see them; Beetle Saturn behaves the
  same.
- With SH-2 Cache Emulation on, a CPU may keep using a value it already holds in its cache for a moment after a cheat
  changed it in RAM.

## Widescreen

Video Settings > Widescreen Hack (off by default) turns on anamorphic 16:9 for the games that have a widescreen code:
the game draws a wider view into its usual picture, and the core shows it at 16:9 (Aspect Ratio `Auto`). The codes
come from [Saturn Widescreen Codes & Patches](https://segaxtreme.net/threads/saturn-widescreen-codes-patches.34544/)
on SegaXtreme, made by Esppiral, paul_met and privateye. 36 releases are covered (by disc product number):

- Cyber Troopers Virtual-On (Japan, USA, Europe), D-Xhird (Japan), Duke Nukem 3D (Europe), Dungeon Master Nexus
  (Japan), Elan Doree (Japan), Exhumed / Powerslave / Seireki 1999 (Europe, USA, Japan), Formula Karts (Europe), Jung
  Rhythm (Japan), Last Bronx (Japan arcade disc, USA, Europe), Pandemonium! / Magical Hoppers (USA, Europe, Japan),
  Panzer Dragoon (Japan, USA, Europe), Quake (USA, Europe), Sega Rally Championship (Japan, USA, Europe), Sega Touring
  Car Championship (Japan, USA, Europe), Virtua Fighter 2 (USA), Virtua Fighter Kids (Japan Java Tea Original, USA,
  Europe), Wipeout XL / 2097 (Japan, Europe), Zero Divide (Japan).
- Tested in Brimir: Sega Rally Championship, Last Bronx and Panzer Dragoon (USA). Their codes write only over the
  values the game has there, and turning the option off puts those back. The others are applied as published; turning
  the option off stops them, and what they changed stays until the game loads that code again.
- The hack applies once the game has started (see [Cheats](#cheats)) and only to the games above; others keep 4:3.
- 2D screens, menus, text and videos are stretched to 16:9 too. Some codes widen only gameplay.
- Not included: games that only have patched game files in the thread (Fighters Megamix, Panzer Dragoon Saga, Dead or
  Alive, Shining the Holy Ark, ...), and Die Hard Trilogy, whose codes are for two of its three games and would write
  into whichever runs. A disc image patched with those files plays as any other; set Aspect Ratio to `16:9`.

Aspect Ratio (Video Settings): `Auto` (16:9 while the hack applies: from the start of the game, and for a tested game
only while its code is the one the hack patches; 4:3 during the BIOS boot and otherwise), `4:3` or `16:9`. Netplay
peers need the same Widescreen Hack setting; a save state of a game with a hack, loaded with the other setting, logs a
warning.

## RetroAchievements

The core declares achievement support and lays out work RAM as Beetle Saturn does (2 MiB: Work RAM Low, then Work RAM
High, the two bytes of each 16-bit word swapped), the layout Saturn achievement sets are made for. The memory map
gives Work RAM Low at `0x00200000` and Work RAM High at `0x06000000`. The same view serves RetroArch's cheat search
and memory viewer; writes from them reach the emulated RAM before the next frame.

## Controllers

Quick Menu > Controls > Port 1/2 Controls > Device Type:

| Device | Notes |
|---|---|
| Control Pad (default) | The standard Saturn pad |
| 3D Control Pad | Analog stick and triggers; Select switches between analog and digital mode (analog at power-on) |
| Arcade Racer | Steering wheel on the left stick |
| Mission Stick | Stick on the left stick, throttle on the right stick |
| Shuttle Mouse | Mouse movement and buttons; mouse buttons 4/5 are Start. Movement is kept until the game reads the mouse (none counted twice; beyond one read's range the rest is dropped, as in Beetle Saturn) |
| Virtua Gun | Light gun: trigger, reload, Start; aiming off screen and pulling the trigger reloads |
| None | Nothing connected |

The analog devices follow Beetle Saturn's mapping:

| RetroPad | Control Pad | 3D Control Pad | Arcade Racer | Mission Stick |
|---|---|---|---|---|
| B / A | A / B | A / B | A / B | A / B |
| Y / X | C / X | X / Y | X / Y | X / Y |
| L / R | L / R | Z / C | Z / C | Z / C |
| L2 / R2 | Y / Z | L / R (analog) | shift up / down | L / R |
| Start | Start | Start | Start | Start |
| Select | - | analog/digital mode | - | - |
| D-pad | D-pad | D-pad | Up/Down (shifter) | - |
| Left stick | - | stick | wheel | stick |
| Right stick Y | - | - | - | throttle |
| R3 | - | - | - | throttle latch (press to hold, again to release) |

Gun Crosshair (Input, applies at once): `Cross` (default), `Dot` or `Off`; red for port 1, blue for port 2. It is
drawn on the shown frame only (the game does not see it), with the software, Vulkan and OpenGL renderers. A device
change applies between frames, also with run-ahead, and a state saved with one device loads with another.

Analog Stick Deadzone and Trigger Deadzone (Input, apply at once; 15% by default, 0% reads the sticks and triggers as
reported): the stick of the 3D Control Pad, Arcade Racer and Mission Stick reads centred within that share of its
range (a round deadzone), and the 3D Control Pad's analog L/R read released within that share of their travel; beyond
it the rest is stretched to the full range, so there is no jump at the edge. They add to the frontend's own deadzone.
The Mission Stick throttle has none; the Control Pad is unaffected. Mouse Sensitivity (Input, applies at
once) scales the Shuttle Mouse's movement; as in Beetle Saturn, a read beyond the mouse's range reports the limit
with the overflow bit and drops the rest. For netplay, peers need the same input options (deadzones, mouse
sensitivity): they change what the game reads.

Input Read Timing (Input, applies at once): `When the Game Reads` (default) takes the controllers' state at the game's first controller read in the frame, which most games make near the end of the frame, so the input is fresher by most of the time the frame takes to emulate (4 to 7 ms on the developer's PC in Virtua Fighter 2, Street Fighter Zero 3, Mega Man 8 and Sonic R; more on slower machines); `Frame Start` takes it before each frame is emulated, as in 0.13 and earlier. The emulation is the same: with the same input, frames and save states are identical with either setting, also with run-ahead (checked in `brimir_vkhost`); netplay was tried between two RetroArch instances on one PC, also with each peer on another setting, and stayed in step. It needs RetroArch's Settings > Input > Polling Behavior at `Late` (the default) or `Normal`; with `Early` RetroArch reads the controllers before the frame anyway. Light guns and ST-V games always use Frame Start. The game's own input lag (frames between a press and the screen changing) is not affected: Brimir adds none, and run-ahead removes it.

## Cartridges

The Cartridge option (System, applies when content is loaded) picks what is in the cartridge slot. `Auto` (default)
inserts what the game needs, from Ymir's game database:

- **RAM expansion** (1, 4 or 6 MB) for the games that use it; saved to `<game>.cart` in the save folder.
- **ROM cartridges**: The King of Fighters '95 needs `mpr-18811-mx.ic1` and Ultraman: Hikari no Kyojin Densetsu
  `mpr-19367-mx.ic1` (2 MiB dumps) in the system folder (the names Beetle Saturn and Kronos use). A missing dump, one of
  the wrong size, or the other game's dump is reported on screen and in the log, and the game starts without the
  cartridge.
- **Backup memory**: a 4 Mbit cartridge for the games that save to one (Dezaemon 2, Sega Ages: Galaxy Force II), saved
  to `<game>.bcr` in the save folder in the same layout as Beetle Saturn's, so a Beetle `.bcr` loads unchanged (Beetle's
  `.4mb.bcr` variant is not read).

The other values force a cartridge: None, 1 MB RAM, 4 MB RAM, Backup Memory, The King of Fighters '95 ROM, Ultraman
ROM. The backup cartridge file is written about every 5 seconds while the game changes it, and when the content is
closed; a RAM cartridge's file (volatile memory on the real hardware) only when the content is closed. A failed write is logged with the file it left the data in (`<file>.tmp`). With run-ahead's "Use
Second Instance", the second instance writes the same files when it closes too, so the last one closed wins (both hold
the game's saves; the second instance runs a few frames ahead).

## ST-V arcade games

Brimir runs Sega ST-V (Titan Video) arcade games from their MAME ROM sets. The ST-V board is a Saturn with a
cartridge ROM board and arcade I/O, so it runs on the same core with the same renderers. 23 games are
**tested**: the first thirteen below were checked against MAME, the last ten were played in RetroArch after an
automated run (they also have a boot test):

| MAME set | Game | Controls |
|---|---|---|
| `bakubaku` | Baku Baku Animal | 3 buttons |
| `colmns97` | Columns '97 | 3 buttons |
| `puyosun` | Puyo Puyo Sun | 3 buttons |
| `diehard` | Die Hard Arcade | 3 buttons |
| `gaxeduel` | Golden Axe: The Duel | 6 buttons |
| `cotton2` | Cotton 2 | 3 buttons |
| `grdforce` | Guardian Force | 3 buttons |
| `rsgun` | Radiant Silvergun | 3 buttons (plus a 4th that the game does not read) |
| `shienryu` | Shienryu (vertical, see below) | 3 buttons |
| `ffreveng` | Final Fight Revenge | 6 buttons (the game reads buttons 1-5; button 6 does nothing, in MAME too) |
| `sss` | Steep Slope Sliders | 3 buttons (the game reads 2); one player |
| `sanjeon` | DaeJeon! SanJeon SuJeon | 3 buttons |
| `decathlt` | Decathlete (V1.001) | 3 buttons |
| `dnmtdeka` | Dynamite Deka (Japanese Die Hard Arcade) | 3 buttons |
| `ffrevng10` | Final Fight Revenge (990714 V1.000) | 6 buttons |
| `cottonbm` | Cotton Boomerang | 3 buttons |
| `groovef` | Groove on Fight - Gouketsuji Ichizoku 3 (two credits at boot, see below) | 6 buttons |
| `sokyugrt` | Soukyugurentai / Terra Diver (two credits at boot) | 3 buttons |
| `winterht` | Winter Heat | 3 buttons |
| `vfkids` | Virtua Fighter Kids | 3 buttons |
| `suikoenb` | Suiko Enbu / Outlaws of the Lost Dynasty (two credits at boot) | 6 buttons |
| `elandore` | Elan Doree - Legend of Dragoon | 6 buttons |
| `znpwfv` | Zen Nippon Pro-Wres Featuring Virtua | 3 buttons |

Decathlete is the one game MAME does not run (its title comes up with wrong colours there), so it was checked against
libretro-stv instead; `decathlt` (V1.001) is the tested set, `decathlto` (V1.000) loads untested. Steep Slope Sliders
is a one-player game: player 2's coin gives a credit, but player 2's Start does nothing, as in MAME. Groove on Fight,
Terra Diver and Suiko Enbu start with two credits without a coin, where MAME starts them with none (a known
difference: Brimir's shorter boot hands over to the game at another point of the frame, see
`src/bridge/stv/STATUS.md`); a coin adds one as usual.

**Untested games.** Every other set MAME's ST-V driver (`stv.cpp`) lists can be **tried**: 94 more sets (the two of
Sport Fishing 2 below are refused). The sets come from the
game list of MAME's driver at a pinned commit (`vendor/mame/`). The others have not been checked: an untested game may
run, run with faults, or stop at a black screen. When one loads, the core shows a notice on screen once and writes it to the
log: `Untested ST-V game: <title>. It may not run correctly.`, followed by `MAME also lists it as not working.` when
MAME marks the game not working, and `Needs <hardware>, which Brimir does not emulate.` when the game needs hardware
Brimir lacks (the Print Club camera and printer, a mahjong panel, a medal hopper, a microphone, Batman Forever's extra
sound board, some protection chips, special controls). Untested games with MAME's standard controls get buttons 1-3
(Batman Forever's Jump, Punch and Kick are on A, Y and X). Sport Fishing 2 (`sfish2`, `sfish2j`) is refused: `ST-V set
sfish2 (Sport Fishing 2 (UET 951106 V1.10e)) cannot be loaded: it needs the ST-V CD drive and its own BIOS, which
Brimir does not emulate`. If you try an untested game, please report what you see (an issue on GitHub): games that
work can become tested ones, and a game that freezes or crashes the core is refused until it is fixed. The results of
the developer's own sweep over the untested sets are in [COMPATIBILITY.md](COMPATIBILITY.md#st-v), and the details in
`src/bridge/stv/STATUS.md` ("Untested games").

**Vertical games.** Shienryu is a vertical-monitor game, and the cabinet sends its picture turned on its side. With
Screen Rotation (TATE) at `Auto` (the default) the core turns it upright and reports a 3:4 picture; Saturn games and the
other ST-V games are never rotated by Auto. `None`, `90°`, `180°` and `270°` override Auto for any content. **If you ran
0.10.0, your saved setting is "None"** (the 0.10.0 default was "None" and RetroArch keeps what it saved): pick `Auto`
in Quick Menu > Core Options > Video Settings > Screen Rotation (TATE), or Shienryu comes up lying on its side (and the BIOS's
own screens with it); the core shows a one-time hint on screen when it loads a vertical game under another setting. Shienryu's default EEPROM, part of its ROM set, sets the cabinet up for the vertical monitor.

**ROM sets.** Load the MAME `.zip` or `.7z` of the game (for example `bakubaku.zip`) through RetroArch's Load Content;
the set is recognised by its name and its file list (the extension alone is never enough), and `.bin`/`.rom` files are
never taken as ST-V. Use MAME's non-merged sets, or MAME's split sets **with the parent's archive in the same folder**:
a clone's archive that lacks files takes them from its parent's, which the core looks for beside it as `<parent>.zip`,
or as `<parent>.7z` when there is no such zip or it cannot be read (the MAME set name, in lowercase, e.g. `diehard.zip`
for `dnmtdeka.zip`); on case-sensitive file systems (Linux, Android) the file name must match exactly. The two may be of
different kinds. Only files with the CRC-32 the set expects are taken from the parent's archive. File names inside the
archive may be in any case or inside a folder. A `.7z` may be solid; it has to be compressed with LZMA or LZMA2 (7-Zip's
default) or stored, without a password. Refusals, with a message RetroArch shows on screen:

- a set with files missing from its archive and its parent's: `ST-V set <set> is incomplete: missing <files>`;
- an archive that is no known set: `<file name> is not a known ST-V game (MAME set)`;
- an archive holding a Saturn disc image: `Zip files are only supported for ST-V games; unzip Saturn discs or convert
  them to CHD`, or `7z files are only supported for ST-V games; extract Saturn discs or convert them to CHD`;
- a set on the exceptions list (Sport Fishing 2): `ST-V set <set> (<title>) cannot be loaded: it <reason>`;
- an archive that cannot be read (damaged or truncated, a zip64, a `.7z` with encrypted names), and a ROM file whose
  data does not match its CRC-32 or is packed in a way the core does not read.

**BIOS.** Put the ST-V BIOS files in RetroArch's `system/` folder (not the Saturn BIOS: an ST-V game needs none). The
core takes the one for the game's regions: Japan first, then USA, then Europe, or the region of the BIOS Selection option
when the game has it (so Die Hard Arcade, which has no Japan version, uses the USA BIOS). MAME's file names, with the
older MAME names of the same dumps also accepted. This is the complete list the core looks for, in the order it tries
them (file names are matched without regard to case). Within a region the verified dumps come first (dumps whose CRC-32
was checked against MAME's; the games were run with `epr-20091.ic8`, and Die Hard Arcade with `epr-17952a.ic8`),
then the dumps that are accepted but were never run with this core, so a verified one wins when both are there:

| Region | Verified | Accepted, not verified |
|---|---|---|
| Japan | `epr-20091.ic8`, `20091.bin`, `epr-19730.ic8`, `epr19730.ic8`, `epr-17951a.ic8`, `mp17951a.s` | `epr-23603.ic8`, `epr-17740a.ic8`, `epr-17740.ic8` |
| USA | `epr-17952a.ic8`, `mp17952a.s` | `epr-17741a.ic8` |
| Europe | `epr-17954a.ic8`, `mp17954a.s` | |
| Taiwan/Asia | `epr-17953a.ic8`, `mp17953a.ic8` | `epr-19854.ic8`, `epr-17742a.ic8` |

The BIOS files are 512 KiB. If no BIOS for any of the game's regions is there, loading fails and the message lists the
file names it accepts. BIOS files and ROM sets are copyrighted: they are never part of Brimir.

**Controls.** The cabinet is on the RetroPad of ports 1 and 2 (the Saturn device type setting does not apply):

| RetroPad | ST-V |
|---|---|
| D-pad, left stick | Joystick |
| B / A / Y | Buttons 1 / 2 / 3 |
| X | Button 4 (four- and six-button games such as Golden Axe: The Duel, Radiant Silvergun, Batman Forever) |
| L / R | Buttons 5 / 6 (six-button games such as Golden Axe: The Duel) |
| Start | Start |
| Select | Coin (each port has its own coin slot) |
| L3 (port 1) | Service |
| R3 (port 1) | Test |

A coin is needed before Start: press Select once for one credit. The Test switch opens the ST-V test menu (Service moves
the cursor, Test selects), which also has the game's own input test.

**Saves.** The cabinet's settings (the EEPROM) and the backup RAM with the high scores are saved to `<set>.srm` in the
save folder (32,901 bytes: the backup RAM of 32,768 bytes, the EEPROM of 128 bytes and five bytes of the SMPC's battery settings,
which 0.10.0 did not save). A 0.10.0 `.srm` (32,896 bytes) still loads, with those settings at their default, and
is saved in the new size at the next save; a `.srm` of another size, such as a Saturn one, is not used. Save states
and run-ahead (all three modes: single instance, second instance with the software renderer, and second instance with
the Vulkan renderer, where RetroArch falls back to one instance) were tried in RetroArch on Windows with Baku Baku
Animal; a save and a load of a state was also tried on Decathlete. The other games were not tried with them, and rewind
and netplay were not tested for ST-V at all. Save states from 0.10.0 still load; states of ST-V games are not
compatible with other sets or other BIOS files.

**Archived Saturn discs.** A `.zip` or `.7z` is read only as an ST-V ROM set (any other is refused with a message), and
the core tells RetroArch not to unpack archives (it has to read the ST-V set itself), which RetroArch cannot ask for
per file type. So a Saturn disc image inside a `.zip` or `.7z` does not load: extract it and load its `.cue`, or convert
it to CHD.

How each game was checked against MAME, and the known differences, are in `src/bridge/stv/STATUS.md`.

## Accuracy options

Ymir's accuracy features, off by default:

| Option | Values | Notes |
|---|---|---|
| SH-2 Cache Emulation (System) | OFF (default), ON | Applies when content is loaded. Emulates the SH-2 caches; costs some speed. Games Ymir's database marks (Astal, Dark Savior, Waku Waku 7 and others) always get it. The SH-2 JIT is not used while it is active |
| CD Block Low-Level Emulation (Media) | OFF (default), ON | Applies when content is loaded. Runs the CD Block's own SH-1 firmware; slower, and a work in progress in Ymir. Needs the CD Block ROM (64 KiB) in the system folder as `cdb106.bin`, `cdb105.bin` or `cdb104.bin`; without one the CD Block stays high-level, with an on-screen message. A high-level save state switches the session to high-level (shown on screen); a low-level state needs this option and the same ROM. Validated with `cdb106.bin` and `cdb105.bin` (see [Known Limitations](#known-limitations)); save states, run-ahead, rewind and netplay are exact with them in the tested games (BIOS menu, Sega Rally, Virtua Fighter 2, Burning Rangers, Guardian Heroes, Panzer Dragoon II Zwei) |
| SCSP Step Granularity (Audio) | 0 (default) to 5 | Applies at once. Steps the sound processor in finer slices (0: 32 slots at a time, 5: one slot) |

**Threaded Sound (SCSP)** (Audio; OFF by default, applies at once) is a speed option: it runs the sound processor on a
CPU core of its own. The picture, the sound and the save states stay the same (checked on eight games and the BIOS menu,
six of the games also with run-ahead). Games whose sound program interrupts the main CPUs, such as Virtua Fighter 2, run
as without it, and it has no effect with an SCSP Step Granularity above 0.

## Vulkan renderer

The Vulkan renderer draws the Saturn's two video chips on the GPU: VDP1 (polygons and sprites) and VDP2
(backgrounds). At native resolution (1x) every frame and every save state is identical to the software renderer. At
2x-4x the GPU renders more pixels: 3D edges, rotated and zoomed backgrounds, and distant or shrunk textures get
smoother. Magnified textures stay blocky, as on the Saturn. Normal and scaled sprites match the 1x image at its
sample points; rotated or distorted sprites (for example in Astal) may differ at their edges.

### Turning it on (RetroArch)

1. Settings > Drivers > Video: `vulkan`. Restart RetroArch.
2. Quick Menu > Core Options > Video Settings > Renderer: `Vulkan`. It applies when content is loaded, so close the content
   (Quick Menu > Close Content) and load it again.
3. Quick Menu > Core Options > Video Settings > Internal Resolution: `2x`, `3x` or `4x`. It applies at once. (Android
   offers up to 2x.)

With any other video driver the core uses the software renderer; it never asks RetroArch to switch drivers.

### Options

| Option | Values | Notes |
|---|---|---|
| Renderer (restart required) | Software (default), Vulkan, OpenGL (Windows x64 and Linux builds) | Applies on content load |
| Internal Resolution | 1x (Native, default), 2x, 3x, 4x | Live. Vulkan and OpenGL renderers. 3x and 4x of the high-resolution modes are above 1080p. Android: up to 2x (see [Android](#android-vulkan)) |
| VDP1 Upscaling | Enabled (default), Disabled | Live. Vulkan and OpenGL renderers. Disabled keeps polygons and sprites at native resolution (backgrounds still upscale); use it if a game shows gaps, seams or misplaced lines at 2x-4x |
| VDP1 Crack Fill (Experimental) | Disabled (default), Enabled | Live. Vulkan and OpenGL renderers at 2x-4x with VDP1 Upscaling. Closes the thin see-through gaps between polygons that the higher resolution uncovers (Sega Rally's distant road, for example). The game's own transparency is kept. Gaps a whole Saturn pixel wide or more stay. Adds 16, 36 or 64 MiB of GPU memory at 2x, 3x or 4x, and at 4x about 0.3-0.9 ms of GPU time per frame on the test GPU (a Radeon RX 9060 XT; most in high-resolution games such as Virtua Fighter 2) |
| VDP1 Exact Corners (Experimental, Heavy) | Disabled (default), Enabled | Live. Vulkan and OpenGL renderers at 2x-4x with VDP1 Upscaling. Games round each polygon corner to a whole Saturn pixel; the core follows their calculations and draws with the part that was rounded away, so 3D shakes less and distant objects are clearer. Works best with VDP1 Crack Fill (exact corners alone leave more of the thin gaps). Needs a fast CPU: a frame took 7-22 % more CPU time in the three games measured (0.3-1.6 ms on a Ryzen 7 5700G). Has no effect with SH-2 JIT, and corners a game calculates on the SCU DSP stay as they are. Adds 12 MiB of memory |

### GPU memory (the core's device memory, measured)

| Internal resolution | VDP1 upscaling on | VDP1 upscaling off |
|---|---|---|
| 1x | about 140 MiB | about 140 MiB |
| 2x | about 210-230 MiB | about 170-185 MiB |
| 3x | about 320-365 MiB | about 225-270 MiB |
| 4x | about 460-530 MiB | about 295-365 MiB |

A live change of the internal resolution needs about 20-40 MiB more for a moment.

### Fallbacks

- No Vulkan video driver, or a GPU without Vulkan 1.2: the software renderer (on an old GPU through a plain Vulkan
  copy of the frames). The reason is logged and shown once.
- The GPU is short of memory: VDP1 upscaling is turned off at that resolution first, then a lower internal resolution
  is used (logged; the requested one is tried again later), then VDP1 is drawn in software. The picture never stops.
  VDP1 upscaling turned off for memory at the requested resolution stays off until the Internal Resolution or VDP1
  Upscaling option changes, VDP1 Crack Fill is turned off, the content is loaded again or the video driver
  is reinitialised.
  Once VDP1 has moved to software it stays there until the content is loaded again or the video driver is
  reinitialised; the internal resolution itself comes back automatically.
- A lost GPU device: the software renderer continues from the last state the GPU handed back; a few frames of VDP1
  drawing may be redrawn by the game.

### Android (Vulkan)

The Vulkan renderer is part of the Android core and was tried on two devices, a Galaxy A56 (at 1x) and a Retroid Pocket 6
(at 1x and 2x; see [Android](#android)).

Internal Resolution goes up to 2x there, and 1x is the default. **2x is new on Android and was only tested on the Retroid
Pocket 6** (Adreno 740), where eight games and the BIOS menu draw the same frames as on a PC at 2x and need 4 to 12 ms per
frame on its fast cores. It may not work on every GPU: an older version froze a Galaxy A56 at 2x until Android restarted.
Save your game first and try it. If the device freezes, restart it and set Internal Resolution back to 1x before you play
that game; if it freezes as soon as the game loads, set Settings > Drivers > Video to `gl` first (the core then uses the
software renderer) and back to `vulkan` afterwards. Please report how it went, with your device's name and the
`Device report:` line of the log.

### Known exceptions and issues

- At 2x-4x with VDP1 upscaling on, 3D polygons are rasterised at the higher resolution, so their edges and texture
  steps differ from the 1x image by design; so do rotated and distorted sprites at their edges. Normal and scaled
  sprites match the 1x image at its sample points.
- A few VDP2 corner cases differ from the software renderer on purpose, where the software renderer is itself wrong
  (for example sprites in exclusive monitor mode); they are listed in
  [src/gpu/shaders/vdp2/README.md](src/gpu/shaders/vdp2/README.md#documented-exceptions).
- Daytona USA CE: the SEGA logo and the restart of the attract mode stutter at 4x (and are slow at 1x too). Gameplay
  is not affected.
- Android: 2x may freeze some devices. An older version froze a Samsung Galaxy A56 (a GPU job of the VDP1 upscaling on
  its Xclipse 540 never finished, and Android restarted). The shaders have changed a lot since, and 2x was not tried
  there again; the cause is not known (see [Android (Vulkan)](#android-vulkan)). 3x and 4x are not offered on Android.
- Run-ahead renders every hidden frame at the internal resolution too, so it multiplies the GPU cost.
- Run-ahead's "Use Second Instance" is not available while this renderer is in use (a second copy of the core cannot
  get the Vulkan context): RetroArch shows "Failed to create second instance. Run-Ahead will now use only one
  instance." once per content load and runs run-ahead on one instance.
- Run-ahead, netplay and save states: a state load keeps the upscaled VDP1 drawing of every framebuffer whose
  contents the loaded state does not change (run-ahead and netplay load one every frame, so this is the usual case);
  a framebuffer the load changes starts again from its native pixels until the game draws it again.

Developer notes: [src/gpu/shaders/vdp2/README.md](src/gpu/shaders/vdp2/README.md) (the GPU passes) and
[tools/README.md](tools/README.md) (`brimir_vkhost`, the compare and fault-injection tool).

## OpenGL renderer

The OpenGL renderer is for RetroArch's `glcore` video driver (Windows x64 and Linux builds). It draws VDP2
(backgrounds) and VDP1 (polygons and sprites) on the GPU, with Internal Resolution 1x-4x and VDP1 Upscaling as on
Vulkan (see [Vulkan renderer](#vulkan-renderer)). How it was checked:

- At 1x, in tests of the BIOS menu and six games (each game for 20 s from 10 s after boot, and for 10 s from 2 s after
  a saved state, one game from 17 s after it), every frame was identical to the software renderer's and to the Vulkan
  renderer's.
- At 2x-4x, the six games' frames from saved states (600 frames each at 2x, 3x and 4x, with VDP1 Upscaling on and off:
  36 runs) were identical to the Vulkan renderer's, whole frame by whole frame. One save-state compare at 4x (Virtua
  Fighter 2, a state every 100 frames, VDP1 Upscaling on) was identical state by state.
- Mesa's llvmpipe (software OpenGL) at 2x gave the AMD GPU's frames in the three games compared.
- In RetroArch 1.22.2 on Windows (an automated run on Sega Rally, 2026-12-23), OpenGL's frames at 2x-4x equal the
  Vulkan renderer's with VDP1 Upscaling on and off, and live changes of Internal Resolution and VDP1 Upscaling,
  fullscreen toggles, saves and loads, run-ahead and the switch back to the software renderer worked. As on Vulkan, the
  first two or three frames after a load show VDP1's drawing at native resolution until the game draws it again.

Speed, measured with the developer's test host on the test GPU (an AMD Radeon RX 9060 XT): the six games run well
inside the 16.7 ms frame at 1x-4x. The heaviest case, Virtua Fighter 2 at 4x, takes about 9.2 ms of CPU time and about
8.5 ms of GPU time per frame on average (12.1 ms on a conservative count). 1% of Sega Rally's frames at 4x take more
than 15 ms of GPU time (19 ms at worst), so a slower GPU may drop frames there.

### Turning it on (RetroArch)

1. Settings > Drivers > Video: `glcore`. Restart RetroArch.
2. Quick Menu > Core Options > Video Settings > Renderer: `OpenGL`. It applies when content is loaded, so close the
   content (Quick Menu > Close Content) and load it again.
3. Quick Menu > Core Options > Video Settings > Internal Resolution: `2x`, `3x` or `4x`. It applies at once.

RetroArch's `gl` video driver is accepted too (the core asks it for the same OpenGL 4.3 core context), but RetroArch
1.22 then switches to `glcore` by itself ("glcore driver forced" in its log); `glcore` is the one to use. With any
other video driver (`vulkan`, `d3d11`, ...) the core uses the software renderer; it never asks RetroArch to switch
drivers.

### Requirements and fallbacks

- OpenGL 4.3. If the video driver gives the core an older OpenGL (3.3 to 4.2), the core shows the software renderer's
  frames through OpenGL instead (the reason is logged); below 3.3 it cannot show frames at all, and RetroArch keeps
  showing the last one. Whether RetroArch ever gives an older context to a core that asks for 4.3 has not been
  checked.
- The core links no OpenGL library; it takes every OpenGL function from RetroArch.
- The first content load after installing the core compiles the renderer's shaders: without VDP1's about 1.3 s on
  the test GPU (a Radeon RX 9060 XT), about 0.15 s on later loads, once the GPU driver has cached them. VDP1's add
  about 0.8 s to the first load and about 0.04 s to later ones (measured in RetroArch 1.22.2), plus at the first load
  some more at the first frame, which the log does not show (about 0.5 s in a standalone test program for the stage 3
  research). The driver caches them per RetroArch executable and per set of shaders, so a core update that changes the
  shaders compiles them again (not measured).
- With VDP1 Upscaling on (the default), the first time the internal resolution goes above 1x also compiles VDP1's
  upscaling shaders: about 3 s on the test GPU when the GPU driver has not cached them (after installing or updating
  the core or the GPU driver). A start at 2x-4x compiles them at the start, so such a first start takes about 5 s of
  compiling; later starts take about 0.3 s. Only a start at 1x followed by a first live change to 2x-4x compiles them
  at that change, which then pauses for about that compile time, about 3 s (the compile was measured, not the pause).
  (Measured with the developer's test host, not in RetroArch.)
- GPU memory: at 4x, VDP2's scaled background layers and composite take about 154 MiB, and VDP1 Upscaling about
  168 MiB more.
- VDP1 on the GPU needs a driver that allows 32 MiB shader storage blocks (`GL_MAX_SHADER_STORAGE_BLOCK_SIZE`); with
  less, VDP1 is drawn in software and VDP2 stays on the GPU (logged).
- Save states, rewind and run-ahead work. A save waits for the GPU's VDP1 framebuffers; run-ahead and rewind save
  often, so that wait is part of their frame time, as with Vulkan. Run-ahead and preemptive frames save a state every
  frame, so in heavy games both GPU renderers, Vulkan and OpenGL alike, may run below full speed with them: with
  one-frame run-ahead Sega Rally took about 18.9 ms per frame on OpenGL, 18.6 ms on Vulkan and 16.8 ms with the
  software renderer on the developer's PC, against 16.7 ms for 60 fps (at 1x). Hidden frames render at the internal
  resolution too: in the RetroArch check at 4x, one-frame run-ahead ran Sega Rally at about 42 fps on OpenGL and 37
  fps on Vulkan (one measurement each, on a busy machine). A save made while the core's OpenGL context is not current
  (another thread or another context; RetroArch's usual setups do not do this) fails, with a log line, rather than
  hold older framebuffers.
- A GPU wait that fails or takes 10 s (a hung GPU) is logged, and the software renderer continues. A lost OpenGL
  context: the renderer starts again on the new one, and a few frames of VDP1 drawing may differ from the software
  renderer's until the game draws them again.
- Run-ahead's "Use Second Instance" is not available, as with Vulkan: RetroArch runs run-ahead on one instance.
- Linux: tried in RetroArch 1.22.2 only under WSLg (Windows' Linux subsystem) with Mesa, on the GPU and in software
  (llvmpipe): the picture, save states and loads were right. Not yet tried on a Linux desktop.

### What was tested

The OpenGL renderer was developed and tested on one GPU, an AMD Radeon RX 9060 XT (driver 26.12.1), on Windows
and under WSLg (Windows' Linux subsystem, through Mesa's d3d12 driver), and on Mesa's llvmpipe (software OpenGL)
in CI and under WSL. It has not been tried on NVIDIA or Intel GPUs, or on a Linux desktop. Two things are verified
on AMD only: how the renderer orders its GPU work between passes and frames (its memory barriers; for one of them
the tests give evidence, not proof), and one test's assumption that a frame's VDP1 work is still running when the
next frame is recorded. If you try it on other hardware, a report is welcome, with the `Device report:` line from
the log.

### Shader presets cost more on `glcore`

RetroArch's shader presets (Quick Menu > Shaders, `.slangp`) are run by the video driver, not by the core, and the
same preset can cost far more on `glcore` than on `vulkan`. A preset saved for Brimir (`config/Brimir/Brimir.slangp`)
is used with whichever driver is active, so switching to `glcore` for the OpenGL renderer also moves your shader to
OpenGL.

Measured on the test machine (Radeon RX 9060 XT, 2560x1440, Sega Rally in game) with `crt-geom-deluxe`, when the
OpenGL renderer still drew VDP1 in software:

| Video driver | Core renderer | Shader preset | Frame rate |
|---|---|---|---|
| `vulkan` | Vulkan | `crt-geom-deluxe` | 60 fps (full speed) |
| `glcore` | OpenGL | `crt-geom-deluxe` | 21 fps |
| `glcore` | Software | `crt-geom-deluxe` | 21 fps |
| `glcore` | OpenGL | none | 60 fps (full speed) |

The core's renderer makes no difference here (software and OpenGL give the same 21 fps): the time goes to the preset
on `glcore`. If a game runs slowly on `glcore`, turn the shader off (Quick Menu > Shaders > Video Shaders) to check, then
use a lighter preset with `glcore`, or keep your preset and use `vulkan` with the Vulkan renderer.

## Android

Brimir runs on 64-bit Android (arm64, Android 8.0 and newer) as a core for RetroArch. It is a core, not an app: you
need RetroArch, a Saturn BIOS and your own games.

**Where to get it.** The release page has `brimir-<tag>-android-arm64.zip` with `brimir_libretro_android.so`,
`brimir_libretro.info`, `ANDROID-INSTALL.txt`, `LICENSE` and `THIRD_PARTY_NOTICES.txt` (and a symbols zip for crash reports, not for installing).

**Install, in short** (the full steps, with both RetroArch builds' folders, are in
[tools/android/ANDROID-INSTALL.txt](tools/android/ANDROID-INSTALL.txt) and the longer
[tools/android/TEST-GUIDE.md](tools/android/TEST-GUIDE.md)):

1. Install RetroArch 1.22.2 or newer (64-bit): the Play Store build or the libretro site's APK. They keep their files
   in different folders: `/storage/emulated/0/RetroArch` for the APK, `/storage/emulated/0/Android/media/com.retroarch/RetroArch`
   for the Play Store build.
2. Main Menu > Load Core > Install or Restore a Core, and pick `brimir_libretro_android.so` from the folder RetroArch
   shows.
3. Put a Saturn BIOS in that RetroArch's `system` folder and your games in a folder RetroArch can browse (for example
   a `roms` folder inside the RetroArch folder). Check the file sizes after copying big games to the phone:
   incomplete copies happened over Phone Link, and large adb transfers stalled.
4. **RetroArch needs Brimir's `.info` file**, or it may hide your games or say no core is available for `.chd`.
   libretro's own set now includes it, so try Main Menu > Online Updater > Update Core Info Files first, then restart
   RetroArch (this way was not tested on a phone yet). If your games still don't show, do what worked on the A56: copy
   `brimir_libretro.info` to a folder and set Settings > Directory > Core Info to it (restart RetroArch), **and** turn
   the file browser's filter off (Settings > User Interface > File Browser > Filter Unknown Extensions; config key
   `menu_navigation_browser_filter_supported_extensions_enable`; the menu label is from RetroArch's source and was not
   checked on a phone). Trade-off: the Core Info folder replaces RetroArch's own info files for every core.
5. For the Vulkan renderer set the video driver to `vulkan`, restart RetroArch, set Renderer to Vulkan, then close the
   content and load the game again (the renderer applies on load).

**Tested on** a Samsung Galaxy A56 (Exynos 1580, Xclipse 540 GPU, Android 17): the BIOS menu and games run. The
Vulkan renderer ran at full speed at 1x in the games tried (the developer's observation; no frame times recorded); the
**software renderer had poor performance on this phone**, so use Vulkan on phones with a Vulkan 1.2 GPU. Also tested on
a Retroid Pocket 6 (Snapdragon 8 Gen 2, Adreno 740 GPU, Android 13): with Vulkan at 1x, eight games and the BIOS menu
draw the same frames as the software renderer (600 frames each), with the SH-2 JIT off and on, and at 2x the same
frames as a PC. Also tested on the x86_64
Android emulator (Android 14 and 15). **Not tested: Android 8-12, Mali GPUs, other Adreno GPUs, phones with 16 KB memory
pages, and app kill or swipe-away** (the saves advice below comes from RetroArch's source and Brimir's tests); the
A56's Vulkan `Device report:` log line was not read. Reports are welcome, with that line from the log.

**Limits.** Internal resolution up to 2x, which may not work on every GPU (see [Android (Vulkan)](#android-vulkan)). Close Content or
Quit before leaving RetroArch: swiping it away saves only what RetroArch's periodic autosave already wrote (an in-game
save is on disk within about 10-15 s of play). Few ST-V games were tried on Android: Radiant Silvergun, Cotton 2 and Final
Fight Revenge on the Retroid Pocket 6 (each played for a few minutes), and Baku Baku Animal on the emulator.

## Build Requirements

- Release targets: Windows x64, Linux x64/ARM64, macOS ARM64 (14 or later) and Android arm64 (built with the Android NDK; see `tools/android/README.md`). 0.16.0 to 0.18.0 have no macOS core.
- C++20 compiler: release CI uses MSVC 2022+ (C and C++ runtimes linked in: no Visual C++ Redistributable needed), GCC 14 against an old glibc (Linux x64 on Ubuntu 18.04, glibc 2.27; arm64 in manylinux_2_28, glibc 2.28; the C++ runtime linked in)
- CMake 3.25+

## Building

### Windows

```powershell
# Use a fresh directory to avoid stale compiler flags in an existing CMake cache.
cmake -S . -B build-release -G "Visual Studio 17 2022" -A x64 -DBRIMIR_LTO=ON -DBrimir_ENABLE_IPO=ON
cmake --build build-release --config Release --target brimir_libretro

# Output: build-release\bin\Release\brimir_libretro.dll
```

### Linux

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++-14 -DCMAKE_C_COMPILER=gcc-14 -DBRIMIR_LTO=ON -DBrimir_ENABLE_IPO=ON
cmake --build build-release --target brimir_libretro -j$(nproc)

# Output: build-release/lib/brimir_libretro.so
```

LTO applies to optimized configurations, not Debug. To disable it completely, set both `BRIMIR_LTO=OFF` and `Brimir_ENABLE_IPO=OFF`. Optional `Brimir_AVX2=ON` raises the x64 CPU requirements and is not enabled in the portable release builds.

The core's developer log (printed to stdout; RetroArch's log does not capture it) is compiled out of normal builds, because formatting it can cost a lot of time in a game that triggers it often; it is on in builds with `-DBRIMIR_BUILD_TESTS=ON`, and `-DBrimir_ENABLE_DEVLOG=ON` turns it on for debugging. The option is cached: an existing build directory keeps the value it was first configured with (and a later `-DBRIMIR_BUILD_TESTS` change does not move it), so pass `-DBrimir_ENABLE_DEVLOG=ON` or `OFF` explicitly when you reuse a directory, or use a fresh one.

On Windows, run the commands from a *Developer PowerShell for VS 2022* (or any shell with the MSVC environment loaded) when using the Ninja generator.

### Vulkan renderer

`-DBRIMIR_VULKAN=ON` (the default on 64-bit Windows x64, Linux x64/arm64 and Android arm64, and on macOS arm64) builds the Vulkan renderer, its core options and the `brimir_vkhost` tool ([tools/README.md](tools/README.md)). `-DBRIMIR_VULKAN=OFF -DBRIMIR_OPENGL=OFF` builds the core without a GPU renderer (no option, no GPU code). The core never links the Vulkan loader (volk loads it at runtime) and a normal build needs neither the Vulkan SDK nor a shader compiler: the SPIR-V and the reflected buffer layouts (`*.layout.h`) are committed in `src/gpu/shaders/generated/`. After editing a shader in `src/gpu/shaders/`, regenerate them with DXC, `spirv-val` and `spirv-cross` on the path (Vulkan SDK):

```bash
cmake -P tools/shaders/build_shaders.cmake
```

### OpenGL renderer

`-DBRIMIR_OPENGL=ON` (the default on Windows x64 and Linux x64/arm64) builds the OpenGL renderer and its Renderer value; `brimir_vkhost` then also builds, with `--opengl`. The core links no GL library: it loads every function through the frontend's `get_proc_address`, with the vendored Khronos headers (`vendor/OpenGL-Registry/`). The GLSL of its compute shaders is generated from the same HLSL sources by the same command (`src/gpu/shaders/generated_gl/`; `glslangValidator` on the path too). Developer notes: [src/gpu/gl/README.md](src/gpu/gl/README.md).

## Testing

Unit and regression tests use Catch2 (amalgamated, in `tests/`) and are registered with CTest:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBRIMIR_BUILD_TESTS=ON
cmake --build build --target brimir_tests
ctest --test-dir build --output-on-failure

# Or run the Catch2 binary directly, optionally filtered by tag:
./build/bin/brimir_tests "[core]"
```

The suite covers core options, the `CoreWrapper` bridge (save states, SRAM persistence, rotation, overscan, audio), the media loader (CUE/CCD, multi-file, MP3/OGG tracks), Ymir hardware-layer backports, VDP color calculation, CD block HLE and the game database. It also covers the SH-2 JIT (tag `[jit]`): differential tests that compare every compiled instruction and random programs against the interpreter, backend-against-backend tests, the block cache and compile worker, and whole-system lockstep of a JIT core against an interpreter core. The executor-level JIT tests run on the backend named by `BRIMIR_JIT_BACKEND` (`ir` or `x64`; default: the build's native backend).

A few integration tests boot a real Saturn BIOS. They run only when a BIOS image is placed in `tests/fixtures/` (e.g. `sega_101.bin`) and are skipped otherwise. BIOS images are copyrighted and ignored by git - never commit them.

The ST-V tests (`[stv]`) need no ROMs and run with the suite. The cases that boot real games are hidden (`[.stv-rom]`, like `[.cheat-db]`): they read the folders named by `BRIMIR_STV_BIOS_DIR` (the ST-V BIOS files) and `BRIMIR_STV_ROM_DIR` (the MAME zips) and skip when those are unset. `"[.stv-rom-quick]"` boots every game to its attract mode and takes one coin; `"[.stv-rom][rsgun]"` runs one game (the tag is the MAME set name); `"[.stv-rom]"` runs everything. See `src/bridge/stv/STATUS.md`.

Continuous integration (`.github/workflows/ci.yml`) builds the core and runs the test suite on Windows x64 and Linux x64, with the GPU renderers' tests on Mesa's lavapipe and llvmpipe and the Android core built and tested on an emulator, for every push to any branch and every pull request and the core and tests on macOS arm64, and runs the JIT tests under ThreadSanitizer on Linux x64. Tagged releases are built by `.github/workflows/release.yml`.

## Installation

### Quick Deploy

```powershell
# Automatically builds and copies to RetroArch
.\deploy-retroarch.ps1
```

The deployment helper uses its own `build` directory, not `build-release`. For the builds above, use the manual installation steps with the DLL or library from the documented output path.

### Manual Install

1. Copy `brimir_libretro.dll` to your RetroArch `cores/` directory and `brimir_libretro.info` to its `info/` directory.
   When updating, also create an empty file named `core_info.refresh` in `info/` (or delete `info/core_info.cache`)
   with RetroArch closed: RetroArch keeps using its cached copy of the old `.info` otherwise, and a version from before
   ST-V support is then never offered for an ST-V `.zip`, and one from before `.7z` support never for a `.7z` (the game still runs from
   History).
2. Place a compatible Saturn BIOS file in the RetroArch `system/` directory. Supported BIOS files (any one will work):
   - `mpr-17933.bin` (US/EU v1.00)
   - `Sega Saturn BIOS (EUR).bin` (US/EU)
   - `Sega Saturn BIOS v1.01 (JAP).bin`
   - `Sega Saturn BIOS v1.00 (JAP).bin`
   - `sega_101.bin` (JP v1.01, Mednafen's name)
   - `sega_100.bin` (JP v1.00, Mednafen's name)

   With BIOS Selection on Auto, a disc for Japan/Asia only boots with a Japanese BIOS and any other disc with a US/EU one (files identified by their hash), falling back to any BIOS present; keep one of each region to get both. Region autodetection then runs a multi-region disc in the BIOS's region (Japanese BIOS: Japan, Asia NTSC, North America, Europe; US/EU BIOS: North America, Japan, Europe, Asia NTSC, so a disc runs as PAL only when it lists neither North America nor Japan).
3. Load a Saturn game (.cue, .chd, .ccd, .mds, .iso or .m3u playlist) through RetroArch. Raw `.bin`/`.img`/`.mdf` track files must be opened through their `.cue`/`.ccd`/`.mds` sheet. An ST-V game is its MAME `.zip` or `.7z` (see [ST-V arcade games](#st-v-arcade-games)); Saturn discs in archives are not supported.

## Core Options

| Category | Option | Values |
|----------|--------|--------|
| System | BIOS Selection | Auto, JP v1.01, JP v1.00, JP v1.01 (sega_101.bin), US v1.00, JP v1.00 (sega_100.bin), EU alt |
| System | Auto-Detect Region from Disc | On/Off |
| System | RTC Mode | Virtual (default), Host; applies on content load (see [Save states](#save-states-run-ahead-rewind-and-netplay)) |
| System | Cartridge | Auto (default), None, 1 MB RAM, 4 MB RAM, Backup Memory, The King of Fighters '95 ROM, Ultraman ROM; applies on content load (see [Cartridges](#cartridges)) |
| System | SH-2 Cache Emulation | On/Off (default Off; applies on content load) |
| System | SH-2 CPU Clock | 50%, 60%, 70%, 80%, 90%, 100% (Stock), 125%, 150%, 175%, 200%, 250%, 300% |
| System | SH-2 JIT (Experimental) | On/Off (default Off; faster on ARM64 Android and Linux, for testing elsewhere) |
| System | SH-2 JIT Compile Thread (Experimental) | Auto/Off (default Auto; only used while the JIT is on, on x86-64 with at least 4 CPU threads) |
| System | Performance Profiling | On/Off |
| Video | Renderer (restart required) | Software, Vulkan (64-bit desktop and Android builds; see [Vulkan renderer](#vulkan-renderer)), OpenGL (Windows x64 and Linux builds; see [OpenGL renderer](#opengl-renderer)) |
| Video | Internal Resolution | 1x (Native), 2x, 3x, 4x (Android: up to 2x); Vulkan and OpenGL renderers |
| Video | VDP1 Upscaling | Enabled/Disabled; Vulkan and OpenGL renderers |
| Video | Deinterlacing | On/Off |
| Video | Deinterlacing Mode | Bob, Weave, Blend, Current, None |
| Video | Threaded VDP1 Rendering | On/Off |
| Video | Threaded VDP2 Rendering | On/Off |
| Video | Screen Rotation (TATE) | Auto (default), None, 90°, 180°, 270°; Auto turns vertical ST-V games upright and never rotates Saturn games, the others override it for any game |
| Video | Overscan Crop | None, Small (~16px), Medium (~32px), Large (~48px) |
| Audio | Audio Interpolation | Linear, Nearest |
| Audio | Audio Volume | 0%, 25%, 50%, 75%, 100%, 125%, 150%, 175%, 200% |
| Audio | SCSP Step Granularity | 0 (default) to 5 |
| Media | CD Read Speed | 2x, 4x, 6x, 8x, 12x, 16x, 24x, 32x, Max (200x) |
| Media | Preload Disc to RAM | On/Off (discs up to an eighth of the device's memory; bigger ones are read ahead of the game) |
| Media | CD Block Low-Level Emulation | On/Off (default Off; needs the CD Block ROM; applies on content load; see [Accuracy options](#accuracy-options)) |
| Input | Gun Crosshair | Cross (default), Dot, Off |
| Input | Analog Stick Deadzone | 0% to 30% in 5% steps (default 15%) |
| Input | Trigger Deadzone | 0% to 30% in 5% steps (default 15%) |
| Input | Mouse Sensitivity | 5% to 200% in 5% steps (default 100%) |

## Project Structure

```
brimir/
  src/
    core/
      include/ymir/   Ymir hardware layer (verbatim upstream sync, except the SH-2 fork)
      include/brimir/ Brimir-specific additions
      src/ymir/       Ymir source files (verbatim, except the SH-2 fork)
    bridge/           CoreWrapper -- interface between emulator and frontends
      stv/            ST-V arcade board (ROM sets, BIOS selection, I/O, protection chip, state); STATUS.md
    libretro/         Libretro API implementation and core options
    jit/              SH-2 JIT library (experimental)
    gpu/              Vulkan GPU renderer (BRIMIR_VULKAN; shaders in gpu/shaders, regenerated with
                      cmake -P tools/shaders/build_shaders.cmake); gpu/gl: the OpenGL renderer (BRIMIR_OPENGL)
  include/         Public headers (libretro.h, CoreWrapper)
  resources/info/  Libretro core info file
  vendor/          Vendored dependencies
  tests/           Catch2 unit and regression tests
  tools/           Development utilities (brimir_bench headless frame benchmark; tools/android for the Android build)
  cmake/           CMake helper modules
```

## Dependencies

All dependencies are vendored in the `vendor/` directory:

- **fmt** -- Formatting library
- **mio** -- Memory-mapped I/O
- **concurrentqueue** -- Lock-free queue
- **xxHash** -- Fast hashing
- **lz4** -- Compression
- **libchdr** -- CHD disc format support (includes zlib, zstd, lzma)
- **LZMA SDK** -- reading ST-V ROM sets in `.7z` files (public domain)
- **dr_libs** -- MP3 decoding (dr_mp3) for CUE audio tracks
- **stb** -- Ogg Vorbis decoding (stb_vorbis) for CUE audio tracks
- **asmjit** -- x86-64 and ARM64 code generation for the SH-2 JIT (zlib license; x86-64 and ARM64 builds only)
- **volk** -- Vulkan function loader for the GPU renderer (MIT; `BRIMIR_VULKAN` builds only)
- **Vulkan-Headers** -- Khronos Vulkan C headers (Apache-2.0 or MIT; `BRIMIR_VULKAN` builds only)
- **libretro_vulkan.h** -- libretro Vulkan interface header from libretro-common, in `include/` (MIT)
- **OpenGL-Registry** -- Khronos `glcorearb.h` and `khrplatform.h` for the OpenGL renderer, in `vendor/OpenGL-Registry/` (MIT; `BRIMIR_OPENGL` builds only)

Upstream test suites, benchmarks and examples are not vendored.

## License

Licensed under the GNU General Public License v3.0 (GPL-3.0), the same license as Ymir. See [LICENSE](LICENSE). The licenses of the third-party code in Brimir (libraries, and code derived from MAME and others) are in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt); every download carries both files.

## Credits

Brimir is built on **[Ymir](https://github.com/StrikerX3/ymir)**, a cycle-accurate Sega Saturn emulator by **StrikerX3**. The hardware layer under `src/core/` is synced from upstream Ymir — all Saturn CPU, VDP, audio, and peripheral emulation is Ymir's work. The SH-2 files are a Brimir-maintained fork of Ymir's SH-2 with hooks for the SH-2 JIT, plus a read-only page-table accessor for the JIT in `ymir/sys/bus.hpp`; see `src/core/BRIMIR_FORK.md`. Apart from these, Brimir uses the hardware layer unmodified and wraps it in a libretro core, adding performance optimizations and frontend integration. Both projects are licensed under GPL.

VDP1 Exact Corners follows the SH-2 code with the vertex tracker of rmccune83's **[Mednafen fork](https://github.com/rmccune83/Mednafen-Fork)** (`src/ss/subpix.inc`, GPL-2.0-or-later), ported to this core in `src/core/src/ymir/hw/sh2/vertex_tracker.cpp`.

The ST-V support follows **[MAME](https://www.mamedev.org/)**, and some of its code is derived from MAME's: the 315-5881 decryption and decompression chip (`src/bridge/stv/stv_315_5881.cpp`/`.hpp`, from `src/mame/sega/315-5881_crypt.cpp`; BSD-3-Clause, copyright Andreas Naive, Olivier Galibert, David Haywood), the 315-5838 compression and encryption chip (`src/bridge/stv/stv_315_5838.cpp`/`.hpp`, from `src/mame/sega/315-5838_317-0229_comp.cpp`; BSD-3-Clause, copyright David Haywood, Samuel Neves, Peter Wilhelmsen, Morten Shearman Kirkegaard), the 93C46 serial EEPROM (`src/bridge/stv/stv_io.cpp`, from `src/devices/machine/eepromser.cpp`; BSD-3-Clause, copyright Aaron Giles) and the protection register handlers (`src/bridge/stv/stv_cartridge.cpp`, from `src/mame/sega/stv.cpp`; LGPL-2.1-or-later, copyright David Haywood, Angelo Salese, Olivier Galibert, Mariusz Wojcieszek, R. Belmont). The BSD-3-Clause notices are kept in those files' headers. Where the 315-5838's connection to the cartridge departs from MAME (which does not run Decathlete), it follows the behaviour of **[libretro-stv](https://github.com/beudbeud/libretro-stv)**, the Mednafen-based core that does; no code is taken from it. The game database (`stv_game_db.cpp`) transcribes the ROM lists and keys of MAME's `stv.cpp`, and the descrambling of DaeJeon! SanJeon SuJeon's cartridge (`stv_loader.cpp`) follows its `init_sanjeon` (the per-set default EEPROM images are read from the user's own ROM sets, not shipped). The ST-V BIOS and game ROMs are never part of Brimir.

## Contributing

Contributions are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md) for coding standards and the pull request process. Please make sure `ctest` passes and add tests for new behavior.
