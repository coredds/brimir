// Brimir - Sega Saturn libretro core based on Ymir
// Copyright (C) 2025 coredds
// Licensed under GPL-3.0

#include "libretro.h"
#include "options.hpp"
#include "brimir/cheat_engine.hpp"
#include "brimir/core_wrapper.hpp"
#include "brimir/jit/a64_executor.hpp"
#include "brimir/jit/backend.hpp"
#include "brimir/lockstep.hpp"
#include "brimir/ram_view.hpp"
#include "hw_context_owner.hpp"
#include "device_report.hpp"

#ifdef BRIMIR_VULKAN
#include "libretro_vulkan.hpp"
#include <gpu/vdp/vulkan_vdp_renderer.hpp>
#endif

#ifdef BRIMIR_OPENGL
#include "libretro_gl.hpp"
#include <gpu/gl/gl_vdp_renderer.hpp>
#endif

#if BRIMIR_VDP1_PROBE
#include <ymir/hw/vdp/renderer/vdp1_probe.hpp>
#endif
#include <ymir/media/binary_reader/binary_reader_preload.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Libretro callbacks
static retro_log_printf_t log_cb = nullptr;
static retro_video_refresh_t video_cb = nullptr;
static retro_audio_sample_t audio_cb = nullptr;
static retro_audio_sample_batch_t audio_batch_cb = nullptr;
static retro_input_poll_t input_poll_cb = nullptr;
static retro_input_state_t input_state_cb = nullptr;
static retro_environment_t environ_cb = nullptr;

// Core instance
static std::unique_ptr<brimir::CoreWrapper> g_core;

// Guards any libretro API call that inspects or mutates core state.
// This protects against frontends that dispatch save/load/reset while the
// core thread is still running a frame (RetroArch normally serializes these,
// but the lock makes the core safe either way).
static std::recursive_mutex g_coreMutex;

// Beetle-compatible work RAM view (brimir/ram_view.hpp): RETRO_MEMORY_SYSTEM_RAM and the memory map point into it, so
// achievement sets and RetroArch cheats authored on Beetle Saturn read and write the same bytes. Its address never
// changes (the frontend keeps the pointers). Order in retro_run: apply_ram_view_writes, apply_cheats, RunFrame,
// publish_ram_view.
static brimir::RamView g_ramView;

// Action Replay codes from retro_cheat_set (brimir/cheat_engine.hpp). Frontend state: not in save states, cleared by
// retro_cheat_reset and when the content is unloaded.
static brimir::CheatEngine g_cheats;

// Memory descriptors for achievements (rcheevos maps Saturn $000000/$100000 to 0x00200000/0x06000000) and RetroArch's
// cheats and memory viewer (which concatenate the RETRO_MEMDESC_SYSTEM_RAM descriptors in order: Low then High, the
// same offsets as RETRO_MEMORY_SYSTEM_RAM). Field order as in libretro.h (flags, ptr, offset, start, select,
// disconnect, len, addrspace). No save RAM descriptor: RetroArch reads and writes the .srm through
// retro_get_memory_data(RETRO_MEMORY_SAVE_RAM), and the backup RAM is not at a work RAM address.
static struct retro_memory_descriptor g_memdesc[] = {
    { RETRO_MEMDESC_SYSTEM_RAM, nullptr, 0, 0x00200000, 0, 0, brimir::RamView::kHalfSize, "WRAML" },
    { RETRO_MEMDESC_SYSTEM_RAM, nullptr, 0, 0x06000000, 0, 0, brimir::RamView::kHalfSize, "WRAMH" },
};
static const unsigned g_memdesc_count = sizeof(g_memdesc) / sizeof(g_memdesc[0]);

// A session without content (retro_load_game(NULL): the BIOS on its own) exposes no save RAM, so the frontend neither
// loads nor writes a .srm for it (RetroArch would name it after the core, Brimir.srm). Nothing in such a session uses
// one: the core copies the .srm into the emulated backup RAM only for a game, and the BIOS keeps its settings
// (language, clock) in the SMPC file (brimir_saturn_rtc_*.smpc). The BIOS's data management screen works on a formatted
// in-memory backup RAM that is not saved. Set by every retro_load_game.
static bool g_noContentSession = false;

// Whether the frontend supports RETRO_DEVICE_ID_JOYPAD_MASK (single-call input read)
static bool g_input_bitmask_supported = false;

// Controller ports (brimir/peripheral_input.hpp): the device type of each port (retro_set_controller_port_device), kept
// across content and applied to the core when it exists.
// The input descriptors set last are an ST-V game's (set_input_descriptors)
static bool g_stvDescriptorsActive = false;
static brimir::PeripheralKind g_portKinds[2] = {brimir::PeripheralKind::ControlPad, brimir::PeripheralKind::ControlPad};

// Per-content frame state. Reset on load/unload so a new game always triggers
// RETRO_ENVIRONMENT_SET_GEOMETRY on its first frame, even at the same resolution.
static unsigned int g_lastWidth = 0;
static unsigned int g_lastHeight = 0;
static float g_lastAspect = 0.0f; // the aspect ratio last reported: it turns with the effective rotation
static size_t g_profileFrameCount = 0;

static void reset_frame_state(void);

// The device report (device_report.hpp): logged once per content load, at the end of the first retro_run, when the
// renderer is final (after context_reset, and after a driver reinit inside that run). g_deviceReport collects the GPU
// and the fallback reason as the content load and the context callbacks decide them.
static brimir::libretro::DeviceReport g_deviceReport;
static bool g_deviceReportLogged = false;

// Largest frame the core reports (SET_GEOMETRY ignores max_*; changing them through SET_SYSTEM_AV_INFO reinits the
// frontend's video driver, so they are fixed per content).
static constexpr unsigned kMaxWidth = 704;
static constexpr unsigned kMaxHeight = 512;

#ifdef BRIMIR_VULKAN
// Vulkan frame output (brimir_renderer = vulkan, src/libretro/libretro_vulkan.cpp). g_vulkanRequested: the frontend
// accepted SET_HW_RENDER for the loaded content. The output is live between context_reset and context_destroy;
// the frontend calls both after retro_load_game, possibly from inside other libretro calls (driver reinit).
static bool g_vulkanRequested = false;
static std::unique_ptr<brimir::libretro::VulkanOutput> g_vulkanOutput;
static bool g_vulkanPresentErrorLogged = false;
// The Vulkan VDP renderer (VDP2 on the GPU) could not be installed or attached on the current context: software
// renderer until the next context_reset.
static bool g_vulkanRendererFailed = false;
// Declared at content load whenever Vulkan is requested, whatever brimir_internal_resolution is: 704 x 4 (the largest
// frame at 4x), square so a 90/270 rotation fits. A later change of the option is then a base-size change only
// (SET_GEOMETRY); a larger maximum would need SET_SYSTEM_AV_INFO, which reinits the frontend's video driver.
static constexpr unsigned kVulkanMaxSize = 704 * 4;
#endif

#ifdef BRIMIR_OPENGL
// OpenGL frame output (brimir_renderer = opengl, src/libretro/libretro_gl.cpp), as the Vulkan one: g_glRequested: the
// frontend accepted SET_HW_RENDER for the loaded content; the output is live between context_reset and context_destroy.
// A content load chooses one API, so at most one of the two outputs exists.
static bool g_glRequested = false;
static std::unique_ptr<brimir::libretro::GlOutput> g_glOutput;
static bool g_glPresentErrorLogged = false;
// The OpenGL VDP renderer could not be installed or attached on the current context, or was dropped there (a failed
// fence wait): software renderer until the next context_reset.
static bool g_glRendererFailed = false;
// Declared at content load whenever OpenGL is requested, whatever brimir_internal_resolution is: 704 x 4 (the largest
// frame at 4x), square so a 90/270 rotation fits. A later change of the option is then a base-size change only
// (SET_GEOMETRY); a larger maximum would need SET_SYSTEM_AV_INFO, which reinits the frontend's video driver.
static constexpr unsigned kGlMaxSize = 704 * 4;
#endif

#ifdef BRIMIR_GPU_RENDERER
// This copy of the library's token in the process-wide hardware context claim (hw_context_owner.hpp): claimed while
// g_vulkanRequested or g_glRequested, also dropped when the library is unloaded without retro_deinit (a stale claim
// would make the next copy loaded into the process decline its own content).
static char g_hwContextToken;
static struct HwContextReleaseAtUnload {
    ~HwContextReleaseAtUnload() { brimir::libretro::ReleaseHwContext(&g_hwContextToken); }
} g_hwContextReleaseAtUnload;
// Internal resolution of the last frame handed over (0: none yet), for the log line vkhost --hash-sample follows.
static unsigned g_presentedScale = 0;
// brimir_internal_resolution above 1 without a GPU VDP2 renderer has no effect: said once per content.
static bool g_internalResolutionNoopLogged = false;
// brimir_internal_resolution above 1 on Android is capped to 1x: said once per content.
static bool g_internalResolutionCapLogged = false;
// retro_load_game is applying the options before it knows whether a GPU renderer is requested.
static bool g_loadingContent = false;
// GPU work outside the frame submits (VDP1 on the GPU's sync submits) is allowed inside retro_run and the context
// callbacks only (VulkanOutput::SetGpuWorkAllowed, GlOutput::SetGpuWorkAllowed: pushed to whichever output exists);
// scopes nest (a driver reinit inside retro_run).
static bool g_gpuWorkAllowed = false;
class GpuWorkScope {
public:
    GpuWorkScope() : m_previous(g_gpuWorkAllowed) {
        g_gpuWorkAllowed = true;
        Apply();
    }
    ~GpuWorkScope() {
        g_gpuWorkAllowed = m_previous;
        Apply();
    }
    GpuWorkScope(const GpuWorkScope&) = delete;
    GpuWorkScope& operator=(const GpuWorkScope&) = delete;
    static void Apply() {
#ifdef BRIMIR_VULKAN
        if (g_vulkanOutput) {
            g_vulkanOutput->SetGpuWorkAllowed(g_gpuWorkAllowed);
        }
#endif
#ifdef BRIMIR_OPENGL
        if (g_glOutput) {
            g_glOutput->SetGpuWorkAllowed(g_gpuWorkAllowed);
        }
#endif
    }

private:
    bool m_previous;
};
#endif

// Work RAM Low and High (Saturn byte order, 1 MiB each), or false if the core has no Saturn.
static bool work_ram(uint8_t*& low, uint8_t*& high) {
    if (!g_core) {
        return false;
    }
    low = static_cast<uint8_t*>(g_core->GetSystemRAMRawPointer());
    high = static_cast<uint8_t*>(g_core->GetSystemRAMHighRawPointer());
    return low != nullptr && high != nullptr && g_core->GetSystemRAMSize() == brimir::RamView::kHalfSize &&
           g_core->GetSystemRAMHighSize() == brimir::RamView::kHalfSize;
}

// After a frame, a state load, a reset and a content load: the view shows the current work RAM, and bytes the
// frontend changed in it before are dropped.
static void publish_ram_view(void) {
    uint8_t* low = nullptr;
    uint8_t* high = nullptr;
    if (!work_ram(low, high)) {
        g_ramView.Clear();
        return;
    }
    g_ramView.Publish(std::span<const uint8_t, brimir::RamView::kHalfSize>(low, brimir::RamView::kHalfSize),
                      std::span<const uint8_t, brimir::RamView::kHalfSize>(high, brimir::RamView::kHalfSize));
}

// Before a frame: the bytes the frontend wrote into the view since the last publish (RetroArch cheats, memory editor,
// achievement tools) go into work RAM.
static void apply_ram_view_writes(void) {
    uint8_t* low = nullptr;
    uint8_t* high = nullptr;
    if (!work_ram(low, high)) {
        return;
    }
    g_ramView.ApplyFrontendWrites(std::span<uint8_t, brimir::RamView::kHalfSize>(low, brimir::RamView::kHalfSize),
                                  std::span<uint8_t, brimir::RamView::kHalfSize>(high, brimir::RamView::kHalfSize));
}

// Before a frame, after the frontend's writes: the enabled Action Replay cheats write work RAM, once the BIOS has
// started the game (a real Action Replay boots the disc without the BIOS boot animation, whose memory codes overwrite).
static void apply_cheats(void) {
    uint8_t* low = nullptr;
    uint8_t* high = nullptr;
    if (g_cheats.ActiveCount() == 0 || !g_core->CheatsMayApply() || !work_ram(low, high)) {
        return;
    }
    g_cheats.Apply(std::span<uint8_t, brimir::RamView::kHalfSize>(low, brimir::RamView::kHalfSize),
                   std::span<uint8_t, brimir::RamView::kHalfSize>(high, brimir::RamView::kHalfSize));
}

static void reset_frame_state(void) {
    g_lastWidth = 0;
    g_lastHeight = 0;
    g_lastAspect = 0.0f;
    g_profileFrameCount = 0;
    g_deviceReport = {};
    g_deviceReportLogged = false;
#ifdef BRIMIR_GPU_RENDERER
    g_presentedScale = 0;
    g_internalResolutionNoopLogged = false;
    g_internalResolutionCapLogged = false;
#endif
}

static unsigned max_geometry_width(void) {
#ifdef BRIMIR_VULKAN
    if (g_vulkanRequested) return kVulkanMaxSize;
#endif
#ifdef BRIMIR_OPENGL
    if (g_glRequested) return kGlMaxSize;
#endif
    return kMaxWidth;
}

static unsigned max_geometry_height(void) {
#ifdef BRIMIR_VULKAN
    if (g_vulkanRequested) return kVulkanMaxSize;
#endif
#ifdef BRIMIR_OPENGL
    if (g_glRequested) return kGlMaxSize;
#endif
    return kMaxHeight;
}

// SET_GEOMETRY when the frame size or the aspect ratio (4:3, 3:4 under a 90/270 effective rotation: a rotation option
// change, or content that is rotated or not under Auto) differs from what the frontend was last told. Display only.
static bool update_geometry(unsigned width, unsigned height) {
    const float aspect = g_core->GetDisplayAspectRatio();
    if (!environ_cb || (width == g_lastWidth && height == g_lastHeight && aspect == g_lastAspect)) {
        return false;
    }
    struct retro_game_geometry geo = {};
    geo.base_width = width;
    geo.base_height = height;
    geo.max_width = max_geometry_width();
    geo.max_height = max_geometry_height();
    geo.aspect_ratio = aspect;
    environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geo);
    g_lastWidth = width;
    g_lastHeight = height;
    g_lastAspect = aspect;
    return true;
}

// Helper function for logging
static void brimir_log(retro_log_level level, const char* fmt, ...) {
    if (!log_cb) return;
    
    char buffer[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    
    log_cb(level, "[Brimir] %s\n", buffer);
}

// Disk control callback forward declarations
static bool disk_set_eject_state(bool ejected);
static bool disk_get_eject_state(void);
static unsigned disk_get_image_index(void);
static bool disk_set_image_index(unsigned index);
static unsigned disk_get_num_images(void);
static bool disk_replace_image_index(unsigned index, const struct retro_game_info* info);
static bool disk_add_image_index(void);
static bool disk_set_initial_image(unsigned index, const char* path);
static bool disk_get_image_path(unsigned index, char* s, size_t len);
static bool disk_get_image_label(unsigned index, char* s, size_t len);


// Helper function to get option value
static const char* get_option_value(const char* key, const char* default_value = nullptr) {
    if (!environ_cb) return default_value;
    
    struct retro_variable var = { key, nullptr };
    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        return var.value;
    }
    return default_value;
}

// Cached core option values so Quick Menu changes can be applied live each frame.
// Defaults here must stay in sync with src/libretro/options.cpp for each key.
struct OptionCache {
    std::string audio_interp = "linear";
    std::string cd_speed = "2";
    std::string sh2_overclock = "100";
    std::string autodetect_region = "enabled";
    BrimirDeinterlaceOptions deinterlace;
    std::string audio_volume = "100";
    std::string rotation = "auto";
    // Live: the next frame (the hack) and the next shown frame (the aspect ratio).
    std::string widescreen_hack = "disabled";
    std::string aspect_ratio = "auto";
    std::string overscan = "0";
    std::string profiling = "disabled";
    std::string cd_preload = "enabled";
    std::string threaded_vdp1 = "enabled";
    std::string threaded_vdp2 = "enabled";
    std::string sh2_jit = "disabled";
    std::string sh2_jit_compile_thread = "auto";
    // Load-time only (read in retro_load_game); kept to report live changes.
    std::string renderer = "software";
    std::string rtc_mode = "virtual";
    std::string cartridge = "auto";
    std::string sh2_cache = "disabled";
    std::string cdblock_lle = "disabled";
    // Live: SCSP step granularity, and the SCSP on its own thread.
    std::string scsp_granularity = "0";
    std::string threaded_scsp = "disabled";
    // Live (the Vulkan or OpenGL VDP2 renderer only): applied at the next shown frame.
    std::string internal_resolution = "1";
    // Live (the Vulkan or OpenGL renderer with VDP1 on the GPU, internal resolution above 1): applied at the next shown
    // frame.
    std::string vdp1_upscaling = "enabled";
    // Live, as vdp1_upscaling.
    std::string vdp1_crack_fill = "disabled";
    // Live: applied before the next frame (sync_vertex_tracking).
    std::string vdp1_exact_corners = "disabled";
    // Live: the next shown frame.
    std::string gun_crosshair = "cross";
    // Live: the next frame's input (CoreWrapper::SetInputSettings).
    std::string analog_deadzone = "15";
    std::string trigger_deadzone = "15";
    std::string mouse_sensitivity = "100";
    // Live: the next frame (retro_run).
    std::string input_read_timing = "game_read";
} g_options;

// Light gun crosshairs of this frame (option brimir_gun_crosshair), drawn on the shown frame only.
static brimir::Crosshair g_crosshairs[2];
static unsigned g_crosshairCount = 0;

static brimir::CrosshairStyle crosshair_style(void) {
    if (g_options.gun_crosshair == "off") {
        return brimir::CrosshairStyle::Off;
    }
    return g_options.gun_crosshair == "dot" ? brimir::CrosshairStyle::Dot : brimir::CrosshairStyle::Cross;
}

static void update_crosshairs(const brimir::InputSnapshot (&inputs)[2]) {
    g_crosshairCount = 0;
    const brimir::CrosshairStyle style = crosshair_style();
    for (unsigned port = 0; port < 2; ++port) {
        if (style != brimir::CrosshairStyle::Off && g_portKinds[port] == brimir::PeripheralKind::VirtuaGun &&
            !inputs[port].gunOffscreen) {
            g_crosshairs[g_crosshairCount++] = { style, inputs[port].gunX, inputs[port].gunY,
                                                 brimir::kCrosshairColors[port] };
        }
    }
}

// The software frame with the crosshairs drawn on a copy (the core's frame stays as emulated), or the frame itself.
static std::vector<uint32_t> g_crosshairFrame;

static const void* frame_with_crosshairs(const void* fb, unsigned width, unsigned height, size_t& pitch) {
    if (g_crosshairCount == 0 || fb == nullptr || width == 0 || height == 0) {
        return fb;
    }
    g_crosshairFrame.resize(static_cast<size_t>(width) * height);
    for (unsigned y = 0; y < height; ++y) {
        std::memcpy(g_crosshairFrame.data() + static_cast<size_t>(y) * width,
                    static_cast<const uint8_t*>(fb) + y * pitch, static_cast<size_t>(width) * 4);
    }
    for (unsigned i = 0; i < g_crosshairCount; ++i) {
        brimir::DrawCrosshair(g_crosshairs[i], g_crosshairFrame.data(), width, height, width);
    }
    pitch = static_cast<size_t>(width) * 4;
    return g_crosshairFrame.data();
}

#ifdef BRIMIR_GPU_RENDERER
// The internal resolution that applies: the option's value, at most 2x on Android (an old option file, a core-option
// override or a netplay host's value above 2x is capped, said once per content).
static unsigned requested_internal_resolution(void) {
    unsigned asked = 1;
    const unsigned n = brimir_internal_resolution_scale(g_options.internal_resolution.c_str(), kBrimirAndroid, &asked);
    if (n < asked && !g_internalResolutionCapLogged) {
        g_internalResolutionCapLogged = true;
        brimir_log(RETRO_LOG_WARN, "%s", brimir_internal_resolution_cap_note(asked).c_str());
    }
    return n;
}

static void note_internal_resolution(void);

// brimir_vdp1_upscaling (VDP1 upscaling: VDP1 drawn at the internal resolution; Vulkan since GPU stage 3, OpenGL since
// stage 4b)
static bool vdp1_upscaling_requested(void) {
    return g_options.vdp1_upscaling != "disabled";
}

// brimir_vdp1_crack_fill (the thin gaps between upscaled polygons closed)
static bool vdp1_crack_fill_requested(void) {
    return g_options.vdp1_crack_fill == "enabled";
}

// brimir_vdp1_exact_corners: the core follows the SH-2s' calculations only while the GPU renderer can draw what that
// finds (VDP1 at 2x or more) and the interpreter runs. Each change of the state is logged.
enum class ExactCorners { Off, On, Jit, NoMemory };
static ExactCorners g_exactCorners = ExactCorners::Off;
static uint32_t g_exactCornersScale = 0; // the last frame's

// Call right before RunFrame, after the option and renderer changes.
static void sync_vertex_tracking(void) {
    const brimir::gpu::GpuVdpRendererCore* renderer = g_core->GetGpuRenderer();
    const uint32_t scale = renderer != nullptr ? renderer->Vdp1UpscaleScale() : 0;
    ExactCorners next = ExactCorners::Off;
    if (g_options.vdp1_exact_corners == "enabled" && scale >= 2) {
        next = g_core->IsSH2JitEnabled() && !g_core->IsSH2CacheEmulationActive() ? ExactCorners::Jit : ExactCorners::On;
        if (next == ExactCorners::On && g_exactCorners == ExactCorners::NoMemory && scale == g_exactCornersScale) {
            next = ExactCorners::NoMemory; // tried again when the option or the scale changes
        }
    }
    g_exactCornersScale = scale;
    const bool on = next == ExactCorners::On;
    if (on != g_core->IsVertexTrackingActive() && !g_core->SetVertexTracking(on)) {
        next = ExactCorners::NoMemory;
    }
    if (next == g_exactCorners) {
        return;
    }
    g_exactCorners = next;
    switch (next) {
    case ExactCorners::Off: brimir_log(RETRO_LOG_INFO, "VDP1 exact corners off"); break;
    case ExactCorners::On: brimir_log(RETRO_LOG_INFO, "VDP1 exact corners on"); break;
    case ExactCorners::Jit:
        brimir_log(RETRO_LOG_WARN, "VDP1 exact corners have no effect with the SH-2 JIT");
        break;
    case ExactCorners::NoMemory: brimir_log(RETRO_LOG_WARN, "VDP1 exact corners off: not enough memory"); break;
    }
}
#endif

// The SH-2 JIT is not used while SH-2 cache emulation is active (the option or the game database): logged once each
// time the two meet (a JIT change, or content loaded with the cache).
static bool g_jitCacheNoted = false;

static void note_jit_with_sh2_cache(void) {
    const bool conflict = g_core && g_core->IsSH2JitEnabled() && g_core->IsSH2CacheEmulationActive();
    if (conflict && !g_jitCacheNoted) {
        brimir_log(RETRO_LOG_INFO, "SH-2 JIT is not used while SH-2 cache emulation is active (option or game "
                                   "database): the SH-2s run in the interpreter");
    }
    g_jitCacheNoted = conflict;
}

// At the end of a game: whether the ARM64 JIT really ran native code (the system can refuse the memory for it).
static void log_a64_jit(void) {
    const brimir::jit::A64Executor* master = g_core->GetA64JitExecutor(true);
    const brimir::jit::A64Executor* slave = g_core->GetA64JitExecutor(false);
    if (master == nullptr || slave == nullptr) {
        return;
    }
    if (master->HasFailed() || slave->HasFailed()) {
        brimir_log(RETRO_LOG_WARN, "SH-2 JIT: no memory for native code, the SH-2s ran in the interpreter");
        return;
    }
    brimir_log(RETRO_LOG_INFO, "SH-2 JIT: %llu blocks compiled in %.0f ms",
               static_cast<unsigned long long>(master->GetStats().compiled + slave->GetStats().compiled),
               static_cast<double>(master->GetStats().compileNs + slave->GetStats().compileNs) / 1e6);
}

static void apply_core_options(bool force) {
    if (!g_core) return;

    auto apply = [force](const char* key, std::string& cached, auto setter) {
        const char* value = get_option_value(key, cached.c_str());
        if (force || cached != value) {
            cached = std::string(value);
            setter(value);
        }
    };

    apply("brimir_audio_interpolation",     g_options.audio_interp,     [](const char* v){ g_core->SetAudioInterpolation(v); });
    apply("brimir_cd_speed",                g_options.cd_speed,         [](const char* v){ g_core->SetCDReadSpeed(static_cast<uint8_t>(atoi(v))); });
    apply("brimir_sh2_overclock",           g_options.sh2_overclock,    [](const char* v){ g_core->SetSH2OverclockFactor(static_cast<uint32_t>(atoi(v))); });
    apply("brimir_autodetect_region",       g_options.autodetect_region,[](const char* v){ g_core->SetAutodetectRegion(strcmp(v, "enabled") == 0); });
    // Both options drive one flag, so it is derived from both values together.
    {
        const char* deinterlacing = get_option_value("brimir_deinterlacing", g_options.deinterlace.deinterlacing.c_str());
        const char* mode = get_option_value("brimir_deinterlace_mode", g_options.deinterlace.mode.c_str());
        bool effective = true;
        if (brimir_update_deinterlace(g_options.deinterlace, deinterlacing, mode, force, effective)) {
            g_core->SetDeinterlacing(effective);
        }
    }
    apply("brimir_audio_volume",            g_options.audio_volume,     [](const char* v){ g_core->SetAudioVolume(atoi(v)); });
    apply("brimir_rotation",                g_options.rotation,         [](const char* v){
        if (strcmp(v, "auto") == 0) {
            g_core->SetRotationAuto();
        } else {
            g_core->SetRotation(atoi(v));
        }
    });
    apply("brimir_widescreen_hack",         g_options.widescreen_hack,  [](const char* v){ g_core->SetWidescreenHack(strcmp(v, "enabled") == 0); });
    apply("brimir_aspect_ratio",            g_options.aspect_ratio,     [](const char* v){ g_core->SetAspectRatioMode(brimir_aspect_ratio_mode(v)); });
    apply("brimir_overscan",                g_options.overscan,         [](const char* v){
        int overscan = atoi(v);
        g_core->SetOverscanCrop(overscan * 16, overscan * 16);
    });
    apply("brimir_profiling",               g_options.profiling,        [](const char* v){ g_core->SetProfilingEnabled(strcmp(v, "enabled") == 0); });
    apply("brimir_cd_preload",              g_options.cd_preload,       [](const char* v){ g_core->SetDiscPreloadEnabled(strcmp(v, "enabled") == 0); });
    apply("brimir_threaded_vdp1",           g_options.threaded_vdp1,    [](const char* v){ g_core->SetThreadedVDP1(strcmp(v, "enabled") == 0); });
    apply("brimir_threaded_vdp2",           g_options.threaded_vdp2,    [](const char* v){ g_core->SetThreadedVDP2(strcmp(v, "enabled") == 0); });
    apply("brimir_sh2_jit_compile_thread",  g_options.sh2_jit_compile_thread, [](const char* v){ g_core->SetSH2JitCompileThread(strcmp(v, "disabled") != 0); });
    apply("brimir_sh2_jit",                 g_options.sh2_jit,          [](const char* v){
        const bool enable = strcmp(v, "enabled") == 0;
        if (enable || g_core->IsSH2JitEnabled()) {
            brimir_log(RETRO_LOG_INFO, "SH-2 JIT %s (%s)", enable ? "on" : "off",
                       brimir::jit::BackendName(g_core->GetSH2JitBackend()));
        }
        g_core->SetSH2JitEnabled(enable);
    });
    apply("brimir_gun_crosshair",           g_options.gun_crosshair,    [](const char*){}); // read per shown frame
    apply("brimir_input_read_timing",       g_options.input_read_timing, [](const char*){}); // read per frame
    // The three controller options form one setting, applied from all three cached values.
    const auto apply_input_settings = [](const char*) {
        g_core->SetInputSettings(brimir_input_settings(g_options.analog_deadzone.c_str(),
                                                       g_options.trigger_deadzone.c_str(),
                                                       g_options.mouse_sensitivity.c_str()));
    };
    apply("brimir_analog_deadzone",         g_options.analog_deadzone,  apply_input_settings);
    apply("brimir_trigger_deadzone",        g_options.trigger_deadzone, apply_input_settings);
    apply("brimir_mouse_sensitivity",       g_options.mouse_sensitivity, apply_input_settings);
    apply("brimir_scsp_granularity",        g_options.scsp_granularity, [](const char* v){ g_core->SetSCSPStepGranularity(static_cast<uint32_t>(atoi(v))); });
    apply("brimir_threaded_scsp",           g_options.threaded_scsp,    [](const char* v){ g_core->SetThreadedSCSP(strcmp(v, "enabled") == 0); });

    if (const std::string warning = g_core->TakeSH2JitWorkerWarning(); !warning.empty()) {
        brimir_log(RETRO_LOG_WARN, "%s", warning.c_str());
    }
    note_jit_with_sh2_cache();

    // The RTC mode is chosen at content load (retro_load_game); a live change only takes effect with the next content.
    if (!force) {
        const char* rtc_mode = get_option_value("brimir_rtc_mode", g_options.rtc_mode.c_str());
        if (g_options.rtc_mode != rtc_mode) {
            g_options.rtc_mode = rtc_mode;
            brimir_log(RETRO_LOG_INFO, "RTC mode '%s' applies when content is next loaded", rtc_mode);
        }
        const char* cartridge = get_option_value("brimir_cartridge", g_options.cartridge.c_str());
        if (g_options.cartridge != cartridge) {
            g_options.cartridge = cartridge;
            brimir_log(RETRO_LOG_INFO, "Cartridge '%s' applies when content is next loaded", cartridge);
        }
        const char* sh2_cache = get_option_value("brimir_sh2_cache", g_options.sh2_cache.c_str());
        if (g_options.sh2_cache != sh2_cache) {
            g_options.sh2_cache = sh2_cache;
            brimir_log(RETRO_LOG_INFO, "SH-2 cache emulation '%s' applies when content is next loaded", sh2_cache);
        }
        const char* cdblock_lle = get_option_value("brimir_cdblock_lle", g_options.cdblock_lle.c_str());
        if (g_options.cdblock_lle != cdblock_lle) {
            g_options.cdblock_lle = cdblock_lle;
            brimir_log(RETRO_LOG_INFO, "CD Block LLE '%s' applies when content is next loaded", cdblock_lle);
        }
    }

#ifdef BRIMIR_GPU_RENDERER
    // The renderer is chosen at content load; a live change only takes effect with the next content.
    if (!force) {
        const char* renderer = get_option_value("brimir_renderer", g_options.renderer.c_str());
        if (g_options.renderer != renderer) {
            g_options.renderer = renderer;
            brimir_log(RETRO_LOG_INFO, "Renderer '%s' applies when content is next loaded", renderer);
        }
    }
    apply("brimir_internal_resolution", g_options.internal_resolution, [](const char*) {
#ifdef BRIMIR_VULKAN
        if (g_vulkanOutput) {
            g_vulkanOutput->SetInternalScale(requested_internal_resolution());
        }
#endif
#ifdef BRIMIR_OPENGL
        if (g_glOutput) {
            g_glOutput->SetInternalScale(requested_internal_resolution());
        }
#endif
        note_internal_resolution();
    });
    apply("brimir_vdp1_upscaling", g_options.vdp1_upscaling, [](const char*) {
#ifdef BRIMIR_VULKAN
        if (g_vulkanOutput) {
            g_vulkanOutput->SetVdp1Upscaling(vdp1_upscaling_requested());
        }
#endif
#ifdef BRIMIR_OPENGL
        if (g_glOutput) {
            g_glOutput->SetVdp1Upscaling(vdp1_upscaling_requested());
        }
#endif
    });
    apply("brimir_vdp1_crack_fill", g_options.vdp1_crack_fill, [](const char*) {
#ifdef BRIMIR_VULKAN
        if (g_vulkanOutput) {
            g_vulkanOutput->SetVdp1CrackFill(vdp1_crack_fill_requested());
        }
#endif
#ifdef BRIMIR_OPENGL
        if (g_glOutput) {
            g_glOutput->SetVdp1CrackFill(vdp1_crack_fill_requested());
        }
#endif
    });
    apply("brimir_vdp1_exact_corners", g_options.vdp1_exact_corners, [](const char*) {}); // sync_vertex_tracking
#endif
}

#ifdef BRIMIR_VULKAN
static const char* vulkan_mode_name(brimir::libretro::VulkanOutputMode mode) {
    switch (mode) {
    case brimir::libretro::VulkanOutputMode::Compute: return "compute";
    case brimir::libretro::VulkanOutputMode::CopyOnly: return "copy-only";
    default: return "none";
    }
}
#endif

#ifdef BRIMIR_OPENGL
static const char* gl_mode_name(brimir::libretro::GlOutputMode mode) {
    switch (mode) {
    case brimir::libretro::GlOutputMode::Compute: return "compute";
    case brimir::libretro::GlOutputMode::DrawOnly: return "draw-only";
    default: return "none";
    }
}
#endif

#ifdef BRIMIR_GPU_RENDERER
// The bridge hands raw frames to the GPU only for a compute output (Vulkan's or OpenGL's); the copy-only and
// draw-only outputs upload the bridge's own converted frame, so the CPU path stays on. (While a GPU VDP renderer is
// installed the bridge gets no software frames at all: its frames stay on the device.)
static void sync_gpu_output(void) {
    bool compute = false;
#ifdef BRIMIR_VULKAN
    compute = compute || (g_vulkanOutput && g_vulkanOutput->Mode() == brimir::libretro::VulkanOutputMode::Compute);
#endif
#ifdef BRIMIR_OPENGL
    compute = compute || (g_glOutput && g_glOutput->Mode() == brimir::libretro::GlOutputMode::Compute);
#endif
    if (g_core && g_core->IsGpuOutputActive() != compute) {
        g_core->SetGpuOutputActive(compute);
    }
}

// Diagnostics: the environment variable BRIMIR_VDP2_PROBE is set (brimir_vkhost --probe; read once).
static bool vdp2_probe_requested(void) {
    static const bool requested = [] {
        const char* env = std::getenv("BRIMIR_VDP2_PROBE");
        return env != nullptr && *env != '\0' && std::strcmp(env, "0") != 0;
    }();
    return requested;
}

// Diagnostics: with BRIMIR_VDP2_PROBE set, the GPU VDP renderer (Vulkan or OpenGL) logs one debug line per VDP2 frame
// with the front half's feature counters and CPU time (and VDP1's times; its GPU time from timestamps). The OpenGL
// output also logs each shown frame's GPU time (GlOutput::SetFrameProbe, set where it is created).
static void set_vdp2_probe(brimir::gpu::GpuVdpRendererCore& renderer) {
    if (!vdp2_probe_requested()) {
        return;
    }
    renderer.FrameProbe = [](const brimir::gpu::vdp2::Vdp2FeatureCounters& f, double frontSeconds,
                             const brimir::gpu::GpuVdpRendererCore::Vdp1ProbeTimes& vdp1) {
        brimir_log(RETRO_LOG_DEBUG,
                   "VDP2 probe: batches %u arena %u copy %u mosaic %u vcell %u chardelay %u ddlinescroll %u "
                   "extcc %u shadow %u mesh %u crammodes %u front_us %.1f vdp1_front_us %.1f vdp1_record_us %.1f "
                   "vdp1_gpu_us %.1f",
                   f.batches, f.arenaBytes, f.copyBytes, f.mosaicLines, f.vcellLines, f.charPatDelayLines,
                   f.ddLineScrollLines, f.extendedCCLines, f.shadowLines, f.meshSlices, f.cramModeMask,
                   frontSeconds * 1e6, vdp1.frontSeconds * 1e6, vdp1.recordSeconds * 1e6, vdp1.gpuSeconds * 1e6);
    };
}

// VDP1 runs on the GPU whenever a GPU VDP renderer is attached (Vulkan since GPU stage 2, OpenGL since stage 3); the
// debug override BRIMIR_VDP1_GPU=0 (brimir_vkhost --software-vdp1) keeps it in software inside the renderer, as in
// Vulkan's stage 1 and OpenGL's stage 2 (also the fallback when the VDP1 back half cannot be created, and VDP1 while
// the renderer is detached).
static bool vdp1_mode_requested(void) {
    static const bool requested = [] {
        const char* env = std::getenv("BRIMIR_VDP1_GPU");
        return env == nullptr || std::strcmp(env, "0") != 0;
    }();
    return requested;
}
#endif

#ifdef BRIMIR_VULKAN
// Diagnostics: with BRIMIR_GPU_PASS_PROFILE set (brimir_vkhost --probe-passes), the GPU time of every pass kind, one
// debug line per VDP2 frame ("GPU passes: ...", VulkanVDPRenderer::PassProfileProbe).
static void set_pass_profile(brimir::gpu::VulkanVDPRenderer& renderer) {
    static const bool requested = [] {
        const char* env = std::getenv("BRIMIR_GPU_PASS_PROFILE");
        return env != nullptr && *env != '\0' && std::strcmp(env, "0") != 0;
    }();
    if (requested) {
        renderer.PassProfileProbe = [](const std::string& line) { brimir_log(RETRO_LOG_DEBUG, "%s", line.c_str()); };
    }
    // Diagnostics: BRIMIR_VDP1_NX_OVERWRITE=0 turns the VDP1 upscaling fast path off (every N x sub-batch ordered)
    const char* overwrite = std::getenv("BRIMIR_VDP1_NX_OVERWRITE");
    if (overwrite != nullptr && std::strcmp(overwrite, "0") == 0) {
        renderer.SetVdp1OverwritePath(false);
        brimir_log(RETRO_LOG_INFO, "VDP1 upscaling: overwrite-class fast path off (BRIMIR_VDP1_NX_OVERWRITE=0)");
    }
}

// Diagnostics: BRIMIR_VDP1_DUMP_OPS="<frame>|<file>" (brimir_vkhost --dump-vdp1-ops) captures the GPU VDP1 work of
// one VDP2 frame, counted from the renderer's attach (VulkanVDPRenderer::SetVdp1OpDump). Once per process.
static void set_vdp1_op_dump(brimir::gpu::VulkanVDPRenderer& renderer) {
    static bool done = false;
    const char* env = std::getenv("BRIMIR_VDP1_DUMP_OPS");
    if (done || env == nullptr) {
        return;
    }
    const std::string text = env;
    const size_t bar = text.find('|');
    if (bar == std::string::npos || bar == 0 || bar + 1 == text.size()) {
        return;
    }
    done = true;
    // Frame F >= 1: the start state is taken at the end of frame F - 1
    const unsigned long long frame = std::strtoull(text.substr(0, bar).c_str(), nullptr, 10);
    if (frame < 1 || frame > 0xFFFFFFFFull) {
        brimir_log(RETRO_LOG_WARN, "VDP1 op dump: frame must be 1 or more (BRIMIR_VDP1_DUMP_OPS=%s)", env);
        return;
    }
    renderer.SetVdp1OpDump(static_cast<uint32_t>(frame), text.substr(bar + 1));
}

// sync_vdp_renderer's Vulkan half.
static void sync_vulkan_vdp_renderer(void) {
    using brimir::libretro::VulkanOutputMode;
    const bool compute = g_vulkanRequested && g_vulkanOutput && g_vulkanOutput->Mode() == VulkanOutputMode::Compute;
    if (compute && !g_vulkanRendererFailed && !g_vulkanOutput->RendererAttached()) {
        std::string error;
        brimir::gpu::VulkanVDPRenderer* renderer = g_core->InstallVulkanRenderer();
        if (renderer != nullptr) {
            // Allocation failures (internal resolution) and the effective scale after a fallback.
            renderer->SetLog([](const std::string& text) { brimir_log(RETRO_LOG_WARN, "%s", text.c_str()); });
        }
        if (renderer == nullptr) {
            error = "installing it failed";
        } else {
            renderer->SetVdp1Mode(vdp1_mode_requested() ? brimir::gpu::Vdp1Mode::Gpu : brimir::gpu::Vdp1Mode::Software);
            set_pass_profile(*renderer); // before the attach: the profile starts with Gpu VDP1 mode
            if (g_vulkanOutput->AttachRenderer(*renderer, error)) {
                set_vdp2_probe(*renderer);
                set_vdp1_op_dump(*renderer);
                brimir_log(RETRO_LOG_INFO, "Vulkan VDP2 renderer active");
                if (renderer->GpuVdp1()) {
                    brimir_log(RETRO_LOG_INFO, "Vulkan VDP1 renderer active (VDP1 on the GPU)");
                } else if (vdp1_mode_requested()) {
                    brimir_log(RETRO_LOG_WARN, "VDP1 on the GPU unavailable; VDP1 in software");
                }
            }
        }
        if (!g_vulkanOutput->RendererAttached()) {
            g_vulkanRendererFailed = true;
            g_deviceReport.fallbackReason = "Vulkan VDP2 renderer unavailable: " + error;
            if (g_core->GetGpuRenderer() == nullptr || g_core->GetVulkanRenderer() != nullptr) {
                g_core->UseSoftwareRenderer();
            } else {
                // Another API's renderer (one API at a time: never expected); its output may still point to it
                brimir_log(RETRO_LOG_ERROR, "Vulkan VDP2 renderer: the %s VDP renderer is installed; left as it is",
                           g_core->GetActiveRenderer());
            }
            brimir_log(RETRO_LOG_WARN, "Vulkan VDP2 renderer unavailable (%s); software renderer with the GPU frame output",
                       error.c_str());
        }
    } else if (!(compute && g_vulkanOutput->RendererAttached()) && g_core->GetVulkanRenderer()) {
        std::string error;
        if (g_vulkanOutput && !g_vulkanOutput->DetachRenderer(error)) {
            brimir_log(RETRO_LOG_ERROR, "Vulkan VDP2 renderer detach: %s", error.c_str());
        }
        g_core->UseSoftwareRenderer();
        brimir_log(RETRO_LOG_INFO, "Vulkan VDP2 renderer off (frame output %s); software renderer",
                   g_vulkanOutput ? vulkan_mode_name(g_vulkanOutput->Mode()) : "none");
    }
}
#endif

#ifdef BRIMIR_OPENGL
// sync_vdp_renderer's OpenGL half: the OpenGL VDP renderer (VDP2 at the internal resolution and, unless
// BRIMIR_VDP1_GPU=0, VDP1 on the GPU at 1x) while the compute output is live.
static void sync_gl_vdp_renderer(void) {
    using brimir::libretro::GlOutputMode;
    const bool compute = g_glRequested && g_glOutput && g_glOutput->Mode() == GlOutputMode::Compute;
    if (compute && !g_glRendererFailed && !g_glOutput->RendererAttached()) {
        std::string error;
        brimir::gpu::gl::GlVDPRenderer* renderer = g_core->InstallGlRenderer();
        if (renderer == nullptr) {
            error = "installing it failed";
        } else {
            // Failures as warnings; information (the upload path) as information
            renderer->SetLog([](const std::string& text) { brimir_log(RETRO_LOG_WARN, "%s", text.c_str()); });
            renderer->SetInfoLog([](const std::string& text) { brimir_log(RETRO_LOG_INFO, "%s", text.c_str()); });
            renderer->SetVdp1Mode(vdp1_mode_requested() ? brimir::gpu::Vdp1Mode::Gpu : brimir::gpu::Vdp1Mode::Software);
            if (g_glOutput->AttachRenderer(*renderer, error)) {
                set_vdp2_probe(*renderer);
                brimir_log(RETRO_LOG_INFO, "OpenGL VDP2 renderer active");
                if (renderer->GpuVdp1()) {
                    brimir_log(RETRO_LOG_INFO, "OpenGL VDP1 renderer active (VDP1 on the GPU)");
                } else if (vdp1_mode_requested()) {
                    brimir_log(RETRO_LOG_WARN, "VDP1 on the GPU unavailable; VDP1 in software");
                }
            }
        }
        if (!g_glOutput->RendererAttached()) {
            g_glRendererFailed = true;
            g_deviceReport.fallbackReason = "OpenGL VDP2 renderer unavailable: " + error;
            if (g_core->GetGpuRenderer() == nullptr || g_core->GetGlRenderer() != nullptr) {
                // The output forgets the renderer before the core destroys it
                g_glOutput->DetachRenderer();
                g_core->UseSoftwareRenderer();
            } else {
                // Another API's renderer (one API at a time: never expected); its output may still point to it
                brimir_log(RETRO_LOG_ERROR, "OpenGL VDP2 renderer: the %s VDP renderer is installed; left as it is",
                           g_core->GetActiveRenderer());
            }
            brimir_log(RETRO_LOG_WARN, "OpenGL VDP2 renderer unavailable (%s); software renderer with the GPU frame output",
                       error.c_str());
        }
    } else if (!(compute && g_glOutput->RendererAttached()) && g_core->GetGlRenderer()) {
        if (g_glOutput) {
            g_glOutput->DetachRenderer();
        }
        g_core->UseSoftwareRenderer();
        brimir_log(RETRO_LOG_INFO, "OpenGL VDP2 renderer off (frame output %s); software renderer",
                   g_glOutput ? gl_mode_name(g_glOutput->Mode()) : "none");
    }
}
#endif

#ifdef BRIMIR_GPU_RENDERER
// The VDP renderer follows the frame output: the requested API's VDP renderer while its compute output is live, the
// software renderer otherwise (copy-only or draw-only output, no context, or the renderer cannot run on the device).
// Switching carries the renderer state over (CoreWrapper). Call between frames: context_reset, the start of retro_run,
// or after a frame output change.
static void sync_vdp_renderer(void) {
    if (!g_core) {
        return;
    }
#ifdef BRIMIR_VULKAN
    sync_vulkan_vdp_renderer();
#endif
#ifdef BRIMIR_OPENGL
    sync_gl_vdp_renderer();
#endif
    sync_gpu_output();
}

// Why brimir_internal_resolution above 1 has no effect now, or nullptr when it may have one.
static const char* internal_resolution_noop_reason(void) {
#ifdef BRIMIR_OPENGL
    using brimir::libretro::GlOutputMode;
    if (g_glRequested) {
        if (g_glOutput && g_glOutput->Live() && g_glOutput->Mode() != GlOutputMode::Compute) {
            return "the draw-only frame output";
        }
        if (g_glRendererFailed) {
            return "the software renderer (the OpenGL VDP2 renderer is unavailable)";
        }
        return nullptr;
    }
#endif
#ifdef BRIMIR_VULKAN
    using brimir::libretro::VulkanOutputMode;
    if (g_vulkanRequested) {
        if (g_vulkanOutput && g_vulkanOutput->Live() && g_vulkanOutput->Mode() != VulkanOutputMode::Compute) {
            return "the copy-only frame output";
        }
        if (g_vulkanRendererFailed) {
            return "the software renderer (the Vulkan VDP2 renderer is unavailable)";
        }
        return nullptr;
    }
#endif
    return "the software renderer";
}

// brimir_internal_resolution above 1 only applies with a GPU VDP2 renderer (Vulkan's or OpenGL's) on its compute
// output: with the software renderer, the copy-only or draw-only output or a renderer that could not be installed the
// frames stay native (said once per content, naming the renderer chosen: OpenGL's when this run requested OpenGL, kept
// after a live switch to Vulkan or software, or when Renderer is OpenGL, whatever the video driver, unless this run
// requested Vulkan; else Vulkan's). Unknown (and silent) between the GPU request and the first context_reset.
static void note_internal_resolution(void) {
    const unsigned n = requested_internal_resolution();
    if (n <= 1 || g_internalResolutionNoopLogged || g_loadingContent) {
        return;
    }
    if (const char* reason = internal_resolution_noop_reason(); reason != nullptr) {
        g_internalResolutionNoopLogged = true;
#ifdef BRIMIR_OPENGL
        bool openGlChosen = g_options.renderer == "opengl";
#ifdef BRIMIR_VULKAN
        openGlChosen = openGlChosen && !g_vulkanRequested; // a Vulkan run switched to OpenGL live: Vulkan's note
#endif
        if (g_glRequested || openGlChosen) {
            brimir_log(RETRO_LOG_INFO,
                       "Internal resolution %ux needs the OpenGL VDP2 renderer; frames stay native with %s", n, reason);
            return;
        }
#endif
        brimir_log(RETRO_LOG_INFO, "Internal resolution %ux needs the Vulkan VDP2 renderer; frames stay native with %s",
                   n, reason);
    }
}
#endif

#ifdef BRIMIR_VULKAN
static void RETRO_CALLCONV vulkan_context_reset(void) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    if (!g_vulkanRequested) {
        return;
    }
    GpuWorkScope gpuWork;
    if (!g_vulkanOutput) {
        g_vulkanOutput = std::make_unique<brimir::libretro::VulkanOutput>();
        GpuWorkScope::Apply();
    }
    g_vulkanOutput->SetInternalScale(requested_internal_resolution());
    g_vulkanOutput->SetVdp1Upscaling(vdp1_upscaling_requested());
    g_vulkanOutput->SetVdp1CrackFill(vdp1_crack_fill_requested());
    std::string reason;
    const bool live = g_vulkanOutput->ContextReset(environ_cb, reason);
    g_vulkanPresentErrorLogged = false;
    g_vulkanRendererFailed = false;
    const brimir::libretro::VulkanOutput::DeviceInfo& device = g_vulkanOutput->ContextDevice();
    g_deviceReport.gpuName = device.name;
    g_deviceReport.vulkanApiVersion = device.apiVersion;
    // The baseline check's own words when create_device2 found no GPU meeting it (e.g. "<GPU>: Vulkan 1.1 < 1.2")
    g_deviceReport.fallbackReason =
        live && !reason.empty() && !device.baselineRejection.empty() ? device.baselineRejection : reason;
    if (!live) {
        // No usable device at all, and too late to fall back (the frontend runs its Vulkan driver now): keep
        // handing over software frames, which RetroArch's vulkan driver does not show.
        brimir_log(RETRO_LOG_ERROR, "Vulkan context unusable, presenting software frames: %s", reason.c_str());
        if (environ_cb) {
            static std::string text;
            text = "Brimir: Vulkan renderer unavailable (" + reason.substr(0, 120) +
                   "). Set Renderer to Software or change the video driver.";
            retro_message message{text.c_str(), 600};
            environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
        }
    } else if (g_vulkanOutput->Mode() == brimir::libretro::VulkanOutputMode::CopyOnly) {
        brimir_log(RETRO_LOG_WARN, "Vulkan compute frame output unavailable (%s); using copy-only frame output",
                   reason.c_str());
        if (environ_cb) {
            static std::string text;
            // The reason names the cause: the GPU (version, limits, queue) or the frontend (device not negotiated).
            text = "Brimir: GPU renderer unavailable (" + reason.substr(0, 120) + "); using the software renderer.";
            retro_message message{text.c_str(), 600};
            environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
        }
    } else {
        brimir_log(RETRO_LOG_INFO, "Vulkan frame output ready");
    }
    // Install (first usable context) or attach the Vulkan VDP renderer; revert to software without the compute output.
    sync_vdp_renderer();
    note_internal_resolution();
}

static void RETRO_CALLCONV vulkan_context_destroy(void) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    // Waits for the device, detaches the Vulkan VDP renderer (it stays installed for the next context_reset), then
    // frees the output. Safe between VDP2EndFrame and the frame's recording (a reinit inside retro_run).
    GpuWorkScope gpuWork;
    if (g_vulkanOutput) {
        g_vulkanOutput->ContextDestroy();
    }
    sync_gpu_output();
}

static void log_vulkan_output_change(brimir::libretro::VulkanOutputMode before, const std::string& error) {
    if (g_vulkanOutput->Mode() != before) {
        brimir_log(RETRO_LOG_WARN, "Vulkan frame output changed to %s: %s", vulkan_mode_name(g_vulkanOutput->Mode()),
                   error.c_str());
        g_deviceReport.fallbackReason =
            std::string("Vulkan frame output changed to ") + vulkan_mode_name(g_vulkanOutput->Mode()) + ": " + error;
    } else if (!error.empty() && !g_vulkanPresentErrorLogged) {
        g_vulkanPresentErrorLogged = true;
        brimir_log(RETRO_LOG_ERROR, "Vulkan frame output failed: %s", error.c_str());
    }
}

// The Vulkan half of retro_run's video output: present the frame RunFrame completed.
static void present_vulkan_frame(void) {
    using brimir::libretro::VulkanOutputMode;

    // Run-ahead and fast-forward frames the frontend will not show: no presenter, no set_image, no video_cb. The
    // Vulkan VDP renderer still submits the frame's VDP2 work (its VRAM copy and, when weaving, the other field
    // must stay current).
    int av = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;
    const bool hidden =
        environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av) && !(av & RETRO_AV_ENABLE_VIDEO);
    if (!g_vulkanOutput->Live()) {
        // Destroyed by a reinit inside the call above, without a new context: nothing to present, repeat.
        if (!hidden && video_cb) {
            video_cb(nullptr, g_lastWidth, g_lastHeight, 0);
        }
        return;
    }
    const VulkanOutputMode mode = g_vulkanOutput->Mode();
    const bool renderer = mode == VulkanOutputMode::Compute && g_vulkanOutput->RendererAttached();
    if (hidden || !video_cb) {
        std::string error;
        if (renderer && !g_vulkanOutput->SubmitHidden(error) && !g_vulkanPresentErrorLogged) {
            g_vulkanPresentErrorLogged = true;
            brimir_log(RETRO_LOG_ERROR, "Vulkan frame output failed (hidden frame): %s", error.c_str());
        }
        return;
    }

    unsigned width = 0;
    unsigned height = 0;
    std::string error;
    bool presented = false;
    g_vulkanOutput->SetCrosshairs(std::span<const brimir::Crosshair>(g_crosshairs, g_crosshairCount));
    if (renderer) {
        // The renderer's frame of this run, or (no VDP2 frame ended) the composite again at the last size.
        const brimir::CoreWrapper::DeviceFrame& frame = g_core->LastDeviceFrame();
        if (frame.width != 0) {
            const brimir::FrameOutputSettings& s = frame.settings;
            presented = g_vulkanOutput->PresentRenderer(frame.width, frame.height, {s.cropH, s.cropV, s.rotation},
                                                        width, height, error);
        }
    } else if (mode == VulkanOutputMode::Compute) {
        if (const uint32_t* raw = g_core->RawFrame()) {
            const brimir::FrameOutputSettings& s = g_core->RawFrameSettings();
            presented = g_vulkanOutput->Present(raw, g_core->RawFrameWidth(), g_core->RawFrameHeight(),
                                                {s.cropH, s.cropV, s.rotation}, width, height, error);
        }
    } else if (g_core->CpuFrameFromLastRun()) {
        // Only a frame this run completed: after a switch from the Vulkan VDP renderer (a reinit ending in copy-only)
        // the bridge's frame predates the renderer.
        width = g_core->GetFramebufferWidth();
        height = g_core->GetFramebufferHeight();
        presented = g_vulkanOutput->PresentCopy(g_core->GetFramebuffer(), width, height,
                                                g_core->GetFramebufferPitch(), error);
    }
    if (renderer && g_vulkanOutput->RendererAttached()) {
        // VDP1 on the GPU: ops the present did not take (nothing to show yet, or no present) go in the ops-only
        // submit, so none waits past this retro_run.
        brimir::gpu::VulkanVDPRenderer* vulkanRenderer = g_core->GetVulkanRenderer();
        std::string opsError;
        if (vulkanRenderer && vulkanRenderer->HasPendingVdp1Work() && !g_vulkanOutput->SubmitHidden(opsError) &&
            !g_vulkanPresentErrorLogged) {
            g_vulkanPresentErrorLogged = true;
            brimir_log(RETRO_LOG_ERROR, "Vulkan frame output failed (VDP1 ops): %s", opsError.c_str());
        }
    }

    if (!presented) {
        log_vulkan_output_change(mode, error);
        if (g_vulkanOutput->Mode() != mode || (renderer && !g_vulkanOutput->RendererAttached())) {
            sync_vdp_renderer();
        }
        // Nothing new to show: repeat the last frame.
        video_cb(nullptr, g_lastWidth, g_lastHeight, 0);
        return;
    }

    // The scale of the frames handed over (brimir_vkhost --hash-sample and --sharpness follow this line), logged when it
    // changes: N x the native size with the Vulkan VDP2 renderer, native otherwise.
    if (const unsigned scale = g_vulkanOutput->PresentedScale(); scale != g_presentedScale) {
        g_presentedScale = scale;
        brimir_log(RETRO_LOG_INFO, "Internal resolution: frames at %ux (requested %ux)", scale,
                   requested_internal_resolution());
    }
    // A change of the internal resolution is a base-size change: N x the native output, within the maximum declared at
    // load (SET_GEOMETRY only, never SET_SYSTEM_AV_INFO).
    update_geometry(width, height);
    video_cb(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}
#endif

#ifdef BRIMIR_OPENGL
static void RETRO_CALLCONV gl_context_reset(void) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    if (!g_glRequested) {
        return;
    }
    GpuWorkScope gpuWork;
    if (!g_glOutput) {
        g_glOutput = std::make_unique<brimir::libretro::GlOutput>();
        GpuWorkScope::Apply();
        if (vdp2_probe_requested()) {
            g_glOutput->SetFrameProbe(true); // diagnostics: "OpenGL probe: frame_gpu_us" per shown frame
        }
    }
    g_glOutput->SetInternalScale(requested_internal_resolution());
    g_glOutput->SetVdp1Upscaling(vdp1_upscaling_requested());
    g_glOutput->SetVdp1CrackFill(vdp1_crack_fill_requested());
    // A reset without a destroy (context loss) forgets the old context's objects, the renderer's back half included.
    std::string reason;
    const bool live = g_glOutput->ContextReset(reason);
    g_glPresentErrorLogged = false;
    g_glRendererFailed = false;
    const brimir::libretro::GlOutput::ContextInfo& context = g_glOutput->Context();
    g_deviceReport.gpuName = context.renderer;
    g_deviceReport.glVersion = context.version;
    g_deviceReport.fallbackReason = reason;
    if (!live) {
        // No context the core can draw with, and too late to fall back (the frontend runs its OpenGL driver now): the
        // frontend repeats its last frame (present_gl_frame).
        brimir_log(RETRO_LOG_ERROR, "OpenGL context unusable, no frames presented: %s", reason.c_str());
        if (environ_cb) {
            static std::string text;
            text = "Brimir: OpenGL renderer unavailable (" + reason.substr(0, 120) +
                   "). Set Renderer to Software or change the video driver.";
            retro_message message{text.c_str(), 600};
            environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
        }
    } else if (g_glOutput->Mode() == brimir::libretro::GlOutputMode::DrawOnly) {
        brimir_log(RETRO_LOG_WARN, "OpenGL compute frame output unavailable (%s); using draw-only frame output",
                   reason.c_str());
        if (environ_cb) {
            static std::string text;
            // The reason names the cause: the context's version, a limit or a missing function.
            text = "Brimir: GPU renderer unavailable (" + reason.substr(0, 120) + "); using the software renderer.";
            retro_message message{text.c_str(), 600};
            environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
        }
    } else {
        brimir_log(RETRO_LOG_INFO, "OpenGL frame output ready");
    }
    // Install (first usable context) or attach the OpenGL VDP renderer; revert to software without the compute output.
    sync_vdp_renderer();
    note_internal_resolution();
}

static void RETRO_CALLCONV gl_context_destroy(void) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    // glFinish, detaches the OpenGL VDP renderer (it stays installed for the next context_reset), then deletes the
    // output's objects while the context is still current.
    GpuWorkScope gpuWork;
    if (g_glOutput) {
        g_glOutput->ContextDestroy();
    }
    sync_gpu_output();
}

// A renderer the output dropped after a failed fence wait (decision 6 of plan 3b; the output logged it) gives way to
// the software renderer with the frame output, as one whose attach fails: true then, once per drop (until the next
// context_reset). The output drops it at three points: in BeginRun (a wait that failed between the runs, a save's:
// prepare_gpu_frame switches before the emulation), in the run's frame record (PresentRenderer or SubmitHidden: their
// own waits, or a CPU read's sync submit during the emulation) and in FinishRun (on entry, a CPU read's failed sync
// wait in a run where no frame record ran; after its record, the record's reuse wait): finish_gl_run switches after
// those two.
static bool switch_from_dropped_gl_renderer(void) {
    if (!g_glOutput->RendererLost() || g_glRendererFailed) {
        return false; // no drop, or handled at the drop
    }
    g_glRendererFailed = true;
    g_deviceReport.fallbackReason = "OpenGL VDP renderer dropped: a GPU fence wait failed";
    sync_vdp_renderer();
    return true;
}

// The end of retro_run's OpenGL video output, on its every exit while the output is live (a hidden frame, a frame
// presented or not): GlOutput::FinishRun records the VDP1 work no frame record took, so a save between runs only
// waits. A frame the present did not record (say, its texture refused) goes with all its VDP1 ops as a hidden frame,
// as Vulkan's end-of-run hidden submit; without a pending frame the ops go alone (the ops-only record). True when a
// drop in this run's frame record or in FinishRun switched to the software renderer
// (switch_from_dropped_gl_renderer); the caller logs no error of its own for it.
static bool finish_gl_run(void) {
    std::string error;
    const bool finished = g_glOutput->FinishRun(error);
    if (g_glOutput->RendererLost()) {
        return switch_from_dropped_gl_renderer();
    }
    if (!finished && !g_glPresentErrorLogged) {
        g_glPresentErrorLogged = true;
        brimir_log(RETRO_LOG_ERROR, "OpenGL frame output failed (VDP1 ops): %s", error.c_str());
    }
    return false;
}

// The OpenGL half of retro_run's video output (OpenGL requested): draw the frame RunFrame completed into the frontend's
// framebuffer.
static void present_gl_frame(void) {
    using brimir::libretro::GlOutputMode;

    // Run-ahead and fast-forward frames the frontend will not show: nothing drawn, no video_cb. The OpenGL VDP renderer
    // still records the frame's VDP2 work (its VRAM copy and composite must stay current) and its VDP1 work.
    int av = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;
    const bool hidden =
        environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av) && !(av & RETRO_AV_ENABLE_VIDEO);
    if (!g_glOutput || !g_glOutput->Live()) {
        // No usable context (none yet, an unusable one, or destroyed by a reinit inside the run): repeat.
        if (!hidden && video_cb) {
            video_cb(nullptr, g_lastWidth, g_lastHeight, 0);
        }
        return;
    }
    const GlOutputMode mode = g_glOutput->Mode();
    const bool renderer = mode == GlOutputMode::Compute && g_glOutput->RendererAttached();
    if (hidden || !video_cb) {
        std::string error;
        const bool submitted = !renderer || g_glOutput->SubmitHidden(error);
        if (!finish_gl_run() && !submitted && !g_glPresentErrorLogged) {
            g_glPresentErrorLogged = true;
            brimir_log(RETRO_LOG_ERROR, "OpenGL frame output failed (hidden frame): %s", error.c_str());
        }
        return;
    }

    unsigned width = 0;
    unsigned height = 0;
    std::string error;
    bool presented = false;
    g_glOutput->SetCrosshairs(std::span<const brimir::Crosshair>(g_crosshairs, g_crosshairCount));
    if (renderer) {
        // The renderer's frame of this run, or (no VDP2 frame ended) the composite again at the last size.
        const brimir::CoreWrapper::DeviceFrame& frame = g_core->LastDeviceFrame();
        if (frame.width != 0) {
            const brimir::FrameOutputSettings& s = frame.settings;
            presented = g_glOutput->PresentRenderer(frame.width, frame.height, {s.cropH, s.cropV, s.rotation}, width,
                                                    height, error);
        }
    } else if (mode == GlOutputMode::Compute) {
        if (const uint32_t* raw = g_core->RawFrame()) {
            const brimir::FrameOutputSettings& s = g_core->RawFrameSettings();
            presented = g_glOutput->Present(raw, g_core->RawFrameWidth(), g_core->RawFrameHeight(),
                                            {s.cropH, s.cropV, s.rotation}, width, height, error);
        }
    } else if (g_core->CpuFrameFromLastRun()) {
        // Only a frame this run completed: after a switch from the OpenGL VDP renderer the bridge's frame predates it.
        width = g_core->GetFramebufferWidth();
        height = g_core->GetFramebufferHeight();
        presented = g_glOutput->PresentCopy(g_core->GetFramebuffer(), width, height, g_core->GetFramebufferPitch(),
                                            error);
    }
    const bool dropped = finish_gl_run();

    if (!presented) {
        if (!error.empty() && !dropped && !g_glPresentErrorLogged) {
            g_glPresentErrorLogged = true;
            brimir_log(RETRO_LOG_ERROR, "OpenGL frame output failed: %s", error.c_str());
        }
        if (renderer && !dropped && !g_glOutput->RendererAttached()) {
            sync_vdp_renderer();
        }
        // Nothing new to show: repeat the last frame.
        video_cb(nullptr, g_lastWidth, g_lastHeight, 0);
        return;
    }

    // The scale of the frames handed over (brimir_vkhost follows this line, as with Vulkan), logged when it changes:
    // N x the native size with the OpenGL VDP2 renderer, native otherwise.
    if (const unsigned scale = g_glOutput->PresentedScale(); scale != g_presentedScale) {
        g_presentedScale = scale;
        brimir_log(RETRO_LOG_INFO, "Internal resolution: frames at %ux (requested %ux)", scale,
                   requested_internal_resolution());
    }
    // A change of the internal resolution is a base-size change, within the maximum declared at load (kGlMaxSize)
    update_geometry(width, height);
    video_cb(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}
#endif

#ifdef BRIMIR_GPU_RENDERER
// Before RunFrame: the VDP renderer follows the output (a context change since the last frame). A sync index mask
// growth is handled by the next shown frame's BeginFrame, which keeps the renderer's composite.
static void prepare_gpu_frame(void) {
    sync_vdp_renderer();
#ifdef BRIMIR_VULKAN
    if (g_vulkanOutput) {
        g_vulkanOutput->BeginRun();
    }
#endif
#ifdef BRIMIR_OPENGL
    if (g_glOutput) {
        g_glOutput->BeginRun();
        // A save's fence wait that failed between the runs dropped the renderer: software before this run's emulation
        switch_from_dropped_gl_renderer();
    }
#endif
}

// Detaches the installed GPU VDP renderer from its output, the emulation state being thrown away (no VDP1 readback),
// then reverts the core to the software renderer: in this order, as the output keeps a pointer to the renderer.
// libretro.h asks only that context_destroy come before the frontend destroys the context in a controlled way; it does
// not order it before retro_unload_game. RetroArch calls it first, so the renderer is normally detached already. A
// frontend that unloads without it leaves the output live. Vulkan's detach then makes its GPU calls here, outside a
// GpuWorkScope. OpenGL's context may be gone or not current here: the context probe makes the renderer's calls no-ops
// when it can tell that another context or none is current, but a context it identifies by its thread alone
// (gl_context_probe.hpp) passes on this thread, so the renderer is forgotten without a GL call instead
// (GlOutput::AbandonRenderer); the output's own objects are left to the next context callback or retro_deinit.
static void revert_gpu_renderer(void) {
#ifdef BRIMIR_VULKAN
    std::string error;
    if (g_vulkanOutput && !g_vulkanOutput->DetachRenderer(error, true)) {
        brimir_log(RETRO_LOG_ERROR, "Vulkan VDP2 renderer detach: %s", error.c_str());
    }
#endif
#ifdef BRIMIR_OPENGL
    if (g_glOutput && g_glOutput->Live()) {
        // context_destroy did not come. The renderer's GL objects (programs, buffers, textures, fences) are left on
        // the context, leaked if the frontend keeps it: with an identity by thread alone the probe cannot tell whether
        // that context is current, so a delete could reach another one. With a handle identity, which can tell, the
        // delete would be safe; it abandons all the same (that refinement is left to stage 4).
        g_glOutput->AbandonRenderer();
    } else if (g_glOutput) {
        g_glOutput->DetachRenderer(true);
    }
#endif
    g_core->UseSoftwareRenderer();
}
#endif

static const struct retro_controller_description kPortTypes[] = {
    { "Control Pad", brimir::RETRO_DEVICE_SATURN_PAD },
    { "3D Control Pad", brimir::RETRO_DEVICE_SATURN_3D_PAD },
    { "Arcade Racer", brimir::RETRO_DEVICE_SATURN_WHEEL },
    { "Mission Stick", brimir::RETRO_DEVICE_SATURN_MISSION_STICK },
    { "Shuttle Mouse", brimir::RETRO_DEVICE_SATURN_MOUSE },
    { "Virtua Gun", brimir::RETRO_DEVICE_SATURN_VIRTUA_GUN },
    { "None", RETRO_DEVICE_NONE },
};
static const struct retro_controller_info kControllerInfo[] = {
    { kPortTypes, sizeof(kPortTypes) / sizeof(kPortTypes[0]) },
    { kPortTypes, sizeof(kPortTypes) / sizeof(kPortTypes[0]) },
    { nullptr, 0 },
};

// Input descriptors of both ports' device types (the layouts of brimir/peripheral_input.hpp). The Control Pad's are
// Brimir's original ones:
// RetroPad B  -> Saturn A
// RetroPad A  -> Saturn B
// RetroPad Y  -> Saturn C
// RetroPad X  -> Saturn X
// RetroPad L2 -> Saturn Y
// RetroPad R2 -> Saturn Z
// RetroPad L  -> Saturn L (shoulder)
// RetroPad R  -> Saturn R (shoulder)
static void set_input_descriptors(retro_environment_t cb) {
    static std::vector<retro_input_descriptor> descriptors;
    descriptors.clear();

    // An ST-V game is on the RetroPad of ports 1 and 2 (stv_input.hpp), whatever the Saturn device types say: the
    // arcade functions replace the Saturn device descriptors. Service and test are the cabinet's, on port 1.
    const brimir::stv::GameInfo* stvGame = g_core ? g_core->GetSTVGame() : nullptr;
    g_stvDescriptorsActive = stvGame != nullptr;
    if (stvGame) {
        for (unsigned port = 0; port < 2; ++port) {
            const auto pad = [&](unsigned id, const char* text) {
                descriptors.push_back({ port, RETRO_DEVICE_JOYPAD, 0, id, text });
            };
            pad(RETRO_DEVICE_ID_JOYPAD_LEFT, "Left");
            pad(RETRO_DEVICE_ID_JOYPAD_UP, "Up");
            pad(RETRO_DEVICE_ID_JOYPAD_DOWN, "Down");
            pad(RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right");
            pad(RETRO_DEVICE_ID_JOYPAD_B, "Button 1");
            pad(RETRO_DEVICE_ID_JOYPAD_A, "Button 2");
            pad(RETRO_DEVICE_ID_JOYPAD_Y, "Button 3");
            switch (stvGame->controls) {
            case brimir::stv::Controls::ThreeButtons: break;
            case brimir::stv::Controls::SixButtons:
                pad(RETRO_DEVICE_ID_JOYPAD_X, "Button 4");
                pad(RETRO_DEVICE_ID_JOYPAD_L, "Button 5");
                pad(RETRO_DEVICE_ID_JOYPAD_R, "Button 6");
                break;
            case brimir::stv::Controls::RadiantSilvergun:
                pad(RETRO_DEVICE_ID_JOYPAD_X, "Button 4");
                break;
            }
            pad(RETRO_DEVICE_ID_JOYPAD_START, "Start");
            pad(RETRO_DEVICE_ID_JOYPAD_SELECT, "Coin");
            if (port == 0) {
                pad(RETRO_DEVICE_ID_JOYPAD_L3, "Service");
                pad(RETRO_DEVICE_ID_JOYPAD_R3, "Test");
            }
            descriptors.push_back({ port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT,
                                    RETRO_DEVICE_ID_ANALOG_X, "Left Stick X (as D-Pad)" });
            descriptors.push_back({ port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT,
                                    RETRO_DEVICE_ID_ANALOG_Y, "Left Stick Y (as D-Pad)" });
        }
        descriptors.push_back({ 0, 0, 0, 0, nullptr });
        if (cb) {
            cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, descriptors.data());
        }
        return;
    }

    for (unsigned port = 0; port < 2; ++port) {
        const auto pad = [&](unsigned id, const char* text) {
            descriptors.push_back({ port, RETRO_DEVICE_JOYPAD, 0, id, text });
        };
        const auto stick = [&](unsigned index, unsigned id, const char* text) {
            descriptors.push_back({ port, RETRO_DEVICE_ANALOG, index, id, text });
        };
        const auto faceButtons = [&] { // 3D Control Pad, Arcade Racer, Mission Stick (Beetle Saturn's layout)
            pad(RETRO_DEVICE_ID_JOYPAD_B, "A");
            pad(RETRO_DEVICE_ID_JOYPAD_A, "B");
            pad(RETRO_DEVICE_ID_JOYPAD_R, "C");
            pad(RETRO_DEVICE_ID_JOYPAD_Y, "X");
            pad(RETRO_DEVICE_ID_JOYPAD_X, "Y");
            pad(RETRO_DEVICE_ID_JOYPAD_L, "Z");
        };
        switch (g_portKinds[port]) {
        case brimir::PeripheralKind::None: break;
        case brimir::PeripheralKind::ControlPad:
            pad(RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left");
            pad(RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up");
            pad(RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down");
            pad(RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right");
            pad(RETRO_DEVICE_ID_JOYPAD_B, "A");
            pad(RETRO_DEVICE_ID_JOYPAD_A, "B");
            pad(RETRO_DEVICE_ID_JOYPAD_Y, "C");
            pad(RETRO_DEVICE_ID_JOYPAD_X, "X");
            pad(RETRO_DEVICE_ID_JOYPAD_L2, "Y");
            pad(RETRO_DEVICE_ID_JOYPAD_R2, "Z");
            pad(RETRO_DEVICE_ID_JOYPAD_L, "L");
            pad(RETRO_DEVICE_ID_JOYPAD_R, "R");
            pad(RETRO_DEVICE_ID_JOYPAD_START, "Start");
            break;
        case brimir::PeripheralKind::AnalogPad:
            pad(RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left");
            pad(RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up");
            pad(RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down");
            pad(RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right");
            faceButtons();
            pad(RETRO_DEVICE_ID_JOYPAD_L2, "L (analog)");
            pad(RETRO_DEVICE_ID_JOYPAD_R2, "R (analog)");
            pad(RETRO_DEVICE_ID_JOYPAD_START, "Start");
            pad(RETRO_DEVICE_ID_JOYPAD_SELECT, "Mode Switch");
            stick(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Analog X");
            stick(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Analog Y");
            break;
        case brimir::PeripheralKind::ArcadeRacer:
            faceButtons();
            pad(RETRO_DEVICE_ID_JOYPAD_L2, "Shift Paddle Up");
            pad(RETRO_DEVICE_ID_JOYPAD_R2, "Shift Paddle Down");
            pad(RETRO_DEVICE_ID_JOYPAD_UP, "Shift Up");
            pad(RETRO_DEVICE_ID_JOYPAD_DOWN, "Shift Down");
            pad(RETRO_DEVICE_ID_JOYPAD_START, "Start");
            stick(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Wheel");
            break;
        case brimir::PeripheralKind::MissionStick:
            faceButtons();
            pad(RETRO_DEVICE_ID_JOYPAD_L2, "L");
            pad(RETRO_DEVICE_ID_JOYPAD_R2, "R");
            pad(RETRO_DEVICE_ID_JOYPAD_START, "Start");
            pad(RETRO_DEVICE_ID_JOYPAD_R3, "Throttle Latch");
            stick(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Stick X");
            stick(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Stick Y");
            stick(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, "Throttle");
            break;
        case brimir::PeripheralKind::ShuttleMouse: break; // mouse buttons and movement have no descriptors
        case brimir::PeripheralKind::VirtuaGun:
            descriptors.push_back({ port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_TRIGGER, "Trigger" });
            descriptors.push_back({ port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_RELOAD, "Reload" });
            descriptors.push_back({ port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_START, "Start" });
            break;
        }
    }
    descriptors.push_back({ 0, 0, 0, 0, nullptr });
    if (cb) {
        cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, descriptors.data());
    }
}

// The RetroPad buttons of a port: one call with RETRO_DEVICE_ID_JOYPAD_MASK when the frontend supports it, otherwise
// one per button the port's device uses (the sticks' buttons only for the analog devices).
static uint16_t poll_joypad(unsigned port, bool sticks) {
    if (g_input_bitmask_supported) {
        return static_cast<uint16_t>(input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK));
    }
    static const unsigned kButtons[] = {
        RETRO_DEVICE_ID_JOYPAD_B,     RETRO_DEVICE_ID_JOYPAD_Y,    RETRO_DEVICE_ID_JOYPAD_SELECT,
        RETRO_DEVICE_ID_JOYPAD_START, RETRO_DEVICE_ID_JOYPAD_UP,   RETRO_DEVICE_ID_JOYPAD_DOWN,
        RETRO_DEVICE_ID_JOYPAD_LEFT,  RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_A,
        RETRO_DEVICE_ID_JOYPAD_X,     RETRO_DEVICE_ID_JOYPAD_L,    RETRO_DEVICE_ID_JOYPAD_R,
        RETRO_DEVICE_ID_JOYPAD_L2,    RETRO_DEVICE_ID_JOYPAD_R2,
    };
    uint16_t buttons = 0;
    for (const unsigned id : kButtons) {
        if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, id)) {
            buttons |= static_cast<uint16_t>(1u << id);
        }
    }
    if (sticks) {
        for (const unsigned id : { RETRO_DEVICE_ID_JOYPAD_L3, RETRO_DEVICE_ID_JOYPAD_R3 }) {
            if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, id)) {
                buttons |= static_cast<uint16_t>(1u << id);
            }
        }
    }
    return buttons;
}

// ST-V: this frame's controls of a port, the RetroPad (stick folded into the D-pad) as the game's controls take them.
static brimir::stv::STVInputFrame poll_stv_port(unsigned port, brimir::stv::Controls controls) {
    uint16_t mask = poll_joypad(port, true);
    const int16_t x = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
    const int16_t y = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
    mask = brimir::stv::AddStickToDPad(mask, x, y);
    return brimir::stv::MapSTVInput(mask, controls);
}

// This frame's input of a port, as its device type needs it.
static brimir::InputSnapshot poll_port(unsigned port, brimir::PeripheralKind kind) {
    using brimir::PeripheralKind;
    brimir::InputSnapshot in;
    switch (kind) {
    case PeripheralKind::None: break;
    case PeripheralKind::ControlPad: in.joypad = poll_joypad(port, false); break;
    case PeripheralKind::AnalogPad:
    case PeripheralKind::ArcadeRacer:
    case PeripheralKind::MissionStick:
        in.joypad = poll_joypad(port, true);
        in.leftX = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
        in.leftY = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
        in.rightX = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X);
        in.rightY = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y);
        in.l2 = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_L2);
        in.r2 = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_R2);
        break;
    case PeripheralKind::ShuttleMouse: {
        using S = brimir::InputSnapshot;
        in.mouseX = input_state_cb(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
        in.mouseY = input_state_cb(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
        const struct {
            unsigned id;
            uint8_t bit;
        } kMouseButtons[] = {
            { RETRO_DEVICE_ID_MOUSE_LEFT, S::kMouseLeft },         { RETRO_DEVICE_ID_MOUSE_RIGHT, S::kMouseRight },
            { RETRO_DEVICE_ID_MOUSE_MIDDLE, S::kMouseMiddle },     { RETRO_DEVICE_ID_MOUSE_BUTTON_4, S::kMouseButton4 },
            { RETRO_DEVICE_ID_MOUSE_BUTTON_5, S::kMouseButton5 },
        };
        for (const auto& b : kMouseButtons) {
            if (input_state_cb(port, RETRO_DEVICE_MOUSE, 0, b.id)) {
                in.mouseButtons |= b.bit;
            }
        }
        break;
    }
    case PeripheralKind::VirtuaGun:
        in.gunX = input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X);
        in.gunY = input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y);
        in.gunOffscreen = input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN) != 0;
        in.gunTrigger = input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_TRIGGER) != 0;
        in.gunReload = input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_RELOAD) != 0;
        in.gunStart = input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_START) != 0;
        break;
    }
    return in;
}

// Libretro API implementation

RETRO_API void retro_set_environment(retro_environment_t cb) {
    environ_cb = cb;
    
    // Set core options v2
    unsigned version = 0;
    if (cb(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version) && version >= 2) {
        const struct retro_core_options_v2* options_v2 = brimir_get_core_options_v2();
        cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, (void*)options_v2);
    }
    
    // Set core options
    bool no_content = true;
    cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_content);
    
    // Input descriptors of the ports' device types (the Control Pad's until the frontend chooses others), and the
    // device types each port offers.
    set_input_descriptors(cb);
    cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)kControllerInfo);
    
    // Request log interface
    struct retro_log_callback logging;
    if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging)) {
        log_cb = logging.log;
    }

    // Check for bitmask input support (avoids 14 separate calls per player per frame)
    g_input_bitmask_supported = cb(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS, nullptr);
}

RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb) {
    video_cb = cb;
}

RETRO_API void retro_set_audio_sample(retro_audio_sample_t cb) {
    audio_cb = cb;
}

RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) {
    audio_batch_cb = cb;
}

RETRO_API void retro_set_input_poll(retro_input_poll_t cb) {
    input_poll_cb = cb;
}

RETRO_API void retro_set_input_state(retro_input_state_t cb) {
    input_state_cb = cb;
}

RETRO_API void retro_init(void) {
#if BRIMIR_ENABLE_DEVLOG
    // The developer log (test and developer builds) goes to stdout. Since 0.12.1 the core has its own C runtime, and
    // so its own stdout buffer: unbuffered, its lines keep their place among the host's (brimir_vkhost's checks).
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#endif
    brimir_log(RETRO_LOG_INFO, "Brimir " BRIMIR_VERSION " initializing...");
    brimir_log(RETRO_LOG_INFO, "Based on Ymir emulator by StrikerX3");
    
    {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);

        // Create core instance
        g_core = std::make_unique<brimir::CoreWrapper>();

        if (!g_core->Initialize()) {
            brimir_log(RETRO_LOG_ERROR, "Failed to initialize core");
            g_core.reset();
            return;
        }
        for (unsigned port = 0; port < 2; ++port) {
            g_core->SetPeripheral(port, g_portKinds[port]);
        }
    }

    // Register disk control interface for multi-disc games
    unsigned dc_version = 0;
    if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION, &dc_version) && dc_version >= 1) {
        static struct retro_disk_control_ext_callback disk_cb = {
            disk_set_eject_state,
            disk_get_eject_state,
            disk_get_image_index,
            disk_set_image_index,
            disk_get_num_images,
            disk_replace_image_index,
            disk_add_image_index,
            disk_set_initial_image,
            disk_get_image_path,
            disk_get_image_label,
        };
        environ_cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &disk_cb);
        brimir_log(RETRO_LOG_INFO, "Disk control ext interface registered");
    }
}

RETRO_API void retro_deinit(void) {
    brimir_log(RETRO_LOG_INFO, "Brimir shutting down");

    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
#ifdef BRIMIR_VULKAN
    if (g_vulkanOutput) {
        if (g_vulkanOutput->Live()) {
            // The frontend never called context_destroy; its device may be gone, so make no Vulkan call.
            brimir_log(RETRO_LOG_WARN, "Vulkan context still live at deinit; releasing it without cleanup");
        }
        g_vulkanOutput->Abandon();
        g_vulkanOutput.reset();
    }
    g_vulkanRequested = false;
#endif
#ifdef BRIMIR_OPENGL
    if (g_glOutput) {
        if (g_glOutput->Live()) {
            // The frontend never called context_destroy; its context may be gone, so make no GL call. Before the core's
            // shutdown: the output forgets the renderer's back half first.
            brimir_log(RETRO_LOG_WARN, "OpenGL context still live at deinit; releasing it without cleanup");
        }
        g_glOutput->Abandon();
        g_glOutput.reset();
    }
    g_glRequested = false;
#endif
#ifdef BRIMIR_GPU_RENDERER
    brimir::libretro::ReleaseHwContext(&g_hwContextToken);
#endif
    if (g_core) {
        // Same rule as retro_unload_game: never let an exception reach the frontend.
        try {
            g_core->Shutdown();
        } catch (const std::exception& e) {
            brimir_log(RETRO_LOG_ERROR, "Exception while shutting down: %s", e.what());
        } catch (...) {
            brimir_log(RETRO_LOG_ERROR, "Unknown exception while shutting down");
        }
        g_core.reset();
    }
}

RETRO_API unsigned retro_api_version(void) {
    return RETRO_API_VERSION;
}

RETRO_API void retro_get_system_info(struct retro_system_info* info) {
    memset(info, 0, sizeof(*info));
    info->library_name = "Brimir";
    info->library_version = BRIMIR_VERSION;
    info->need_fullpath = true;
    // An ST-V set is a .zip or .7z the core reads itself: without this the frontend extracts archives before loading
    // them (RetroArch would look inside for a file with one of the extensions below and fail).
    info->block_extract = true;
    // Only formats Ymir's loader can open directly. Track data files (.bin, .img,
    // .mdf) must be loaded through their .cue/.ccd/.mds sheet.
    // Keep in sync with supported_extensions in resources/info/brimir_libretro.info.
    info->valid_extensions = "chd|cue|ccd|mds|iso|m3u|zip|7z";
}

RETRO_API void retro_get_system_av_info(struct retro_system_av_info* info) {
    memset(info, 0, sizeof(*info));
    
    // Base resolution for Saturn (varies between games)
    info->geometry.base_width = 320;
    info->geometry.base_height = 224;
    
    // Saturn max native resolution
    info->geometry.max_width = max_geometry_width();
    info->geometry.max_height = max_geometry_height();
    info->geometry.aspect_ratio = 4.0f / 3.0f;
    if (g_core && g_core->GetDisplayAspectRatio() < 1.0f) {
        // Rotated 90/270 (an option value, or the loaded game under Auto): the picture is turned
        std::swap(info->geometry.base_width, info->geometry.base_height);
        info->geometry.aspect_ratio = g_core->GetDisplayAspectRatio();
    }

    // The frame rate of the console's region, known once retro_load_game has loaded the disc (region autodetection);
    // the frontend calls this after the load. Not SET_SYSTEM_AV_INFO from retro_load_game: libretro.h allows it only
    // from retro_run, and RetroArch 1.22.2 then built its drivers twice (its Vulkan driver crashed the second time).
    info->timing.fps = g_core && g_core->GetConsoleRegion() == brimir::ConsoleRegion::PAL ? 50.0 : 59.94;
    info->timing.sample_rate = 44100.0;
}

// Between frames (the frontend never calls it during retro_run); a state saved with another device loads with this one
// (each port keeps the state of the peripheral it has).
RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    if (port > 1) {
        brimir_log(RETRO_LOG_DEBUG, "Controller port %u ignored (the Saturn has two)", port + 1);
        return;
    }
    const brimir::PeripheralKind kind = brimir::PeripheralKindForDevice(device);
    brimir_log(RETRO_LOG_INFO, "Controller port %u: %s (device %u)", port + 1, brimir::PeripheralKindName(kind), device);
    if (kind == g_portKinds[port]) {
        return;
    }
    g_portKinds[port] = kind;
    if (g_core) {
        g_core->SetPeripheral(port, kind);
    }
    set_input_descriptors(environ_cb);
}

RETRO_API void retro_reset(void) {
    brimir_log(RETRO_LOG_INFO, "Reset requested");

    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    if (g_core) {
        g_core->Reset();
        publish_ram_view();
    }
}

// Diagnostics: in builds configured with BRIMIR_VDP1_PROBE=ON and with the environment variable BRIMIR_VDP1_PROBE set
// (brimir_vkhost --probe), one debug line per retro_run with the VDP1 work counted by the software renderer and the draw
// batches the GPU VDP1 front half closed, by end reason (ymir/hw/vdp/renderer/vdp1_probe.hpp). Other builds compile this
// to nothing.
static void log_vdp1_probe(void) {
#if BRIMIR_VDP1_PROBE
    static const bool requested = [] {
        const char* env = std::getenv("BRIMIR_VDP1_PROBE");
        return env != nullptr && *env != '\0' && std::strcmp(env, "0") != 0;
    }();
    const ymir::vdp::probe::VDP1Snapshot s = ymir::vdp::probe::VDP1ProbeTake();
    if (requested) {
        brimir_log(RETRO_LOG_DEBUG,
                   "VDP1 probe: commands %llu lines %llu pixels %llu syncs %llu dirtysyncs %llu fbwrites %llu "
                   "erases %llu batches opkind %llu hazard %llu swap %llu capacity %llu boundary %llu take %llu "
                   "nx rect %llu quad %llu replicate %llu slots %llu subbatches %llu gen_ns %llu",
                   static_cast<unsigned long long>(s.commands), static_cast<unsigned long long>(s.lines),
                   static_cast<unsigned long long>(s.pixels), static_cast<unsigned long long>(s.syncs),
                   static_cast<unsigned long long>(s.dirtySyncs), static_cast<unsigned long long>(s.fbWrites),
                   static_cast<unsigned long long>(s.erases), static_cast<unsigned long long>(s.batchEnds[0]),
                   static_cast<unsigned long long>(s.batchEnds[1]), static_cast<unsigned long long>(s.batchEnds[2]),
                   static_cast<unsigned long long>(s.batchEnds[3]), static_cast<unsigned long long>(s.batchEnds[4]),
                   static_cast<unsigned long long>(s.batchEnds[5]), static_cast<unsigned long long>(s.nxSpans[0]),
                   static_cast<unsigned long long>(s.nxSpans[1]), static_cast<unsigned long long>(s.nxSpans[2]),
                   static_cast<unsigned long long>(s.nxSlots), static_cast<unsigned long long>(s.nxSubBatches),
                   static_cast<unsigned long long>(s.nxGenerateNanos));
    }
#endif
}

// Periodic save of the backup cartridge (<game>.bcr; also written at unload, as is a RAM cartridge's .cart): every
// kCartridgeFlushFrames shown frames (about 5 s), when the cartridge changed. Never on run-ahead's hidden frames nor on
// the frame right after a state load; it only reads the cartridge, so emulation is unaffected.
static constexpr unsigned kCartridgeFlushFrames = 300;
static unsigned g_cartridgeFlushFrames = 0;
static bool g_stateLoadedBeforeRun = false;

static void log_cartridge_save_error(void) {
    if (const std::string error = g_core->TakeCartridgeSaveError(); !error.empty()) {
        brimir_log(RETRO_LOG_WARN, "%s", error.c_str());
    }
}

static void log_backup_ram_save_error(void) {
    if (const std::string error = g_core->TakeBackupRAMSaveError(); !error.empty()) {
        brimir_log(RETRO_LOG_WARN, "Backup RAM: %s", error.c_str());
    }
}

static void log_backup_ram_notice(void) {
    if (const std::string notice = g_core->TakeBackupRAMNotice(); !notice.empty()) {
        brimir_log(RETRO_LOG_WARN, "Backup RAM: %s", notice.c_str());
    }
}

static void flush_cartridge_save(void) {
    const bool afterLoad = std::exchange(g_stateLoadedBeforeRun, false);
    int av = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;
    const bool hidden =
        environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av) && !(av & RETRO_AV_ENABLE_VIDEO);
    if (hidden) {
        return;
    }
    if (++g_cartridgeFlushFrames < kCartridgeFlushFrames || afterLoad) {
        return;
    }
    g_cartridgeFlushFrames = 0;
    if (!g_core->FlushCartridgeSave()) {
        log_cartridge_save_error();
    }
}

// Once per content load, at the end of the first retro_run (g_deviceReport).
static void log_device_report_once(void) {
    if (g_deviceReportLogged) {
        return;
    }
    g_deviceReportLogged = true;
    brimir::libretro::DeviceReport report = g_deviceReport;
    report.hostThreads = std::thread::hardware_concurrency();
#ifdef BRIMIR_VULKAN
    report.vulkanRenderer = g_vulkanOutput && g_vulkanOutput->RendererAttached();
    if (g_vulkanRequested && !report.vulkanRenderer && report.fallbackReason.empty()) {
        report.fallbackReason = g_vulkanOutput && g_vulkanOutput->Live() ? "the Vulkan VDP2 renderer is not attached"
                                                                         : "no Vulkan context from the frontend yet";
    }
#endif
#ifdef BRIMIR_OPENGL
    report.openGlRenderer = g_glOutput && g_glOutput->RendererAttached();
    if (g_glRequested && !report.openGlRenderer && report.fallbackReason.empty()) {
        report.fallbackReason = g_glOutput && g_glOutput->Live() ? "the OpenGL VDP2 renderer is not attached"
                                                                 : "no OpenGL context from the frontend yet";
    }
#endif
    brimir_log(RETRO_LOG_INFO, "%s", brimir::libretro::FormatDeviceReport(report).c_str());
}

// This frame's input of both Saturn ports, as each port's device type needs it (brimir/peripheral_input.hpp), with the
// frontend's input_poll first: before the frame, or (brimir_input_read_timing = game_read) from CoreWrapper's input pull
// at the game's first controller read, or after the frame when the game read none. Once per retro_run either way.
static void take_saturn_input(void) {
    if (input_poll_cb) {
        input_poll_cb();
    }
    brimir::InputSnapshot inputs[2];
    for (unsigned port = 0; port < 2; ++port) {
        inputs[port] = poll_port(port, g_portKinds[port]);
        g_core->SetPeripheralInput(port, inputs[port]);
    }
    update_crosshairs(inputs);
}

static void take_saturn_input_pull(void*) {
    take_saturn_input();
}

// brimir_input_read_timing = game_read, where it applies: a Virtua Gun's report depends on the screen of the frame and
// its crosshair on the input before the frame, so with a gun on either port both ports are read at the frame's start.
static bool input_at_game_read(void) {
    return g_options.input_read_timing == "game_read" && g_portKinds[0] != brimir::PeripheralKind::VirtuaGun &&
           g_portKinds[1] != brimir::PeripheralKind::VirtuaGun;
}

RETRO_API void retro_run(void) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    if (!g_core) {
        return;
    }
#ifdef BRIMIR_GPU_RENDERER
    GpuWorkScope gpuWork;
#endif

    // Only re-query core options when the frontend reports a change. This avoids
    // string comparisons and setter calls on every frame when nothing changed.
    bool updated = false;
    if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated) {
        apply_core_options(false);
    }

    // Performance profiling: dump report every 300 frames if enabled
    if (g_options.profiling == "enabled") {
        g_profileFrameCount++;
        if (g_profileFrameCount == 300) {
            brimir_log(RETRO_LOG_INFO, "=== Performance Profile (300 frames) ===");
            std::string report = g_core->GetProfilingReport();
            size_t pos = 0;
            while (pos < report.size()) {
                size_t end = report.find('\n', pos);
                if (end == std::string::npos) end = report.size();
                std::string line = report.substr(pos, end - pos);
                if (!line.empty()) {
                    brimir_log(RETRO_LOG_INFO, "%s", line.c_str());
                }
                pos = end + 1;
            }
            g_core->ResetProfiling();
            g_profileFrameCount = 0;
        }
    } else {
        g_profileFrameCount = 0;
    }

    // This frame's input. ST-V: the cabinet's controls, not the Saturn devices (the I/O board latches them once per frame,
    // at the start of RunFrame).
    const bool inputAtGameRead = input_state_cb && !g_core->IsSTVLoaded() && input_at_game_read();
    if (inputAtGameRead) {
        g_core->ArmInputPull(&take_saturn_input_pull, nullptr);
    } else if (input_state_cb && g_core->IsSTVLoaded()) {
        if (input_poll_cb) {
            input_poll_cb();
        }
        const brimir::stv::Controls controls = g_core->GetSTVGame()->controls;
        for (unsigned port = 0; port < 2; ++port) {
            g_core->SetSTVInput(port, poll_stv_port(port, controls));
        }
    } else if (input_state_cb) {
        take_saturn_input();
    } else if (input_poll_cb) {
        input_poll_cb();
    }
    
#ifdef BRIMIR_GPU_RENDERER
    prepare_gpu_frame();
#endif

    // Frontend writes to the work RAM view, then the cheats, then one frame of emulation, then the view shows the new
    // work RAM. The same point every frame, hidden run-ahead frames included.
    {
        brimir::ScopedTimer timer(g_core->GetProfiler(), "RamView_ApplyFrontendWrites");
        apply_ram_view_writes();
    }
    {
        brimir::ScopedTimer timer(g_core->GetProfiler(), "Cheats_Apply");
        apply_cheats();
    }
#ifdef BRIMIR_GPU_RENDERER
    sync_vertex_tracking();
#endif
    g_core->RunFrame();
    if (inputAtGameRead && g_core->DisarmInputPull()) {
        take_saturn_input(); // the game read no controller in this frame
    }
    log_backup_ram_notice();
    {
        brimir::ScopedTimer timer(g_core->GetProfiler(), "RamView_Publish");
        publish_ram_view();
    }
    log_vdp1_probe();
    
    // Output video
#ifdef BRIMIR_VULKAN
    if (g_vulkanOutput && g_vulkanOutput->Live()) {
        present_vulkan_frame();
    } else
#endif
#ifdef BRIMIR_OPENGL
    // OpenGL requested: every frame goes through the context (repeated while there is no usable one)
    if (g_glRequested) {
        present_gl_frame();
    } else
#endif
    if (video_cb) {
        const void* fb = g_core->GetFramebuffer();
        unsigned int width = g_core->GetFramebufferWidth();
        unsigned int height = g_core->GetFramebufferHeight();
        unsigned int pitch = g_core->GetFramebufferPitch();
        
        // Update geometry whenever dimensions change, including the first frame.
        // retro_get_system_av_info() reports a fixed fallback base size, so we
        // correct it here as soon as the running content produces its first frame.
        update_geometry(width, height);
        
        size_t shownPitch = pitch;
        const void* shown = frame_with_crosshairs(fb, width, height, shownPitch);
        video_cb(shown, width, height, shownPitch);
    }
    
    // Output audio
    if (audio_batch_cb) {
        int16_t audio_buffer[2048 * 2]; // Stereo buffer
        size_t samples = g_core->GetAudioSamples(audio_buffer, 2048);
        if (samples > 0) {
            audio_batch_cb(audio_buffer, samples);
        }
    }

    flush_cartridge_save();
    log_device_report_once();
}

// The state and disc-control callbacks (not retro_run: a swallowed exception there would hide a broken state) can
// reach file system and allocation failures; an exception must never cross into the frontend (RetroArch's C code
// terminates on it, or worse). It is logged and the callback answers `fallback`.
template <typename T, typename F>
static T guarded_callback(const char* name, T fallback, F&& body) {
    try {
        return body();
    } catch (const std::exception& e) {
        brimir_log(RETRO_LOG_WARN, "%s: exception: %s", name, e.what());
    } catch (...) {
        brimir_log(RETRO_LOG_WARN, "%s: unknown exception", name);
    }
    return fallback;
}

RETRO_API size_t retro_serialize_size(void) {
    return guarded_callback("retro_serialize_size", size_t{0}, [&]() -> size_t {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) {
            return 0;
        }
        return g_core->GetStateSize();
    });
}

RETRO_API bool retro_serialize(void* data, size_t size) {
    return guarded_callback("retro_serialize", false, [&]() -> bool {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) {
            return false;
        }
        return g_core->SaveState(data, size);
    });
}

RETRO_API bool retro_unserialize(const void* data, size_t size) {
    return guarded_callback("retro_unserialize", false, [&]() -> bool {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) {
            return false;
        }
        const bool wasLLE = g_core->IsCDBlockLLEActive();
        // Its own guard: the view below is published whatever the load did
        const bool loaded = guarded_callback("retro_unserialize", false, [&]() -> bool {
            return g_core->LoadState(data, size);
        });
        // Also after a rejected state: the view must match work RAM whatever the load left in it.
        publish_ram_view();
        g_stateLoadedBeforeRun = true;
        if (loaded) {
            if (g_core->IsCDBlockLLEActive() != wasLLE) {
                brimir_log(RETRO_LOG_INFO, "Save state uses %s CD Block emulation: switched to it for this session",
                           wasLLE ? "high-level" : "low-level");
                if (environ_cb) {
                    static std::string text;
                    text = std::string("Brimir: the save state uses ") + (wasLLE ? "high-level" : "low-level") +
                           " CD Block emulation; switched to it until the content is reloaded";
                    retro_message message{text.c_str(), 300};
                    environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
                }
            }
            if (const std::string warning = g_core->TakeStateWarningToReport(); !warning.empty()) {
                brimir_log(RETRO_LOG_WARN,
                           "Save state: %s (emulation may differ from the saving session; logged once)",
                           warning.c_str());
            }
            return true;
        }
        if (!g_core->GetLastStateError().empty()) {
            brimir_log(RETRO_LOG_WARN, "Save state rejected: %s", g_core->GetLastStateError().c_str());
        }
        return false;
    });
}

RETRO_API void retro_cheat_reset(void) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    g_cheats.Reset();
}

// Saturn Pro Action Replay codes as in RetroArch's Saturn database (brimir/cheat_engine.hpp). RetroArch-handled
// entries (address/value fields) do not come here: RetroArch writes them through the memory map (the RAM view).
RETRO_API void retro_cheat_set(unsigned index, bool enabled, const char* code) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    const char* text = code != nullptr ? code : "";
    std::optional<std::vector<brimir::CheatOp>> ops = brimir::ParseCheat(text);
    if (!ops) {
        g_cheats.Erase(index);
        brimir_log(RETRO_LOG_WARN, "Cheat %u: '%s' is not an Action Replay code (1AAAAAAA VVVV, 3AAAAAAA 00VV, "
                                   "DAAAAAAA VVVV, sub-codes joined with '+'); ignored", index, text);
        return;
    }
    unsigned master = 0;
    unsigned unknown = 0;
    unsigned malformed = 0;
    unsigned outside = 0;
    unsigned untyped = 0;
    for (const brimir::CheatOp& op : *ops) {
        if (op.kind != brimir::CheatOp::Kind::Ignored) {
            outside += brimir::CheatAddressInWorkRam(op.address) ? 0 : 1;
            untyped += op.noTypeDigit ? 1 : 0;
        } else if (op.reason == brimir::CheatOp::IgnoreReason::MasterCode) {
            ++master;
        } else if (op.reason == brimir::CheatOp::IgnoreReason::UnknownType) {
            ++unknown;
        } else {
            ++malformed;
        }
    }
    const size_t count = ops->size();
    g_cheats.Set(index, enabled, std::move(*ops));
    if (untyped > 0) {
        brimir_log(RETRO_LOG_INFO,
                   "Cheat %u: %u sub-codes have no type digit (0AAAAAAA VVVV); written as 16-bit writes (type 1)",
                   index, untyped);
    }
    if (malformed > 0) {
        brimir_log(RETRO_LOG_WARN,
                   "Cheat %u: '%s': %u of %zu sub-codes malformed (template values such as 00?? must be edited); "
                   "the whole cheat is ignored",
                   index, text, malformed, count);
    } else if (unknown + outside > 0) {
        brimir_log(RETRO_LOG_WARN,
                   "Cheat %u: '%s': %zu sub-codes, ignored: %u master, %u unknown type, %u outside work RAM",
                   index, text, count, master, unknown, outside);
    } else {
        brimir_log(RETRO_LOG_INFO, "Cheat %u %s: '%s' (%zu sub-codes, %u master codes ignored)", index,
                   enabled ? "on" : "off", text, count, master);
    }
}

// Deterministic runs (brimir_vkhost --fixed-date): BRIMIR_RTC_FIXED pins the RTC to the virtual clock at a fixed date
// ("" or "1": brimir_bench's lockstep date; "YYYY-MM-DD[THH:MM:SS]"). Called after the content is loaded, which loads
// the persisted RTC file, and before the first frame. No user-facing option.
static void apply_fixed_rtc(void) {
    const char* env = std::getenv("BRIMIR_RTC_FIXED");
    if (env == nullptr || !g_core) {
        return;
    }
    util::datetime::DateTime date{};
    if (!brimir::ParseFixedRtcDate(env, date)) {
        brimir_log(RETRO_LOG_ERROR, "BRIMIR_RTC_FIXED=%s is not 1 or YYYY-MM-DD[THH:MM:SS]; RTC not fixed", env);
        return;
    }
    util::datetime::DateTime guest{};
    const bool fixed = brimir::ApplyFixedRtc(*g_core, date, &guest);
    const auto text = [](const util::datetime::DateTime& t) {
        char buffer[48];
        std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02u %02u:%02u:%02u", static_cast<int>(t.year),
                      unsigned{t.month}, unsigned{t.day}, unsigned{t.hour}, unsigned{t.minute}, unsigned{t.second});
        return std::string(buffer);
    };
    if (!fixed) {
        brimir_log(RETRO_LOG_ERROR,
                   "BRIMIR_RTC_FIXED=%s: the RTC cannot be fixed to %s (the guest would read %s: not representable in "
                   "this host's time zone, or the core is not initialized); RTC not fixed",
                   env, text(date).c_str(), text(guest).c_str());
        return;
    }
    brimir_log(RETRO_LOG_INFO, "RTC fixed to %s (virtual clock, guest time %s)", text(date).c_str(),
               text(guest).c_str());
}

static const char* brimir_region_name(brimir::DiscRegion region) {
    switch (region) {
    case brimir::DiscRegion::Japan: return "Japan";
    case brimir::DiscRegion::UsEu: return "US/EU";
    default: return "unknown";
    }
}

// A disc header's area code symbols from the ymir::media::AreaCode bitmap ("none" for 0).
static std::string brimir_area_letters(uint16_t area_codes) {
    static constexpr struct { unsigned bit; char letter; } kAreas[] = {
        {0x1, 'J'}, {0x2, 'T'}, {0x4, 'U'}, {0x5, 'B'}, {0x6, 'K'}, {0xA, 'A'}, {0xC, 'E'}, {0xD, 'L'},
    };
    std::string letters;
    for (const auto& area : kAreas) {
        if (area_codes & (1u << area.bit)) {
            letters += area.letter;
        }
    }
    return letters.empty() ? "none" : letters;
}

RETRO_API bool retro_load_game(const struct retro_game_info* game) {
    // No content (SET_SUPPORT_NO_GAME): the BIOS runs on its own, like brimir_bench without --game.
    const bool no_content = game == nullptr;

    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    g_noContentSession = no_content;

    if (!g_core) {
        brimir_log(RETRO_LOG_ERROR, "Core not initialized");
        return false;
    }

#ifdef BRIMIR_GPU_RENDERER
    // RetroArch's run-ahead second instance while the main instance renders through the hardware context (Vulkan or
    // OpenGL): its frames are the ones shown and could never reach that context (black picture). Checked before
    // anything is loaded or requested (RetroArch 1.22.2 would hand this copy's SET_HW_RENDER callbacks to the main
    // instance's context). RetroArch then destroys this copy (retro_unload_game, retro_deinit: the main instance's
    // claim stays) and runs run-ahead on the main instance alone.
    const char* const rendererOption = get_option_value("brimir_renderer", "software");
    if ((std::strcmp(rendererOption, "vulkan") == 0 || std::strcmp(rendererOption, "opengl") == 0) &&
        brimir::libretro::HwContextHeldByOther(&g_hwContextToken)) {
        brimir_log(RETRO_LOG_WARN, "Another instance of Brimir in this process renders through the hardware context "
                                   "(run-ahead second instance): not loading the content in this one, the frontend "
                                   "runs run-ahead on a single instance instead");
        return false;
    }
#endif

    // New content may report the same resolution as the previous one; force a
    // geometry update on its first frame regardless.
    reset_frame_state();

    brimir_log(RETRO_LOG_INFO, "Loading game: %s", no_content ? "(none)" : game->path ? game->path : "unknown");

    // Set pixel format - XRGB8888 for full quality (lossless from VDP output)
    // This is a lossless channel swap from VDP's native XBGR8888, replacing the old
    // lossy RGB565 conversion.
    enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
    if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt)) {
        brimir_log(RETRO_LOG_ERROR, "XRGB8888 pixel format is not supported by this frontend");
        return false;
    }
    
    // Get system directory from RetroArch (needed for BIOS and RTC)
    const char* system_dir = nullptr;
    if (!environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_dir) || !system_dir) {
        brimir_log(RETRO_LOG_ERROR, "Could not get system directory");
        return false;
    }
    
    // Get save directory from RetroArch for persistent backup RAM
    const char* save_dir = nullptr;
    if (!environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &save_dir) || !save_dir) {
        brimir_log(RETRO_LOG_WARN, "Could not get save directory, using temp directory");
    } else {
        brimir_log(RETRO_LOG_INFO, "Save directory: %s", save_dir);
    }
    
    // Get BIOS preference from core options
    const char* bios_pref = get_option_value("brimir_bios", "auto");

    // A zip or 7z is an ST-V ROM set (or an error LoadGame reports): the core picks the ST-V BIOS itself, from the
    // system directory and the same option, so the Saturn BIOS step below is not for it
    const bool archive_content =
        !no_content && brimir::CoreWrapper::DetectContent(game->path).kind != brimir::stv::DetectKind::NotArchive;
    g_core->SetBiosPreference(bios_pref);

    // Load the BIOS: Auto chooses for each content (its region), an explicit choice once
    if (!archive_content && brimir::ShouldSelectBios(bios_pref, g_core->IsIPLLoaded())) {
        brimir_log(RETRO_LOG_INFO, "Loading BIOS...");
        
        // Map of BIOS option keys to filenames
        struct BIOSEntry {
            const char* key;
            const char* filename;
        };
        
        static const BIOSEntry bios_map[] = {
            { "jp_101", "Sega Saturn BIOS v1.01 (JAP).bin" },
            { "jp_100", "Sega Saturn BIOS v1.00 (JAP).bin" },
            { "us_101", "sega_101.bin" },
            { "us_100", "mpr-17933.bin" },
            { "eu_100", "sega_100.bin" },
            { "eu_alt", "Sega Saturn BIOS (EUR).bin" },
        };
        static const int bios_count = sizeof(bios_map) / sizeof(bios_map[0]);
        
        bool bios_loaded = false;
        
        // If user selected a specific BIOS, try only that one
        if (strcmp(bios_pref, "auto") != 0) {
            for (int i = 0; i < bios_count; i++) {
                if (strcmp(bios_pref, bios_map[i].key) == 0) {
                    char bios_path[4096];
                    snprintf(bios_path, sizeof(bios_path), "%s%c%s", system_dir,
#ifdef _WIN32
                        '\\',
#else
                        '/',
#endif
                        bios_map[i].filename);
                    
                    if (g_core->LoadIPLFromFile(bios_path)) {
                        brimir_log(RETRO_LOG_INFO, "Loaded BIOS: %s", bios_map[i].filename);
                        bios_loaded = true;
                    } else {
                        brimir_log(RETRO_LOG_ERROR, "Selected BIOS not found: %s", bios_map[i].filename);
                    }
                    break;
                }
            }
        } else {
            // Auto: the BIOS of the disc's region, else any available one; no content: Japanese first (bios_select.hpp)
            const uint16_t area_codes = g_core->ReadContentAreaCodes(no_content ? nullptr : game->path);
            const brimir::DiscRegion region = brimir::DiscRegionFromAreaCodes(area_codes);
            const std::string filename = g_core->LoadAutoIPL(system_dir, region);
            if (!filename.empty()) {
                const brimir::DiscRegion loaded = g_core->GetLoadedIPLRegion();
                brimir_log(RETRO_LOG_INFO,
                           "Auto-detected and loaded BIOS: %s (disc areas: %s, disc region: %s, BIOS region: %s)",
                           filename.c_str(), brimir_area_letters(area_codes).c_str(), brimir_region_name(region),
                           brimir_region_name(loaded));
                bios_loaded = true;
            }
        }
        
        if (!bios_loaded) {
            brimir_log(RETRO_LOG_ERROR, "Failed to load BIOS. Place one of the following in system directory: %s", system_dir);
            brimir_log(RETRO_LOG_ERROR, "  - Sega Saturn BIOS v1.01 (JAP).bin (JP v1.01)");
            brimir_log(RETRO_LOG_ERROR, "  - Sega Saturn BIOS v1.00 (JAP).bin (JP v1.00)");
            brimir_log(RETRO_LOG_ERROR, "  - sega_101.bin (JP v1.01)");
            brimir_log(RETRO_LOG_ERROR, "  - mpr-17933.bin (US/EU v1.00)");
            brimir_log(RETRO_LOG_ERROR, "  - sega_100.bin (JP v1.00)");
            brimir_log(RETRO_LOG_ERROR, "  - Sega Saturn BIOS (EUR).bin (US/EU)");
            brimir_log(RETRO_LOG_ERROR, "Note: sega1003.bin (JP v1.003) is NOT supported due to compatibility issues");
            return false;
        }
    }
    
    // Before LoadGame, which applies the mode again once the RTC file is read (no content: applies now).
    g_options.rtc_mode = get_option_value("brimir_rtc_mode", "virtual");
    g_core->SetRTCMode(g_options.rtc_mode == "host" ? brimir::RTCMode::Host : brimir::RTCMode::Virtual);
    g_options.cartridge = get_option_value("brimir_cartridge", "auto");
    g_core->SetCartridgeOverride(brimir_cartridge_choice(g_options.cartridge.c_str()));
    g_options.sh2_cache = get_option_value("brimir_sh2_cache", "disabled");
    g_core->SetSH2CacheEmulation(g_options.sh2_cache == "enabled");
    g_options.cdblock_lle = get_option_value("brimir_cdblock_lle", "disabled");
    g_core->SetCDBlockLLE(g_options.cdblock_lle == "enabled");
    g_options.cd_preload = get_option_value("brimir_cd_preload", "enabled");
    g_core->SetDiscPreloadEnabled(g_options.cd_preload == "enabled");
    if (no_content) {
        g_core->ApplyLoadTimeOptions(system_dir); // LoadGame applies them for content
    }

    if (!no_content) {
        brimir_log(RETRO_LOG_INFO, "Loading game: %s", game->path);

        if (!g_core->LoadGame(game->path, save_dir, system_dir)) {
            const std::string& error = g_core->GetLastError();
            brimir_log(RETRO_LOG_ERROR, "Failed to load game: %s",
                error.empty() ? "(no error message)" : error.c_str());
            // A zip or 7z (an ST-V set, or one the core refuses) fails for a reason the player can fix: a missing BIOS
            // or ROM file, a damaged archive. Say it on screen, not only in the log.
            if (archive_content && environ_cb) {
                static std::string text;
                text = "Brimir: " + (error.empty() ? std::string("the archive could not be loaded") : error);
                retro_message message{text.c_str(), 600};
                environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
            }
            log_backup_ram_save_error();
            return false;
        }

        brimir_log(RETRO_LOG_INFO, "Game loaded successfully");
        if (g_core->IsSTVLoaded()) {
            brimir_log(RETRO_LOG_INFO, "%s", g_core->GetSTVLoadDescription().c_str());
        } else if (g_core->IsDiscPreloadEnabled()) {
            brimir_log(RETRO_LOG_INFO, "Disc: copied into memory in the background if it is at most %llu MB",
                       static_cast<unsigned long long>(ymir::media::PreloadQueue::DefaultBudget() / 1000000));
        } else {
            brimir_log(RETRO_LOG_INFO, "Disc: read from the file (Preload Disc to RAM is off)");
        }
        log_backup_ram_save_error();
        brimir_log(RETRO_LOG_INFO, "Cartridge: %s", g_core->GetCartridgeDescription().c_str());
        if (const std::string& cartMessage = g_core->GetLastCartridgeMessage(); !cartMessage.empty()) {
            brimir_log(RETRO_LOG_WARN, "Cartridge: %s", cartMessage.c_str());
            if (environ_cb) {
                static std::string text;
                text = "Brimir: " + cartMessage;
                retro_message message{text.c_str(), 600};
                environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
            }
        }
    }

    // An unrecognised ROM is used (Ymir's database lists the known dumps), with a warning
    const std::string& cdblockDescription = g_core->GetCDBlockDescription();
    const bool unrecognisedROM = g_core->IsCDBlockLLEActive() && !g_core->IsCDBlockROMRecognised();
    brimir_log(unrecognisedROM ? RETRO_LOG_WARN : RETRO_LOG_INFO, "CD Block: %s", cdblockDescription.c_str());
    if (unrecognisedROM && environ_cb) {
        static std::string text;
        text = "Brimir: CD Block LLE uses " + cdblockDescription + "; it may not work";
        retro_message message{text.c_str(), 600};
        environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
    }
    if (const std::string& cdblockMessage = g_core->GetLastCDBlockMessage(); !cdblockMessage.empty()) {
        brimir_log(RETRO_LOG_WARN, "CD Block: %s", cdblockMessage.c_str());
        if (environ_cb) {
            static std::string text;
            text = "Brimir: " + cdblockMessage;
            retro_message message{text.c_str(), 600};
            environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
        }
    }
    if (g_core->IsSH2CacheEmulationActive()) {
        brimir_log(RETRO_LOG_INFO, "SH-2 cache emulation: on (%s)",
                   g_options.sh2_cache == "enabled" ? "option" : "game database");
    }
    g_jitCacheNoted = false;

    apply_fixed_rtc();

    // Apply core options after the disc is loaded. Region autodetection happens
    // during disc loading, so options that disable it must not be applied until
    // afterwards (otherwise the system would stay at the default Japan area code).
#ifdef BRIMIR_GPU_RENDERER
    g_loadingContent = true;
#endif
    apply_core_options(true);

    // The disc's widescreen hack, with the option as just applied
    if (const brimir::WidescreenHack* hack = g_core->GetWidescreenHack()) {
        brimir_log(RETRO_LOG_INFO, "Widescreen Hack: %.*s (%.*s), %s; %s (codes by Esppiral, paul_met and privateye)",
                   static_cast<int>(hack->title.size()), hack->title.data(), static_cast<int>(hack->region.size()),
                   hack->region.data(), hack->verified ? "tested in Brimir" : "applied as published",
                   g_core->IsWidescreenHackActive() ? "on" : "off (core option)");
    }

    // A vertical ST-V game under an explicit Screen Rotation that does not turn it upright: say how to fix it, once
    if (environ_cb) {
        const brimir::stv::GameInfo* stvGame = g_core->GetSTVGame();
        const char* hint = brimir_rotation_hint(get_option_value("brimir_rotation", "auto"), stvGame != nullptr,
                                                stvGame != nullptr ? static_cast<int>(stvGame->rotation) : 0);
        if (hint != nullptr) {
            brimir_log(RETRO_LOG_INFO, "%s", hint);
            static std::string text;
            text = hint;
            retro_message message{text.c_str(), 300};
            environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
        }
    }

    // An untested ST-V game: say so once, after the other load messages so none of them replaces it
    if (const std::string& notice = g_core->GetSTVNotice(); !notice.empty()) {
        brimir_log(RETRO_LOG_WARN, "%s", notice.c_str());
        if (environ_cb) {
            static std::string text;
            text = notice;
            retro_message message{text.c_str(), 600};
            environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
        }
    }

#ifdef BRIMIR_GPU_RENDERER
    g_loadingContent = false;
    // The renderer applies at content load. With Vulkan or OpenGL the frontend builds the context after this function
    // returns (context_reset); the maximum geometry reported below already accounts for it. One API per load: a GPU
    // renderer an earlier load left installed (retro_unload_game normally reverted it) goes first.
    if (g_core->GetGpuRenderer()) {
        revert_gpu_renderer();
    }
#ifdef BRIMIR_VULKAN
    g_vulkanRequested = false;
#endif
#ifdef BRIMIR_OPENGL
    g_glRequested = false;
#endif
    g_options.renderer = get_option_value("brimir_renderer", "software");
#endif
#ifdef BRIMIR_VULKAN
    if (g_options.renderer == "vulkan") {
        using brimir::libretro::VulkanRequest;
        std::string reason;
        switch (brimir::libretro::RequestVulkanContext(environ_cb, vulkan_context_reset, vulkan_context_destroy,
                                                       log_cb, reason)) {
        case VulkanRequest::Accepted:
            g_vulkanRequested = true;
            brimir::libretro::ClaimHwContext(&g_hwContextToken);
            brimir_log(RETRO_LOG_INFO, "Vulkan renderer requested");
            break;
        case VulkanRequest::NotVulkanDriver:
            brimir_log(RETRO_LOG_WARN,
                       "Vulkan renderer selected but the frontend video driver is not Vulkan; using software");
            break;
        case VulkanRequest::Refused:
            brimir_log(RETRO_LOG_WARN, "Vulkan renderer unavailable, falling back to software: %s", reason.c_str());
            break;
        }
        g_deviceReport.fallbackReason = g_vulkanRequested ? std::string() : reason;
    }
#endif
#ifdef BRIMIR_OPENGL
    if (g_options.renderer == "opengl") {
        using brimir::libretro::GlRequest;
        std::string reason;
        switch (brimir::libretro::RequestGlContext(environ_cb, gl_context_reset, gl_context_destroy, log_cb, reason)) {
        case GlRequest::Accepted:
            g_glRequested = true;
            brimir::libretro::ClaimHwContext(&g_hwContextToken);
            brimir_log(RETRO_LOG_INFO, "OpenGL renderer requested");
            break;
        case GlRequest::NotGlDriver:
            brimir_log(RETRO_LOG_WARN,
                       "OpenGL renderer selected but the frontend video driver is not OpenGL; using software");
            break;
        case GlRequest::Refused:
            brimir_log(RETRO_LOG_WARN, "OpenGL renderer unavailable, falling back to software: %s", reason.c_str());
            break;
        }
        g_deviceReport.openGl = true;
        g_deviceReport.fallbackReason = g_glRequested ? std::string() : reason;
    }
    // The software renderer on an OpenGL video driver: the line names the OpenGL context (none: none is asked for)
    if (g_options.renderer != "opengl" && g_options.renderer != "vulkan" &&
        brimir::libretro::FrontendPrefersGl(environ_cb)) {
        g_deviceReport.openGl = true;
    }
#endif
#if defined(BRIMIR_VULKAN) && defined(BRIMIR_OPENGL)
    // At most one output: the other API's, from an earlier load in this instance (its context destroyed at that
    // unload), is forgotten without an API call.
    if (g_glRequested && g_vulkanOutput) {
        g_vulkanOutput->Abandon();
        g_vulkanOutput.reset();
    }
    if (g_vulkanRequested && g_glOutput) {
        g_glOutput->Abandon();
        g_glOutput.reset();
    }
#endif
#ifdef BRIMIR_GPU_RENDERER
    note_internal_resolution(); // the software renderer: native frames (a GPU request waits for its context_reset)
#endif

    g_core->SetRenderer("software");

    // Work RAM view for achievements and RetroArch cheats / memory viewer.
    publish_ram_view();
    g_memdesc[0].ptr = g_ramView.Data();
    g_memdesc[1].ptr = g_ramView.Data() + brimir::RamView::kHighOffset;

    static struct retro_memory_map mmap = {
        .descriptors     = g_memdesc,
        .num_descriptors = g_memdesc_count,
    };
    environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &mmap);

    bool achievements = true;
    environ_cb(RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS, &achievements);

    // The content's own descriptors: the arcade functions for an ST-V game, the ports' Saturn devices again for a Saturn
    // game after an ST-V one in the same instance (Saturn content after Saturn content keeps what is set)
    if (g_core->IsSTVLoaded() || g_stvDescriptorsActive) {
        set_input_descriptors(environ_cb);
    }

    return true;
}

RETRO_API bool retro_load_game_special(unsigned game_type, const struct retro_game_info* info, size_t num_info) {
    // Not used for Saturn
    (void)game_type;
    (void)info;
    (void)num_info;
    return false;
}

RETRO_API void retro_unload_game(void) {
    brimir_log(RETRO_LOG_INFO, "Unloading game");

    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    // A C++ exception must never cross the libretro C ABI: the frontend cannot catch it and
    // the process dies (issue #7). Log it instead so the cause is visible in the frontend log.
    try {
        if (g_core) {
            // Read by brimir_vkhost (its state proofs check that run-ahead loads took the reuse path)
            brimir_log(RETRO_LOG_INFO, "Save states: %llu loads reused the state just saved",
                       static_cast<unsigned long long>(g_core->GetReusedStateLoads()));
            log_a64_jit();
            g_core->UnloadGame();
            log_cartridge_save_error();
            log_backup_ram_notice();
            log_backup_ram_save_error();
            g_cartridgeFlushFrames = 0;
            g_stateLoadedBeforeRun = false;
#ifdef BRIMIR_GPU_RENDERER
            // The next content chooses its renderer (and API) again. The frontend has normally destroyed the context
            // already (the renderer is detached then). The state is discarded: no VDP1 readback.
            revert_gpu_renderer();
            g_core->SetVertexTracking(false);
            g_exactCorners = ExactCorners::Off;
#endif
        }
    } catch (const std::exception& e) {
        brimir_log(RETRO_LOG_ERROR, "Exception while unloading game: %s", e.what());
    } catch (...) {
        brimir_log(RETRO_LOG_ERROR, "Unknown exception while unloading game");
    }
    reset_frame_state();
    g_ramView.Clear();
    g_cheats.Reset();
    if (g_stvDescriptorsActive) {
        set_input_descriptors(environ_cb); // the system is a Saturn again
    }
#ifdef BRIMIR_GPU_RENDERER
    // RetroArch destroys the context (context_destroy) before unloading (revert_gpu_renderer above handles a frontend
    // that does not); nothing GPU-side happens here.
#ifdef BRIMIR_VULKAN
    g_vulkanRequested = false;
#endif
#ifdef BRIMIR_OPENGL
    g_glRequested = false;
#endif
    brimir::libretro::ReleaseHwContext(&g_hwContextToken);
#endif
}

// Disk control callbacks

static bool disk_set_eject_state(bool ejected) {
    return guarded_callback("disk_set_eject_state", false, [&]() -> bool {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) return false;
        return g_core->SetEjectState(ejected);
    });
}

static bool disk_get_eject_state(void) {
    return guarded_callback("disk_get_eject_state", false, [&]() -> bool {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) return false;
        return g_core->GetEjectState();
    });
}

static unsigned disk_get_image_index(void) {
    return guarded_callback("disk_get_image_index", 0u, [&]() -> unsigned {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) return 0;
        return static_cast<unsigned>(g_core->GetCurrentDiscIndex());
    });
}

static bool disk_set_image_index(unsigned index) {
    return guarded_callback("disk_set_image_index", false, [&]() -> bool {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) return false;
        if (g_core->SetDiscIndex(index)) {
            return true;
        }
        if (!g_core->GetLastError().empty()) {
            brimir_log(RETRO_LOG_WARN, "Disc swap to image %u failed: %s", index, g_core->GetLastError().c_str());
        }
        return false;
    });
}

static unsigned disk_get_num_images(void) {
    return guarded_callback("disk_get_num_images", 0u, [&]() -> unsigned {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) return 0;
        return static_cast<unsigned>(g_core->GetNumDiscs());
    });
}

static bool disk_replace_image_index(unsigned index, const struct retro_game_info* info) {
    return guarded_callback("disk_replace_image_index", false, [&]() -> bool {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) return false;
        if (info) {
            return g_core->ReplaceDiscIndex(index, info->path);
        } else {
            return g_core->ReplaceDiscIndex(index, nullptr);
        }
    });
}

static bool disk_add_image_index(void) {
    return guarded_callback("disk_add_image_index", false, [&]() -> bool {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) return false;
        return g_core->AddDiscIndex();
    });
}

static bool disk_set_initial_image(unsigned index, const char* path) {
    return guarded_callback("disk_set_initial_image", false, [&]() -> bool {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) return false;
        return g_core->SetInitialDisc(index, path);
    });
}

static bool disk_get_image_path(unsigned index, char* s, size_t len) {
    return guarded_callback("disk_get_image_path", false, [&]() -> bool {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) return false;
        return g_core->GetDiscPath(index, s, len);
    });
}

static bool disk_get_image_label(unsigned index, char* s, size_t len) {
    return guarded_callback("disk_get_image_label", false, [&]() -> bool {
        std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
        if (!g_core) return false;
        return g_core->GetDiscLabel(index, s, len);
    });
}

RETRO_API unsigned retro_get_region(void) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    if (g_core && g_core->IsGameLoaded()) {
        return g_core->GetConsoleRegion() == brimir::ConsoleRegion::PAL
               ? RETRO_REGION_PAL
               : RETRO_REGION_NTSC;
    }
    return RETRO_REGION_NTSC;
}

RETRO_API void* retro_get_memory_data(unsigned id) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    if (!g_core) {
        return nullptr;
    }
    
    switch (id) {
        case RETRO_MEMORY_SAVE_RAM:
            return g_noContentSession ? nullptr : g_core->GetSRAMData();
        case RETRO_MEMORY_SYSTEM_RAM:
            return g_ramView.Data();
        default:
            return nullptr;
    }
}

RETRO_API size_t retro_get_memory_size(unsigned id) {
    std::lock_guard<std::recursive_mutex> lock(g_coreMutex);
    if (!g_core) {
        return 0;
    }
    
    switch (id) {
        case RETRO_MEMORY_SAVE_RAM:
            return g_noContentSession ? 0 : g_core->GetSRAMSize();
        case RETRO_MEMORY_SYSTEM_RAM:
            return brimir::RamView::kSize;
        default:
            return 0;
    }
}
