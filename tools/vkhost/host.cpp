// Brimir - brimir_vkhost: headless libretro host
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "host.hpp"

#ifdef BRIMIR_VULKAN
#include <libretro_vulkan.h>
#endif

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <type_traits>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace vkhost {

namespace {

// Command numbers without the EXPERIMENTAL/PRIVATE flag bits, for the dispatch switch.
constexpr unsigned kEnv(unsigned cmd) {
    return cmd & ~(RETRO_ENVIRONMENT_EXPERIMENTAL | RETRO_ENVIRONMENT_PRIVATE);
}

// Libretro callbacks carry no user data: one set of thunks per instance slot.
constexpr int kMaxHosts = 2;
LibretroHost* g_hosts[kMaxHosts] = {};

// --input-pattern: the seed (0: no input) and the frame whose input the instances read.
uint32_t g_inputSeed = 0;
int g_inputOffset = 0;
int g_inputFrame = 0;
// The libretro input contract (retro_run: input_poll at least once; Brimir: exactly once, and input only inside
// retro_run) and when in the run the core first asks for input (brimir_input_read_timing), over all instances
struct InputCallStats {
    bool inRun = false;
    int pollsThisRun = 0;
    bool stateThisRun = false;
    std::chrono::steady_clock::time_point runStart;
    uint64_t runs = 0;
    uint64_t runsWithState = 0;
    uint64_t outsideRun = 0;
    int minPolls = INT32_MAX;
    int maxPolls = 0;
    double firstStateSum = 0.0;
    double firstStateMax = 0.0;
    double runSum = 0.0;
} g_inputCalls;

// --press: port 1's RetroPad buttons held at given frames
std::vector<HostConfig::Press> g_presses;

// The --press buttons held at the current input frame, as a RetroPad bitmask
int16_t PressedMask() {
    uint32_t mask = 0;
    for (const auto& press : g_presses) {
        if (g_inputFrame >= press.frame && g_inputFrame < press.frame + press.hold) {
            mask |= 1u << press.id;
        }
    }
    return static_cast<int16_t>(mask);
}

uint64_t SplitMix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

// Scripted input: held for 6 frames at a time (mouse movement changes every frame), so games see presses, holds and
// releases. A function of its arguments only.
int16_t ScriptedInput(unsigned port, unsigned device, unsigned index, unsigned id) {
    const uint64_t period = static_cast<uint64_t>(g_inputFrame / 6);
    const auto draw = [&](uint64_t salt, uint64_t time, unsigned which) {
        return SplitMix(SplitMix(SplitMix(g_inputSeed ^ (time << 20)) ^ (uint64_t{port} << 8) ^ (uint64_t{device} << 16) ^
                                 (uint64_t{index} << 24) ^ (uint64_t{which} << 32)) ^
                        salt);
    };
    switch (device & RETRO_DEVICE_MASK) {
    case RETRO_DEVICE_JOYPAD: {
        // About one button in four pressed (two draws ANDed); one mask for the bitmask and the per-button queries
        const uint64_t mask = draw(1, period, 0) & draw(2, period, 0) & 0xFFFF;
        if (id == RETRO_DEVICE_ID_JOYPAD_MASK) {
            return static_cast<int16_t>(mask);
        }
        return static_cast<int16_t>((mask >> id) & 1);
    }
    case RETRO_DEVICE_ANALOG:
        if (index == RETRO_DEVICE_INDEX_ANALOG_BUTTON) {
            return static_cast<int16_t>(draw(3, period, id) & 0x7FFF);
        }
        return static_cast<int16_t>(draw(3, period, id) & 0xFFFF);
    case RETRO_DEVICE_MOUSE:
        if (id == RETRO_DEVICE_ID_MOUSE_X || id == RETRO_DEVICE_ID_MOUSE_Y) {
            return static_cast<int16_t>(static_cast<int>(draw(4, static_cast<uint64_t>(g_inputFrame), id) % 41) - 20);
        }
        return static_cast<int16_t>(draw(5, period, id) % 3 == 0);
    case RETRO_DEVICE_LIGHTGUN:
        if (id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X || id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y) {
            return static_cast<int16_t>(static_cast<int32_t>(draw(6, period, id) % 0xFFFF) - 0x7FFF);
        }
        if (id == RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN) {
            return static_cast<int16_t>(draw(7, period, id) % 8 == 0);
        }
        return static_cast<int16_t>(draw(8, period, id) % 3 == 0);
    default: return 0;
    }
}
bool g_verbose = false;

// Shared library handle, loaded the way a frontend does.
class DynLib {
public:
    DynLib() = default;
    ~DynLib() { Close(); }
    DynLib(const DynLib&) = delete;
    DynLib& operator=(const DynLib&) = delete;

    bool Open(const std::string& path, std::string& error) {
#ifdef _WIN32
        m_handle = LoadLibraryExA(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (m_handle == nullptr) {
            error = "LoadLibrary failed (error " + std::to_string(GetLastError()) + ")";
        }
#else
        m_handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (m_handle == nullptr) {
            const char* message = dlerror();
            error = message != nullptr ? message : "dlopen failed";
        }
#endif
        return m_handle != nullptr;
    }

    void Close() {
        if (m_handle == nullptr) {
            return;
        }
#ifdef _WIN32
        FreeLibrary(static_cast<HMODULE>(m_handle));
#else
        dlclose(m_handle);
#endif
        m_handle = nullptr;
    }

    void* Symbol(const char* name) const {
#ifdef _WIN32
        return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(m_handle), name));
#else
        return dlsym(m_handle, name);
#endif
    }

    // Where the library is mapped: the HMODULE on Windows, elsewhere the base dladdr reports for one of its symbols.
    uintptr_t Base(void* symbol) const {
#ifdef _WIN32
        (void)symbol;
        return reinterpret_cast<uintptr_t>(m_handle);
#else
        Dl_info info{};
        if (symbol == nullptr || dladdr(symbol, &info) == 0) {
            return 0;
        }
        return reinterpret_cast<uintptr_t>(info.dli_fbase);
#endif
    }

private:
    void* m_handle = nullptr;
};

template <int Slot>
void RETRO_CALLCONV LogCallback(enum retro_log_level level, const char* fmt, ...) {
    char text[4096];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    // --probe lines are collected, not printed.
    if (std::strstr(text, "VDP2 probe: ") != nullptr && g_hosts[Slot] != nullptr && g_hosts[Slot]->ProbeLine(text)) {
        return;
    }
    if (std::strstr(text, "VDP1 probe: ") != nullptr && g_hosts[Slot] != nullptr &&
        g_hosts[Slot]->Vdp1ProbeLine(text)) {
        return;
    }
    if (std::strstr(text, "OpenGL probe: frame_gpu_us ") != nullptr && g_hosts[Slot] != nullptr &&
        g_hosts[Slot]->FrameGpuLine(text)) {
        return;
    }
    if (std::strstr(text, "GPU passes: ") != nullptr && g_hosts[Slot] != nullptr && g_hosts[Slot]->PassLine(text)) {
        return;
    }
    if (g_hosts[Slot] != nullptr) {
        g_hosts[Slot]->CoreLogLine(text);
    }
    if (level == RETRO_LOG_DEBUG && !g_verbose) {
        return;
    }
    static const char* const names[] = {"debug", "info", "warn", "error"};
    const unsigned index = static_cast<unsigned>(level);
    std::fprintf(stderr, Slot == 0 ? "[core %s] %s" : "[core#2 %s] %s", index < 4 ? names[index] : "?", text);
}

bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// The .srm paths: the strings the core gets (GET_SAVE_DIRECTORY, the content path, library_name) are UTF-8 for a
// libretro core, so they are read as UTF-8 here too (not in the Windows ANSI code page) and the files opened by path.
std::filesystem::path PathFromUtf8(const std::string& text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::string PathToUtf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// A Saturn backup RAM image (data bytes): formatted ones start with "BackUpRam Format"; all zero is unformatted too.
const char* DescribeBackupRam(const uint8_t* data, size_t size) {
    static constexpr char kHeader[] = "BackUpRam Format";
    if (size >= 16 && std::memcmp(data, kHeader, 16) == 0) {
        return "formatted";
    }
    return std::all_of(data, data + size, [](uint8_t b) { return b == 0; }) ? "all zero (unformatted)" : "unformatted";
}

size_t NonZeroBytes(const uint8_t* data, size_t size) {
    return static_cast<size_t>(std::count_if(data, data + size, [](uint8_t b) { return b != 0; }));
}

} // namespace

struct LibretroHost::Api {
    DynLib lib;
    void (*set_environment)(retro_environment_t) = nullptr;
    void (*set_video_refresh)(retro_video_refresh_t) = nullptr;
    void (*set_audio_sample)(retro_audio_sample_t) = nullptr;
    void (*set_audio_sample_batch)(retro_audio_sample_batch_t) = nullptr;
    void (*set_input_poll)(retro_input_poll_t) = nullptr;
    void (*set_input_state)(retro_input_state_t) = nullptr;
    void (*init)() = nullptr;
    void (*deinit)() = nullptr;
    unsigned (*api_version)() = nullptr;
    void (*get_system_info)(retro_system_info*) = nullptr;
    void (*get_system_av_info)(retro_system_av_info*) = nullptr;
    bool (*load_game)(const retro_game_info*) = nullptr;
    void (*unload_game)() = nullptr;
    void (*run)() = nullptr;
    size_t (*serialize_size)() = nullptr;
    bool (*serialize)(void*, size_t) = nullptr;
    bool (*unserialize)(const void*, size_t) = nullptr;
    void* (*get_memory_data)(unsigned) = nullptr;
    size_t (*get_memory_size)(unsigned) = nullptr;
    void (*cheat_reset)() = nullptr;
    void (*cheat_set)(unsigned, bool, const char*) = nullptr;
    void (*set_controller_port_device)(unsigned, unsigned) = nullptr;
};

LibretroHost::LibretroHost() = default;

LibretroHost::~LibretroHost() {
    Unload();
}

bool LibretroHost::Load(const HostConfig& config, const std::string& systemDir, const std::string& saveDir) {
    if (m_slot >= 0) {
        std::fprintf(stderr, "vkhost: this host already has a core loaded\n");
        return false;
    }
    int slot = 0;
    while (slot < kMaxHosts && g_hosts[slot] != nullptr) {
        ++slot;
    }
    if (slot == kMaxHosts) {
        std::fprintf(stderr, "vkhost: at most %d cores can be loaded at a time\n", kMaxHosts);
        return false;
    }
    m_systemDir = systemDir;
    m_saveDir = saveDir;
    m_verbose = config.verbose;
    g_verbose = config.verbose;
    m_overrides.clear();
    for (const auto& [key, value] : config.options) {
        m_overrides[key] = value;
    }
    m_refuseHw = config.refuseHw;
    m_preferGl = config.preferGl;
    m_preferVulkan = config.preferVulkan;
    m_secondInstance = config.secondInstance;
    m_secondInstanceOnVulkan = config.secondInstanceOnVulkan;
    m_secondInstanceOnGl = config.secondInstanceOnGl;
    m_loadGameFailed = false;
    m_growMaskAt = config.growMaskAt;
    m_resetInRun = config.resetInRun;
    m_resetInPresent = config.resetInPresent;
    m_frameIndex = 0;
    m_probeFrames.clear();
    m_vdp1ProbeFrames.clear();
    m_frameGpuMicros.clear();
    m_passNames.clear();
    m_passFrames.clear();
    if (config.probePasses) {
        // Read by the core when it installs the Vulkan VDP renderer
#ifdef _WIN32
        _putenv_s("BRIMIR_GPU_PASS_PROFILE", "1");
#else
        setenv("BRIMIR_GPU_PASS_PROFILE", "1", 1);
#endif
    }
    if (config.probe) {
        // The core reads BRIMIR_VDP2_PROBE when it installs the Vulkan VDP renderer, BRIMIR_VDP1_PROBE on its first
        // retro_run (only cores built with BRIMIR_VDP1_PROBE=ON count VDP1 work).
#ifdef _WIN32
        _putenv_s("BRIMIR_VDP2_PROBE", "1");
        _putenv_s("BRIMIR_VDP1_PROBE", "1");
#else
        setenv("BRIMIR_VDP2_PROBE", "1", 1);
        setenv("BRIMIR_VDP1_PROBE", "1", 1);
#endif
    }
    if (config.gpuVdp1 || config.softwareVdp1) {
        // The core reads BRIMIR_VDP1_GPU when it first attaches the Vulkan or OpenGL VDP renderer (VDP1 on the GPU
        // unless 0).
        const char* value = config.softwareVdp1 ? "0" : "1";
#ifdef _WIN32
        _putenv_s("BRIMIR_VDP1_GPU", value);
#else
        setenv("BRIMIR_VDP1_GPU", value, 1);
#endif
    }
#ifndef BRIMIR_VULKAN
    if (config.vulkan) {
        throw VulkanUnavailable("this brimir_vkhost was built without Vulkan (BRIMIR_VULKAN off)");
    }
#endif
#ifndef BRIMIR_OPENGL
    if (config.opengl) {
        throw GlUnavailable("this brimir_vkhost was built without OpenGL (BRIMIR_OPENGL off)");
    }
#endif
#ifdef BRIMIR_OPENGL
    if (config.opengl && !config.refuseHw) {
        // Like a frontend's video driver, the context exists before the core is loaded.
        m_gl = std::make_unique<GlProvider>(config.fakeGlMajor, config.fakeGlMinor, config.verbose, !config.noValidation,
                                            config.serializeContext);
        if (config.failSerializeWaits) {
            m_gl->SetFailSerializeWaits(true);
            std::fprintf(stderr, "vkhost: opengl: --fail-serialize-waits: the core's glClientWaitSync in "
                                 "retro_serialize answers GL_WAIT_FAILED\n");
        }
        GlAllocations& allocations = m_gl->Allocations();
        allocations.SetFailAllocAbove(config.failAllocAboveMiB << 20);
        allocations.SetFailAllocRuns(config.failAllocFirst, config.failAllocEnd);
        allocations.SetFailAllocTotalAbove(config.failAllocTotalAboveMiB << 20);
        allocations.SetFailOutputImagesAbove(config.failOutputImagesAbove);
        allocations.SetFailOutputImagesRuns(config.failOutputImagesFirst, config.failOutputImagesEnd);
    }
#endif
#ifdef BRIMIR_VULKAN
    if (config.vulkan && !config.refuseHw) {
        // Like a frontend's video driver, the instance and device exist before the core is loaded.
        m_vulkan = std::make_unique<VulkanProvider>(config.fakeApi, !config.noValidation);
        if (config.growMaskAt >= 0) {
            m_vulkan->SetSyncSlots(1);
        }
        m_vulkan->SetFailComputeOnGrow(config.failComputeOnGrow);
        m_vulkan->SetFailComputeOnReset(config.failComputeOnReset);
        m_vulkan->SetFailAllocAbove(config.failAllocAboveMiB << 20);
        m_vulkan->SetFailAllocRuns(config.failAllocFirst, config.failAllocEnd);
        m_vulkan->SetFailAllocTotalAbove(config.failAllocTotalAboveMiB << 20);
        if (config.failOutputImagesOnGrow) {
            m_vulkan->SetFailOutputImagesOnGrow(config.failOutputImagesAbove);
        } else {
            m_vulkan->SetFailOutputImagesAbove(config.failOutputImagesAbove);
        }
        m_vulkan->SetFailSubmits(config.failSubmitAt, config.failSubmits);
        m_vulkan->SetFailOutputImagesRuns(config.failOutputImagesFirst, config.failOutputImagesEnd);
    }
    m_deferImageRead = m_vulkan ? config.deferImageRead : 0;
#else
    m_deferImageRead = 0;
#endif
    m_haveCaptured = false;
    m_deferred.clear();
    m_frameScale = 0;
    m_reusedStateLoads = 0;
    m_optionsUpdated = false;
    m_systemAvInfoCalls = 0;
    m_geometryCalls = 0;
    m_messages = 0;

    auto api = std::make_unique<Api>();
    std::string error;
    if (!api->lib.Open(config.corePath, error)) {
        std::fprintf(stderr, "vkhost: cannot load core %s: %s\n", config.corePath.c_str(), error.c_str());
        return false;
    }
    bool missing = false;
    const auto resolve = [&](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(api->lib.Symbol(name));
        if (fn == nullptr) {
            std::fprintf(stderr, "vkhost: core does not export %s\n", name);
            missing = true;
        }
    };
    resolve(api->set_environment, "retro_set_environment");
    resolve(api->set_video_refresh, "retro_set_video_refresh");
    resolve(api->set_audio_sample, "retro_set_audio_sample");
    resolve(api->set_audio_sample_batch, "retro_set_audio_sample_batch");
    resolve(api->set_input_poll, "retro_set_input_poll");
    resolve(api->set_input_state, "retro_set_input_state");
    resolve(api->init, "retro_init");
    resolve(api->deinit, "retro_deinit");
    resolve(api->api_version, "retro_api_version");
    resolve(api->get_system_info, "retro_get_system_info");
    resolve(api->get_system_av_info, "retro_get_system_av_info");
    resolve(api->load_game, "retro_load_game");
    resolve(api->unload_game, "retro_unload_game");
    resolve(api->run, "retro_run");
    resolve(api->serialize_size, "retro_serialize_size");
    resolve(api->serialize, "retro_serialize");
    resolve(api->unserialize, "retro_unserialize");
    resolve(api->get_memory_data, "retro_get_memory_data");
    resolve(api->get_memory_size, "retro_get_memory_size");
    resolve(api->cheat_reset, "retro_cheat_reset");
    resolve(api->cheat_set, "retro_cheat_set");
    resolve(api->set_controller_port_device, "retro_set_controller_port_device");
    if (missing) {
        return false;
    }
    // tools/perf reads it (gpu_measure.csv's coreBase): whether a timing follows the core's load address.
    std::fprintf(stderr, "vkhost: core module base 0x%llx\n",
                 static_cast<unsigned long long>(api->lib.Base(api->lib.Symbol("retro_run"))));
    if (api->api_version() != RETRO_API_VERSION) {
        std::fprintf(stderr, "vkhost: core reports libretro API version %u, expected %u\n", api->api_version(),
                     static_cast<unsigned>(RETRO_API_VERSION));
        return false;
    }

    m_api = std::move(api);
    m_slot = slot;
    g_hosts[slot] = this;

    // RetroArch order: environment, init, the other callbacks, then the content.
    m_api->set_environment(slot == 0 ? &LibretroHost::EnvironmentThunk<0> : &LibretroHost::EnvironmentThunk<1>);
    m_api->init();
    m_coreInitialized = true;
    m_api->set_video_refresh(slot == 0 ? &LibretroHost::VideoThunk<0> : &LibretroHost::VideoThunk<1>);
    m_api->set_audio_sample(&LibretroHost::AudioSampleThunk);
    m_api->set_audio_sample_batch(&LibretroHost::AudioBatchThunk);
    m_api->set_input_poll(&LibretroHost::InputPollThunk);
    m_api->set_input_state(&LibretroHost::InputStateThunk);

    retro_system_info info{};
    m_api->get_system_info(&info);
    std::fprintf(stderr, "vkhost: core %s %s\n", info.library_name != nullptr ? info.library_name : "?",
                 info.library_version != nullptr ? info.library_version : "?");
    std::fprintf(stderr, "vkhost: content need_fullpath %d block_extract %d extensions %s\n", info.need_fullpath ? 1 : 0,
                 info.block_extract ? 1 : 0, info.valid_extensions != nullptr ? info.valid_extensions : "?");

    retro_game_info game{};
    std::vector<uint8_t> gameData;
    const bool hasGame = !config.gamePath.empty();
    if (hasGame) {
        game.path = config.gamePath.c_str();
        if (!info.need_fullpath) {
            if (!ReadWholeFile(config.gamePath, gameData)) {
                std::fprintf(stderr, "vkhost: cannot read %s\n", config.gamePath.c_str());
                return false;
            }
            game.data = gameData.data();
            game.size = gameData.size();
        }
    }
    if (!m_api->load_game(hasGame ? &game : nullptr)) {
        std::fprintf(stderr, "vkhost: retro_load_game failed\n");
        m_loadGameFailed = true;
        return false;
    }
    m_contentLoaded = true;

    // --save-dir: RetroArch's .srm load (event_init_content: content_init, then event_load_save_files), into the
    // memory retro_get_memory_data returns now. RetroArch does not do this for the run-ahead second instance.
    m_srmPath.clear();
    m_autosaveData = nullptr;
    m_autosaveCopy.clear();
    m_autosaveWrites = 0;
    if (!config.saveDir.empty() && !config.secondInstance) {
        const std::filesystem::path name =
            hasGame ? PathFromUtf8(config.gamePath).stem()
                    : PathFromUtf8(info.library_name != nullptr ? info.library_name : "core");
        m_srmPath = PathFromUtf8(config.saveDir) / name;
        m_srmPath += u8".srm";
        const std::string shown = PathToUtf8(m_srmPath);
        size_t size = 0;
        uint8_t* data = MemoryData(RETRO_MEMORY_SAVE_RAM, size);
        if (data == nullptr || size == 0) {
            std::fprintf(stderr, "vkhost: srm: the core exposes no save RAM after retro_load_game: %s not loaded\n",
                         shown.c_str());
        } else {
            std::fprintf(stderr, "vkhost: srm: save RAM after retro_load_game: %zu bytes, %s\n", size,
                         DescribeBackupRam(data, size));
            // --autosave-every: RetroArch's autosave_init (before the .srm load, runloop.c event_init_content) keeps
            // this pointer and a copy of the buffer (save.c autosave_new)
            if (config.autosaveEvery > 0) {
                m_autosaveData = data;
                m_autosaveCopy.assign(data, data + size);
            }
            std::vector<uint8_t> file;
            if (ReadWholeFile(m_srmPath, file) && !file.empty()) {
                std::memcpy(data, file.data(), std::min(file.size(), size)); // a longer file is truncated
                std::fprintf(stderr, "vkhost: srm: loaded %s (%zu bytes, %s)\n", shown.c_str(), file.size(),
                             DescribeBackupRam(file.data(), file.size()));
            } else {
                std::fprintf(stderr, "vkhost: srm: no %s\n", shown.c_str());
            }
        }
    }

    // RetroArch takes the timing from here (runloop_event_load_core), over any SET_SYSTEM_AV_INFO made during the load.
    m_api->get_system_av_info(&m_avInfo);
    m_geometry = m_avInfo.geometry;
    std::fprintf(stderr, "vkhost: av: retro_get_system_av_info after retro_load_game: %ux%u (max %ux%u) %.2f fps, %.0f Hz\n",
                 m_geometry.base_width, m_geometry.base_height, m_geometry.max_width, m_geometry.max_height,
                 m_avInfo.timing.fps, m_avInfo.timing.sample_rate);
    if (m_pixelFormat != RETRO_PIXEL_FORMAT_XRGB8888) {
        std::fprintf(stderr, "vkhost: the core did not select XRGB8888 (the only format this host reads)\n");
        return false;
    }

    // RetroArch builds the video driver after retro_load_game: the device, then context_reset.
    if (m_hwAccepted && !StartContext()) {
        return false;
    }
    // RetroArch sets the ports' device types once the content is loaded.
    for (const auto& [port, device] : config.devices) {
        m_api->set_controller_port_device(port, device);
        std::fprintf(stderr, "vkhost: port %u device %u\n", port, device);
    }
    g_inputSeed = config.inputPattern;
    g_presses = config.presses;
    g_inputOffset = config.inputOffset;
    // RetroArch applies the cheats after the content (and the video driver) is up: a reset, then every cheat.
    if (!config.cheats.empty()) {
        m_api->cheat_reset();
        for (size_t i = 0; i < config.cheats.size(); ++i) {
            m_api->cheat_set(static_cast<unsigned>(i), true, config.cheats[i].c_str());
            std::fprintf(stderr, "vkhost: cheat %zu set: %s\n", i, config.cheats[i].c_str());
        }
    }
    return true;
}

CorePhase LibretroHost::SetPhase(CorePhase phase) {
    CorePhase previous = CorePhase::Other;
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        previous = m_vulkan->SetPhase(phase);
    }
#endif
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        previous = m_gl->SetPhase(phase);
    }
#endif
    return previous;
}

void LibretroHost::CallContextReset() {
    if (m_hwRender.context_reset != nullptr) {
        const CorePhase previous = SetPhase(CorePhase::Context);
        m_hwRender.context_reset();
        SetPhase(previous);
    }
}

void LibretroHost::CallContextDestroy() {
    if (m_hwRender.context_destroy != nullptr) {
        const CorePhase previous = SetPhase(CorePhase::Context);
        m_hwRender.context_destroy();
        SetPhase(previous);
    }
}

bool LibretroHost::StartContext() {
#ifdef BRIMIR_VULKAN
    if (m_vulkan && !m_vulkan->CreateContext(m_negotiation)) {
        std::fprintf(stderr, "vkhost: creating the Vulkan context failed\n");
        return false;
    }
#endif
#ifdef BRIMIR_OPENGL
    // RetroArch's GL drivers size the hardware framebuffer to the maximum geometry (a SET_SYSTEM_AV_INFO that changes
    // it reinits the driver).
    if (m_gl && !m_gl->CreateContext(m_avInfo.geometry.max_width, m_avInfo.geometry.max_height)) {
        std::fprintf(stderr, "vkhost: creating the OpenGL context failed\n");
        return false;
    }
#endif
    m_contextLive = true;
    ++m_contextResets;
    CallContextReset();
    return true;
}

bool LibretroHost::ResetContext() {
    if (!m_contextLive) {
        Problem("--reset-at: there is no hardware context to reset");
        return false;
    }
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        std::fprintf(stderr, "vkhost: opengl: driver reinit (context_destroy, new context, context_reset)\n");
        CallContextDestroy();
        m_contextLive = false;
        m_gl->DestroyContext();
        return StartContext();
    }
#endif
    std::fprintf(stderr, "vkhost: vulkan: driver reinit (context_destroy, new device, context_reset)\n");
    ProcessDeferred(0); // the frontend finishes its frames before it tears the driver down
    CallContextDestroy();
    m_contextLive = false;
#ifdef BRIMIR_VULKAN
    m_vulkan->DestroyContext();
#endif
    return StartContext();
}

bool LibretroHost::LoseContext() {
#ifdef BRIMIR_OPENGL
    if (m_gl && m_contextLive) {
        // A lost context (a GPU reset, a frontend recreating its context without telling the core): the core gets only
        // the new context's context_reset, and the new context may reuse the lost one's handle value.
        std::fprintf(stderr, "vkhost: opengl: context lost (a new context, context_reset without context_destroy)\n");
        m_contextLive = false;
        m_gl->LoseContext();
        ++m_contextLosses;
        return StartContext();
    }
#endif
    Problem("--reset-context-at: there is no OpenGL context to lose");
    return false;
}

bool LibretroHost::WriteSrm(const uint8_t* data, size_t size) {
    std::ofstream out(m_srmPath, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    if (!out) {
        Problem("--save-dir: cannot write " + PathToUtf8(m_srmPath));
        return false;
    }
    return true;
}

void LibretroHost::Autosave(int frame) {
    // RetroArch's autosave thread (save.c autosave_thread): compare the kept pointer with its copy, write on change.
    // It never calls retro_get_memory_data again.
    if (m_autosaveData == nullptr) {
        return;
    }
    const size_t size = m_autosaveCopy.size();
    if (std::memcmp(m_autosaveCopy.data(), m_autosaveData, size) == 0) {
        return;
    }
    std::memcpy(m_autosaveCopy.data(), m_autosaveData, size);
    if (WriteSrm(m_autosaveCopy.data(), size)) {
        ++m_autosaveWrites;
        std::fprintf(stderr, "vkhost: srm: autosave after frame %d wrote %s (%s, %zu non-zero bytes)\n", frame,
                     PathToUtf8(m_srmPath).c_str(), DescribeBackupRam(m_autosaveCopy.data(), size),
                     NonZeroBytes(m_autosaveCopy.data(), size));
    }
}

void LibretroHost::Unload() {
    if (m_api && m_contentLoaded && g_inputCalls.runs != 0) {
        const auto& s = g_inputCalls;
        std::fflush(stdout); // the frame lines first: a caller may read both streams as one
        std::fprintf(stderr,
                     "vkhost: input: %llu runs, input_poll %d..%d per run, %llu input calls outside retro_run; first input "
                     "request %.3f ms mean (max %.3f) after retro_run started, in %llu runs (a run takes %.3f ms mean)\n",
                     static_cast<unsigned long long>(s.runs), s.minPolls, s.maxPolls,
                     static_cast<unsigned long long>(s.outsideRun),
                     s.runsWithState != 0 ? s.firstStateSum / static_cast<double>(s.runsWithState) : 0.0, s.firstStateMax,
                     static_cast<unsigned long long>(s.runsWithState), s.runSum / static_cast<double>(s.runs));
        if (s.outsideRun != 0) {
            Problem("the core called input_poll or input_state outside retro_run");
        }
    }
    if (m_api) {
        if (m_contentLoaded && !m_srmPath.empty()) {
            // RetroArch saves the .srm before it deinitialises the core and the video driver (RARCH_CTL_MAIN_DEINIT:
            // CMD_EVENT_SAVE_FILES, then CMD_EVENT_CORE_DEINIT)
            // (after autosave_deinit, which ends the autosave thread)
            if (m_autosaveData != nullptr) {
                std::fprintf(stderr, "vkhost: srm: %llu autosave writes\n",
                             static_cast<unsigned long long>(m_autosaveWrites));
            }
            m_autosaveData = nullptr;
            const std::string shown = PathToUtf8(m_srmPath);
            size_t size = 0;
            const uint8_t* data = MemoryData(RETRO_MEMORY_SAVE_RAM, size);
            if (data == nullptr || size == 0) {
                std::fprintf(stderr, "vkhost: srm: the core exposes no save RAM: %s not saved\n", shown.c_str());
            } else if (WriteSrm(data, size)) {
                std::fprintf(stderr, "vkhost: srm: saved %s (%zu bytes, %s, %zu non-zero bytes)\n", shown.c_str(), size,
                             DescribeBackupRam(data, size), NonZeroBytes(data, size));
            }
            m_srmPath.clear();
        }
        // RetroArch's order: context_destroy, retro_unload_game, then the video driver frees the device
        // (destroy_device, vkDestroyDevice). On Close Content RetroArch frees the device only after it has unloaded
        // the core, so the provider refuses a core that sets destroy_device.
        if (m_contextLive) {
            ProcessDeferred(0);
            CallContextDestroy();
            m_contextLive = false;
        }
        if (m_contentLoaded || (m_secondInstance && m_loadGameFailed)) {
            // RetroArch's runahead_secondary_core_destroy unloads the second instance's content whether or not its
            // retro_load_game succeeded
            m_api->unload_game();
            m_contentLoaded = false;
            m_loadGameFailed = false;
        }
#ifdef BRIMIR_VULKAN
        if (m_vulkan) {
            m_vulkan->DestroyContext();
        }
#endif
#ifdef BRIMIR_OPENGL
        if (m_gl) {
            m_gl->DestroyContext();
        }
#endif
        if (m_coreInitialized) {
            std::fprintf(stderr, "vkhost: messages: %llu\n", static_cast<unsigned long long>(m_messages));
            m_api->deinit();
            m_coreInitialized = false;
        }
    }
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        const GlCallStats calls = m_gl->Calls();
        m_glRunCalls = calls.runCalls;
        m_glContextCalls = calls.contextCalls;
        m_glSerializeCalls = calls.serializeCalls;
        m_glSerializeWaits = calls.serializeWaits;
        m_glSerializeMaps = calls.serializeMaps;
        m_glOutsideCalls = calls.outsideCalls;
        m_glHiddenDraws = calls.hiddenDraws;
        m_glHiddenFramebufferBinds = calls.hiddenFramebufferBinds;
        m_glUnwrappedFunctions = calls.unwrappedFunctions;
        m_glFakedOutCalls = calls.fakedOutCalls;
        m_glHiddenFramesWithoutWork = calls.hiddenFramesWithoutWork;
        m_glDebugOutput = m_gl->DebugOutput();
        m_glDebugErrors = m_gl->DebugErrors();
        m_failedAllocations = m_gl->Allocations().Failed();
        m_coreMemoryPeak = m_gl->Allocations().Peak();
        m_coreMemoryAllocations = m_gl->Allocations().Allocations();
        m_problems.insert(m_problems.end(), m_gl->Problems().begin(), m_gl->Problems().end());
        m_gl.reset();
    }
#endif
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        m_coreSubmits = m_vulkan->CoreSubmits();
        m_lockViolations = m_vulkan->LockViolations();
        m_hiddenGpuCalls = m_vulkan->HiddenGpuCalls();
        m_hiddenSubmits = m_vulkan->HiddenSubmits();
        m_maxRunSubmits = m_vulkan->MaxRunSubmits();
        m_submitWaits = m_vulkan->SubmitWaits();
        m_failedAllocations = m_vulkan->FailedAllocations();
        m_computePipelines = m_vulkan->ComputePipelines();
        m_coreMemoryPeak = m_vulkan->CoreMemoryPeak();
        m_coreMemoryAllocations = m_vulkan->CoreMemoryAllocations();
        m_validation = m_vulkan->ValidationEnabled();
        m_problems.insert(m_problems.end(), m_vulkan->Problems().begin(), m_vulkan->Problems().end());
        // Destroying the instance can still report (leaks): read the counter afterwards.
        const auto validationErrors = m_vulkan->ValidationCounter();
        m_vulkan.reset();
        m_validationErrors = validationErrors ? validationErrors->load() : 0;
    }
#endif
    m_api.reset();
    if (m_slot >= 0 && g_hosts[m_slot] == this) {
        g_hosts[m_slot] = nullptr;
    }
    m_slot = -1;
}

bool LibretroHost::RunFrame(FrameSink* sink) {
    if (!m_api || !m_contentLoaded) {
        return false;
    }
    const bool video = (m_avEnable & RETRO_AV_ENABLE_VIDEO) != 0;
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        m_vulkan->SetVideoEnabled(video);
    }
    if (m_vulkan && m_frameIndex == m_growMaskAt) {
        ProcessDeferred(0); // a mask change: the device is idle, the frontend done with every image
        m_vulkan->SetSyncSlots(3);
    }
#endif
    m_sink = sink;
    m_resetInRunPending = m_frameIndex == m_resetInRun;
    m_resetInPresentPending = m_frameIndex == m_resetInPresent;
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        m_vulkan->ArmFailedSubmit(m_frameIndex);
        m_vulkan->ArmOutputImagesFailure(m_frameIndex);
        m_vulkan->ArmAllocFailure(m_frameIndex);
        m_vulkan->BeginRun();
    }
#endif
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        m_gl->Allocations().ArmOutputImagesFailure(m_frameIndex);
        m_gl->Allocations().ArmAllocFailure(m_frameIndex);
        m_gl->SetVideoEnabled(video);
        m_gl->BeginRun();
    }
#endif
    g_inputCalls.inRun = true;
    g_inputCalls.pollsThisRun = 0;
    g_inputCalls.stateThisRun = false;
    g_inputCalls.runStart = std::chrono::steady_clock::now();
    m_inRun = true;
    m_api->run();
    m_inRun = false;
    g_inputCalls.runSum +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_inputCalls.runStart).count();
    g_inputCalls.inRun = false;
    ++g_inputCalls.runs;
    g_inputCalls.minPolls = std::min(g_inputCalls.minPolls, g_inputCalls.pollsThisRun);
    g_inputCalls.maxPolls = std::max(g_inputCalls.maxPolls, g_inputCalls.pollsThisRun);
    if (g_inputCalls.pollsThisRun != 1) {
        Problem("the core called input_poll " + std::to_string(g_inputCalls.pollsThisRun) +
                " times in a retro_run (libretro: at least once; Brimir: exactly once)");
    }
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        m_vulkan->EndRun();
    }
#endif
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        m_gl->EndRun();
    }
#endif
    if (m_resetInRunPending) {
        m_resetInRunPending = false;
        Problem("--reset-in-run: the core made no environment call in the frame");
    }
    if (m_resetInPresentPending) {
        m_resetInPresentPending = false;
        Problem("--reset-in-present: the core did not query GET_AUDIO_VIDEO_ENABLE in the frame");
    }
    ++m_frameIndex;
    m_sink = nullptr;
#ifdef BRIMIR_VULKAN
    if (m_vulkan && m_contextLive && video) {
        m_vulkan->EndFrame();
    }
#endif
    return true;
}

bool LibretroHost::Serialize(std::vector<uint8_t>& state) {
    if (!m_api || !m_contentLoaded) {
        return false;
    }
    const CorePhase previous = SetPhase(CorePhase::Serialize);
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        m_gl->BeginSerialize(); // --serialize-context
    }
#endif
    const auto start = std::chrono::steady_clock::now();
    state.resize(m_api->serialize_size());
    const bool ok = !state.empty() && m_api->serialize(state.data(), state.size());
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        m_gl->EndSerialize();
    }
#endif
    m_serializeSeconds += seconds;
    m_maxSerializeSeconds = std::max(m_maxSerializeSeconds, seconds);
    ++m_serializeCalls;
    SetPhase(previous);
    return ok;
}

bool LibretroHost::Unserialize(const std::vector<uint8_t>& state) {
    if (!m_api || !m_contentLoaded) {
        return false;
    }
    const CorePhase previous = SetPhase(CorePhase::Unserialize);
    const auto start = std::chrono::steady_clock::now();
    const bool ok = m_api->unserialize(state.data(), state.size());
    m_unserializeSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    SetPhase(previous);
    return ok;
}

uint64_t LibretroHost::FailedAllocations() const {
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        return m_vulkan->FailedAllocations();
    }
#endif
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        return m_gl->Allocations().Failed();
    }
#endif
    return m_failedAllocations;
}

uint64_t LibretroHost::CoreMemoryPeak() const {
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        return m_vulkan->CoreMemoryPeak();
    }
#endif
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        return m_gl->Allocations().Peak();
    }
#endif
    return m_coreMemoryPeak;
}

uint64_t LibretroHost::CoreMemoryLive() const {
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        return m_vulkan->CoreMemoryLive();
    }
#endif
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        return m_gl->Allocations().Live();
    }
#endif
    return 0;
}

uint64_t LibretroHost::CoreMemoryAllocations() const {
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        return m_vulkan->CoreMemoryAllocations();
    }
#endif
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        return m_gl->Allocations().Allocations();
    }
#endif
    return m_coreMemoryAllocations;
}

uint64_t LibretroHost::ComputePipelines() const {
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        return m_vulkan->ComputePipelines();
    }
#endif
    return m_computePipelines;
}

uint8_t* LibretroHost::MemoryData(unsigned id, size_t& size) const {
    size = 0;
    if (!m_api || !m_contentLoaded) {
        return nullptr;
    }
    auto* data = static_cast<uint8_t*>(m_api->get_memory_data(id));
    size = data != nullptr ? m_api->get_memory_size(id) : 0;
    return data;
}

static std::string RangeProblem(const char* option, size_t offset, size_t length, size_t size) {
    char text[160];
    std::snprintf(text, sizeof(text), "%s: 0x%zx + %zu bytes is outside RETRO_MEMORY_SYSTEM_RAM (%zu bytes)", option,
                  offset, length, size);
    return text;
}

// Where each memory map descriptor points, relative to RETRO_MEMORY_SYSTEM_RAM (once per SET_MEMORY_MAPS).
static void LogMemoryMap(const std::vector<retro_memory_descriptor>& map, const uint8_t* ram, size_t ramSize,
                         bool achievements) {
    std::fprintf(stderr,
                 "vkhost: memory: RETRO_MEMORY_SYSTEM_RAM %zu bytes, achievements %s, memory map %zu descriptors\n",
                 ramSize, achievements ? "supported" : "not declared", map.size());
    for (size_t i = 0; i < map.size(); ++i) {
        const retro_memory_descriptor& d = map[i];
        // Integer addresses: no pointer arithmetic on a null or foreign pointer
        char where[64] = "outside RETRO_MEMORY_SYSTEM_RAM";
        if (d.ptr != nullptr && ram != nullptr) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(ram);
            const uintptr_t at = reinterpret_cast<uintptr_t>(d.ptr);
            if (at >= base && at - base <= ramSize && d.offset <= ramSize - (at - base) &&
                d.len <= ramSize - (at - base) - d.offset) {
                std::snprintf(where, sizeof(where), "RETRO_MEMORY_SYSTEM_RAM + 0x%zx",
                              static_cast<size_t>(at - base + d.offset));
            }
        }
        std::fprintf(stderr, "vkhost: memory map %zu: flags 0x%llx start 0x%08zx len 0x%zx (%s) -> %s\n", i,
                     static_cast<unsigned long long>(d.flags), static_cast<size_t>(d.start), static_cast<size_t>(d.len),
                     d.addrspace != nullptr ? d.addrspace : "", where);
    }
}

bool LibretroHost::DumpView(int frame, size_t offset, size_t length) {
    size_t size = 0;
    const uint8_t* ram = MemoryData(RETRO_MEMORY_SYSTEM_RAM, size);
    if (!m_memoryMapLogged) {
        LogMemoryMap(m_memoryMap, ram, size, m_achievements);
        m_memoryMapLogged = true;
    }
    if (ram == nullptr || offset > size || length > size - offset) {
        Problem(RangeProblem("--dump-view-at", offset, length, size));
        return false;
    }
    std::string text;
    char byte[4];
    for (size_t i = 0; i < length; ++i) {
        std::snprintf(byte, sizeof(byte), i == 0 ? "%02x" : " %02x", ram[offset + i]);
        text += byte;
    }
    std::printf("view frame %d offset 0x%06zx: %s\n", frame, offset, text.c_str());
    std::fflush(stdout);
    return true;
}

bool LibretroHost::DumpRam(int frame, uint32_t address, size_t length) {
    // The view's layout (Beetle Saturn's): Work RAM Low at 0, Work RAM High at 0x100000, host-endian 16-bit words.
    constexpr size_t kHalf = 0x100000;
    size_t offset = 0;
    if (address >= 0x00200000 && address < 0x00200000 + kHalf && length <= 0x00200000 + kHalf - address) {
        offset = address - 0x00200000;
    } else if (address >= 0x06000000 && address < 0x06000000 + kHalf && length <= 0x06000000 + kHalf - address) {
        offset = kHalf + (address - 0x06000000);
    } else {
        char text[128];
        std::snprintf(text, sizeof(text), "--dump-ram-at: 0x%08x + %zu bytes is not inside Work RAM Low or High",
                      address, length);
        Problem(text);
        return false;
    }
    size_t size = 0;
    const uint8_t* ram = MemoryData(RETRO_MEMORY_SYSTEM_RAM, size);
    if (ram == nullptr || size < 2 * kHalf) {
        Problem(RangeProblem("--dump-ram-at", offset, length, size));
        return false;
    }
    const size_t swap = std::endian::native == std::endian::little ? 1 : 0;
    std::string text;
    char byte[4];
    for (size_t i = 0; i < length; ++i) {
        std::snprintf(byte, sizeof(byte), i == 0 ? "%02x" : " %02x", ram[(offset + i) ^ swap]);
        text += byte;
    }
    std::printf("ram frame %d 0x%08x: %s\n", frame, address, text.c_str());
    std::fflush(stdout);
    return true;
}

bool LibretroHost::WriteView(int frame, size_t offset, const std::vector<uint8_t>& bytes) {
    size_t size = 0;
    uint8_t* ram = MemoryData(RETRO_MEMORY_SYSTEM_RAM, size);
    if (ram == nullptr || offset > size || bytes.size() > size - offset) {
        Problem(RangeProblem("--write-view-at", offset, bytes.size(), size));
        return false;
    }
    std::memcpy(ram + offset, bytes.data(), bytes.size());
    std::fprintf(stderr, "vkhost: wrote %zu bytes into RETRO_MEMORY_SYSTEM_RAM at 0x%06zx before frame %d\n",
                 bytes.size(), offset, frame);
    return true;
}

void LibretroHost::CoreLogLine(const char* text) {
#ifdef BRIMIR_VULKAN
    if (m_vulkan && std::strstr(text, "VDP1 ops-only submit after a refused frame submit") != nullptr) {
        m_vulkan->NoteOpsOnlyAfterRefused();
    }
    if (const char* line = m_vulkan ? std::strstr(text, "VDP1 sync submit fence 0x") : nullptr) {
        unsigned long long fence = 0;
        if (std::sscanf(line, "VDP1 sync submit fence 0x%llx", &fence) == 1) {
            m_vulkan->NoteSyncFence(fence);
        }
    }
#endif
    if (const char* line = std::strstr(text, "Save states: ")) {
        unsigned long long loads = 0;
        if (std::sscanf(line, "Save states: %llu loads reused the state just saved", &loads) == 1) {
            m_reusedStateLoads = loads;
        }
    }
    if (const char* line = std::strstr(text, "Internal resolution: frames at ")) {
        unsigned scale = 0;
        if (std::sscanf(line, "Internal resolution: frames at %ux", &scale) == 1 && scale >= 1 && scale <= 4) {
            m_frameScale = scale;
        }
    }
}

void LibretroHost::SetOption(const std::string& key, const std::string& value) {
    m_overrides[key] = value;
    m_optionsUpdated = true;
    std::fprintf(stderr, "vkhost: option %s=%s (live change)\n", key.c_str(), value.c_str());
}

bool LibretroHost::ProbeLine(const char* text) {
    const char* line = std::strstr(text, "VDP2 probe: ");
    ProbeFrame f;
    const int n = std::sscanf(line,
                              "VDP2 probe: batches %u arena %u copy %u mosaic %u vcell %u chardelay %u ddlinescroll %u "
                              "extcc %u shadow %u mesh %u crammodes %u front_us %lf vdp1_front_us %lf "
                              "vdp1_record_us %lf vdp1_gpu_us %lf",
                              &f.batches, &f.arenaBytes, &f.copyBytes, &f.mosaicLines, &f.vcellLines,
                              &f.charPatDelayLines, &f.ddLineScrollLines, &f.extendedCCLines, &f.shadowLines,
                              &f.meshSlices, &f.cramModeMask, &f.frontMicroseconds, &f.vdp1FrontMicroseconds,
                              &f.vdp1RecordMicroseconds, &f.vdp1GpuMicroseconds);
    if (n != 12 && n != 15) { // 12: a core without the VDP1 times
        return false;
    }
    if (m_sink != nullptr) {
        m_probeFrames.push_back(f);
    }
    return true;
}

bool LibretroHost::Vdp1ProbeLine(const char* text) {
    const char* line = std::strstr(text, "VDP1 probe: ");
    unsigned long long v[19] = {};
    const int n = std::sscanf(line,
                              "VDP1 probe: commands %llu lines %llu pixels %llu syncs %llu dirtysyncs %llu fbwrites %llu "
                              "erases %llu batches opkind %llu hazard %llu swap %llu capacity %llu boundary %llu take %llu "
                              "nx rect %llu quad %llu replicate %llu slots %llu subbatches %llu gen_ns %llu",
                              &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11], &v[12],
                              &v[13], &v[14], &v[15], &v[16], &v[17], &v[18]);
    if (n != 7 && n != 13 && n != 19) { // 7: a core without the batch counters; 13: without the N x counters
        return false;
    }
    if (m_sink != nullptr) {
        Vdp1ProbeFrame f{v[0], v[1], v[2], v[3], v[4], v[5], v[6], {}};
        for (int i = 0; i < 6; ++i) {
            f.batchEnds[i] = v[7 + i];
        }
        for (int i = 0; i < 3; ++i) {
            f.nxSpans[i] = v[13 + i];
        }
        f.nxSlots = v[16];
        f.nxSubBatches = v[17];
        f.nxGenerateNanos = v[18];
        m_vdp1ProbeFrames.push_back(f);
    }
    return true;
}

bool LibretroHost::FrameGpuLine(const char* text) {
    const char* line = std::strstr(text, "OpenGL probe: frame_gpu_us ");
    double micros = 0;
    if (std::sscanf(line, "OpenGL probe: frame_gpu_us %lf", &micros) != 1) {
        return false;
    }
    if (m_sink != nullptr) {
        m_frameGpuMicros.push_back(micros);
    }
    return true;
}

bool LibretroHost::PassLine(const char* text) {
    // "GPU passes: name value name value ... overflow N"
    std::istringstream in(std::strstr(text, "GPU passes: ") + std::strlen("GPU passes: "));
    std::vector<std::string> names;
    PassFrame f;
    std::string name;
    double value = 0;
    while (in >> name >> value) {
        if (name == "overflow") {
            f.overflow = static_cast<uint64_t>(value);
            break;
        }
        names.push_back(name);
        f.micros.push_back(value);
    }
    if (names.empty()) {
        return false;
    }
    if (m_sink != nullptr) {
        if (m_passNames.empty()) {
            m_passNames = names;
        }
        if (names == m_passNames) {
            m_passFrames.push_back(std::move(f));
        }
    }
    return true;
}

void LibretroHost::Problem(const std::string& text) {
    // Each kind once; the counters carry the totals.
    if (std::find(m_problems.begin(), m_problems.end(), text) == m_problems.end()) {
        m_problems.push_back(text);
        std::fprintf(stderr, "vkhost: problem: %s\n", text.c_str());
    }
}

void LibretroHost::FillReport(RunReport& report) const {
    report.recordedFrames += m_recordedFrames;
    report.recordedHardwareFrames += m_recordedHardware;
    report.contextResets += m_contextResets;
    report.unreadableFrames += m_unreadable;
    report.readbackSeconds += m_readbackSeconds;
    report.systemAvInfoCalls += m_systemAvInfoCalls;
    report.geometryCalls += m_geometryCalls;
    report.hiddenGpuCalls += m_hiddenFrames;
    report.serializeCalls += m_serializeCalls;
    report.serializeSeconds += m_serializeSeconds;
    report.maxSerializeSeconds = std::max(report.maxSerializeSeconds, m_maxSerializeSeconds);
    report.unserializeSeconds += m_unserializeSeconds;
    report.probeFrames.insert(report.probeFrames.end(), m_probeFrames.begin(), m_probeFrames.end());
    report.vdp1ProbeFrames.insert(report.vdp1ProbeFrames.end(), m_vdp1ProbeFrames.begin(), m_vdp1ProbeFrames.end());
    report.frameGpuMicros.insert(report.frameGpuMicros.end(), m_frameGpuMicros.begin(), m_frameGpuMicros.end());
    if (report.passNames.empty() || report.passNames == m_passNames) {
        if (report.passNames.empty()) {
            report.passNames = m_passNames;
        }
        report.passFrames.insert(report.passFrames.end(), m_passFrames.begin(), m_passFrames.end());
    }
    report.problems.insert(report.problems.end(), m_problems.begin(), m_problems.end());
    report.contextLosses += m_contextLosses;
#ifdef BRIMIR_OPENGL
    if (m_gl) {
        const GlCallStats calls = m_gl->Calls();
        report.glRunCalls += calls.runCalls;
        report.glContextCalls += calls.contextCalls;
        report.glSerializeCalls += calls.serializeCalls;
        report.glSerializeWaits += calls.serializeWaits;
        report.glSerializeMaps += calls.serializeMaps;
        report.glOutsideCalls += calls.outsideCalls;
        report.glHiddenDraws += calls.hiddenDraws;
        report.glHiddenFramebufferBinds += calls.hiddenFramebufferBinds;
        report.glUnwrappedFunctions += calls.unwrappedFunctions;
        report.glFakedOutCalls += calls.fakedOutCalls;
        report.glHiddenFramesWithoutWork += calls.hiddenFramesWithoutWork;
        report.glDebugOutput = report.glDebugOutput || m_gl->DebugOutput();
        report.glDebugErrors += m_gl->DebugErrors();
        report.problems.insert(report.problems.end(), m_gl->Problems().begin(), m_gl->Problems().end());
    } else
#endif
    {
        report.glRunCalls += m_glRunCalls;
        report.glContextCalls += m_glContextCalls;
        report.glSerializeCalls += m_glSerializeCalls;
        report.glSerializeWaits += m_glSerializeWaits;
        report.glSerializeMaps += m_glSerializeMaps;
        report.glOutsideCalls += m_glOutsideCalls;
        report.glHiddenDraws += m_glHiddenDraws;
        report.glHiddenFramebufferBinds += m_glHiddenFramebufferBinds;
        report.glUnwrappedFunctions += m_glUnwrappedFunctions;
        report.glFakedOutCalls += m_glFakedOutCalls;
        report.glHiddenFramesWithoutWork += m_glHiddenFramesWithoutWork;
        report.glDebugOutput = report.glDebugOutput || m_glDebugOutput;
        report.glDebugErrors += m_glDebugErrors;
    }
#ifdef BRIMIR_VULKAN
    if (m_vulkan) {
        report.coreSubmits += m_vulkan->CoreSubmits();
        report.lockViolations += m_vulkan->LockViolations();
        report.hiddenGpuCalls += m_vulkan->HiddenGpuCalls();
        report.hiddenSubmits += m_vulkan->HiddenSubmits();
        report.maxRunSubmits = std::max(report.maxRunSubmits, m_vulkan->MaxRunSubmits());
        report.submitWaits.Add(m_vulkan->SubmitWaits());
        report.validation = report.validation || m_vulkan->ValidationEnabled();
        report.validationErrors += m_vulkan->ValidationErrors();
        report.problems.insert(report.problems.end(), m_vulkan->Problems().begin(), m_vulkan->Problems().end());
    } else
#endif
    {
        report.coreSubmits += m_coreSubmits;
        report.lockViolations += m_lockViolations;
        report.hiddenGpuCalls += m_hiddenGpuCalls;
        report.hiddenSubmits += m_hiddenSubmits;
        report.maxRunSubmits = std::max(report.maxRunSubmits, m_maxRunSubmits);
        report.submitWaits.Add(m_submitWaits);
        report.validation = report.validation || m_validation;
        report.validationErrors += m_validationErrors;
    }
}

template <int Slot>
bool RETRO_CALLCONV LibretroHost::EnvironmentThunk(unsigned cmd, void* data) {
    return g_hosts[Slot] != nullptr && g_hosts[Slot]->Environment(cmd, data);
}

template <int Slot>
void RETRO_CALLCONV LibretroHost::VideoThunk(const void* data, unsigned width, unsigned height, size_t pitch) {
    if (g_hosts[Slot] != nullptr) {
        g_hosts[Slot]->Video(data, width, height, pitch);
    }
}

void RETRO_CALLCONV LibretroHost::AudioSampleThunk(int16_t, int16_t) {}

size_t RETRO_CALLCONV LibretroHost::AudioBatchThunk(const int16_t*, size_t frames) {
    return frames;
}

void RETRO_CALLCONV LibretroHost::InputPollThunk() {
    g_inputCalls.outsideRun += g_inputCalls.inRun ? 0 : 1;
    ++g_inputCalls.pollsThisRun;
}

int16_t RETRO_CALLCONV LibretroHost::InputStateThunk(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (!g_inputCalls.inRun) {
        ++g_inputCalls.outsideRun;
    } else if (!g_inputCalls.stateThisRun) {
        g_inputCalls.stateThisRun = true;
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_inputCalls.runStart).count();
        g_inputCalls.firstStateSum += ms;
        g_inputCalls.firstStateMax = std::max(g_inputCalls.firstStateMax, ms);
        ++g_inputCalls.runsWithState;
    }
    if (g_inputSeed != 0) {
        return ScriptedInput(port, device, index, id);
    }
    if (!g_presses.empty() && port == 0 && (device & RETRO_DEVICE_MASK) == RETRO_DEVICE_JOYPAD) {
        const int16_t mask = PressedMask();
        return id == RETRO_DEVICE_ID_JOYPAD_MASK ? mask : static_cast<int16_t>((mask >> id) & 1);
    }
    return 0;
}

void LibretroHost::SetInputFrame(int frame) {
    g_inputFrame = frame + g_inputOffset;
}

void LibretroHost::LogUnsupportedOnce(unsigned cmd) {
    if (m_unsupportedLogged.insert(cmd).second) {
        std::fprintf(stderr, "vkhost: environment call %u%s not supported (returning false)\n", cmd & 0xFFFFu,
                     (cmd & RETRO_ENVIRONMENT_EXPERIMENTAL) != 0 ? " (experimental)" : "");
    }
}

void LibretroHost::StoreOptionDefaults(const retro_core_options_v2& options) {
    m_defaults.clear();
    for (const retro_core_option_v2_definition* def = options.definitions; def != nullptr && def->key != nullptr;
         ++def) {
        const char* value = def->default_value != nullptr ? def->default_value : def->values[0].value;
        if (value != nullptr) {
            m_defaults[def->key] = value;
        }
    }
}

bool LibretroHost::Environment(unsigned rawCmd, void* data) {
    const unsigned cmd = rawCmd & ~(RETRO_ENVIRONMENT_EXPERIMENTAL | RETRO_ENVIRONMENT_PRIVATE);
    switch (cmd) {
    case kEnv(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION):
        *static_cast<unsigned*>(data) = 2;
        return true;
    case kEnv(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2):
        if (data == nullptr) {
            return false;
        }
        StoreOptionDefaults(*static_cast<const retro_core_options_v2*>(data));
        return true;
    case kEnv(RETRO_ENVIRONMENT_GET_VARIABLE): {
        auto* var = static_cast<retro_variable*>(data);
        var->value = nullptr;
        if (var->key == nullptr) {
            return false;
        }
        if (const auto it = m_overrides.find(var->key); it != m_overrides.end()) {
            var->value = it->second.c_str();
            return true;
        }
        if (const auto it = m_defaults.find(var->key); it != m_defaults.end()) {
            var->value = it->second.c_str();
            return true;
        }
        return false;
    }
    case kEnv(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE):
        *static_cast<bool*>(data) = m_optionsUpdated;
        m_optionsUpdated = false;
        if (m_resetInRunPending) {
            // A driver reinit from inside retro_run, the way RetroArch runs one inside SET_SYSTEM_AV_INFO: the
            // core gets context_destroy and context_reset while its own call is still in progress.
            m_resetInRunPending = false;
            ResetContext();
        }
        return true;
    case kEnv(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME):
    case kEnv(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS):
    case kEnv(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE):
        return true;
    case kEnv(RETRO_ENVIRONMENT_SET_MEMORY_MAPS): {
        const auto* map = static_cast<const retro_memory_map*>(data);
        if (map == nullptr || (map->descriptors == nullptr && map->num_descriptors != 0)) {
            return false;
        }
        m_memoryMap.clear();
        if (map->num_descriptors != 0) {
            m_memoryMap.assign(map->descriptors, map->descriptors + map->num_descriptors);
        }
        m_memoryMapLogged = false;
        return true;
    }
    case kEnv(RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS):
        m_achievements = *static_cast<const bool*>(data);
        return true;
    case kEnv(RETRO_ENVIRONMENT_SET_MESSAGE): {
        const auto* message = static_cast<const retro_message*>(data);
        if (message == nullptr) {
            return false;
        }
        ++m_messages;
        std::fprintf(stderr, "vkhost: message (%u frames): %s\n", message->frames,
                     message->msg != nullptr ? message->msg : "");
        return true;
    }
    case kEnv(RETRO_ENVIRONMENT_GET_LOG_INTERFACE):
        static_cast<retro_log_callback*>(data)->log = m_slot == 0 ? &LogCallback<0> : &LogCallback<1>;
        return true;
    case kEnv(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER):
#ifdef BRIMIR_VULKAN
        if (m_vulkan) {
            // --preferred-hw gl: RetroArch on the gl driver with driver switching allowed (it would still accept
            // SET_HW_RENDER and switch to vulkan).
            *static_cast<unsigned*>(data) = m_preferGl ? RETRO_HW_CONTEXT_OPENGL : RETRO_HW_CONTEXT_VULKAN;
            return true;
        }
#endif
#ifdef BRIMIR_OPENGL
        if (m_gl) {
            // RetroArch on the glcore driver; --preferred-hw gl: on the gl driver (it makes core contexts too);
            // --preferred-hw vulkan: on the vulkan driver with driver switching allowed (SET_HW_RENDER still accepted).
            *static_cast<unsigned*>(data) = m_preferVulkan ? RETRO_HW_CONTEXT_VULKAN
                                            : m_preferGl   ? RETRO_HW_CONTEXT_OPENGL
                                                           : RETRO_HW_CONTEXT_OPENGL_CORE;
            return true;
        }
#endif
        if (m_secondInstanceOnVulkan) {
            *static_cast<unsigned*>(data) = RETRO_HW_CONTEXT_VULKAN;
            return true;
        }
        if (m_secondInstanceOnGl) {
            *static_cast<unsigned*>(data) = RETRO_HW_CONTEXT_OPENGL_CORE;
            return true;
        }
        if (m_refuseHw) {
            // RetroArch on the gl driver with driver switching disabled: reports gl, returns false.
            *static_cast<unsigned*>(data) = RETRO_HW_CONTEXT_OPENGL;
        }
        return false;
    case kEnv(RETRO_ENVIRONMENT_SET_HW_RENDER): {
        auto* callback = static_cast<retro_hw_render_callback*>(data);
        if (m_secondInstanceOnVulkan || m_secondInstanceOnGl) {
            Problem("SET_HW_RENDER from the run-ahead second instance: RetroArch 1.22.2 accepts it and hands this "
                    "copy's callbacks to the main instance's context");
        }
#ifdef BRIMIR_OPENGL
        if (m_gl && !m_refuseHw) {
            // RetroArch's GL drivers: a core context up to the version they can make (the host's context is 4.3 core
            // or later) or a compatibility one.
            const bool core = callback->context_type == RETRO_HW_CONTEXT_OPENGL_CORE;
            const bool tooNew = callback->version_major > 4 || (callback->version_major == 4 && callback->version_minor > 3);
            if ((!core && callback->context_type != RETRO_HW_CONTEXT_OPENGL) || (core && tooNew)) {
                std::fprintf(stderr, "vkhost: SET_HW_RENDER (context type %d, version %u.%u) refused\n",
                             static_cast<int>(callback->context_type), callback->version_major,
                             callback->version_minor);
                return false;
            }
            if (m_contentLoaded) {
                Problem("SET_HW_RENDER outside retro_load_game");
            }
            // The frontend writes its callbacks into the core's struct, which the core keeps (it must be static).
            callback->get_current_framebuffer = &GlProvider::CurrentFramebuffer;
            callback->get_proc_address = &GlProvider::ProcAddress;
            m_hwRender = *callback;
            m_hwAccepted = true;
            std::fprintf(stderr,
                         "vkhost: SET_HW_RENDER OpenGL %s %u.%u accepted (bottom_left_origin %d, depth %d, stencil %d)\n",
                         core ? "core" : "compatibility", callback->version_major, callback->version_minor,
                         callback->bottom_left_origin ? 1 : 0, callback->depth ? 1 : 0, callback->stencil ? 1 : 0);
            return true;
        }
#endif
#ifdef BRIMIR_VULKAN
        const bool vulkanHost = m_vulkan != nullptr;
#else
        bool vulkanHost = false; // not const: no constant condition below
#endif
        if (!vulkanHost || m_refuseHw || callback->context_type != RETRO_HW_CONTEXT_VULKAN) {
            std::fprintf(stderr, "vkhost: SET_HW_RENDER (context type %d) refused\n",
                         static_cast<int>(callback->context_type));
            return false;
        }
        if (m_contentLoaded) {
            Problem("SET_HW_RENDER outside retro_load_game");
        }
        // Not used with Vulkan; RetroArch fills them for GL.
        callback->get_current_framebuffer = nullptr;
        callback->get_proc_address = nullptr;
        m_hwRender = *callback;
        m_hwAccepted = true;
        std::fprintf(stderr, "vkhost: SET_HW_RENDER Vulkan %u.%u accepted\n", callback->version_major,
                     callback->version_minor);
        return true;
    }
#ifdef BRIMIR_VULKAN
    case kEnv(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT): {
        auto* support = static_cast<retro_hw_render_context_negotiation_interface*>(data);
        if (!m_vulkan || support->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN) {
            return false;
        }
        support->interface_version = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN_VERSION;
        return true;
    }
    case kEnv(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE):
        // RetroArch refuses it in a run-ahead second instance, like SET_HW_RENDER. Only the pointer is kept: the
        // core's struct must be static (it is used again at every driver reinit).
        if (!m_vulkan || m_refuseHw) {
            return false;
        }
        m_negotiation = static_cast<const retro_hw_render_context_negotiation_interface*>(data);
        return true;
    case kEnv(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE):
        if (!m_vulkan || !m_contextLive) {
            return false;
        }
        *static_cast<const retro_hw_render_interface**>(data) = m_vulkan->Interface();
        return true;
#else
    // No Vulkan provider: no negotiation interface, and the GL drivers have no hardware render interface.
    case kEnv(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT):
    case kEnv(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE):
    case kEnv(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE):
        return false;
#endif
    case kEnv(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS):
        return true;
    case kEnv(RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION):
        *static_cast<unsigned*>(data) = 1;
        return true;
    case kEnv(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT): {
        const auto format = *static_cast<const retro_pixel_format*>(data);
        if (format != RETRO_PIXEL_FORMAT_XRGB8888) {
            std::fprintf(stderr, "vkhost: pixel format %d refused (only XRGB8888 is supported)\n",
                         static_cast<int>(format));
            return false;
        }
        m_pixelFormat = format;
        return true;
    }
    case kEnv(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY):
        *static_cast<const char**>(data) = m_systemDir.c_str();
        return true;
    case kEnv(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY):
        *static_cast<const char**>(data) = m_saveDir.c_str();
        return true;
    case kEnv(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO): {
        const auto& info = *static_cast<const retro_system_av_info*>(data);
        // libretro.h allows the call only from retro_run. RetroArch 1.22.2 takes it anywhere: inside retro_load_game it
        // builds its drivers there and again after the load, from retro_get_system_av_info (the call's timing lost);
        // its Vulkan driver failed the second time (exit 0xC0000005, PAL content).
        if (!m_inRun) {
            Problem("SET_SYSTEM_AV_INFO outside retro_run");
        }
        // RetroArch reinits the video driver (context_destroy, context_reset) inside the call when the maximum
        // geometry or the frame rate changes.
        const bool reinit = m_contextLive && (info.geometry.max_width != m_avInfo.geometry.max_width ||
                                              info.geometry.max_height != m_avInfo.geometry.max_height ||
                                              info.timing.fps != m_avInfo.timing.fps);
        m_avInfo = info;
        m_geometry = m_avInfo.geometry;
        ++m_systemAvInfoCalls;
        std::fprintf(stderr, "vkhost: geometry: SET_SYSTEM_AV_INFO %ux%u (max %ux%u) %.2f fps\n",
                     m_geometry.base_width, m_geometry.base_height, m_geometry.max_width, m_geometry.max_height,
                     m_avInfo.timing.fps);
        if (reinit) {
            ResetContext();
        }
        return true;
    }
    case kEnv(RETRO_ENVIRONMENT_SET_GEOMETRY):
        m_geometry = *static_cast<const retro_game_geometry*>(data);
        m_avInfo.geometry = m_geometry;
        ++m_geometryCalls;
        std::fprintf(stderr, "vkhost: geometry: SET_GEOMETRY %ux%u (max %ux%u, aspect %.4f)\n", m_geometry.base_width,
                     m_geometry.base_height, m_geometry.max_width, m_geometry.max_height,
                     static_cast<double>(m_geometry.aspect_ratio));
        return true;
    case kEnv(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE):
        if (m_resetInPresentPending) {
            // The reinit after the core emulated its frame (its renderer ended the VDP2 frame) and before it
            // recorded and presented it.
            m_resetInPresentPending = false;
            ResetContext();
        }
        *static_cast<int*>(data) = m_avEnable;
        return true;
    default:
        LogUnsupportedOnce(rawCmd);
        return false;
    }
}

void LibretroHost::ProcessDeferred(size_t keep) {
    while (m_deferred.size() > keep) {
        DeferredFrame entry = m_deferred.front();
        m_deferred.erase(m_deferred.begin());
        HostFrame frame;
        const auto readStart = std::chrono::steady_clock::now();
#ifdef BRIMIR_VULKAN
        const bool readOk = m_vulkan && m_vulkan->ReadDeferred(entry.image, frame);
#else
        const bool readOk = false;
#endif
        m_readbackSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - readStart).count();
        if (!readOk) {
            ++m_unreadable;
            Problem("--defer-image-read: a set_image image could not be read when the frontend got to it");
            continue;
        }
        frame.scale = entry.scale;
        m_lastFrame = frame;
        if (entry.sink != nullptr) {
            ++m_recordedFrames;
            m_recordedHardware += entry.dupe ? 0 : 1; // a dupe is displayed again, not a new hardware frame
            entry.sink->OnFrame(std::move(frame));
        }
    }
}

void LibretroHost::Video(const void* data, unsigned width, unsigned height, size_t pitch) {
#ifdef BRIMIR_OPENGL
    if (data == RETRO_HW_FRAME_BUFFER_VALID && m_gl && m_contextLive) {
        m_gl->CheckFrameExtent(width, height);
    }
#endif
#ifdef BRIMIR_VULKAN
    if (data == RETRO_HW_FRAME_BUFFER_VALID && m_vulkan && m_contextLive) {
        m_vulkan->CheckFrameExtent(width, height);
    }
    if (data == nullptr && m_deferImageRead > 0 && m_contextLive) {
        ++m_duplicate;
        // A frontend repeats the image it holds (the last set_image) and reads it again on its own schedule.
        if (!m_haveCaptured) {
            return;
        }
        DeferredFrame entry;
        entry.image = m_lastCaptured;
        entry.sink = m_sink;
        entry.scale = m_lastCapturedScale;
        entry.dupe = true;
        m_vulkan->PinImage(entry.image);
        m_deferred.push_back(entry);
        ProcessDeferred(static_cast<size_t>(m_deferImageRead));
        return;
    }
    if (data == RETRO_HW_FRAME_BUFFER_VALID && m_deferImageRead > 0 && m_vulkan && m_contextLive) {
        if ((m_avEnable & RETRO_AV_ENABLE_VIDEO) == 0) {
            ++m_hiddenFrames;
            Problem("hardware frame in a frame with video disabled");
        }
        ++m_displayed;
        ++m_hardwareFrames;
        // Kept as a threaded frontend keeps it (the handles copied) and read N displayed frames later.
        DeferredFrame entry;
        entry.sink = m_sink;
        entry.scale = m_frameScale;
        if (!m_vulkan->CaptureImage(width, height, entry.image)) {
            ++m_unreadable;
            Problem("hardware frame without a readable set_image image");
            return;
        }
        m_lastCaptured = entry.image;
        m_lastCapturedScale = entry.scale;
        m_haveCaptured = true;
        m_deferred.push_back(entry);
        ProcessDeferred(static_cast<size_t>(m_deferImageRead));
        return;
    }
#endif
    if (data != nullptr) {
        m_haveCaptured = false;
        ProcessDeferred(0); // a software frame: everything handed over before it is shown first
    }
    if (data == nullptr) {
        ++m_duplicate; // the core asks the frontend to repeat the last frame
        if (m_sink != nullptr && m_lastFrame.w != 0) {
            // Displayed again, as a frontend does.
            ++m_recordedFrames;
            HostFrame frame = m_lastFrame;
            m_sink->OnFrame(std::move(frame));
        }
        return;
    }
    if (data == RETRO_HW_FRAME_BUFFER_VALID) {
        bool provider = false;
#ifdef BRIMIR_VULKAN
        provider = provider || m_vulkan;
#endif
#ifdef BRIMIR_OPENGL
        provider = provider || m_gl;
#endif
        if (!provider || !m_contextLive) {
            ++m_unreadable;
            Problem("hardware frame without a hardware context");
            return;
        }
        if ((m_avEnable & RETRO_AV_ENABLE_VIDEO) == 0) {
            ++m_hiddenFrames;
            Problem("hardware frame in a frame with video disabled");
        }
        ++m_displayed;
        ++m_hardwareFrames;
        if (m_sink == nullptr) {
            return;
        }
        HostFrame frame;
        const auto readStart = std::chrono::steady_clock::now();
        bool readOk = false;
#ifdef BRIMIR_VULKAN
        if (m_vulkan) {
            // The image the core handed over with set_image, read in GENERAL layout after its work completed.
            readOk = m_vulkan->ReadImage(width, height, frame);
        }
#endif
#ifdef BRIMIR_OPENGL
        if (m_gl) {
            // What the core drew into the frontend's framebuffer, in the row order it declared.
            readOk = m_gl->ReadFrame(width, height, m_hwRender.bottom_left_origin, frame);
        }
#endif
        m_readbackSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - readStart).count();
        if (!readOk) {
            ++m_unreadable;
#ifdef BRIMIR_OPENGL
            if (m_gl) {
                Problem("hardware frame the frontend's framebuffer cannot hold");
                return;
            }
#endif
            Problem("hardware frame without a readable set_image image");
            return;
        }
        ++m_recordedFrames;
        ++m_recordedHardware;
        frame.scale = m_frameScale;
        m_lastFrame = frame;
        m_sink->OnFrame(std::move(frame));
        return;
    }
    ++m_displayed;
    if (m_sink == nullptr) {
        return;
    }
    ++m_recordedFrames;
    HostFrame frame;
    frame.w = width;
    frame.h = height;
    frame.xrgb.resize(static_cast<size_t>(width) * height);
    const auto* rows = static_cast<const uint8_t*>(data);
    for (unsigned y = 0; y < height; ++y) {
        std::memcpy(&frame.xrgb[static_cast<size_t>(y) * width], rows + static_cast<size_t>(y) * pitch,
                    static_cast<size_t>(width) * sizeof(uint32_t));
    }
    frame.scale = m_frameScale;
    m_lastFrame = frame;
    m_sink->OnFrame(std::move(frame));
}

} // namespace vkhost
