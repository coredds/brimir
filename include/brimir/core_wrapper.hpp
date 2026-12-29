// Brimir - Core wrapper for Ymir emulator
// Copyright (C) 2025 coredds
// Licensed under GPL-3.0

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <stv/stv_detect.hpp>
#include <stv/stv_input.hpp>

#include "audio_ring_buffer.hpp"
#include "bios_select.hpp"
#include "game_start_gate.hpp"
#include "peripheral_input.hpp"
#include "profiler.hpp"
#include "widescreen.hpp"

// Include Saturn headers for test access
// Note: Only include in test builds to keep libretro API clean
#ifdef BRIMIR_BUILD_TESTS
#include <ymir/sys/saturn.hpp>
#endif

// Forward declarations to avoid including Ymir headers in libretro builds
namespace ymir {
struct Saturn;

namespace smpc {
struct PersistentSMPCData;
}

namespace savestate {
struct SaveState;
}

namespace cart {
class BackupMemoryCartridge;
}

namespace peripheral {
class ControlPad;
struct PeripheralReport;
enum class Button : uint16_t;
}

namespace vdp {
struct VDPState;
namespace config {
struct VDP2DebugRender;
struct VDP2AccessPatternsConfig;
}
}
}

namespace brimir::gpu {
class GpuVdpRendererCore;
class VulkanVDPRenderer;
namespace gl {
class GlVDPRenderer;
}
} // namespace brimir::gpu

namespace brimir::stv {
class STVIOBoard;
class STVSystem;
struct STVStateBlock;
} // namespace brimir::stv

namespace brimir::jit {
class CompileWorker;
class A64Executor;
class Executor;
enum class BackendKind : uint8_t;
} // namespace brimir::jit

namespace brimir {

enum class ConsoleRegion {
    NTSC,
    PAL,
    Unknown,
};

/// @brief How the emulated RTC keeps time (option brimir_rtc_mode)
enum class RTCMode {
    Virtual, ///< advances with emulated time only (deterministic; held in save states)
    Host,    ///< reads the host clock plus the user's offset
};

/// @brief The cartridge LoadGame inserts (option brimir_cartridge)
enum class CartridgeChoice {
    Auto,        ///< the game database's cartridge (DRAM, ROM or backup memory), none for other games
    None,        ///< no cartridge
    DRAM8Mbit,   ///< 1 MB RAM cartridge
    DRAM32Mbit,  ///< 4 MB RAM cartridge
    Backup,      ///< 4 Mbit (512 KiB) backup memory cartridge, saved to <game>.bcr
    ROM_KOF95,   ///< The King of Fighters '95 ROM cartridge (mpr-18811-mx.ic1 in the system directory)
    ROM_Ultraman ///< Ultraman: Hikari no Kyojin Densetsu ROM cartridge (mpr-19367-mx.ic1 in the system directory)
};

/// @brief The output transforms the GPU frame output applies to a raw frame (see SetOverscanCrop/SetRotation)
struct FrameOutputSettings {
    uint32_t cropH = 0;    ///< total horizontal overscan crop
    uint32_t cropV = 0;    ///< total vertical overscan crop
    uint32_t rotation = 0; ///< 0, 90, 180 or 270
};

/// @brief Wraps the Ymir Saturn emulator for use with libretro
class CoreWrapper {
public:
    /// @brief Version word in the BRI2 save-state header. Version 4 serializes the state field by field
    /// (savestate_codec.hpp); earlier versions held the raw struct, including stale heap pointers, and are
    /// rejected, as are the older unversioned "BRIM" states. Version 5 keeps the same layout but stores the
    /// VDP2 fetchers' palette numbers whole; version 4 states are converted on load. Version 6 appends the state
    /// upstream save states omit (ymir::savestate::BrimirSaveState); version 4 and 5 states load without it. Version 7
    /// adds the SCSP slot modulation inputs to it; version 6 states load without them. Version 8 keeps the layout:
    /// the SCU cartridge image holds a backup memory cartridge's data bytes and is empty for a ROM cartridge (the
    /// ROM is the dump inserted at content load); version 7 states have no image for either. Version 9 adds the
    /// controller port peripherals' state and the bridge's input state per port (BrimirSaveState::Peripherals);
    /// version 7 and 8 states load without them. Version 10 adds the Virtua Gun jitter's random state
    /// (BrimirSaveState::VirtuaGun); version 9 states load without it. Version 11 records the saving session's SH-2
    /// cache and SCSP step granularity (BrimirSaveState::Settings, diagnostic: GetLastStateWarning); version 10
    /// states load without them. Version 12 adds the BIOS settings (SMPC SMEM and STE,
    /// BrimirSaveState::SMPCSettings), applied for the session on load; version 11 states keep the session's. It also
    /// adds the Shuttle Mouse movement built up per port and the report of a read in progress
    /// (BrimirSaveState::Mouse); older states load with none built up. Version 13 adds whether the BIOS had started
    /// the game (cheats and widescreen hacks wait for it) and the Widescreen Hack setting (BrimirSaveState::Bridge);
    /// version 12 states rebuild the first from the state (GameStartFallbackRule) and have nothing to compare.
    /// Version 14 adds state from the 2026-12 upstream Ymir sync (BrimirSaveState::Timing: the SMPC's optimized INTBACK
    /// window, the SH-2 FRT input capture counts and the master SH-2 stall of StallMSH2OnSSH2Start games); version 13
    /// states load with the defaults Saturn::LoadState gives.
    static constexpr uint32_t kSaveStateVersion = 14;

    /// @brief Oldest BRI2 version LoadState accepts
    static constexpr uint32_t kOldestLoadableSaveStateVersion = 4;

    CoreWrapper();
    ~CoreWrapper();

    // Prevent copying
    CoreWrapper(const CoreWrapper&) = delete;
    CoreWrapper& operator=(const CoreWrapper&) = delete;

    /// @brief Initialize the emulator
    /// @return true if successful
    bool Initialize();

    /// @brief Shutdown the emulator
    void Shutdown();

    /// @brief Load a game from the given path. A zip or 7z is read as an ST-V arcade ROM set (the contents decide, see
    /// DetectContent): the ST-V BIOS is chosen from system_directory (SetBiosPreference) and the system becomes an ST-V
    /// board; the system is a Saturn again after UnloadGame (and at the start of every LoadGame).
    /// @param path Path to the game file
    /// @param save_directory Directory where save files (.srm, backup RAM) are stored
    /// @param system_directory Directory where system-wide files (RTC, etc.) are stored
    /// @return true if successful
    bool LoadGame(const char* path, const char* save_directory = nullptr, const char* system_directory = nullptr);

    /// @brief What LoadGame would make of `path`: not a zip or 7z (a Saturn disc image, handled as always), one that is
    /// not an ST-V set, an incomplete set (game and missing files named) or a complete one. Reads the archive's
    /// directory only.
    static stv::DetectResult DetectContent(const char* path);

    /// @brief The brimir_bios option value ("auto", "jp_101", "us_101", ...) the ST-V BIOS choice takes its preferred
    /// region from (stv::SelectSTVBios). Applies at the next LoadGame of an ST-V set.
    void SetBiosPreference(const char* preference);

    /// @brief Whether an ST-V game is loaded (the system is an ST-V board)
    bool IsSTVLoaded() const { return m_stv != nullptr; }

    /// @brief The loaded ST-V game, or nullptr
    const stv::GameInfo* GetSTVGame() const;

    /// @brief What the last ST-V LoadGame set up (set, BIOS file and why, area code), for the log; empty otherwise
    const std::string& GetSTVLoadDescription() const { return m_stvDescription; }

    /// @brief The loaded ST-V game's stv::UntestedNotice, for the player at load; empty for a tested game, a failed
    /// load and Saturn content
    const std::string& GetSTVNotice() const { return m_stvNotice; }

    /// @brief Get the last error message from game loading
    /// @return Last error message, or empty string if none
    const std::string& GetLastError() const { return m_lastError; }

    /// @brief Unload the current game
    void UnloadGame();

    /// @brief Get pointer to the canonical backup RAM (SRAM) buffer used by RetroArch.
    /// @return Pointer to SRAM data, or nullptr if not available
    void* GetSRAMData();

    /// @brief Get size of backup RAM (SRAM). In an ST-V session the save RAM is the internal backup RAM (32768 bytes)
    /// followed by the cabinet EEPROM (128 bytes) and the SMPC's five SMEM bytes: 32901 bytes from the moment the game is
    /// loaded (0.10.0's 32896 bytes, without SMEM, is still accepted by SetSRAMData and the core's own file read).
    /// @return Size in bytes
    size_t GetSRAMSize() const;

    /// @brief Replace the SRAM buffer with external data (e.g. RetroArch's .srm)
    /// @param data New SRAM data, must be exactly GetSRAMSize() bytes
    /// @param size Number of bytes in data
    /// @return true if the data was accepted (size matches and data non-null)
    bool SetSRAMData(const uint8_t* data, size_t size);

    /// @brief Get pointer to Work RAM Low, in Saturn (big-endian) byte order. The libretro layer gives the frontend
    /// the Beetle-compatible view of Low and High instead (brimir/ram_view.hpp).
    /// @return Pointer to WRAM Low data (1MiB), or nullptr if not available
    void* GetSystemRAMData();

    /// @brief Get size of system RAM
    /// @return Size in bytes (1MiB)
    size_t GetSystemRAMSize() const;

    /// @brief Get raw pointer to backup RAM buffer without triggering .srm sync side effects.
    /// Used by memory descriptors; callers needing full SRAM lifecycle MUST use GetSRAMData().
    /// @return Pointer to SRAM buffer, or nullptr if not available
    void* GetSRAMRawPointer();

    /// @brief Get raw pointer to system RAM without any side effects.
    /// @return Pointer to WRAM Low data, or nullptr if not available
    void* GetSystemRAMRawPointer();

    /// @brief Get raw pointer to WRAM High without any side effects.
    /// @return Pointer to WRAM High data (1MiB), or nullptr if not available
    void* GetSystemRAMHighRawPointer();

    /// @brief Get size of WRAM High
    /// @return Size in bytes (1MiB)
    size_t GetSystemRAMHighSize() const;

    /// @brief Force refresh SRAM from Ymir's backup RAM
    /// This reads Ymir's internal backup RAM into our buffer
    void RefreshSRAMFromEmulator();

    /// @brief Run one frame of emulation
    void RunFrame();

    /// @brief Reset the emulator
    void Reset();

    /// @brief Load IPL (BIOS) ROM from memory
    /// @param data BIOS data (should be 512KB)
    /// @return true if BIOS was loaded successfully
    bool LoadIPL(std::span<const uint8_t> data);

    /// @brief Load IPL (BIOS) ROM from file
    /// @param path Path to BIOS file
    /// @return true if BIOS was loaded successfully
    bool LoadIPLFromFile(const char* path);

    /// @brief Check if BIOS/IPL is loaded
    /// @return true if BIOS is loaded
    bool IsIPLLoaded() const { return m_iplLoaded; }

    /// @brief The region of the loaded BIOS per Ymir's IPL ROM database (Unknown: none loaded, not listed, Korean)
    DiscRegion GetLoadedIPLRegion() const;

    /// @brief The compatible area codes (ymir::media::AreaCode bitmap) of the disc LoadGame would load from `path`
    /// (for an M3U, its first disc or the frontend's initial image), read without loading it; 0 when unreadable.
    uint16_t ReadContentAreaCodes(const char* path) const;

    /// @brief brimir_bios = auto: loads the BIOS of `region` (the content's, DiscRegionFromAreaCodes; no content:
    /// Unknown) from `system_dir`, else any available one (bios_select.hpp). Returns the chosen file name, empty when
    /// none loads.
    std::string LoadAutoIPL(const char* system_dir, DiscRegion region);

    /// @brief Get the currently configured console region for libretro reporting
    ConsoleRegion GetConsoleRegion() const;

    /// @brief Set controller input state for a port: SetPeripheralInput with only the RetroPad buttons
    /// @param port Port number (0 or 1)
    /// @param buttons Button states (libretro button mask)
    void SetControllerState(unsigned int port, uint16_t buttons);

    /// @brief Connects a peripheral to a controller port (0 or 1); nothing changes if it is connected already. The new
    /// peripheral starts in its power-on state with released controls. Call between frames; before Initialize the
    /// choice is kept and applied there. Both ports start with the Control Pad.
    void SetPeripheral(unsigned port, PeripheralKind kind);
    PeripheralKind GetPeripheral(unsigned port) const;

    /// @brief This frame's libretro input for a port (call before RunFrame): the port's edges advance
    /// (AdvancePortInput) and the report its peripheral reads during the frame is mapped (peripheral_input.hpp).
    void SetPeripheralInput(unsigned port, const InputSnapshot& input);

    /// @brief Takes the frame's input when the game first reads a controller instead of before the frame
    /// (brimir_input_read_timing): armed before RunFrame, pull runs once, at the frame's first controller read (INTBACK
    /// or a port register access), before that read's report is built; it calls SetPeripheralInput for the ports.
    /// Disarmed by the read or by DisarmInputPull.
    using InputPull = void (*)(void* context);
    void ArmInputPull(InputPull pull, void* context) {
        m_inputPull = pull;
        m_inputPullContext = context;
    }
    /// @brief Disarms the input pull; true if it was still armed (the game read no controller: the caller takes the
    /// frame's input itself)
    bool DisarmInputPull() { return std::exchange(m_inputPull, nullptr) != nullptr; }

    /// @brief ST-V sessions: a player's (0 or 1) controls for the next frame (stv_input.hpp: MapSTVInput of the RetroPad).
    /// RunFrame hands them to the I/O board once per emulated frame. Does nothing without an ST-V game loaded.
    void SetSTVInput(unsigned player, const stv::STVInputFrame& input);

    /// @brief The port's input state across frames (3D Control Pad mode, Mission Stick throttle latch, Shuttle Mouse
    /// movement built up); in states
    const PortInputState& GetPortInputState(unsigned port) const { return m_portInput[port & 1]; }

    /// @brief Controller options (deadzones, mouse sensitivity); live: they apply from the next SetPeripheralInput.
    /// Not in save states (each session keeps its own, like the other options). Default: 0.7.0's mapping.
    void SetInputSettings(const InputSettings& settings) { m_inputSettings = settings; }
    const InputSettings& GetInputSettings() const { return m_inputSettings; }

    /// @brief The screen the Virtua Gun aims at: the current Saturn resolution and the overscan crop and rotation
    GunScreen GetGunScreen() const;

    /// @brief Get the current video frame buffer
    /// @return Pointer to framebuffer data, or nullptr if not available
    const void* GetFramebuffer() const;

    /// @brief Get the current framebuffer width
    /// @return Width in pixels
    unsigned int GetFramebufferWidth() const;

    /// @brief Get the current framebuffer height
    /// @return Height in pixels
    unsigned int GetFramebufferHeight() const;

    /// @brief Get the current framebuffer pitch (bytes per scanline)
    /// @return Pitch in bytes
    unsigned int GetFramebufferPitch() const;

    /// @brief Hand frames to a GPU frame output instead of the CPU path. While active, each completed frame is
    /// kept as Ymir's native XBGR8888 frame (RawFrame) with the crop/rotation settings current at completion
    /// (RawFrameSettings), and the CPU convert/crop/rotate is skipped: GetFramebuffer() and its size keep the last
    /// software frame. Changing the state drops the kept frame.
    void SetGpuOutputActive(bool active);
    bool IsGpuOutputActive() const { return m_gpuOutputActive; }

    /// @brief The last RunFrame completed a frame on the CPU path (GetFramebuffer() holds it), as opposed to keeping
    /// an older one (no frame ended, or the frame went to the GPU output or a GPU VDP renderer)
    bool CpuFrameFromLastRun() const { return m_cpuFrameFromLastRun; }

    /// @brief The last frame completed while the GPU output was active (tightly packed XBGR8888), or nullptr
    const uint32_t* RawFrame() const { return m_rawWidth != 0 ? m_rawFrame.data() : nullptr; }
    uint32_t RawFrameWidth() const { return m_rawWidth; }
    uint32_t RawFrameHeight() const { return m_rawHeight; }
    const FrameOutputSettings& RawFrameSettings() const { return m_rawSettings; }

    /// @brief Creates a GPU VDP renderer for InstallGpuRenderer (the arguments VDP::UseExternalRenderer passes)
    using GpuRendererFactory = std::function<std::unique_ptr<gpu::GpuVdpRendererCore>(
        ymir::vdp::VDPState&, ymir::vdp::config::VDP2DebugRender&, const ymir::vdp::config::VDP2AccessPatternsConfig&)>;

    /// @brief Installs the GPU VDP renderer `factory` creates (BRIMIR_GPU_RENDERER builds) in place of the software
    /// renderer, carrying the renderer save-state section over, with VDP1 threading as configured. Its frames stay on
    /// the device (LastDeviceFrame); the caller attaches it to a device or context. `apiName` ("Vulkan", "OpenGL"; a
    /// string literal: it is kept, not copied) is what GetActiveRenderer answers while it is installed. Call between
    /// frames. Returns the renderer (also when one of the same API was installed already), or nullptr with the current
    /// renderer kept (the factory failed, or a renderer of another API is installed: UseSoftwareRenderer first).
    gpu::GpuVdpRendererCore* InstallGpuRenderer(GpuRendererFactory factory, const char* apiName);

    /// @brief InstallGpuRenderer with the Vulkan VDP renderer (VDP2 on the GPU, VDP1 in software; BRIMIR_VULKAN
    /// builds, else nullptr)
    gpu::VulkanVDPRenderer* InstallVulkanRenderer();

    /// @brief InstallGpuRenderer with the OpenGL VDP renderer (VDP2 on the GPU, VDP1 in software, 1x; BRIMIR_OPENGL
    /// builds, else nullptr). Installing does not attach it to a context.
    gpu::gl::GlVDPRenderer* InstallGlRenderer();

    /// @brief Switches back from the GPU VDP renderer to the software renderer, carrying the renderer save-state
    /// section over; the software renderer gets the configured threading. The caller has detached the GPU renderer
    /// from its device or context. No-op when none is installed. Call between frames.
    void UseSoftwareRenderer();

    /// @brief The installed GPU VDP renderer, or nullptr
    gpu::GpuVdpRendererCore* GetGpuRenderer() const { return m_gpuRenderer; }
    /// @brief The installed Vulkan VDP renderer, or nullptr (also while another API's renderer is installed)
    gpu::VulkanVDPRenderer* GetVulkanRenderer() const;
    /// @brief The installed OpenGL VDP renderer, or nullptr (also while another API's renderer is installed)
    gpu::gl::GlVDPRenderer* GetGlRenderer() const;

    /// @brief A frame the GPU VDP renderer completed on the device: its size and the crop/rotation settings
    /// current at completion (no CPU copy). Width 0 until the first frame after the install.
    struct DeviceFrame {
        uint32_t width = 0;
        uint32_t height = 0;
        FrameOutputSettings settings;
    };
    const DeviceFrame& LastDeviceFrame() const { return m_deviceFrame; }

    /// @brief Get audio samples for this frame
    /// @param buffer Buffer to write samples to
    /// @param max_samples Maximum number of stereo samples to write
    /// @return Number of stereo samples written
    size_t GetAudioSamples(int16_t* buffer, size_t max_samples);

    /// @brief Get the size needed for a save state
    /// @return Size in bytes; stable while a game is loaded, larger for games with a RAM cartridge
    size_t GetStateSize() const;

    /// @brief Save state to buffer
    /// @param data Buffer to write state to (must be at least GetStateSize() bytes)
    /// @param size Size of the buffer
    /// @return true if successful
    bool SaveState(void* data, size_t size);

    /// @brief Load state from buffer
    /// @param data Buffer containing state data
    /// @param size Size of the buffer
    /// @return true if successful
    bool LoadState(const void* data, size_t size);

    /// @brief ST-V: the cabinet's part of a save state (I/O board, protection chip, time base; the Saturn payload is
    /// separate). False when no ST-V game is loaded.
    bool CaptureSTVState(stv::STVStateBlock& block) const;

    /// @brief ST-V: restores a block CaptureSTVState returned (of this game). False, with nothing changed, when no ST-V
    /// game is loaded or the block does not fit this session.
    bool RestoreSTVState(const stv::STVStateBlock& block);

    /// @brief How many LoadState() calls took the decoded state of the last SaveState() instead of decompressing and
    /// decoding the buffer (it held exactly the bytes that SaveState() wrote, as in run-ahead)
    uint64_t GetReusedStateLoads() const { return m_reusedStateLoads; }

    /// @brief Why the last LoadState() rejected a well-formed state, or an empty string
    const std::string& GetLastStateError() const { return m_lastStateError; }

    /// @brief How the state the last LoadState() loaded was saved differently from this session (SH-2 cache
    /// emulation, SCSP step granularity: not emulation state, so the session keeps its own and may run differently
    /// from the saving one), or an empty string
    const std::string& GetLastStateWarning() const { return m_lastStateWarning; }

    /// @brief GetLastStateWarning() if it was not reported yet for this content, else an empty string; marks it
    /// reported. Each distinct warning is reported once per content (LoadGame or ApplyLoadTimeOptions starts again):
    /// run-ahead and rewind load states with the same settings every frame.
    std::string TakeStateWarningToReport();

    /// @brief Check if the emulator is initialized
    /// @return true if initialized
    bool IsInitialized() const { return m_initialized; }

    /// @brief Check if a game is currently loaded
    /// @return true if a game is loaded
    bool IsGameLoaded() const { return m_gameLoaded; }

    /// @brief Get the Ymir Saturn instance (for advanced access)
    /// @return Pointer to Saturn instance, or nullptr if not initialized
    ymir::Saturn* GetSaturn() { return m_saturn.get(); }

    /// @brief Set audio interpolation mode
    /// @param mode Interpolation mode: "linear" or "nearest"
    void SetAudioInterpolation(const char* mode);

    /// @brief Set CD read speed multiplier
    /// @param speed Speed multiplier (2-200)
    void SetCDReadSpeed(uint8_t speed);

    /// @brief Set whether disc images are preloaded entirely into RAM
    /// @param enable True to load the whole image into memory (avoids streaming hitches)
    void SetDiscPreloadEnabled(bool enable) { m_discPreload = enable; }
    bool IsDiscPreloadEnabled() const { return m_discPreload; }

    /// @brief Set SH-2 CPU clock factor (underclock below 100, overclock above)
    /// @param factor Clock percentage (50-300), 100 = stock
    void SetSH2OverclockFactor(uint32_t factor);

    /// @brief Set autodetect region from disc
    /// @param enable True to enable autodetect
    void SetAutodetectRegion(bool enable);

    /// @brief Set the RTC mode. Applies now to the running system and again at each LoadGame, after the RTC file is
    /// read. Virtual: the clock advances with emulated time, survives hard resets, and starts at the host's local
    /// time (plus the file's offset to the host clock) when no virtual time is stored yet. Host: reads the host
    /// clock plus the stored offset.
    void SetRTCMode(RTCMode mode);
    RTCMode GetRTCMode() const { return m_rtcMode; }

    /// @brief ROM cartridge dump file names (in the system directory), as Beetle and Kronos name them
    static constexpr const char* kKOF95ROMFileName = "mpr-18811-mx.ic1";
    static constexpr const char* kUltramanROMFileName = "mpr-19367-mx.ic1";
    /// @brief Size of the backup memory cartridge and of its <game>.bcr file (4 Mbit of data bytes)
    static constexpr size_t kBackupCartSize = 512 * 1024;
    /// @brief During play the save RAM buffer (GetSRAMData) is refreshed from the emulated backup RAM at least every
    /// this many frames, so a frontend's periodic save of the pointer it kept (RetroArch's autosave) sees in-game saves.
    static constexpr uint32_t kSRAMSyncInterval = 60;

    /// @brief Choose the cartridge. Applies at the next LoadGame (the cartridge is inserted before the BIOS boots).
    void SetCartridgeOverride(CartridgeChoice choice) { m_cartridgeChoice = choice; }
    CartridgeChoice GetCartridgeOverride() const { return m_cartridgeChoice; }

    /// @brief Why the last LoadGame started without the chosen cartridge or with an unsaved one (missing or wrong ROM
    /// dump, unreadable .bcr file), or an empty string. For the frontend's on-screen message and log.
    const std::string& GetLastCartridgeMessage() const { return m_cartridgeMessage; }

    /// @brief The cartridge the last LoadGame inserted, for the log (e.g. "4 MB RAM"), or "none"
    const std::string& GetCartridgeDescription() const { return m_cartridgeDescription; }

    /// @brief Writes the backup cartridge's save file (<game>.bcr) if its contents changed since the last write or
    /// the load; a RAM cartridge's <game>.cart is written at unload only (volatile on hardware, 4-6 MiB). Reads the cartridge only (emulation state is untouched), so it may run between any
    /// two frames. UnloadGame writes it too. A failure is kept for TakeCartridgeSaveError; a flush does not wait to
    /// retry a refused rename, and after a failure it does nothing until the contents change again (UnloadGame still
    /// tries, with one retry).
    /// @return false if the file could not be written
    bool FlushCartridgeSave();

    /// @brief Takes why the last cartridge save failed (the file and where the data is), or an empty string
    std::string TakeCartridgeSaveError() { return std::exchange(m_cartridgeSaveError, std::string{}); }

    /// @brief Takes why the core cannot write (LoadGame: no save directory and no usable temp directory) or could
    /// not write (UnloadGame) the internal backup RAM's <game>.srm, or an empty string. The frontend's own save of
    /// the backup RAM (RETRO_MEMORY_SAVE_RAM) is separate.
    std::string TakeBackupRAMSaveError() { return std::exchange(m_backupRAMSaveError, std::string{}); }

    /// @brief Takes a note that an all-zero (unformatted) backup RAM image from the .srm or the frontend was replaced
    /// with a formatted one, or an empty string.
    std::string TakeBackupRAMNotice() { return std::exchange(m_backupRAMNotice, std::string{}); }

    /// @brief Writes data into a backup memory cartridge (data byte i at bus address 2i + 1), only the bytes that
    /// differ; data must be the cartridge's size. Used by LoadState (public for the cost measurement test).
    static void RestoreBackupCartData(ymir::cart::BackupMemoryCartridge& cart, std::span<const uint8_t> data);

    /// @brief CD Block ROM file names searched in the system directory, in this order (MAME names the v1.05 dump
    /// cdb105.bin). The first one of 64 KiB is used.
    static constexpr const char* kCDBlockROMFileNames[] = {"cdb106.bin", "cdb105.bin", "cdb104.bin"};

    /// @brief SH-2 cache emulation (option brimir_sh2_cache). Applies at the next LoadGame or ApplyLoadTimeOptions;
    /// games the Ymir database marks keep their forced cache emulation either way.
    void SetSH2CacheEmulation(bool enable) { m_sh2CacheRequested = enable; }
    /// @brief Whether SH-2 cache emulation is active (the option or the game database); the SH-2 JIT is not used then
    bool IsSH2CacheEmulationActive() const;

    /// @brief Low-level CD Block emulation (option brimir_cdblock_lle). Applies at the next LoadGame or
    /// ApplyLoadTimeOptions, with the CD Block ROM from the system directory (kCDBlockROMFileNames); without one the
    /// CD Block stays high-level and GetLastCDBlockMessage says why.
    void SetCDBlockLLE(bool enable) { m_cdblockLLERequested = enable; }
    /// @brief Whether the CD Block is emulated low-level now (a save state of the other mode switches it)
    bool IsCDBlockLLEActive() const { return m_cdblockLLEActive; }
    /// @brief Why the last ApplyLoadTimeOptions kept the CD Block high-level although low-level was chosen (no or a
    /// wrong-size ROM), or an empty string. For the frontend's on-screen message and log.
    const std::string& GetLastCDBlockMessage() const { return m_cdblockMessage; }
    /// @brief The CD Block emulation the last ApplyLoadTimeOptions chose, for the log (e.g. "high-level")
    const std::string& GetCDBlockDescription() const { return m_cdblockDescription; }
    /// @brief Whether low-level emulation runs a CD Block ROM Ymir's database lists (false without LLE, or for an
    /// unrecognised dump, which is used anyway)
    bool IsCDBlockROMRecognised() const;

    /// @brief SCSP step granularity, 0 (a sample, 32 slots, at a time: Ymir's default) to 5 (one slot at a time).
    /// Applies now (Ymir switches between steps live). Not emulation state: states record it for a warning only.
    void SetSCSPStepGranularity(uint32_t granularity);
    uint32_t GetSCSPStepGranularity() const { return m_scspStepGranularity; }

    /// @brief Run the sound processor (SCSP with its 68000) on its own thread. Off by default. Applies now; remembered
    /// across Initialize(). Only with SCSP step granularity 0, the thread's step.
    void SetThreadedSCSP(bool enable);
    bool GetThreadedSCSP() const { return m_threadedSCSP; }

    /// @brief Applies the load-time accuracy options (SH-2 cache, CD Block LLE with its ROM from systemDirectory).
    /// LoadGame calls it; a BIOS-only boot (no content) calls it before the first frame. Switching the CD Block mode
    /// hard-resets the system.
    void ApplyLoadTimeOptions(const char* systemDirectory);
    
    /// @brief Set renderer type (Ymir hw layer only supports software)
    /// @param renderer Renderer string: "software"
    void SetRenderer(const char* renderer);
    /// @brief "Software", the installed GPU renderer's API name, or "Unknown" before Initialize: a string with static
    /// storage, valid after the renderer is gone
    const char* GetActiveRenderer() const;

    /// @brief Set threaded VDP1 rendering
    void SetThreadedVDP1(bool enable);

    /// @brief Set threaded VDP2 rendering
    void SetThreadedVDP2(bool enable);

    /// @brief Run the SH-2 CPUs through the experimental JIT (see design/sh2-jit.md).
    /// Remembered across Initialize(). Has no effect while SH-2 cache emulation is active.
    void SetSH2JitEnabled(bool enable);
    bool IsSH2JitEnabled() const { return m_sh2JitEnabled; }

    /// @brief Recovers the fractions of the VDP1 vertices that games round away (option brimir_vdp1_exact_corners; see
    /// ymir::sh2::VertexTracker). Slower and 12 MiB larger while on, and the emulation stays the same. Instructions the
    /// SH-2 JIT runs are not followed. Call between frames, after Initialize().
    /// @return false when it could not be turned on
    bool SetVertexTracking(bool enable);
    bool IsVertexTrackingActive() const;

    /// @brief Select the JIT code backend (default: jit::CoreBackend()). An unavailable kind
    /// selects the IR backend. Changing it drops both executors (and their compiled blocks); if the
    /// JIT is enabled they are recreated with the new backend. Remembered across Initialize().
    void SetSH2JitBackend(jit::BackendKind kind);
    jit::BackendKind GetSH2JitBackend() const { return m_sh2JitBackend; }

    /// @brief Allow compiling native code on one extra thread (default true, the "auto" option).
    /// The worker exists only if this is true, jit::CompileThreadSupported() holds and the backend
    /// is x64; otherwise compiles run on the emulation thread. Changing it drops both executors
    /// (and their compiled blocks) and recreates them if the JIT is enabled. Remembered across
    /// Initialize().
    void SetSH2JitCompileThread(bool enable);
    bool IsSH2JitCompileThreadEnabled() const { return m_sh2JitCompileThread; }

    /// @brief The compile worker shared by both executors, or nullptr if there is none.
    jit::CompileWorker* GetSH2JitCompileWorker() const { return m_jitWorker.get(); }

    /// @brief Takes the warning left when the compile worker's thread could not start (the JIT then
    /// compiles on the emulation thread), or an empty string if there is none. Each failure is
    /// reported once.
    std::string TakeSH2JitWorkerWarning() { return std::exchange(m_jitWorkerWarning, std::string{}); }

    /// @brief The JIT executor of the master or slave SH-2, or nullptr if the JIT was never enabled.
    const jit::Executor* GetSH2JitExecutor(bool master) const {
        return master ? m_jitMaster.get() : m_jitSlave.get();
    }
    /// @brief The same for the lean ARM64 JIT: nullptr unless it was enabled with BackendKind::A64.
    const jit::A64Executor* GetA64JitExecutor(bool master) const {
        return master ? m_a64Master.get() : m_a64Slave.get();
    }

    /// @brief Set deinterlacing enable
    void SetDeinterlacing(bool enable);

    /// @brief Set audio volume percentage
    /// @param percent Volume percentage (0-200)
    void SetAudioVolume(int percent);

    /// @brief Set screen rotation for TATE mode: an explicit override (0 is "no rotation"), also for ST-V games
    /// @param degrees Rotation angle: 0, 90, 180, 270
    void SetRotation(int degrees);

    /// @brief The rotation follows the content: an ST-V game's database rotation, none for Saturn content
    void SetRotationAuto();

    /// @brief The rotation the output uses now: the explicit value, or under Auto the loaded ST-V game's (0 without one)
    int GetEffectiveRotation() const;

    /// @brief The display aspect ratio the core reports to the frontend (display only): 4:3 for the picture, 16:9
    /// under AspectRatioMode::Wide or, under Auto, while a widescreen hack is active; the inverse while the effective
    /// rotation is 90 or 270, whatever set it
    float GetDisplayAspectRatio() const;

    /// @brief The brimir_aspect_ratio option: Auto (16:9 while a widescreen hack is active, else 4:3), Standard (4:3)
    /// or Wide (16:9, for disc images patched for widescreen)
    enum class AspectRatioMode { Auto, Standard, Wide };
    void SetAspectRatioMode(AspectRatioMode mode) { m_aspectRatioMode = mode; }

    /// @brief The brimir_widescreen_hack option (widescreen.hpp). Turning it off puts back the values a verified hack
    /// replaced.
    void SetWidescreenHack(bool enabled);

    /// @brief The widescreen hack for the loaded disc (whether or not the option is on), or nullptr
    const WidescreenHack* GetWidescreenHack() const { return m_widescreenHack; }

    /// @brief The option is on and the loaded disc has a hack
    bool IsWidescreenHackActive() const { return m_widescreenHackEnabled && m_widescreenHack != nullptr; }

    /// @brief Whether cheats may write work RAM: once the BIOS has started the game on the disc (game_start_gate.hpp);
    /// always with no disc to boot (the BIOS menu alone, ST-V)
    bool CheatsMayApply() const { return m_gameStartGate.IsOpen(); }

    /// @brief Test hook: as if the BIOS had (or had not) started the game
    void SetGameStartedForTesting(bool started) { m_gameStartGate.Restore(started); }

    /// @brief Set overscan crop in pixels from each edge
    /// @param horizontal Total horizontal pixels to crop (from both edges)
    /// @param vertical Total vertical pixels to crop (from both edges)
    void SetOverscanCrop(int horizontal, int vertical);

    // --- Disk control (multi-disc games via M3U) ---

    /// @brief Get the number of discs in the loaded M3U playlist
    size_t GetNumDiscs() const;

    /// @brief Get the current disc index (0-based)
    size_t GetCurrentDiscIndex() const;

    /// @brief Get the filesystem path of a disc by index
    bool GetDiscPath(unsigned index, char* s, size_t len) const;

    /// @brief Get a display label for a disc by index
    bool GetDiscLabel(unsigned index, char* s, size_t len) const;

    /// @brief Open or close the virtual disk tray
    bool SetEjectState(bool ejected);

    /// @brief Check if the virtual disk tray is open
    bool GetEjectState() const;

    /// @brief Eject current disc and insert the disc at the given index
    bool SetDiscIndex(unsigned index);

    /// @brief Add room for a new disc index (for retro_add_image_index)
    bool AddDiscIndex();

    /// @brief Replace the disc at the given index with a new image path
    bool ReplaceDiscIndex(unsigned index, const char* path);

    /// @brief Set the initial disc index from retro_set_initial_image
    bool SetInitialDisc(unsigned index, const char* path);
    
    /// @brief Enable profiling collection (disabled by default). State changes clear samples.
    void SetProfilingEnabled(bool enabled);

    /// @brief Get profiling report
    /// @return Performance profiling data as string
    std::string GetProfilingReport() const { return m_profiler.GetReport(); }
    
    /// @brief Reset profiling data
    void ResetProfiling() { m_profiler.Reset(); }

    /// @brief Read-only access to the profiler (for tools and tests)
    const Profiler& GetProfiler() const { return m_profiler; }
    /// @brief The profiler, for samples timed outside the core (libretro layer: the work RAM view)
    Profiler& GetProfiler() { return m_profiler; }

#ifdef BRIMIR_BUILD_TESTS
    /// @brief Test seam: feed a synthetic native frame (Ymir XBGR8888, tightly packed) through the same path
    /// the VDP frame-complete callback uses. Inline so only test builds that define BRIMIR_BUILD_TESTS see it.
    void TestInjectFrame(const uint32_t* xbgr, uint32_t w, uint32_t h) {
        OnFrameComplete(const_cast<uint32_t*>(xbgr), w, h);
    }

    /// @brief Test seam: the product number LoadGame looks the cartridge up with (empty: the disc's own)
    void TestSetProductNumber(std::string productNumber) { m_testProductNumber = std::move(productNumber); }

    /// @brief Test seam: the loaded ST-V game's I/O board (coin, Start, buttons, EEPROM), or nullptr
    stv::STVIOBoard* GetSTVIOBoardForTesting() { return STVIOBoardOrNull(); }
#endif

private:
    /// @brief Callback for when VDP completes a frame
    void OnFrameComplete(uint32_t* fb, uint32_t width, uint32_t height);

    /// @brief Callback for when SCSP outputs an audio sample
    void OnAudioSample(int16_t left, int16_t right);

    std::unique_ptr<ymir::Saturn> m_saturn;
    // The ST-V board's wiring while an ST-V game is loaded (null for Saturn: nothing of it exists then)
    std::unique_ptr<stv::STVSystem> m_stv;
    std::string m_stvDescription;
    std::string m_stvNotice;
    std::string m_biosPreference = "auto";
    bool m_restartAfterIPL = false; // ST-V content ended: the next BIOS loaded gets a hard reset (ReturnToSaturn)
    bool m_initialized = false;
    bool m_gameLoaded = false;
    bool m_iplLoaded = false;

    // Video framebuffer info (will be updated from Ymir's VDP)
    unsigned int m_fbWidth = 320;
    unsigned int m_fbHeight = 224;
    unsigned int m_fbPitch = 320 * 4; // XRGB8888 = 4 bytes per pixel
    unsigned int m_pixelFormat = 1;   // XRGB8888
    std::vector<uint32_t> m_framebuffer;  // XRGB8888 converted from Ymir's XBGR
    std::vector<uint32_t> m_displayFramebuffer; // Final output after crop/rotation
    const void* m_displayPointer = nullptr; // Points to final display buffer

    bool m_cpuFrameFromLastRun = false;

    // GPU frame output (SetGpuOutputActive): the raw native frame instead of the CPU transforms
    bool m_gpuOutputActive = false;
    std::vector<uint32_t> m_rawFrame;
    uint32_t m_rawWidth = 0;
    uint32_t m_rawHeight = 0;
    FrameOutputSettings m_rawSettings;

    // The installed GPU VDP renderer (owned by the VDP), the same as each API's type (set at the install: no cast per
    // call), its API's name (InstallGpuRenderer's string, which outlives the core) and its last frame
    gpu::GpuVdpRendererCore* m_gpuRenderer = nullptr;
    gpu::VulkanVDPRenderer* m_vulkanRenderer = nullptr;
    gpu::gl::GlVDPRenderer* m_glRenderer = nullptr;
    const char* m_gpuRendererApi = nullptr;
    DeviceFrame m_deviceFrame;

    /// @brief Passes the configured VDP1 threading to the GPU VDP renderer (the VDP's observers only reach the
    /// software renderer)
    void ApplyGpuRendererThreading();

    // Screen rotation (TATE mode)
    int m_rotation = 0; // 0, 90, 180, 270: the explicit value, used unless m_rotationAuto
    bool m_rotationAuto = true; // the rotation follows the content (GetEffectiveRotation)

    // Widescreen hacks and the start of the game (cheats and hacks wait for it)
    AspectRatioMode m_aspectRatioMode = AspectRatioMode::Auto;
    bool m_widescreenHackEnabled = false;
    const WidescreenHack* m_widescreenHack = nullptr; // matched to the loaded disc
    GameStartGate m_gameStartGate;                    // open until a Saturn disc is loaded
    bool m_gameStartArmedForDisc = false;             // last armed with a disc to boot (else open: nothing to boot)

    /// @brief Whether the BIOS boots a Saturn disc in this session (a disc loaded, not ST-V)
    bool BootsSaturnDisc() const;
    /// @brief Closes the gate until the BIOS starts the disc again (a disc loaded, a reset); opens it otherwise
    void ArmGameStartGate();
    /// @brief Matches the hack to the disc now in the drive (content load, disc change); reverts the previous one
    void UpdateWidescreenHack();
    void ApplyWidescreenHack();
    void RevertWidescreenHack();

    // Overscan crop in pixels (total from both edges)
    int m_overscanCropH = 0;
    int m_overscanCropV = 0;
    
    // Audio volume (0-200%, scaled as fixed-point 0.0-2.0 in 16.16)
    int m_audioVolume = 100;
    int32_t m_audioVolumeFixed = 65536; // 1.0 in 16.16 fixed-point

    // Audio ring buffer (power of two stereo capacity for fast modulo)
    static constexpr size_t kAudioRingBufferStereoCapacity = 2048;
    AudioRingBuffer<kAudioRingBufferStereoCapacity> m_audioRingBuffer;
    
    // Controller ports: the connected peripheral, the input state kept across frames, and the report mapped from this
    // frame's input (the peripheral report callbacks hand it to the peripheral whenever it is read)
    std::array<PeripheralKind, 2> m_portKind{PeripheralKind::ControlPad, PeripheralKind::ControlPad};
    std::array<PortInputState, 2> m_portInput{};
    std::array<ymir::peripheral::PeripheralReport, 2> m_portReport{};
    // ArmInputPull's pull, until the frame's first controller read
    InputPull m_inputPull = nullptr;
    void* m_inputPullContext = nullptr;
    InputSettings m_inputSettings{};

    /// @brief Connects m_portKind[port] to the Saturn's port and resets its input to released controls
    void ConnectPeripheral(unsigned port);
    /// @brief The report for the port's peripheral from this input
    ymir::peripheral::PeripheralReport MapPortReport(unsigned port, const InputSnapshot& input) const;

    // Peripheral report callbacks
    void HandPeripheralReport(unsigned port, ymir::peripheral::PeripheralReport& report);
    void OnPeripheralReport1(ymir::peripheral::PeripheralReport& report);
    void OnPeripheralReport2(ymir::peripheral::PeripheralReport& report);
    
    // Last error message from operations (for debugging)
    std::string m_lastError;

    // Uncompressed save-state payload and decoded state (several MB each), kept between calls so
    // that rewind and run-ahead do not reallocate them every frame
    std::vector<uint8_t> m_statePayload;
    std::unique_ptr<ymir::savestate::SaveState> m_stateScratch;
    // The bytes the last successful SaveState() wrote (header and compressed payload) while m_stateScratch still holds
    // the state they encode: LoadState() of exactly these bytes (run-ahead loads the state it just saved) checks that
    // state instead of decompressing and decoding it again
    std::vector<uint8_t> m_savedStateBytes;
    bool m_stateScratchIsSaved = false;
    uint64_t m_reusedStateLoads = 0;
    // LZ4_compress_fast_extState's state (LZ4_sizeofState() bytes, pointer-aligned), allocated once
    std::vector<uint64_t> m_lz4State;
    std::string m_lastStateError;
    std::string m_lastStateWarning;
    std::vector<std::string> m_reportedStateWarnings; // TakeStateWarningToReport, since the content was loaded
    
    // Backup RAM (SRAM) data cached for libretro access
    mutable std::vector<uint8_t> m_sramData;
    bool m_sramInitialized = false;
    bool m_sramDataFromFrontend = false;   // True when SetSRAMData or our own .srm load supplied data
    std::filesystem::path m_srmPath;       // Canonical .srm path (also managed by the frontend)
    std::filesystem::path m_smpcBaseDir;   // Directory for system-wide RTC persistent data files
    std::filesystem::path m_smpcPath;      // RTC file of the BIOS region at LoadGame (empty: no persistence)
    // The BIOS settings the RTC file holds (the user's): read at LoadGame, changed only by a guest SETSMEM. A loaded
    // state's settings apply to the session (the SMPC's) without reaching the file.
    std::array<uint8_t, 4> m_savedSMEM{};
    bool m_savedSTE = false;
    uint64_t m_seenSETSMEMCount = 0; // SMPC::GetSETSMEMCount when m_savedSMEM was last taken
    mutable bool m_sramCacheDirty = true;  // Track if SRAM cache needs refresh
    mutable uint32_t m_framesSinceLastSRAMSync = 0;  // Frames since last SRAM sync
    bool m_sramFirstLoad = true;  // True until first frame runs (for .srm loading)
    bool m_stvSrmRejected = false; // ST-V: the .srm found at load was of another size; its contents are not used
    
    // Performance profiling
    Profiler m_profiler;

    // SH-2 JIT executors (one per CPU), created on first enable
    bool m_sh2JitEnabled = false;
    jit::BackendKind m_sh2JitBackend; // set to jit::CoreBackend() in the constructor
    bool m_sh2JitCompileThread = true;
    // Declared before the executors so it is destroyed after them: their block caches cancel
    // their jobs on it when they are destroyed.
    std::unique_ptr<jit::CompileWorker> m_jitWorker;
    // The worker's thread could not start: compiles stay synchronous until the option or the
    // backend changes. The message waits for the frontend to take and log it.
    bool m_jitWorkerFailed = false;
    std::string m_jitWorkerWarning;
    std::unique_ptr<jit::Executor> m_jitMaster;
    std::unique_ptr<jit::Executor> m_jitSlave;
    std::unique_ptr<jit::A64Executor> m_a64Master; // instead of the two above with BackendKind::A64
    std::unique_ptr<jit::A64Executor> m_a64Slave;

    // Detaches both CPUs, then destroys the executors and the worker, in that order.
    void DropSH2JitExecutors();
    
    // Cartridge support
    std::filesystem::path m_cartridgePath;  // The cartridge's save file (<game>.cart for DRAM, <game>.bcr for backup)
    bool m_hasCartridge = false;  // True if LoadGame inserted a cartridge
    CartridgeChoice m_cartridgeChoice = CartridgeChoice::Auto;
    std::string m_cartridgeMessage;
    std::string m_cartridgeDescription = "none";
    std::string m_testProductNumber; // TestSetProductNumber
    std::vector<uint8_t> m_cartridgeSaved; // the cartridge's contents as last written to or read from its file
    std::vector<uint8_t> m_cartridgeFailed; // the contents a periodic save failed to write (not retried until changed)
    std::string m_cartridgeSaveError;
    std::string m_backupRAMSaveError; // TakeBackupRAMSaveError
    std::string m_backupRAMNotice;    // TakeBackupRAMNotice

    // Accuracy options (SetSH2CacheEmulation, SetCDBlockLLE, SetSCSPStepGranularity)
    bool m_sh2CacheRequested = false;
    bool m_cdblockLLERequested = false;
    bool m_cdblockLLEActive = false;
    bool m_cdblockROMLoaded = false;         // the SH-1 holds a CD Block ROM from the system directory
    std::array<uint8_t, 16> m_cdblockROMHash{}; // its XXH128 hash (sh1::kROMHashSeed), as save states record it
    std::string m_cdblockMessage;
    std::string m_cdblockDescription = "high-level";
    uint32_t m_scspStepGranularity = 0;
    bool m_threadedSCSP = false; // SetThreadedSCSP

    /// @brief LoadGame for a zip or 7z: the error for one that is not a complete ST-V set, else loads the set
    bool LoadSTVContent(const stv::DetectResult& detected, const std::filesystem::path& gamePath,
                        const char* save_directory, const char* system_directory);

    stv::STVIOBoard* STVIOBoardOrNull();

    /// @brief Puts the system back to a Saturn after ST-V content: no ST-V hook, bus mapping, SMPC mode or cartridge
    /// remains, the BIOS is unloaded and the CPUs restart (no-op for Saturn content)
    void ReturnToSaturn();

    /// @brief Inserts the chosen cartridge for the loaded disc (see SetCartridgeOverride), then hard-resets
    void InsertGameCartridge(const std::filesystem::path& gamePath, const char* save_directory);

    /// @brief The RAM or backup cartridge's contents in its save file's layout (empty for other cartridges)
    std::vector<uint8_t> DumpCartridgeSave() const;
    /// @brief Writes the cartridge's save file; force: even if unchanged since the last write (see FlushCartridgeSave)
    bool SaveCartridgeRAM(bool force);
    void LoadCartridgeRAM();

    /// @brief Copy the cached m_sramData buffer into Ymir's internal backup RAM. An all-zero buffer (unformatted, so
    /// it holds no save) is not copied: the buffer takes Ymir's current image instead (and a notice is kept for
    /// TakeBackupRAMNotice). At the first frame and at the UnloadGame safety net that is the image LoadGame formatted;
    /// for SetSRAMData during play it is the running game's backup RAM, saves made this session included.
    /// ST-V: the buffer's two parts go to the backup RAM and the EEPROM as they are (all zero is a valid backup RAM),
    /// unless the .srm found at load was of another size: the buffer then takes the cold state.
    void WriteSRAMToYmir();

    /// @brief Copy Ymir's internal backup RAM into m_sramData, in place once it has its size (the frontend may keep
    /// the pointer GetSRAMData returned, as RetroArch's autosave thread does). ST-V: followed by the EEPROM's cells.
    void ReadSRAMFromYmir();

    /// @brief ST-V LoadGame: the save RAM buffer (cold state, or the .srm of the right size), ready for the frontend to
    /// read its size and pointer and to load its .srm into it before the first frame (m_sramFirstLoad).
    void PrepareSTVSaveRAM(const std::filesystem::path& gamePath, const char* save_directory);

    /// @brief Returns the region-qualified SMPC persistent data file path.
    std::filesystem::path GetPersistentSMPCDataPath() const;

    /// @brief Returns the region suffix to use for the SMPC persistent data file.
    std::string GetSMPCRegionSuffix() const;
    /// Region autodetection's preferred order for the loaded BIOS (PreferredAreaOrder); LoadGame, before the disc
    void ApplyPreferredRegionOrder();

    /// @brief Callback invoked by the core when persistent SMPC data should be saved.
    static void OnPersistSMPCData(const ymir::smpc::PersistentSMPCData &data, void *ctx);

    /// @brief Applies m_rtcMode to the Saturn's RTC configuration (see SetRTCMode).
    void ApplyRTCMode();

    RTCMode m_rtcMode = RTCMode::Virtual;

    // Disc loading options
    bool m_discPreload = true; // Preload disc images to RAM by default to avoid streaming hitches

    // Multi-disc support (M3U playlists)
    std::vector<std::filesystem::path> m_discList;
    size_t m_currentDiscIndex = 0;
    std::filesystem::path m_gamePath;
    std::string m_saveDirectory;
    std::string m_systemDirectory;
    bool m_initialDiscSet = false;
    unsigned m_initialDiscIndex = 0;
    std::filesystem::path m_initialDiscPath;
};

} // namespace brimir
