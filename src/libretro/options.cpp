// Brimir - Core options implementation
// Copyright (C) 2025 coredds
// Licensed under GPL-3.0

#include "options.hpp"
#include <brimir/core_wrapper.hpp>
#include <algorithm>
#include <cstdlib>
#include <cstring>

#ifdef BRIMIR_GPU_RENDERER
// The GPU renderers this build has, as the texts name them (D12; plan 4c decision 1)
#if defined(BRIMIR_VULKAN) && defined(BRIMIR_OPENGL)
#define BRIMIR_RENDERER_CHOICE "Renderer = Vulkan or OpenGL"
#define BRIMIR_RENDERERS_USING "the GPU renderers (Renderer = Vulkan or OpenGL)"
#define BRIMIR_NATIVE_OUTPUTS "the copy-only and draw-only outputs"
#elif defined(BRIMIR_VULKAN)
#define BRIMIR_RENDERER_CHOICE "Renderer = Vulkan"
#define BRIMIR_RENDERERS_USING "the Vulkan renderer (Renderer = Vulkan)"
#define BRIMIR_NATIVE_OUTPUTS "the copy-only output"
#else
#define BRIMIR_RENDERER_CHOICE "Renderer = OpenGL"
#define BRIMIR_RENDERERS_USING "the OpenGL renderer (Renderer = OpenGL)"
#define BRIMIR_NATIVE_OUTPUTS "the draw-only output"
#endif
#endif

// Core option definitions using libretro API v2
static struct retro_core_option_v2_category option_cats[] = {
    {
        "system",
        "System Settings",
        "Configure BIOS and region settings"
    },
    {
        "video",
        "Video Settings",
        "Configure video output options"
    },
    {
        "audio",
        "Audio Settings",
        "Configure audio quality and emulation"
    },
    {
        "media",
        "Media Settings",
        "Configure CD-ROM and disc loading"
    },
    {
        "input",
        "Input Settings",
        "Configure controllers and the light gun"
    },
    { nullptr, nullptr, nullptr }
};

static struct retro_core_option_v2_definition option_defs[] = {
    {
        "brimir_bios",
        "BIOS Selection",
        nullptr,
        "Select which BIOS file to use. Auto uses a BIOS of the disc's region (discs for Japan/Asia only: Japanese; others: US/EU), else any BIOS found.",
        nullptr,
        "system",
        {
            { "auto", "Auto-detect" },
            { "jp_101", "JP v1.01 (Sega Saturn BIOS v1.01 (JAP).bin)" },
            { "jp_100", "JP v1.00 (Sega Saturn BIOS v1.00 (JAP).bin)" },
            { "us_101", "JP v1.01 (sega_101.bin)" },
            { "us_100", "US v1.00 (mpr-17933.bin)" },
            { "eu_100", "JP v1.00 (sega_100.bin)" },
            { "eu_alt", "EU (Sega Saturn BIOS (EUR).bin)" },
            { nullptr, nullptr }
        },
        "auto"
    },
#ifdef BRIMIR_GPU_RENDERER
    {
        // Read once at content load (retro_load_game), like brimir_bios. One value per API this build has.
        "brimir_renderer",
        "Renderer (restart required)",
        nullptr,
        "Software draws every frame on the CPU. "
#ifdef BRIMIR_VULKAN
        "Vulkan draws VDP1 (polygons and sprites) and VDP2 (backgrounds) on the GPU and enables Internal Resolution. "
        "Needs the frontend's vulkan video driver and a Vulkan 1.2 GPU (older ones get software frames through a "
        "plain copy). "
#endif
#ifdef BRIMIR_OPENGL
        "OpenGL draws VDP1 (polygons and sprites) and VDP2 (backgrounds) on the GPU and enables Internal Resolution. "
        "Needs RetroArch's glcore video driver (the gl driver is accepted too) and an OpenGL 4.3 GPU (if the driver "
        "gives the core OpenGL 3.3 to 4.2, it shows software frames). "
#endif
        "The core never switches video drivers: with a driver that does not match, it runs the software renderer. "
        "Applies when content is loaded.",
        nullptr,
        "video",
        {
            { "software", "Software" },
#ifdef BRIMIR_VULKAN
            { "vulkan", "Vulkan" },
#endif
#ifdef BRIMIR_OPENGL
            { "opengl", "OpenGL" },
#endif
            { nullptr, nullptr }
        },
        "software"
    },
#endif
#ifdef BRIMIR_GPU_RENDERER
    {
        // Live: applies at the next frame (libretro.cpp, VulkanOutput::SetInternalScale, GlOutput::SetInternalScale).
        "brimir_internal_resolution",
        "Internal Resolution",
        nullptr,
        "Renders at a multiple of the Saturn resolution: backgrounds (VDP2) always, rotating and zoomed ones getting "
        "sharper, and polygons and sprites (VDP1) when VDP1 Upscaling is on. Used by " BRIMIR_RENDERERS_USING "; "
        "ignored by the software renderer and by " BRIMIR_NATIVE_OUTPUTS ". Applies immediately."
#if defined(__ANDROID__)
        " 2x is new on Android and may not work on every GPU: an older version froze a Samsung Galaxy A56. Save first, and "
        "go back to 1x if the device freezes."
#else
        " 3x and 4x of high-resolution modes exceed 1080p."
#endif
        ,
        nullptr,
        "video",
        {
            { "1", "1x (Native)" },
            { "2", "2x" },
#if !defined(__ANDROID__)
            { "3", "3x" },
            { "4", "4x" },
#endif
            { nullptr, nullptr }
        },
        "1"
    },
    {
        // Live: applies at the next frame, like brimir_internal_resolution (VulkanOutput::SetVdp1Upscaling,
        // GlOutput::SetVdp1Upscaling).
        "brimir_vdp1_upscaling",
        "VDP1 Upscaling",
        nullptr,
        "Draws polygons and sprites (VDP1) at the internal resolution: smoother 3D edges and distant/shrunk "
        "textures (magnified textures stay blocky and unscaled 2D sprites look as at native resolution). "
        "Disable it for a game that shows artefacts (gaps, seams or misplaced lines) at higher internal resolutions; "
        "sprites then stay at native resolution. Only used with " BRIMIR_RENDERER_CHOICE " at Internal Resolution 2x "
        "or more. Applies immediately.",
        nullptr,
        "video",
        {
            { "enabled", "Enabled" },
            { "disabled", "Disabled" },
            { nullptr, nullptr }
        },
        "enabled"
    },
    {
        // Live: applies at the next frame, like brimir_internal_resolution (VulkanOutput::SetVdp1CrackFill,
        // GlOutput::SetVdp1CrackFill).
        "brimir_vdp1_crack_fill",
        "VDP1 Crack Fill (Experimental)",
        nullptr,
        "Experimental. Closes the thin see-through gaps between polygons at higher internal resolutions. Only used "
        "with VDP1 Upscaling at Internal Resolution 2x or more. Uses more video memory (up to 64 MB at 4x). Applies "
        "immediately.",
        nullptr,
        "video",
        {
            { "disabled", "Disabled" },
            { "enabled", "Enabled" },
            { nullptr, nullptr }
        },
        "disabled"
    },
    {
        // Live: applies at the next frame (libretro.cpp, sync_vertex_tracking).
        "brimir_vdp1_exact_corners",
        "VDP1 Exact Corners (Experimental, Heavy)",
        nullptr,
        "Experimental. Recovers the precision games lose when they round polygon corners: 3D shakes less and distant "
        "objects are clearer. Needs a fast CPU. Works best with VDP1 Crack Fill. Only used with VDP1 Upscaling at "
        "Internal Resolution 2x or more. Has no effect with SH-2 JIT. Applies immediately.",
        nullptr,
        "video",
        {
            { "disabled", "Disabled" },
            { "enabled", "Enabled" },
            { nullptr, nullptr }
        },
        "disabled"
    },
#endif
    {
        "brimir_deinterlacing",
        "Deinterlacing",
        nullptr,
        "Enable deinterlacing for interlaced video modes. Many games use interlaced high-res modes for menus. "
        "Uses optimized single-field rendering for 60 FPS with no scanlines. "
        "Disable only for progressive-only games to skip post-processing. "
        "OFF turns deinterlacing off whatever Deinterlacing Mode is set to.",
        nullptr,
        "video",
        {
            { "disabled", "OFF" },
            { "enabled", "ON" },
            { nullptr, nullptr }
        },
        "enabled"
    },
    {
        "brimir_deinterlace_mode",
        "Deinterlacing Mode",
        nullptr,
        "Bob, Weave, Blend and Current currently behave the same: the frame is fully deinterlaced. "
        "None: No deinterlacing (native interlaced output), same as turning Deinterlacing OFF. "
        "Only used while Deinterlacing is ON.",
        nullptr,
        "video",
        {
            { "bob", "Bob" },
            { "weave", "Weave" },
            { "blend", "Blend" },
            { "current", "Current" },
            { "none", "None" },
            { nullptr, nullptr }
        },
        "bob"
    },
    {
        "brimir_threaded_vdp1",
        "Threaded VDP1 Rendering",
        nullptr,
        "Run VDP1 rendering on a separate worker thread. "
        "Disabling can improve stability with save states at the cost of performance.",
        nullptr,
        "video",
        {
            { "enabled", "ON" },
            { "disabled", "OFF" },
            { nullptr, nullptr }
        },
        "enabled"
    },
    {
        "brimir_threaded_vdp2",
        "Threaded VDP2 Rendering",
        nullptr,
        "Run VDP2 rendering on a separate worker thread. "
        "Disabling can improve stability with save states at the cost of performance.",
        nullptr,
        "video",
        {
            { "enabled", "ON" },
            { "disabled", "OFF" },
            { nullptr, nullptr }
        },
        "enabled"
    },
    {
        "brimir_autodetect_region",
        "Auto-Detect Region from Disc",
        nullptr,
        "Automatically set console region based on loaded game disc. "
        "When enabled, the Console Region setting is overridden by the disc's region code.",
        nullptr,
        "system",
        {
            { "disabled", "OFF" },
            { "enabled", "ON" },
            { nullptr, nullptr }
        },
        "enabled"
    },
    {
        // Read once at content load (retro_load_game), like brimir_bios.
        "brimir_rtc_mode",
        "RTC Mode",
        nullptr,
        "How the Saturn's clock keeps time. Virtual: the clock runs with the emulated time only, so save states, "
        "run-ahead, rewind and netplay stay exact; it starts at your computer's local time and continues from the "
        "saved clock (one per BIOS region, in the system folder) on later sessions. Host: the clock follows your "
        "computer's clock. Applies when content is loaded.",
        nullptr,
        "system",
        {
            { "virtual", "Virtual" },
            { "host", "Host" },
            { nullptr, nullptr }
        },
        "virtual"
    },
    {
        // Read once at content load (retro_load_game), like brimir_rtc_mode.
        "brimir_cartridge",
        "Cartridge",
        nullptr,
        "The cartridge in the Saturn's cartridge slot. Auto: the one the game needs (1 MB or 4 MB RAM for the games "
        "that use it, the ROM cartridge for The King of Fighters '95 and Ultraman, backup memory for the games that "
        "save to it), none for other games. Backup memory is a 4 Mbit cartridge saved to <game>.bcr in the save "
        "folder (the same file as Beetle Saturn's). The ROM cartridges need their dumps in the system folder: "
        "mpr-18811-mx.ic1 (The King of Fighters '95) and mpr-19367-mx.ic1 (Ultraman); without one, the game starts "
        "without the cartridge. Applies when content is loaded.",
        nullptr,
        "system",
        {
            { "auto", "Auto" },
            { "none", "None" },
            { "dram_1mb", "1 MB RAM" },
            { "dram_4mb", "4 MB RAM" },
            { "backup", "Backup Memory" },
            { "rom_kof95", "The King of Fighters '95 ROM" },
            { "rom_ultraman", "Ultraman ROM" },
            { nullptr, nullptr }
        },
        "auto"
    },
    {
        // Read once at content load (retro_load_game), like brimir_cartridge.
        "brimir_sh2_cache",
        "SH-2 Cache Emulation",
        nullptr,
        "Emulates the SH-2 CPUs' caches. Most games do not need it; it costs some speed. Games known to need it "
        "(Astal, Dark Savior, Waku Waku 7 and others in Ymir's game database) always get it. The SH-2 JIT is not "
        "used while it is active. Applies when content is loaded.",
        nullptr,
        "system",
        {
            { "disabled", "OFF" },
            { "enabled", "ON" },
            { nullptr, nullptr }
        },
        "disabled"
    },
    {
        // Read once at content load (retro_load_game), like brimir_cartridge.
        "brimir_cdblock_lle",
        "CD Block Low-Level Emulation",
        nullptr,
        "Emulates the CD Block's own SH-1 processor running its firmware instead of emulating its commands. Slower, "
        "and a work in progress in Ymir. Needs the CD Block ROM (64 KiB) in the system folder as cdb106.bin, "
        "cdb105.bin or cdb104.bin; without it the CD Block stays high-level. Save states record the mode: a "
        "high-level state switches the session to high-level, a low-level state needs this option and the same ROM. "
        "Applies when content is loaded.",
        nullptr,
        "media",
        {
            { "disabled", "OFF" },
            { "enabled", "ON" },
            { nullptr, nullptr }
        },
        "disabled"
    },
    {
        // Live: SCSP::SetStepGranularity switches between steps while running.
        "brimir_scsp_granularity",
        "SCSP Step Granularity",
        nullptr,
        "How finely the sound processor (SCSP) is stepped against the CPUs: 0 steps one sample (32 slots) at a time, "
        "5 one slot at a time. Higher values are more accurate for games that time the sound hardware closely, and "
        "slower. Applies immediately.",
        nullptr,
        "audio",
        {
            { "0", "0 (32 slots, default)" },
            { "1", "1 (16 slots)" },
            { "2", "2 (8 slots)" },
            { "3", "3 (4 slots)" },
            { "4", "4 (2 slots)" },
            { "5", "5 (1 slot)" },
            { nullptr, nullptr }
        },
        "0"
    },
    {
        // Live: SCSP::EnableThreading switches while running.
        "brimir_threaded_scsp",
        "Threaded Sound (SCSP)",
        nullptr,
        "Run the sound processor (SCSP) on a separate worker thread. Makes many games faster on slow devices. Games "
        "whose sound program interrupts the main CPUs, such as Virtua Fighter 2, run as without it. No effect with an "
        "SCSP Step Granularity above 0. Applies immediately.",
        nullptr,
        "audio",
        {
            { "disabled", "OFF" },
            { "enabled", "ON" },
            { nullptr, nullptr }
        },
        "disabled"
    },
    {
        "brimir_audio_interpolation",
        "Audio Interpolation",
        nullptr,
        "Sample interpolation method. Linear is hardware accurate. "
        "Nearest Neighbor is faster but introduces aliasing.",
        nullptr,
        "audio",
        {
            { "linear", "Linear" },
            { "nearest", "Nearest" },
            { nullptr, nullptr }
        },
        "linear"
    },
    {
        "brimir_audio_volume",
        "Audio Volume",
        nullptr,
        "Audio output volume as a percentage. 100% is unchanged, lower values reduce volume, higher values amplify.",
        nullptr,
        "audio",
        {
            { "0", "0%" },
            { "25", "25%" },
            { "50", "50%" },
            { "75", "75%" },
            { "100", "100%" },
            { "125", "125%" },
            { "150", "150%" },
            { "175", "175%" },
            { "200", "200%" },
            { nullptr, nullptr }
        },
        "100"
    },
    {
        "brimir_rotation",
        "Screen Rotation (TATE)",
        nullptr,
        "Rotate the screen for vertical (TATE) arcade games. Auto follows the game: vertical ST-V games "
        "are turned upright and Saturn games are never rotated. The other values override it for any game: "
        "90° and 270° are for vertical shooters like Battle Garegga, Dodonpachi, Radiant Silvergun.",
        nullptr,
        "video",
        {
            { "auto", "Auto" },
            { "0", "None" },
            { "90", "90\u00B0" },
            { "180", "180\u00B0" },
            { "270", "270\u00B0" },
            { nullptr, nullptr }
        },
        "auto"
    },
    {
        "brimir_widescreen_hack",
        "Widescreen Hack",
        nullptr,
        "Anamorphic 16:9 widescreen for the 18 games (36 releases) that have a widescreen code (Sega Rally "
        "Championship, Panzer Dragoon, Last Bronx, Virtual-On, Quake and 13 more), from the collection on "
        "SegaXtreme by Esppiral, paul_met and privateye. The game draws a wider view and the picture is shown at "
        "16:9 (Aspect Ratio Auto); 2D screens, menus and videos are stretched. Applies once the game has started. "
        "Other games are not affected. Codes for Sega Rally Championship, Last Bronx and Panzer Dragoon (USA) were "
        "tested here; the others are applied as published.",
        nullptr,
        "video",
        {
            { "disabled", "Disabled" },
            { "enabled", "Enabled" },
            { nullptr, nullptr }
        },
        "disabled"
    },
    {
        "brimir_aspect_ratio",
        "Aspect Ratio",
        nullptr,
        "Aspect ratio of the picture. Auto: 16:9 while the Widescreen Hack applies to the game, 4:3 otherwise. "
        "16:9 is for disc images patched for widescreen.",
        nullptr,
        "video",
        {
            { "auto", "Auto" },
            { "4:3", "4:3" },
            { "16:9", "16:9" },
            { nullptr, nullptr }
        },
        "auto"
    },
    {
        "brimir_overscan",
        "Overscan Crop",
        nullptr,
        "Crop overscan edges from the video output. "
        "Small cuts ~16px, Medium ~32px, Large ~48px from each edge.",
        nullptr,
        "video",
        {
            { "0", "None" },
            { "1", "Small (~16px)" },
            { "2", "Medium (~32px)" },
            { "3", "Large (~48px)" },
            { nullptr, nullptr }
        },
        "0"
    },
    {
        "brimir_cd_speed",
        "CD Read Speed",
        nullptr,
        "CD-ROM read speed multiplier. Higher values reduce loading times but may break some games. "
        "2x matches real hardware.",
        nullptr,
        "media",
        {
            { "2", "2x" },
            { "4", "4x" },
            { "6", "6x" },
            { "8", "8x" },
            { "12", "12x" },
            { "16", "16x" },
            { "24", "24x" },
            { "32", "32x" },
            { "200", "Max (200x)" },
            { nullptr, nullptr }
        },
        "2"
    },
    {
        "brimir_cd_preload",
        "Preload Disc to RAM",
        nullptr,
        "Copy the disc image into memory in the background while the game starts, if it is no bigger than an eighth of "
        "this device's memory. The game then never waits for slow storage. OFF uses less memory: the core still reads "
        "about two seconds ahead of the game. A change applies to the next disc loaded.",
        nullptr,
        "media",
        {
            { "enabled", "ON" },
            { "disabled", "OFF" },
            { nullptr, nullptr }
        },
        "enabled"
    },
    {
        "brimir_sh2_overclock",
        "SH-2 CPU Clock",
        nullptr,
        "Clock speed of the dual SH-2 CPUs. 100% matches real hardware. "
        "Above 100% reduces in-game slowdown in demanding games (Panzer Dragoon Saga, Burning Rangers, Sonic R, "
        "Tomb Raider). Below 100% lowers the load on your device in games with time to spare, but demanding scenes "
        "slow down in game; it gains less with the SH-2 JIT. Values other than 100% may cause issues in some titles. "
        "Applies immediately.",
        nullptr,
        "system",
        {
            { "50", "50%" },
            { "60", "60%" },
            { "70", "70%" },
            { "80", "80%" },
            { "90", "90%" },
            { "100", "100% (Stock)" },
            { "125", "125%" },
            { "150", "150%" },
            { "175", "175%" },
            { "200", "200%" },
            { "250", "250%" },
            { "300", "300%" },
            { nullptr, nullptr }
        },
        "100"
    },
    {
        "brimir_sh2_jit",
        "SH-2 JIT (Experimental)",
        nullptr,
#if BRIMIR_JIT_HAS_A64
        "Experimental. Runs the Saturn's two main CPUs (SH-2) as native ARM code, which needs less CPU time and gives "
        "exactly the same results as the interpreter. Games that need SH-2 cache emulation (Astal and others) do not "
        "use it. Applies immediately.",
#else
        "Experimental. Run the SH-2 CPUs through the JIT. It compiles all SH-2 instructions except "
        "exception entry/return and SLEEP to native code on x86-64 (through an IR interpreter on "
        "other CPUs) and is validated to produce exactly the interpreter's results. It is currently "
        "slower than the interpreter in most games (on x86-64 too) and can stutter (frame spikes) "
        "while a game loads a lot of new code. For testing only; leave it off for play. Not "
        "used while SH-2 cache emulation is active.",
#endif
        nullptr,
        "system",
        {
            { "disabled", "OFF" },
            { "enabled", "ON" },
            { nullptr, nullptr }
        },
        "disabled"
    },
    {
        "brimir_sh2_jit_compile_thread",
        "SH-2 JIT Compile Thread (Experimental)",
        nullptr,
        "Compile new SH-2 JIT code on one extra thread when the CPU has at least 4 threads, "
        "instead of on the emulation thread. This removes most of the stutter caused by "
        "compiling, but not all: a game that loads a lot of new code at once can still drop "
        "frames while the JIT decodes it. OFF compiles on the emulation thread. Only used by the "
        "x86-64 JIT, and only while SH-2 JIT is ON.",
        nullptr,
        "system",
        {
            { "auto", "Auto" },
            { "disabled", "OFF" },
            { nullptr, nullptr }
        },
        "auto"
    },
    {
        // Live: the next shown frame (libretro.cpp, update_crosshairs).
        "brimir_gun_crosshair",
        "Gun Crosshair",
        nullptr,
        "The crosshair shown where a Virtua Gun aims (red for port 1, blue for port 2). Drawn on the shown frame "
        "only: the game does not see it. Off hides it (with a real light gun, or for games that draw their own). "
        "Applies immediately.",
        nullptr,
        "input",
        {
            { "cross", "Cross" },
            { "dot", "Dot" },
            { "off", "Off" },
            { nullptr, nullptr }
        },
        "cross"
    },
    {
        // Live: the next frame's input (libretro.cpp, CoreWrapper::SetInputSettings).
        "brimir_analog_deadzone",
        "Analog Stick Deadzone",
        nullptr,
        "Inner deadzone of the analog stick of the 3D Control Pad, Arcade Racer and Mission Stick device types, as a "
        "share of the stick's range: inside it the stick reads centred, beyond it the rest of the range is stretched "
        "to the full range (no jump at the edge). It adds to any deadzone set in the frontend's input settings. 0% "
        "reads the stick as reported. Applies immediately.",
        nullptr,
        "input",
        {
            { "0", "0%" },
            { "5", "5%" },
            { "10", "10%" },
            { "15", "15%" },
            { "20", "20%" },
            { "25", "25%" },
            { "30", "30%" },
            { nullptr, nullptr }
        },
        "15"
    },
    {
        // Live, like brimir_analog_deadzone.
        "brimir_trigger_deadzone",
        "Trigger Deadzone",
        nullptr,
        "Inner deadzone of the analog L and R triggers of the 3D Control Pad device type, as a share of their travel: "
        "a trigger pulled less reads released, the rest of the travel is stretched to the full range. It adds to any "
        "deadzone set in the frontend's input settings. 0% reads the triggers as reported. Applies immediately.",
        nullptr,
        "input",
        {
            { "0", "0%" },
            { "5", "5%" },
            { "10", "10%" },
            { "15", "15%" },
            { "20", "20%" },
            { "25", "25%" },
            { "30", "30%" },
            { nullptr, nullptr }
        },
        "15"
    },
    {
        // Live, like brimir_analog_deadzone.
        "brimir_mouse_sensitivity",
        "Mouse Sensitivity",
        nullptr,
        "Scales the movement of the Shuttle Mouse device type. Movement is kept until the game reads the mouse, so "
        "none is counted twice. Applies immediately.",
        nullptr,
        "input",
        {
            { "5", "5%" },     { "10", "10%" },   { "15", "15%" },   { "20", "20%" },   { "25", "25%" },
            { "30", "30%" },   { "35", "35%" },   { "40", "40%" },   { "45", "45%" },   { "50", "50%" },
            { "55", "55%" },   { "60", "60%" },   { "65", "65%" },   { "70", "70%" },   { "75", "75%" },
            { "80", "80%" },   { "85", "85%" },   { "90", "90%" },   { "95", "95%" },   { "100", "100%" },
            { "105", "105%" }, { "110", "110%" }, { "115", "115%" }, { "120", "120%" }, { "125", "125%" },
            { "130", "130%" }, { "135", "135%" }, { "140", "140%" }, { "145", "145%" }, { "150", "150%" },
            { "155", "155%" }, { "160", "160%" }, { "165", "165%" }, { "170", "170%" }, { "175", "175%" },
            { "180", "180%" }, { "185", "185%" }, { "190", "190%" }, { "195", "195%" }, { "200", "200%" },
            { nullptr, nullptr }
        },
        "100"
    },
    {
        // Live: the next frame (libretro.cpp, retro_run; CoreWrapper::ArmInputPull).
        "brimir_input_read_timing",
        "Input Read Timing",
        nullptr,
        "When the core takes the controllers' state from the frontend. When the Game Reads (default): at the game's "
        "first controller read in the frame, which most games make near the end of the frame, so the input it gets is a "
        "few milliseconds fresher (less input lag; the emulation is the same). It needs the frontend's input polling set "
        "to Late or Normal (RetroArch: Settings > Input > Polling Behavior). Frame Start: before each frame is emulated, "
        "as in 0.13 and earlier. Light guns and ST-V games always use Frame Start. Applies immediately.",
        nullptr,
        "input",
        {
            { "frame_start", "Frame Start" },
            { "game_read", "When the Game Reads" },
            { nullptr, nullptr }
        },
        "game_read"
    },
    {
        "brimir_profiling",
        "Performance Profiling",
        nullptr,
        "Log a performance breakdown every 300 frames. Enabled can be noisy.",
        nullptr,
        "system",
        {
            { "disabled", "OFF" },
            { "enabled", "ON" },
            { nullptr, nullptr }
        },
        "disabled"
    },
    { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, {{nullptr, nullptr}}, nullptr }
};

bool brimir_deinterlace_effective(const char* deinterlacing, const char* mode) {
    const bool enabled = deinterlacing && std::strcmp(deinterlacing, "enabled") == 0;
    const bool modeOff = mode && std::strcmp(mode, "none") == 0;
    return enabled && !modeOff;
}

bool brimir_update_deinterlace(BrimirDeinterlaceOptions& cache, const char* deinterlacing, const char* mode,
                               bool force, bool& effective) {
    const char* newDeinterlacing = deinterlacing ? deinterlacing : cache.deinterlacing.c_str();
    const char* newMode = mode ? mode : cache.mode.c_str();
    const bool changed = cache.deinterlacing != newDeinterlacing || cache.mode != newMode;
    cache.deinterlacing = newDeinterlacing;
    cache.mode = newMode;
    effective = brimir_deinterlace_effective(cache.deinterlacing.c_str(), cache.mode.c_str());
    return force || changed;
}

unsigned brimir_internal_resolution_scale(const char* value, bool android, unsigned* requested) {
    const int n = value ? std::atoi(value) : 1;
    const unsigned asked = n < 1 ? 1u : (n > 4 ? 4u : static_cast<unsigned>(n));
    if (requested) {
        *requested = asked;
    }
    return android ? std::min(asked, 2u) : asked;
}

std::string brimir_internal_resolution_cap_note(unsigned requested) {
    return "Internal resolution " + std::to_string(requested) +
           "x is not available on Android; using 2x";
}
const char* brimir_rotation_hint(const char* rotationOption, bool stv, int gameRotation) {
    if (!stv || gameRotation == 0 || rotationOption == nullptr || std::strcmp(rotationOption, "auto") == 0) {
        return nullptr;
    }
    // As CoreWrapper::SetRotation reads the value: anything but 90, 180 or 270 is no rotation
    int chosen = std::atoi(rotationOption);
    if (chosen != 90 && chosen != 180 && chosen != 270) {
        chosen = 0;
    }
    if (chosen == gameRotation) {
        return nullptr;
    }
    return "Vertical game: set Screen Rotation to Auto (Quick Menu > Core Options > Video Settings) to show it upright";
}
brimir::CoreWrapper::AspectRatioMode brimir_aspect_ratio_mode(const char* value) {
    using Mode = brimir::CoreWrapper::AspectRatioMode;
    if (value != nullptr && std::strcmp(value, "4:3") == 0) {
        return Mode::Standard;
    }
    if (value != nullptr && std::strcmp(value, "16:9") == 0) {
        return Mode::Wide;
    }
    return Mode::Auto;
}

brimir::CartridgeChoice brimir_cartridge_choice(const char* value) {
    using brimir::CartridgeChoice;
    static const struct {
        const char* value;
        CartridgeChoice choice;
    } kChoices[] = {
        { "none", CartridgeChoice::None },
        { "dram_1mb", CartridgeChoice::DRAM8Mbit },
        { "dram_4mb", CartridgeChoice::DRAM32Mbit },
        { "backup", CartridgeChoice::Backup },
        { "rom_kof95", CartridgeChoice::ROM_KOF95 },
        { "rom_ultraman", CartridgeChoice::ROM_Ultraman },
    };
    for (const auto& c : kChoices) {
        if (value && std::strcmp(value, c.value) == 0) {
            return c.choice;
        }
    }
    return CartridgeChoice::Auto;
}

namespace {

// A percentage option value: a multiple of 5 within [min, max], else the fallback (the option's default).
unsigned percent_value(const char* value, unsigned min, unsigned max, unsigned fallback) {
    if (value == nullptr || *value == '\0') {
        return fallback;
    }
    unsigned n = 0;
    for (const char* c = value; *c != '\0'; ++c) {
        if (*c < '0' || *c > '9' || n > max) {
            return fallback;
        }
        n = n * 10 + static_cast<unsigned>(*c - '0');
    }
    return n >= min && n <= max && n % 5 == 0 ? n : fallback;
}

} // namespace

brimir::InputSettings brimir_input_settings(const char* analog_deadzone, const char* trigger_deadzone,
                                            const char* mouse_sensitivity) {
    brimir::InputSettings settings;
    settings.analogDeadzone = percent_value(analog_deadzone, 0, 30, 15);
    settings.triggerDeadzone = percent_value(trigger_deadzone, 0, 30, 15);
    settings.mouseSensitivity = percent_value(mouse_sensitivity, 5, 200, 100);
    return settings;
}

const struct retro_core_options_v2* brimir_get_core_options_v2(void) {
    static struct retro_core_options_v2 options = {
        option_cats,
        option_defs
    };
    return &options;
}
