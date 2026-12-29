// Brimir - Core wrapper for Ymir emulator
// Copyright (C) 2025 coredds
// Licensed under GPL-3.0

#include "brimir/core_wrapper.hpp"
#include <brimir/savestate_codec.hpp>
#include <brimir/jit/a64_executor.hpp>
#include <brimir/jit/compile_worker.hpp>
#include <brimir/jit/executor.hpp>

#include <ymir/ymir.hpp>
#include <ymir/media/loader/loader.hpp>
#include <ymir/core/configuration.hpp>
#include <ymir/hw/smpc/peripheral/peripheral_state_common.hpp>
#include <ymir/hw/smpc/peripheral/peripheral_report.hpp>
#include <ymir/savestate/savestate.hpp>
#include <ymir/db/game_db.hpp>
#include <ymir/db/rom_cart_db.hpp>
#include <ymir/db/ipl_db.hpp>
#include <ymir/db/cdb_rom_db.hpp>
#include <ymir/hw/sh1/sh1_defs.hpp>
#include <ymir/hw/cart/cart_impl_bup.hpp>
#include <ymir/hw/cart/cart_impl_dram.hpp>
#include <ymir/hw/cart/cart_impl_rom.hpp>
#include <ymir/hw/cart/rom_cart_defs.hpp>
#include <ymir/core/hash.hpp>
#include <ymir/hw/smpc/smpc_defs.hpp>
#include <ymir/util/bit_ops.hpp>

#include <ymir/sys/backup_ram.hpp>

#include <stv/stv_archive.hpp>
#include <stv/stv_bios.hpp>
#include <stv/stv_cartridge.hpp>
#include <stv/stv_loader.hpp>
#include <stv/stv_state.hpp>
#include <stv/stv_system.hpp>

#ifdef BRIMIR_GPU_RENDERER
#include <gpu/common/gpu_vdp_renderer_core.hpp>
#endif
#ifdef BRIMIR_VULKAN
#include <gpu/vdp/vulkan_vdp_renderer.hpp>
#endif
#ifdef BRIMIR_OPENGL
#include <gpu/gl/gl_vdp_renderer.hpp>
#endif

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <system_error>
#include <thread>

#include <lz4.h>
#include <algorithm>
#include <cctype>

// SIMD intrinsics
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>  // SSE2
#if defined(__AVX2__)
#include <immintrin.h>  // AVX2 (superset of SSE)
#endif
#endif

// Undefine any Windows macros that might interfere
#ifdef DRAM8Mbit
#undef DRAM8Mbit
#endif
#ifdef DRAM32Mbit
#undef DRAM32Mbit
#endif
#ifdef DRAM48Mbit
#undef DRAM48Mbit
#endif

namespace {

constexpr size_t kSaturnInternalBackupRAMSize = 32 * 1024;

constexpr uint8_t kPersistentSMPCDataVersion = 0x01;

constexpr uint32_t kNewStateMagic    = 0x32524942; // "BRI2" in LE
constexpr uint32_t kLegacyStateMagic = 0x4D495242; // "BRIM" in LE

static_assert(brimir::CoreWrapper::kSaveStateVersion == brimir::kSaveStatePayloadVersion,
              "the BRI2 header version is the codec's payload version");

// The loaded IPL's region per Ymir's IPL ROM database; nullopt without a system or for a dump it does not list.
std::optional<ymir::db::SystemRegion> IPLSystemRegion(const ymir::Saturn *saturn) {
    if (!saturn) {
        return std::nullopt;
    }
    const auto *info = ymir::db::GetIPLROMInfo(saturn->GetIPLHash());
    if (!info) {
        return std::nullopt;
    }
    return info->region;
}

// The frontend's paths are UTF-8 (libretro); a path made from a narrow string is in the ANSI code page on Windows.
// A frontend that passes ANSI (non-UTF-8) paths on Windows therefore fails to load content with non-ASCII names;
// libretro and RetroArch pass UTF-8.
std::filesystem::path PathFromUtf8(const char *text) {
    const std::string_view view(text);
    return std::filesystem::path(std::u8string(view.begin(), view.end()));
}

// For messages: path::string() is in the ANSI code page on Windows and throws for a character it cannot hold.
std::string PathToUtf8(const std::filesystem::path &path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

bool IsM3UPath(const std::filesystem::path &path) {
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    return ext == ".m3u" || ext == ".m3u8";
}

// The M3U's disc paths (absolute; relative entries are relative to the M3U). False when it cannot be opened.
bool ReadM3UEntries(const std::filesystem::path &m3uPath, std::vector<std::filesystem::path> &entries) {
    entries.clear();
    std::ifstream m3uFile(m3uPath);
    if (!m3uFile) {
        return false;
    }
    std::string line;
    const std::filesystem::path m3uDir = m3uPath.parent_path();
    while (std::getline(m3uFile, line)) {
        // Trim whitespace
        size_t start = 0;
        while (start < line.size() && (line[start] == ' ' || line[start] == '\t' || line[start] == '\r')) start++;
        size_t end = line.size();
        while (end > start && (line[end-1] == ' ' || line[end-1] == '\t' || line[end-1] == '\r')) end--;
        if (start >= end || line[start] == '#') continue;
        std::string entry = line.substr(start, end - start);
        std::filesystem::path entryPath(entry);
        if (entryPath.is_relative()) {
            entryPath = m3uDir / entryPath;
        }
        entries.push_back(std::filesystem::absolute(entryPath));
    }
    return true;
}

// The M3U entry LoadGame loads: the frontend's initial image when set and valid, else the first.
size_t InitialM3UIndex(bool initialSet, unsigned initialIndex, size_t count) {
    return initialSet && initialIndex < count ? initialIndex : 0;
}

bool LoadPersistentSMPCDataFromFile(ymir::smpc::PersistentSMPCData &data,
                                    const std::filesystem::path &path) {
    std::ifstream in{path, std::ios::binary};
    if (!in) {
        return false;
    }

    const int version = in.get();
    if (version < 0 || static_cast<uint8_t>(version) != kPersistentSMPCDataVersion) {
        return false;
    }
    in.seekg(3, std::ios::cur); // skip 3 reserved bytes

    std::array<uint8_t, 4> smem{};
    uint8_t steRaw = 0;
    uint64_t rtcOffset = 0;
    uint64_t rtcTimestamp = 0;

    in.read(reinterpret_cast<char *>(smem.data()), smem.size());
    in.read(reinterpret_cast<char *>(&steRaw), sizeof(steRaw));
    in.read(reinterpret_cast<char *>(&rtcOffset), sizeof(rtcOffset));
    in.read(reinterpret_cast<char *>(&rtcTimestamp), sizeof(rtcTimestamp));
    if (!in) {
        return false;
    }

    data.SMEM = smem;
    data.STE = (steRaw != 0);
    data.rtc.offset = static_cast<sint64>(bit::little_endian_swap(rtcOffset));
    data.rtc.timestamp = static_cast<sint64>(bit::little_endian_swap(rtcTimestamp));
    return true;
}

// Writes to a sibling temp file and renames it into place, so a failed or
// interrupted write never truncates an existing RTC file. Returns false on error.
bool SavePersistentSMPCDataToFile(const ymir::smpc::PersistentSMPCData &data,
                                  const std::filesystem::path &path) {
    auto tmpPath = path;
    tmpPath += ".tmp";

    std::ofstream out{tmpPath, std::ios::binary | std::ios::trunc};
    if (!out) {
        return false;
    }

    out.put(static_cast<char>(kPersistentSMPCDataVersion));
    out.put(0x00); // reserved for future expansion
    out.put(0x00); // reserved for future expansion
    out.put(0x00); // reserved for future expansion

    const uint64_t rtcOffset = bit::little_endian_swap(static_cast<uint64_t>(data.rtc.offset));
    const uint64_t rtcTimestamp = bit::little_endian_swap(static_cast<uint64_t>(data.rtc.timestamp));

    out.write(reinterpret_cast<const char *>(data.SMEM.data()), data.SMEM.size());
    const uint8_t steRaw = data.STE ? uint8_t{1} : uint8_t{0};
    out.write(reinterpret_cast<const char *>(&steRaw), sizeof(steRaw));
    out.write(reinterpret_cast<const char *>(&rtcOffset), sizeof(rtcOffset));
    out.write(reinterpret_cast<const char *>(&rtcTimestamp), sizeof(rtcTimestamp));
    out.close();

    std::error_code ec;
    if (!out) {
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
    return true;
}

// Gives the Saturn a freshly formatted, in-memory 32 KiB internal backup RAM.
//
// The image must always exist: BackupMemory::Size() and ReadAll() dereference it unconditionally,
// and the CoreWrapper SRAM paths call them. It is in-memory on purpose: the persistent save is the
// libretro .srm buffer (m_sramData), which is copied into this image on the first frame and read
// back from it, so a file-backed image would add a failure mode (temp directory, mmap) without
// persisting anything.
void ResetInternalBackupRAM(ymir::Saturn &saturn) {
    ymir::bup::BackupMemory bup;
    bup.CreateInMemory(ymir::bup::BackupMemorySize::_256Kbit);
    [[maybe_unused]] const bool ok = saturn.mem.SetInternalBackupRAM(std::move(bup));
    assert(ok && "a 256 Kbit image always matches the internal backup RAM size");
}

// The ST-V .srm's SMEM tail is MAME's smpc_hle_device::m_smem[5] (NVRAM "smem", default all zero): the four bytes SETSMEM
// writes, then the byte SETSMEM sets to 0xFF, whose bit 7 INTBACK reports (Ymir's STE; MAME's SETTIME does not touch it).
void ReadSTVSMEM(const ymir::Saturn &saturn, uint8_t *out) {
    ymir::smpc::PersistentSMPCData data{};
    saturn.SMPC.SavePersistentData(data);
    std::copy(data.SMEM.begin(), data.SMEM.end(), out);
    out[4] = data.STE ? 0xFF : 0x00;
}

// Only SMEM and the flag: the clock the session runs is not the cabinet's saved state (MAME does not keep the RTC)
void WriteSTVSMEM(ymir::Saturn &saturn, const uint8_t *in) {
    ymir::smpc::PersistentSMPCData data{};
    saturn.SMPC.SavePersistentData(data);
    std::copy(in, in + data.SMEM.size(), data.SMEM.begin());
    data.STE = (in[4] & 0x80) != 0;
    saturn.SMPC.LoadPersistentData(data);
}

// The cartridge a choice inserts for a game whose database entry asks for gameCart (None for games not in it).
ymir::db::Cartridge ResolveCartridge(brimir::CartridgeChoice choice, ymir::db::Cartridge gameCart) {
    using brimir::CartridgeChoice;
    using ymir::db::Cartridge;
    switch (choice) {
    case CartridgeChoice::Auto: return gameCart;
    case CartridgeChoice::None: return Cartridge::None;
    case CartridgeChoice::DRAM8Mbit: return Cartridge::DRAM8Mbit;
    case CartridgeChoice::DRAM32Mbit: return Cartridge::DRAM32Mbit;
    case CartridgeChoice::Backup: return Cartridge::BackupRAM;
    case CartridgeChoice::ROM_KOF95: return Cartridge::ROM_KOF95;
    case CartridgeChoice::ROM_Ultraman: return Cartridge::ROM_Ultraman;
    }
    return gameCart;
}

// Reads a whole file of at most maxSize bytes; returns false if it cannot be read, with size set to the file's size
// (0 if unknown) and out left empty when it is larger.
bool ReadFileUpTo(const std::filesystem::path& path, size_t maxSize, std::vector<uint8_t>& out, uintmax_t& size) {
    out.clear();
    std::error_code ec;
    size = std::filesystem::file_size(path, ec);
    if (ec) {
        size = 0;
        return false;
    }
    if (size > maxSize) {
        return true;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out.resize(static_cast<size_t>(size));
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return static_cast<bool>(in);
}

// Writes to a sibling temp file and renames it into place, so a failed write never truncates the existing file.
// Returns an empty string, or what failed and where the data is. With retryRename, a refused rename (the file open
// elsewhere, an antivirus scan) is retried once after a short delay; if it still fails, the complete temp file is kept.
std::string WriteFileReplacing(const std::filesystem::path& path, const std::vector<uint8_t>& data,
                               bool retryRename) {
    auto tmpPath = path;
    tmpPath += ".tmp";
    std::error_code ec;
    std::error_code dirEc;
    std::filesystem::create_directories(path.parent_path(), dirEc);
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            return "could not create " + PathToUtf8(tmpPath) + "; " + PathToUtf8(path.filename()) + " was not updated";
        }
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        out.close();
        if (!out) {
            std::filesystem::remove(tmpPath, ec);
            return "could not write " + PathToUtf8(tmpPath) + " (disk full?); " + PathToUtf8(path.filename()) +
                   " was not updated";
        }
    }
    std::filesystem::rename(tmpPath, path, ec);
    if (ec && retryRename) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        ec.clear();
        std::filesystem::rename(tmpPath, path, ec);
    }
    if (ec) {
        return "could not replace " + PathToUtf8(path) + " (" + ec.message() + "); the data is in " + PathToUtf8(tmpPath);
    }
    return {};
}

// Loads a ROM cartridge dump from the system directory into rom (kROMCartSize bytes). Returns an empty string, or why
// the game starts without the cartridge. recognised: the dump's hash is the expected one (an unknown dump of the right
// size is used: the database lists one dump per cartridge).
std::string LoadROMCartDump(const std::string& systemDirectory, const char* fileName,
                            const ymir::db::ROMCartInfo& expected, std::vector<uint8_t>& rom, bool& recognised) {
    const std::string suffix = " Starting without the cartridge.";
    recognised = false;
    const std::filesystem::path path = std::filesystem::path(systemDirectory) / fileName;
    std::error_code ec;
    if (systemDirectory.empty() || !std::filesystem::is_regular_file(path, ec)) {
        return std::string(expected.gameName) + " needs its ROM cartridge: " + fileName +
               " was not found in the system directory." + suffix;
    }
    uintmax_t size = 0;
    if (!ReadFileUpTo(path, ymir::cart::kROMCartSize, rom, size)) {
        return std::string(fileName) + " could not be read." + suffix;
    }
    if (size != ymir::cart::kROMCartSize) {
        rom.clear();
        return std::string(fileName) + " is " + std::to_string(size) + " bytes, not " +
               std::to_string(ymir::cart::kROMCartSize) + " (2 MiB): not a " + expected.gameName +
               " ROM cartridge dump." + suffix;
    }
    const auto* info =
        ymir::db::GetROMCartInfo(ymir::CalcHash128(rom.data(), rom.size(), ymir::cart::kROMCartHashSeed));
    if (info != nullptr && info != &expected) {
        rom.clear();
        return std::string(fileName) + " holds the " + info->gameName + " ROM cartridge, not the " +
               expected.gameName + " one." + suffix;
    }
    recognised = info == &expected;
    return {};
}

// "CD Block ROM v1.05", or "an unrecognised CD Block ROM" for a hash Ymir's CD Block ROM database does not list.
std::string CDBlockROMName(const ymir::XXH128Hash& hash) {
    const auto* info = ymir::db::GetCDBlockROMInfo(hash);
    return info != nullptr ? "CD Block ROM v" + std::string(info->version) : std::string("an unrecognised CD Block ROM");
}

} // namespace

namespace brimir {

CoreWrapper::CoreWrapper()
    : m_sh2JitBackend(jit::CoreBackend()) {
    // Reserve framebuffer space (max Saturn resolution)
    m_framebuffer.resize(704 * 512);
}

CoreWrapper::~CoreWrapper() {
    Shutdown();
}

bool CoreWrapper::Initialize() {
    if (m_initialized) {
        return true;
    }

    try {
        // Create the Saturn emulator instance
        m_saturn = std::make_unique<ymir::Saturn>();

        // Apply a profiling state chosen before initialization
        m_saturn->masterSH2.SetHostTimeProfiling(m_profiler.IsEnabled());
        m_saturn->slaveSH2.SetHostTimeProfiling(m_profiler.IsEnabled());

        // Apply an SH-2 JIT state chosen before initialization
        SetSH2JitEnabled(m_sh2JitEnabled);
        SetSCSPStepGranularity(m_scspStepGranularity);
        
        // Internal backup RAM exists from the start, like on a real console (BIOS-only boots see a
        // formatted backup RAM). LoadGame replaces it with a fresh image for each game.
        ResetInternalBackupRAM(*m_saturn);

        // Configure Ymir with optimized settings for libretro
        // Threaded VDP1/VDP2 provides better frame pacing and async rendering
        m_saturn->configuration.video.threadedVDP1 = true;
        m_saturn->configuration.video.threadedVDP2 = true;
        m_saturn->configuration.video.threadedDeinterlacer = true;

        ApplyRTCMode();
        
        // Configure enhancements for optimal libretro performance
        m_saturn->VDP.ModifyEnhancements([](ymir::vdp::config::Enhancements& enh) {
            enh.deinterlace = true;        // Bob mode deinterlacing
            enh.transparentMeshes = true;  // Accurate VDP1 mesh rendering
        });
        
        // Set up VDP software render callback to capture framebuffer
        m_saturn->VDP.SetSoftwareRenderCallback(
            {this, [](uint32* fb, uint32 width, uint32 height, void* ctx) {
                static_cast<CoreWrapper*>(ctx)->OnFrameComplete(fb, width, height);
            }});
        
        // Set up SCSP audio callback to capture audio samples
        auto audioCallback = util::MakeClassMemberOptionalCallback<&CoreWrapper::OnAudioSample>(this);
        m_saturn->SCSP.SetSampleCallback(audioCallback);
        
        // Peripheral report callbacks for input injection (the ports keep them for every peripheral connected later),
        // then the chosen peripherals (the Control Pad unless SetPeripheral chose another)
        auto callback1 = util::MakeClassMemberOptionalCallback<&CoreWrapper::OnPeripheralReport1>(this);
        m_saturn->SMPC.GetPeripheralPort1().SetPeripheralReportCallback(callback1);
        
        auto callback2 = util::MakeClassMemberOptionalCallback<&CoreWrapper::OnPeripheralReport2>(this);
        m_saturn->SMPC.GetPeripheralPort2().SetPeripheralReportCallback(callback2);

        ConnectPeripheral(0);
        ConnectPeripheral(1);
        
        m_initialized = true;
        return true;
    } catch (const std::exception&) {
        // Failed to create Saturn instance
        m_saturn.reset();
        return false;
    }
}

void CoreWrapper::Shutdown() {
    if (!m_initialized) {
        return;
    }

    UnloadGame();
    m_gpuRenderer = nullptr;
    m_vulkanRenderer = nullptr;
    m_glRenderer = nullptr;
    m_gpuRendererApi = nullptr;
    m_deviceFrame = {};
    // UnloadGame persisted the RTC; the SMPC persists again from its destructor, when m_saturn is already null.
    if (m_saturn) {
        m_saturn->SMPC.ClearPersistDataCallback();
    }
    m_saturn.reset();
    m_initialized = false;
}

bool CoreWrapper::LoadGame(const char* path, const char* save_directory, const char* system_directory) {
    m_lastError.clear();
    m_cartridgeMessage.clear();
    m_cartridgeDescription = "none";
    m_stvNotice.clear();

    if (!m_initialized || !m_saturn) {
        m_lastError = "Core not initialized";
        return false;
    }

    // Check for nullptr or empty path
    if (!path || path[0] == '\0') {
        m_lastError = "No game path provided";
        return false;
    }

    // ST-V content loaded before (without an UnloadGame in between): the system is a Saturn again first
    ReturnToSaturn();
    
    // Re-enable threaded VDP if it was previously disabled during UnloadGame
    try {
        m_saturn->configuration.video.threadedVDP1 = true;
        m_saturn->configuration.video.threadedVDP2 = true;
        // Note: threadedDeinterlacer is controlled by DeinterlaceMode, don't override it here
        ApplyGpuRendererThreading();
    } catch (const std::exception& e) {
        m_lastError = std::string("Exception setting threadedVDP: ") + e.what();
        return false;
    } catch (...) {
        m_lastError = "Unknown exception setting threadedVDP";
        return false;
    }

    std::filesystem::path gamePath;
    try {
        gamePath = PathFromUtf8(path);
        
        // Check if file/directory exists
        std::error_code existsError;
        if (!std::filesystem::exists(gamePath, existsError)) {
            m_lastError = "Game file not found: " + PathToUtf8(gamePath);
            if (std::string_view(path).find("://") != std::string_view::npos) {
                // e.g. an Android content:// URI: Brimir reads files only
                m_lastError += " (a URI, not a file path: the frontend must give the core a file path)";
            }
            return false;
        }

        // A zip or 7z is read as an ST-V ROM set: the contents decide, never the name
        {
            const stv::DetectResult detected = stv::DetectSTVContent(gamePath);
            if (detected.kind != stv::DetectKind::NotArchive) {
                return LoadSTVContent(detected, gamePath, save_directory, system_directory);
            }
        }
        
        // Store game path and directories for later disc swaps
        m_gamePath = gamePath;
        m_saveDirectory = save_directory ? save_directory : "";
        m_systemDirectory = system_directory ? system_directory : "";

        // Before the disc goes in: switching the CD Block mode hard-resets the system
        ApplyLoadTimeOptions(system_directory);

        // Handle M3U playlists for multi-disc games
        std::filesystem::path discToLoad = gamePath;

        if (IsM3UPath(gamePath)) {
            // Parse M3U file
            if (!ReadM3UEntries(gamePath, m_discList)) {
                m_lastError = "Failed to open M3U file: " + PathToUtf8(gamePath);
                m_initialDiscSet = false;
                return false;
            }
            if (m_discList.empty()) {
                m_lastError = "M3U file contains no valid disc entries";
                m_initialDiscSet = false;
                return false;
            }
            // Determine which disc to load
            const size_t loadIndex = InitialM3UIndex(m_initialDiscSet, m_initialDiscIndex, m_discList.size());
            m_currentDiscIndex = loadIndex;
            discToLoad = m_discList[loadIndex];
        } else {
            // Single disc: create a one-entry disc list for consistency
            m_discList.clear();
            m_discList.push_back(std::filesystem::absolute(gamePath));
            m_currentDiscIndex = 0;
        }
        m_initialDiscSet = false;

        // Internal backup RAM: a fresh formatted in-memory image per game, so a previous
        // game's backup RAM never carries over. This is NOT the persistent save; the
        // user's saves live in the .srm file in the save directory, which is loaded into
        // m_sramData below and copied into this image on the first frame.
        ResetInternalBackupRAM(*m_saturn);
        const std::filesystem::path gameFileName = gamePath.stem();

        // Load SMPC persistent data (RTC clock settings!)
        // This is system-wide (not per-game) as the RTC is a console setting, not a game setting.
        // The filename is qualified by the loaded IPL ROM region to keep per-console settings separate.
        // With neither directory available, RTC persistence is disabled
        // (GetPersistentSMPCDataPath() returns an empty path).
        m_smpcBaseDir.clear();
        if (system_directory && system_directory[0] != '\0') {
            m_smpcBaseDir = PathFromUtf8(system_directory);
        } else if (save_directory && save_directory[0] != '\0') {
            // Fallback to save directory if no system_directory provided
            m_smpcBaseDir = PathFromUtf8(save_directory);
        }
        if (!m_smpcBaseDir.empty()) {
            std::error_code dirError;
            std::filesystem::create_directories(m_smpcBaseDir, dirError);
        }

        // The file of the BIOS loaded now: every later persist writes there.
        m_smpcPath = GetPersistentSMPCDataPath();

        // Register SMPC data persistence callback so core settings are saved whenever they change.
        m_saturn->SMPC.SetPersistDataCallback({this, &CoreWrapper::OnPersistSMPCData});

        // Load existing SMPC data for the current BIOS region.
        ymir::smpc::PersistentSMPCData smpcData{};
        const auto& smpcPath = m_smpcPath;
        if (!smpcPath.empty()) {
            if (!LoadPersistentSMPCDataFromFile(smpcData, smpcPath)) {
                // Migrate from the old non-region-qualified filename, if present.
                const auto legacyPath = m_smpcBaseDir / "brimir_saturn_rtc.smpc";
                if (LoadPersistentSMPCDataFromFile(smpcData, legacyPath)) {
                    std::error_code migrateError;
                    std::filesystem::create_directories(smpcPath.parent_path(), migrateError);
                    SavePersistentSMPCDataToFile(smpcData, smpcPath);
                } else if (m_rtcMode == RTCMode::Virtual) {
                    // No settings saved for this region yet: the virtual clock starts at the host's time
                    // (ApplyRTCMode), so mark the clock as set (STE) with the default settings (SMEM zero:
                    // English) and the BIOS boots without its language and clock setup screen. Host mode
                    // keeps showing it, as before.
                    smpcData.STE = true;
                }
            }
            m_saturn->SMPC.LoadPersistentData(smpcData);
        }
        // The user's BIOS settings, kept for the file whatever a loaded state applies to the session
        {
            ymir::smpc::PersistentSMPCData session{};
            m_saturn->SMPC.SavePersistentData(session);
            m_savedSMEM = session.SMEM;
            m_savedSTE = session.STE;
            m_seenSETSMEMCount = m_saturn->SMPC.GetSETSMEMCount();
        }
        ApplyRTCMode();

        // Set up the canonical .srm path the frontend normally manages. If the
        // frontend did not preload the .srm into m_sramData (e.g. because the
        // core is being driven outside libretro or the memory pointer was not
        // ready in time), load it ourselves so saves are visible to the game.
        const std::filesystem::path srmName = std::filesystem::path(gameFileName) += ".srm";
        m_backupRAMSaveError.clear();
        if (save_directory && save_directory[0] != '\0') {
            m_srmPath = PathFromUtf8(save_directory) / srmName;
        } else {
            // Android: an app cannot use the temp directory (missing or not writable); the core then writes no .srm
            std::error_code tempError;
            const std::filesystem::path tempDir = std::filesystem::temp_directory_path(tempError);
            if (tempError) {
                m_srmPath.clear();
                m_backupRAMSaveError = "no save directory and no usable temp directory (" + tempError.message() +
                                       "): the core does not write " + PathToUtf8(srmName) + " this session";
            } else {
                m_srmPath = tempDir / srmName;
            }
        }

        std::error_code srmError;
        if (std::filesystem::exists(m_srmPath, srmError) && !srmError) {
            const auto srmSize = std::filesystem::file_size(m_srmPath, srmError);
            if (!srmError && srmSize == kSaturnInternalBackupRAMSize) {
                std::ifstream srmFile(m_srmPath, std::ios::binary);
                if (srmFile) {
                    std::vector<uint8_t> fileData(srmSize);
                    srmFile.read(reinterpret_cast<char*>(fileData.data()), srmSize);
                    if (srmFile) {
                        m_sramData.assign(fileData.begin(), fileData.end()); // in place, as ReadSRAMFromYmir
                        m_sramDataFromFrontend = true;
                    }
                }
            }
        }

        // Discard any stale SRAM from a previous game unless the frontend
        // explicitly provided new data (e.g. via SetSRAMData / pre-loaded .srm).
        if (!m_sramDataFromFrontend) {
            m_sramData.clear();
        }
        m_sramDataFromFrontend = false;

        // Bring Ymir's backup RAM into the canonical SRAM buffer. If the frontend
        // already provided data (e.g. an .srm loaded before retro_load_game), keep
        // that buffer authoritative and copy it into Ymir before the first frame.
        if (m_sramData.empty()) {
            ReadSRAMFromYmir();
        }
        m_sramInitialized = true;
        
        // Create a Disc object and load the disc image into it. The format is
        // detected by Ymir's loader, not by file extension.
        ymir::media::Disc disc;

        // Drop any non-fatal message from backup RAM setup; only disc loader
        // errors are relevant from here on.
        m_lastError.clear();

        // Callback for loader messages - capture errors for debugging
        auto loaderCallback = [this](ymir::media::MessageType type, std::string message) {
            // Store error messages
            if (type == ymir::media::MessageType::Error) {
                if (!m_lastError.empty()) {
                    m_lastError += "; ";
                }
                m_lastError += message;
            }
            // Note: Could also capture Warning/Info messages if needed
        };
        
        // Use Ymir's loader to load the disc
        bool success = false;
        try {
            success = ymir::media::LoadDisc(discToLoad, disc, m_discPreload, loaderCallback);
        } catch (const std::exception& e) {
            m_lastError = std::string("Exception during disc load: ") + e.what();
            return false;
        } catch (...) {
            m_lastError = "Unknown exception during disc load";
            return false;
        }
        
        if (!success || disc.sessions.empty()) {
            if (m_lastError.empty()) {
                m_lastError = "Failed to load disc (unknown error)";
            }
            return false;
        }

        // Region autodetection (in LoadDisc and below) prefers the loaded BIOS's regions (bios_select.hpp)
        ApplyPreferredRegionOrder();

        // Load the disc into the emulator first
        try {
            m_saturn->LoadDisc(std::move(disc));
        } catch (const std::exception& e) {
            m_lastError = std::string("Exception during Saturn LoadDisc: ") + e.what();
            return false;
        } catch (...) {
            m_lastError = "Unknown exception during Saturn LoadDisc";
            return false;
        }
        
        // Detect and insert required cartridge AFTER loading disc but BEFORE closing tray
        // The cartridge must be inserted before the BIOS initializes
        InsertGameCartridge(gamePath, save_directory);
        
        // Close the tray to start execution
        // Note: Some BIOS versions (especially Japanese) require this to properly initialize
        try {
            m_saturn->CloseTray();
        } catch (const std::exception& e) {
            m_lastError = std::string("Exception during CloseTray: ") + e.what();
            return false;
        } catch (...) {
            m_lastError = "Unknown exception during CloseTray";
            return false;
        }
        
        // Re-enable threaded VDP for performance (may have been disabled during previous unload)
        // Do this AFTER CloseTray() to avoid timing issues with Japanese BIOS
        m_saturn->configuration.video.threadedVDP1 = true;
        m_saturn->configuration.video.threadedVDP2 = true;
        m_saturn->configuration.video.threadedDeinterlacer = true;
        ApplyGpuRendererThreading();
        
        // Region auto-detection (if enabled in configuration)
        const auto& loadedDisc = m_saturn->GetDisc();
        if (!loadedDisc.sessions.empty()) {
            try {
                m_saturn->AutodetectRegion(loadedDisc.header.compatAreaCode);
            } catch (...) {
                // Non-critical, continue
            }
        }
        
        m_gameLoaded = true;
        // Cheats and the widescreen hack wait until the BIOS has started this disc
        UpdateWidescreenHack();
        ArmGameStartGate();
        // Mark SRAM as dirty to force refresh after game load
        m_sramCacheDirty = true;
        m_sramFirstLoad = true;  // Reset for .srm loading on next run
        return true;
        
    } catch (const std::exception& e) {
        m_lastError = std::string("Exception during game load: ") + e.what();
        m_gameLoaded = false;
        return false;
    } catch (...) {
        m_lastError = "Unknown exception during game load";
        m_gameLoaded = false;
        return false;
    }
}

stv::DetectResult CoreWrapper::DetectContent(const char* path) {
    if (!path || path[0] == '\0') {
        return {};
    }
    try {
        return stv::DetectSTVContent(PathFromUtf8(path));
    } catch (...) {
        // An archive the core cannot even look at is still one (LoadGame reports it), never a Saturn disc
        std::string text(path);
        std::transform(text.begin(), text.end(), text.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        stv::DetectResult result;
        if (text.ends_with(".zip") || text.ends_with(".7z")) {
            result.kind = stv::DetectKind::Unreadable;
        }
        return result;
    }
}

void CoreWrapper::SetBiosPreference(const char* preference) {
    m_biosPreference = (preference && preference[0] != '\0') ? preference : "auto";
}

const stv::GameInfo* CoreWrapper::GetSTVGame() const {
    return m_stv ? m_stv->Game() : nullptr;
}

stv::STVIOBoard* CoreWrapper::STVIOBoardOrNull() {
    return m_stv ? &m_stv->IO() : nullptr;
}

bool CoreWrapper::LoadSTVContent(const stv::DetectResult& detected, const std::filesystem::path& gamePath,
                                 const char* save_directory, const char* system_directory) {
    const std::u8string extension = gamePath.extension().u8string();
    const bool is7z = extension == u8".7z" || extension == u8".7Z";
    if (detected.kind == stv::DetectKind::Unreadable) {
        m_lastError = PathToUtf8(gamePath.filename()) +
                      (is7z ? " is not a readable 7z archive (damaged, truncated, encrypted or not supported)"
                            : " is not a readable zip archive (damaged, truncated or zip64)");
        return false;
    }
    if (detected.kind == stv::DetectKind::NotSTV) {
        m_lastError = PathToUtf8(gamePath.filename()) + " is not a known ST-V game (MAME set)";
        return false;
    }
    if (detected.kind == stv::DetectKind::SaturnDiscArchive) {
        m_lastError = is7z ? "7z files are only supported for ST-V games; extract Saturn discs or convert them to CHD"
                           : "Zip files are only supported for ST-V games; unzip Saturn discs or convert them to CHD";
        return false;
    }
    if (detected.kind == stv::DetectKind::Refused) {
        m_lastError = std::string("ST-V set ") + detected.game->shortName + " (" + detected.game->title +
                      ") cannot be loaded: it " + detected.game->refusal;
        return false;
    }
    if (detected.kind == stv::DetectKind::Incomplete) {
        std::string files;
        for (const std::string& name : detected.missing) {
            files += files.empty() ? name : ", " + name;
        }
        m_lastError = std::string("ST-V set ") + detected.game->shortName + " is incomplete: missing " + files;
        return false;
    }
    const stv::GameInfo& game = *detected.game;
    if (!system_directory || system_directory[0] == '\0') {
        m_lastError = "A system directory with the ST-V BIOS is needed for " + std::string(game.shortName);
        return false;
    }

    // Everything that can fail is read before the system changes
    std::string error;
    const std::optional<stv::BiosChoice> choice =
        stv::SelectSTVBios(PathFromUtf8(system_directory), game, m_biosPreference, error);
    if (!choice) {
        m_lastError = error;
        return false;
    }
    auto bios = std::make_unique<std::array<uint8_t, stv::kSTVBiosSize>>();
    if (!stv::LoadSTVBiosImage(choice->path, *bios, error)) {
        m_lastError = error;
        return false;
    }
    std::vector<uint8_t> cart;
    std::array<uint8_t, stv::kSTVEEPROMSize> eeprom;
    {
        const std::unique_ptr<stv::RomArchive> archive = stv::OpenRomArchive(gamePath);
        if (archive == nullptr || !archive->IsOpen()) {
            m_lastError = "Cannot read " + PathToUtf8(gamePath);
            return false;
        }
        // A split clone: the files it shares with its parent come from the parent's archive
        std::unique_ptr<stv::RomArchive> parentArchive;
        if (!detected.parentArchive.empty()) {
            parentArchive = stv::OpenRomArchive(detected.parentArchive);
            if (parentArchive == nullptr || !parentArchive->IsOpen()) {
                m_lastError = "Cannot read " + PathToUtf8(detected.parentArchive);
                return false;
            }
        }
        stv::RomSource source(*archive, parentArchive.get());
        if (!stv::BuildCartImage(source, game, cart, error) || !stv::ReadDefaultEEPROM(source, game, eeprom, error)) {
            m_lastError = error;
            return false;
        }
    }

    m_gamePath = gamePath;
    m_saveDirectory = save_directory ? save_directory : "";
    m_systemDirectory = system_directory;
    ApplyLoadTimeOptions(system_directory);

    // No discs, no RTC file (the board's clock is not a Saturn console setting), no .srm yet
    m_discList.clear();
    m_currentDiscIndex = 0;
    m_initialDiscSet = false;
    m_smpcBaseDir.clear();
    m_smpcPath.clear();
    ApplyRTCMode();
    m_srmPath.clear();
    m_backupRAMSaveError.clear();
    m_sramData.clear();
    m_sramDataFromFrontend = false;
    m_sramInitialized = false;
    m_sramCacheDirty = true;
    m_sramFirstLoad = true;
    m_stvSrmRejected = false;
    m_stateScratchIsSaved = false; // a state of the content before is not this one's
    m_hasCartridge = false;
    m_cartridgePath.clear();
    m_cartridgeSaved.clear();
    m_cartridgeFailed.clear();
    m_cartridgeMessage.clear();

    // The internal backup RAM starts as it is on a new ST-V board: all zero, not formatted as a Saturn's
    {
        ymir::bup::BackupMemory bup;
        bup.CreateInMemory(ymir::bup::BackupMemorySize::_256Kbit);
        const uint32_t size = bup.Size();
        for (uint32_t i = 0; i < size * 2; i += 2) {
            bup.WriteByte(i, 0);
        }
        [[maybe_unused]] const bool ok = m_saturn->mem.SetInternalBackupRAM(std::move(bup));
        assert(ok && "a 256 Kbit image always matches the internal backup RAM size");
    }

    const uint8_t areaCode = stv::kSTVAreaCode; // MAME's, not derived from the BIOS region (see stv_system.hpp)
    m_stv = std::make_unique<stv::STVSystem>();
    if (!m_stv->Attach(*m_saturn, game, *bios, cart, areaCode, error, eeprom)) {
        m_stv.reset();
        m_lastError = error;
        return false;
    }
    m_iplLoaded = true;
    // The SMPC starts cold in Attach: the virtual clock then begins at the host's time, as MAME's
    ApplyRTCMode();
    PrepareSTVSaveRAM(gamePath, save_directory);

    m_saturn->configuration.video.threadedVDP1 = true;
    m_saturn->configuration.video.threadedVDP2 = true;
    m_saturn->configuration.video.threadedDeinterlacer = true;
    ApplyGpuRendererThreading();

    m_cartridgeDescription = std::string("ST-V ") + game.shortName + " ROM (" +
                             std::to_string(m_stv->Cartridge()->GetROMSize() / (1024 * 1024)) + " MiB)";
    m_stvDescription = std::string("ST-V game ") + game.shortName + " (" + game.title + "), BIOS " +
                       PathToUtf8(choice->path.filename()) + " (" + choice->reason + "), SMPC area code " +
                       std::to_string(areaCode) + " (as MAME sets it for ST-V, whatever the BIOS region)";
    m_stvNotice = stv::UntestedNotice(game);
    m_gameLoaded = true;
    UpdateWidescreenHack(); // none for ST-V
    ArmGameStartGate();     // open: no disc to boot
    return true;
}

void CoreWrapper::ReturnToSaturn() {
    if (!m_stv) {
        return;
    }
    m_stv->Detach();
    m_stv.reset();
    m_stvDescription.clear();
    m_stvNotice.clear();
    m_cartridgeDescription = "none";
    m_iplLoaded = false;
    m_stateScratchIsSaved = false; // the ST-V session's last state is not a Saturn one

    if (m_saturn) {
        // A Saturn as it was built: no BIOS, empty work RAM, formatted backup RAM, the CPUs at their reset vector. The
        // owner loads the BIOS it wants (libretro: retro_load_game, bench: --bios) and the content.
        auto blank = std::make_unique<std::array<uint8_t, stv::kSTVBiosSize>>();
        m_saturn->LoadIPL(std::span<uint8_t, stv::kSTVBiosSize>(*blank));
        m_saturn->mem.Reset(true);
        ResetInternalBackupRAM(*m_saturn);
        m_saturn->Reset(true);
        m_restartAfterIPL = true;
    }
    // the ST-V session's audio the frontend has not taken
    int16_t discarded[512];
    while (m_audioRingBuffer.Pop(discarded, 256) != 0) {
    }
    // The ST-V session's backup RAM image is not a Saturn save
    m_sramData.clear();
    m_sramDataFromFrontend = false;
    m_sramInitialized = false;
    m_sramFirstLoad = true;
    m_stvSrmRejected = false;
}

void CoreWrapper::PrepareSTVSaveRAM(const std::filesystem::path& gamePath, const char* save_directory) {
    const std::filesystem::path srmName = std::filesystem::path(gamePath.stem()) += ".srm";
    m_srmPath.clear();
    m_backupRAMSaveError.clear();
    if (save_directory && save_directory[0] != '\0') {
        m_srmPath = PathFromUtf8(save_directory) / srmName;
    } else {
        // As for a Saturn: with no save directory the temp directory, and no file where there is none (Android)
        std::error_code tempError;
        const std::filesystem::path tempDir = std::filesystem::temp_directory_path(tempError);
        if (tempError) {
            m_backupRAMSaveError = "no save directory and no usable temp directory (" + tempError.message() +
                                   "): the core does not write " + PathToUtf8(srmName) + " this session";
        } else {
            m_srmPath = tempDir / srmName;
        }
    }

    // The cold state first, which gives the buffer its size and the pointer the frontend will keep
    m_sramData.clear();
    ReadSRAMFromYmir();
    m_stvSrmRejected = false;

    // The core reads its own file as for a Saturn (a frontend that does not load it, a run outside libretro). A file of
    // another size is not a save of this layout (an earlier build's raw 32 KiB backup RAM, a Saturn's): not used, and
    // replaced when the game is unloaded. RetroArch loads such a file into the start of the buffer all the same;
    // m_stvSrmRejected makes the first frame discard that.
    // 0.10.0's file (backup RAM and EEPROM, no SMEM) is old, not wrong: loaded whole, its SMEM the default the buffer
    // already holds (RetroArch copies min(file, buffer) bytes into the start of the buffer, leaving that tail), and
    // the unload writes the new size.
    std::error_code error;
    if (!m_srmPath.empty() && std::filesystem::exists(m_srmPath, error) && !error) {
        const uintmax_t size = std::filesystem::file_size(m_srmPath, error);
        if (!error && (size == stv::kSTVSaveRAMSize || size == stv::kSTVSaveRAMSizeV1)) {
            std::ifstream file(m_srmPath, std::ios::binary);
            std::vector<uint8_t> bytes(static_cast<size_t>(size));
            if (file && file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
                std::copy(bytes.begin(), bytes.end(), m_sramData.begin());
                if (size == stv::kSTVSaveRAMSizeV1) {
                    m_backupRAMNotice = "ST-V save RAM file " + PathToUtf8(m_srmPath) + " is from an earlier version (" +
                                        std::to_string(size) + " bytes, no SMPC settings): loaded, the SMPC settings "
                                        "start at their default and the file is written with them (" +
                                        std::to_string(stv::kSTVSaveRAMSize) + " bytes) when the game is unloaded";
                }
            }
        } else if (!error) {
            m_stvSrmRejected = true;
            m_backupRAMNotice = "ST-V save RAM file " + PathToUtf8(m_srmPath) + " has " + std::to_string(size) +
                                " bytes, not " + std::to_string(stv::kSTVSaveRAMSize) +
                                " (backup RAM, EEPROM and SMPC settings; " + std::to_string(stv::kSTVSaveRAMSizeV1) +
                                " without the settings is also read): not used, the cabinet starts cold and the file "
                                "is replaced when the game is unloaded";
        }
    }
    m_sramInitialized = true;
    m_sramFirstLoad = true;
}

void CoreWrapper::InsertGameCartridge(const std::filesystem::path& gamePath, const char* save_directory) {
    m_cartridgeMessage.clear();
    m_cartridgeDescription = "none";
    m_hasCartridge = false;
    m_cartridgePath.clear();
    m_cartridgeSaved.clear();
    m_cartridgeFailed.clear();

    const auto& disc = m_saturn->GetDisc();
    if (disc.sessions.empty()) {
        return;
    }
    const std::string productNumber = m_testProductNumber.empty() ? disc.header.productNumber : m_testProductNumber;
    const ymir::db::GameInfo* gameInfo = ymir::db::GetGameInfo(productNumber, m_saturn->GetDiscHash());
    const ymir::db::Cartridge cartridge =
        ResolveCartridge(m_cartridgeChoice, gameInfo ? gameInfo->GetCartridge() : ymir::db::Cartridge::None);
    if (cartridge == ymir::db::Cartridge::None) {
        return;
    }

    // Empty (not saved, with a message) when there is no save directory and no usable temp directory (Android)
    const auto savePath = [&](const char* extension) -> std::filesystem::path {
        const std::filesystem::path name = gamePath.stem() += extension;
        if (save_directory && save_directory[0] != '\0') {
            return PathFromUtf8(save_directory) / name;
        }
        std::error_code tempError;
        const std::filesystem::path tempDir = std::filesystem::temp_directory_path(tempError);
        if (tempError) {
            m_cartridgeMessage = "no save directory and no usable temp directory (" + tempError.message() +
                                 "): the cartridge is not saved this session.";
            return {};
        }
        return tempDir / name;
    };

    try {
        switch (cartridge) {
        case ymir::db::Cartridge::DRAM8Mbit:
            m_saturn->InsertCartridge<ymir::cart::DRAM8MbitCartridge>();
            m_cartridgeDescription = "1 MB RAM";
            m_cartridgePath = savePath(".cart");
            break;
        case ymir::db::Cartridge::DRAM32Mbit:
            m_saturn->InsertCartridge<ymir::cart::DRAM32MbitCartridge>();
            m_cartridgeDescription = "4 MB RAM";
            m_cartridgePath = savePath(".cart");
            break;
        case ymir::db::Cartridge::DRAM48Mbit:
            m_saturn->InsertCartridge<ymir::cart::DRAM48MbitCartridge>();
            m_cartridgeDescription = "6 MB RAM";
            m_cartridgePath = savePath(".cart");
            break;
        case ymir::db::Cartridge::BackupRAM: {
            // <game>.bcr holds the cartridge's 512 KiB of data bytes in bus order (data byte i at the cartridge's bus
            // address 2i + 1), as Beetle Saturn's .bcr does, so Beetle files load unchanged.
            const std::filesystem::path path = savePath(".bcr");
            ymir::bup::BackupMemory bup;
            bup.CreateInMemory(ymir::bup::BackupMemorySize::_4Mbit); // formatted
            std::error_code ec;
            bool persist = !path.empty();
            if (std::filesystem::exists(path, ec)) {
                std::vector<uint8_t> data;
                uintmax_t size = 0;
                if (!ReadFileUpTo(path, kBackupCartSize, data, size) || size != kBackupCartSize) {
                    persist = false;
                    m_cartridgeMessage = PathToUtf8(path.filename()) +
                                         (size != 0 && size != kBackupCartSize
                                              ? " is " + std::to_string(size) + " bytes, not " +
                                                    std::to_string(kBackupCartSize) + " (4 Mbit backup cartridge)"
                                              : std::string(" could not be read")) +
                                         ": the file is left unchanged and the backup cartridge starts empty and is "
                                         "not saved this session.";
                } else {
                    for (uint32_t i = 0; i < data.size(); ++i) {
                        bup.WriteByte(i << 1, data[i]);
                    }
                }
            }
            m_saturn->InsertCartridge<ymir::cart::BackupMemoryCartridge>(std::move(bup));
            m_cartridgeDescription = path.empty() ? std::string("4 Mbit backup memory (not saved)")
                                                  : "4 Mbit backup memory (" + PathToUtf8(path.filename()) +
                                                        (persist ? ")" : ", not saved)");
            if (persist) {
                m_cartridgePath = path;
            }
            break;
        }
        case ymir::db::Cartridge::ROM_KOF95:
        case ymir::db::Cartridge::ROM_Ultraman: {
            const bool kof95 = cartridge == ymir::db::Cartridge::ROM_KOF95;
            const char* fileName = kof95 ? kKOF95ROMFileName : kUltramanROMFileName;
            const auto& expected = kof95 ? ymir::db::kKOF95ROMInfo : ymir::db::kUltramanROMInfo;
            std::vector<uint8_t> rom;
            bool recognised = false;
            m_cartridgeMessage = LoadROMCartDump(m_systemDirectory, fileName, expected, rom, recognised);
            if (!m_cartridgeMessage.empty()) {
                return;
            }
            auto* cart = m_saturn->InsertCartridge<ymir::cart::ROMCartridge>();
            cart->LoadROM(rom);
            m_cartridgeDescription = std::string(expected.gameName) + " ROM (" + fileName +
                                     (recognised ? ")" : ", unrecognised dump)");
            break;
        }
        default:
            return;
        }
        m_hasCartridge = true;

        // Do a HARD reset after inserting cartridge to force BIOS reboot
        // This is necessary because the BIOS has already initialized
        m_saturn->Reset(true);

        // Load saved cartridge RAM AFTER reset (Reset zeros the RAM)
        LoadCartridgeRAM();
        // What the file holds (or a fresh cartridge): FlushCartridgeSave writes only once a game changes it
        m_cartridgeSaved = DumpCartridgeSave();
    } catch (const std::exception& e) {
        m_lastError = std::string("Exception inserting cartridge: ") + e.what();
        // Don't fail - game might still work without cartridge
    } catch (...) {
        m_lastError = "Unknown exception inserting cartridge";
        // Don't fail - game might still work without cartridge
    }
}

std::vector<uint8_t> CoreWrapper::DumpCartridgeSave() const {
    std::vector<uint8_t> ram;
    if (!m_saturn) {
        return ram;
    }
    auto& cart = m_saturn->GetCartridge();
    switch (cart.GetType()) {
    case ymir::cart::CartType::DRAM8Mbit:
        ram.resize(1_MiB);
        cart.As<ymir::cart::CartType::DRAM8Mbit>()->DumpRAM(std::span<uint8, 1_MiB>(ram.data(), ram.size()));
        break;
    case ymir::cart::CartType::DRAM32Mbit:
        ram.resize(4_MiB);
        cart.As<ymir::cart::CartType::DRAM32Mbit>()->DumpRAM(std::span<uint8, 4_MiB>(ram.data(), ram.size()));
        break;
    case ymir::cart::CartType::DRAM48Mbit:
        ram.resize(6_MiB);
        cart.As<ymir::cart::CartType::DRAM48Mbit>()->DumpRAM(std::span<uint8, 6_MiB>(ram.data(), ram.size()));
        break;
    case ymir::cart::CartType::BackupMemory:
        // the .bcr layout (InsertGameCartridge)
        ram = cart.As<ymir::cart::CartType::BackupMemory>()->GetBackupMemory().ReadAll();
        break;
    default:
        break;
    }
    return ram;
}

bool CoreWrapper::SaveCartridgeRAM(bool force) {
    if (!m_saturn || !m_hasCartridge || m_cartridgePath.empty()) {
        return true;
    }
    try {
        std::vector<uint8_t> ram = DumpCartridgeSave();
        if (ram.empty() || (!force && ram == m_cartridgeSaved)) {
            return true;
        }
        // A periodic save that failed is not tried again until the game changes the cartridge once more (unload
        // always tries, with the retry).
        if (!force && ram == m_cartridgeFailed) {
            return true;
        }
        const std::string error = WriteFileReplacing(m_cartridgePath, ram, force);
        if (!error.empty()) {
            m_cartridgeSaveError = "cartridge save failed: " + error;
            if (!force) {
                m_cartridgeFailed = std::move(ram);
            }
            return false;
        }
        m_cartridgeSaved = std::move(ram);
        m_cartridgeFailed.clear();
        return true;
    } catch (const std::exception& e) {
        m_cartridgeSaveError = std::string("cartridge save failed: ") + e.what();
        return false;
    }
}

bool CoreWrapper::FlushCartridgeSave() {
    // RAM cartridges are volatile on hardware and 4-6 MiB to compare and write: saved at unload only
    if (!m_saturn || m_saturn->GetCartridge().GetType() != ymir::cart::CartType::BackupMemory) {
        return true;
    }
    return SaveCartridgeRAM(false);
}

// The cartridge's backup memory is a bup::BackupMemory (BackupMemoryCartridge's member), whose bulk copies avoid the
// per-byte bus path (about 1 ms per 512 KiB).
static ymir::bup::BackupMemory& CartBackupMemory(ymir::cart::BackupMemoryCartridge& cart) {
    return static_cast<ymir::bup::BackupMemory&>(cart.GetBackupMemory());
}

void CoreWrapper::RestoreBackupCartData(ymir::cart::BackupMemoryCartridge& cart, std::span<const uint8_t> data) {
    CartBackupMemory(cart).BrimirWriteData(data);
}

void CoreWrapper::LoadCartridgeRAM() {
    if (!m_saturn || !m_hasCartridge || m_cartridgePath.empty()) {
        return;
    }

    std::error_code existsError;
    if (!std::filesystem::exists(m_cartridgePath, existsError)) {
        return;
    }

    auto& cart = m_saturn->GetCartridge();
    const auto type = cart.GetType();

    std::vector<uint8> ram;
    size_t expectedSize = 0;

    switch (type) {
    case ymir::cart::CartType::DRAM8Mbit:
        expectedSize = 1_MiB;
        break;
    case ymir::cart::CartType::DRAM32Mbit:
        expectedSize = 4_MiB;
        break;
    case ymir::cart::CartType::DRAM48Mbit:
        expectedSize = 6_MiB;
        break;
    default:
        return;
    }

    try {
        std::ifstream file(m_cartridgePath, std::ios::binary | std::ios::ate);
        if (!file.is_open()) return;

        const auto fileSize = static_cast<size_t>(file.tellg());
        if (fileSize != expectedSize) return;

        file.seekg(0, std::ios::beg);
        ram.resize(expectedSize);
        file.read(reinterpret_cast<char*>(ram.data()), expectedSize);
    } catch (...) {
        return;
    }

    switch (type) {
    case ymir::cart::CartType::DRAM8Mbit: {
        auto* dram = cart.As<ymir::cart::CartType::DRAM8Mbit>();
        if (dram) dram->LoadRAM(std::span<const uint8, 1_MiB>(ram.data(), 1_MiB));
        break;
    }
    case ymir::cart::CartType::DRAM32Mbit: {
        auto* dram = cart.As<ymir::cart::CartType::DRAM32Mbit>();
        if (dram) dram->LoadRAM(std::span<const uint8, 4_MiB>(ram.data(), 4_MiB));
        break;
    }
    case ymir::cart::CartType::DRAM48Mbit: {
        auto* dram = cart.As<ymir::cart::CartType::DRAM48Mbit>();
        if (dram) dram->LoadRAM(std::span<const uint8, 6_MiB>(ram.data(), 6_MiB));
        break;
    }
    default:
        break;
    }
}

void CoreWrapper::UnloadGame() {
    if (!m_initialized || !m_saturn) {
        return;
    }
    
    // Stop threaded VDP cleanly before cleanup. The observable assignment
    // synchronously joins the worker threads, so no extra delay is needed.
    m_saturn->configuration.video.threadedVDP1 = false;
    m_saturn->configuration.video.threadedVDP2 = false;
    ApplyGpuRendererThreading();
    
    // Save cartridge RAM if present (a failure is kept for TakeCartridgeSaveError)
    if (m_hasCartridge) {
        SaveCartridgeRAM(true);
    }
    
    // Save SMPC persistent data (RTC clock!) before unloading
    // This preserves the date/time the user set (system-wide, not per-game)
    if (m_saturn) {
        try {
            // The virtual clock only catches up with emulated time when the guest reads it: bring it up to date so
            // the file holds the time emulation reached.
            m_saturn->SMPC.SyncVirtualRTC();
            m_saturn->SMPC.PersistData();
        } catch (...) {
            // Non-critical, continue
        }
    }
    // No content, no BIOS region to file the clock under until the next LoadGame.
    m_smpcPath.clear();
    
    // Read final SRAM state from Ymir BEFORE unloading
    // This ensures RetroArch can save the latest state (including clock settings)
    if (m_sramInitialized) {
        // Safety net: if no frame ever ran, the frontend-loaded .srm was never
        // pushed into Ymir. Copy it down now so the read-back captures it.
        if (m_sramFirstLoad) {
            WriteSRAMToYmir();
        }
        ReadSRAMFromYmir();
    }

    // Persist the canonical SRAM buffer to the .srm file. The frontend also
    // saves via RETRO_MEMORY_SAVE_RAM, but writing it ourselves guarantees
    // persistence even when the frontend's memory pointer path is skipped.
    if (!m_srmPath.empty() && !m_sramData.empty()) {
        try {
            std::error_code dirEc;
            std::filesystem::create_directories(m_srmPath.parent_path(), dirEc);
            std::ofstream srmFile(m_srmPath, std::ios::binary | std::ios::trunc);
            if (srmFile) {
                srmFile.write(reinterpret_cast<const char*>(m_sramData.data()), m_sramData.size());
            }
            if (!srmFile) {
                m_backupRAMSaveError = "could not write " + PathToUtf8(m_srmPath) +
                                       (dirEc ? " (" + dirEc.message() + ")" : std::string{});
            }
        } catch (...) {
            // Non-critical: the frontend may still have saved the buffer.
            m_backupRAMSaveError = "could not write the backup RAM file";
        }
    }
    // The file belongs to this game: a later session without content in this instance must not write it
    m_srmPath.clear();

    // Eject disc
    m_saturn->EjectDisc();
    m_gameLoaded = false;
    m_widescreenHack = nullptr;
    m_gameStartGate.OpenAlways();
    m_gameStartArmedForDisc = false;
    
    // Reset cartridge state: the next content gets its own cartridge (or none)
    if (m_hasCartridge) {
        m_saturn->RemoveCartridge();
    }
    m_hasCartridge = false;
    m_cartridgePath.clear();
    m_cartridgeSaved.clear();
    m_cartridgeFailed.clear();

    // The last saved state belongs to this content: the next content's loads never reuse it
    m_stateScratchIsSaved = false;
    m_savedStateBytes.clear();
    m_savedStateBytes.shrink_to_fit();
    
    // A Saturn game's SRAM buffer is kept until the next load (a frontend may still read it through
    // RETRO_MEMORY_SAVE_RAM). An ST-V game's was written to its .srm above and is cleared by ReturnToSaturn below: the
    // board's backup RAM and EEPROM image are not a Saturn save.
    m_sramInitialized = false;
    m_framesSinceLastSRAMSync = 0;
    m_sramFirstLoad = true;  // Reset for next game load

    // ST-V content: nothing of the board stays for whatever is loaded next
    ReturnToSaturn();
}

void CoreWrapper::SetRTCMode(RTCMode mode) {
    m_rtcMode = mode;
    ApplyRTCMode();
}

void CoreWrapper::ApplyRTCMode() {
    if (!m_saturn) {
        return;
    }
    using namespace ymir::core::config;
    auto &config = m_saturn->configuration.rtc;
    if (m_rtcMode == RTCMode::Host) {
        config.mode = rtc::Mode::Host;
        return;
    }
    config.mode = rtc::Mode::Virtual;
    config.virtHardResetStrategy = rtc::HardResetStrategy::Preserve;
    // No virtual time was ever stored when the timestamp is still a default: Ymir's (1994-01-01 00:00 local, also
    // what LoadGame loads without an RTC file) or 0 (files written by older versions in Host mode, which only keep
    // the offset to the host clock). Start at the date the guest would read in Host mode.
    ymir::smpc::PersistentSMPCData data{};
    m_saturn->SMPC.SavePersistentData(data);
    if (data.rtc.timestamp == 0 || data.rtc.timestamp == util::datetime::to_timestamp(util::datetime::kDefaultDateTime)) {
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
        data.rtc.timestamp = static_cast<sint64>(now) + data.rtc.offset;
        m_saturn->SMPC.LoadPersistentData(data);
    }
}

std::string CoreWrapper::GetSMPCRegionSuffix() const {
    const auto region = IPLSystemRegion(m_saturn.get());
    if (!region) {
        return "none";
    }
    switch (*region) {
    case ymir::db::SystemRegion::US_EU: return "us_eu";
    case ymir::db::SystemRegion::JP: return "jp";
    case ymir::db::SystemRegion::KR: return "asia";
    default: return "other";
    }
}

std::filesystem::path CoreWrapper::GetPersistentSMPCDataPath() const {
    if (m_smpcBaseDir.empty()) {
        return {};
    }
    return m_smpcBaseDir / ("brimir_saturn_rtc_" + GetSMPCRegionSuffix() + ".smpc");
}

void CoreWrapper::OnPersistSMPCData(const ymir::smpc::PersistentSMPCData &data, void *ctx) {
    auto *self = static_cast<CoreWrapper *>(ctx);
    if (!self) {
        return;
    }
    // The cabinet's SMEM is its own (the ST-V .srm's tail), never the console's settings the files and m_savedSMEM hold
    if (self->m_stv) {
        return;
    }
    // Only the guest changes the user's BIOS settings (SETSMEM, e.g. the BIOS settings screen); a state load applies
    // its own to the session alone, so the file keeps the user's and the session's clock (as before).
    if (self->m_saturn) {
        const uint64_t setsmemCount = self->m_saturn->SMPC.GetSETSMEMCount();
        if (setsmemCount != self->m_seenSETSMEMCount) {
            self->m_seenSETSMEMCount = setsmemCount;
            self->m_savedSMEM = data.SMEM;
            self->m_savedSTE = data.STE;
        }
    }
    const auto& path = self->m_smpcPath;
    if (path.empty()) {
        return;
    }
    ymir::smpc::PersistentSMPCData file = data;
    file.SMEM = self->m_savedSMEM;
    file.STE = self->m_savedSTE;
    std::error_code dirError;
    std::filesystem::create_directories(path.parent_path(), dirError);
    SavePersistentSMPCDataToFile(file, path);
}

void* CoreWrapper::GetSRAMData() {
    if (!m_initialized || !m_saturn) {
        return nullptr;
    }

    // Before any game is loaded (a session without content, or a frontend asking before retro_load_game) the buffer
    // is Ymir's formatted backup RAM, never zeros: a frontend saves this buffer as the .srm, and an all-zero image is
    // unformatted backup RAM (games then ask for every record to be deleted). The frontend may still load its .srm
    // into it; this does not count as frontend-provided data (LoadGame starts from a fresh formatted image).
    if (m_sramData.empty()) {
        ReadSRAMFromYmir();
        return m_sramData.data();
    }

    // Refresh SRAM from Ymir on every call so RetroArch saves the current image: its close-time save asks again and
    // writes what this returns, and RunFrame's periodic refresh (which resets the counter) can be up to a full
    // interval old by then. The refresh is in place, so the pointer stays valid. Do NOT refresh before the first
    // RunFrame: m_sramData is still the frontend's .srm buffer at that point, and a refresh would overwrite it with
    // the empty/formatted backup RAM contents.
    if (m_gameLoaded && m_sramInitialized && !m_sramFirstLoad) {
        ReadSRAMFromYmir();
        m_sramCacheDirty = false;
        m_framesSinceLastSRAMSync = 0;
    }

    return m_sramData.data();
}

size_t CoreWrapper::GetSRAMSize() const {
    if (!m_initialized || !m_saturn) {
        return 0;
    }

    // The ST-V save RAM is the backup RAM, the EEPROM and the SMPC's SMEM, from the moment the game is loaded
    if (m_stv) {
        return stv::kSTVSaveRAMSize;
    }

    // The internal backup RAM image always exists (see ResetInternalBackupRAM).
    return m_saturn->mem.GetInternalBackupRAM().Size();
}

ConsoleRegion CoreWrapper::GetConsoleRegion() const {
    if (!m_initialized || !m_saturn) {
        return ConsoleRegion::Unknown;
    }

    switch (m_saturn->SMPC.GetAreaCode()) {
        case 1:  // Japan
        case 2:  // Asia NTSC
        case 4:  // North America
        case 5:  // Central/South America NTSC
        case 6:  // Korea
            return ConsoleRegion::NTSC;
        case 12: // Europe PAL
        case 10: // Asia PAL
        case 13: // Central/South America PAL
            return ConsoleRegion::PAL;
        default:
            return ConsoleRegion::NTSC;
    }
}

bool CoreWrapper::SetSRAMData(const uint8_t* data, size_t size) {
    if (!data || size == 0) {
        return false;
    }
    // 0.10.0's layout (no SMEM) is taken for the backup RAM and the EEPROM; the SMEM stays as it is
    const bool stvEarlierLayout = m_stv && size == stv::kSTVSaveRAMSizeV1;
    if (size != GetSRAMSize() && !stvEarlierLayout) {
        if (m_stv) {
            m_backupRAMNotice = "ST-V save RAM of " + std::to_string(size) + " bytes rejected: the layout is " +
                                std::to_string(stv::kSTVSaveRAMSize) + " bytes (backup RAM, EEPROM and SMPC settings; " +
                                std::to_string(stv::kSTVSaveRAMSizeV1) + " without the settings is also read), "
                                "the cabinet keeps its state";
        }
        return false;
    }

    m_stvSrmRejected = false;
    if (stvEarlierLayout) {
        // In place (the frontend keeps the buffer's address). Until the first frame the SMEM is the buffer's tail (the
        // file the core read, or the default); after it, the session's.
        uint8_t smem[stv::kSTVSMEMSize];
        if (m_sramFirstLoad && m_sramData.size() == stv::kSTVSaveRAMSize) {
            std::copy(m_sramData.end() - stv::kSTVSMEMSize, m_sramData.end(), smem);
        } else {
            ReadSTVSMEM(*m_saturn, smem);
        }
        m_sramData.resize(stv::kSTVSaveRAMSize);
        std::copy(data, data + size, m_sramData.begin());
        std::copy(smem, smem + stv::kSTVSMEMSize, m_sramData.begin() + static_cast<std::ptrdiff_t>(size));
    } else {
        m_sramData.assign(data, data + size);
    }
    m_sramDataFromFrontend = true;

    if (m_gameLoaded && m_saturn) {
        WriteSRAMToYmir();
        m_sramCacheDirty = false;
        m_framesSinceLastSRAMSync = 0;
        m_sramFirstLoad = false;
    }
    return true;
}

void CoreWrapper::WriteSRAMToYmir() {
    if (!m_initialized || !m_saturn || m_sramData.empty()) {
        return;
    }

    auto& bup = m_saturn->mem.GetInternalBackupRAM();
    if (m_stv) {
        // The board's own layout: all zero is a valid (blank) backup RAM, not an unformatted Saturn image to replace
        if (m_stvSrmRejected || m_sramData.size() != stv::kSTVSaveRAMSize) {
            m_stvSrmRejected = false;
            ReadSRAMFromYmir();
            return;
        }
        for (uint32_t i = 0; i < stv::kSTVBackupRAMSize; ++i) {
            bup.WriteByte(i * 2, m_sramData[i]);
        }
        std::array<uint8_t, stv::kSTVEEPROMSize> cells;
        const auto cellsBegin = m_sramData.begin() + static_cast<std::ptrdiff_t>(stv::kSTVBackupRAMSize);
        std::copy(cellsBegin, cellsBegin + static_cast<std::ptrdiff_t>(cells.size()), cells.begin());
        m_stv->IO().LoadEEPROM(cells);
        WriteSTVSMEM(*m_saturn, m_sramData.data() + stv::kSTVBackupRAMSize + stv::kSTVEEPROMSize);
        return;
    }
    // An all-zero image is unformatted backup RAM and holds no save (a .srm written by earlier versions from a session
    // without content, for example): copied down, the game would ask for every record to be deleted, and the file
    // would be saved back unformatted every session. Ymir's image is kept and the frontend's buffer takes it, so the
    // .srm is saved formatted: at the first frame (and the UnloadGame safety net) that is the image LoadGame formatted,
    // for SetSRAMData during play the running game's backup RAM. Any other image is used as it is.
    if (std::all_of(m_sramData.begin(), m_sramData.end(), [](uint8_t b) { return b == 0; })) {
        ReadSRAMFromYmir();
        m_backupRAMNotice = "all-zero backup RAM image (unformatted, holds no save) replaced with a formatted one";
        return;
    }
    const uint32_t size = bup.Size();
    for (uint32_t i = 0; i < size && i < m_sramData.size(); ++i) {
        bup.WriteByte(i * 2, m_sramData[i]);
    }
}

void CoreWrapper::RefreshSRAMFromEmulator() {
    if (!m_initialized || !m_saturn || !m_gameLoaded) {
        return;
    }
    
    // Force read from Ymir's internal backup RAM into our buffer
    // This overwrites whatever RetroArch loaded from .srm
    ReadSRAMFromYmir();
    m_sramCacheDirty = false;
    m_framesSinceLastSRAMSync = 0;
}

void CoreWrapper::ReadSRAMFromYmir() {
    const std::vector<uint8_t> image = m_saturn->mem.GetInternalBackupRAM().ReadAll();
    const size_t total = m_stv ? stv::kSTVSaveRAMSize : image.size();
    if (m_sramData.size() != total) {
        m_sramData.resize(total);
    }
    std::copy(image.begin(), image.end(), m_sramData.begin());
    if (m_stv) {
        const auto& cells = m_stv->IO().GetEEPROM();
        std::copy(cells.begin(), cells.end(), m_sramData.begin() + static_cast<std::ptrdiff_t>(image.size()));
        ReadSTVSMEM(*m_saturn, m_sramData.data() + image.size() + cells.size());
    }
}

void* CoreWrapper::GetSystemRAMData() {
    if (!m_initialized || !m_saturn) {
        return nullptr;
    }
    return m_saturn->mem.WRAMLow.data();
}

size_t CoreWrapper::GetSystemRAMSize() const {
    if (!m_initialized || !m_saturn) {
        return 0;
    }
    return m_saturn->mem.WRAMLow.size();
}

void* CoreWrapper::GetSRAMRawPointer() {
    if (!m_initialized || !m_saturn) {
        return nullptr;
    }
    if (m_sramData.empty()) {
        ReadSRAMFromYmir(); // formatted, as in GetSRAMData
    }
    return m_sramData.data();
}

void* CoreWrapper::GetSystemRAMRawPointer() {
    if (!m_initialized || !m_saturn) {
        return nullptr;
    }
    return m_saturn->mem.WRAMLow.data();
}

void* CoreWrapper::GetSystemRAMHighRawPointer() {
    if (!m_initialized || !m_saturn) {
        return nullptr;
    }
    return m_saturn->mem.WRAMHigh.data();
}

size_t CoreWrapper::GetSystemRAMHighSize() const {
    if (!m_initialized || !m_saturn) {
        return 0;
    }
    return m_saturn->mem.WRAMHigh.size();
}


void CoreWrapper::SetProfilingEnabled(bool enabled) {
    m_profiler.SetEnabled(enabled);
    if (m_saturn) {
        m_saturn->masterSH2.SetHostTimeProfiling(enabled);
        m_saturn->slaveSH2.SetHostTimeProfiling(enabled);
    }
}

void CoreWrapper::RunFrame() {
    if (!m_initialized || !m_saturn) {
        return;
    }

    // On the first frame after a game is loaded, copy the canonical SRAM buffer
    // down into Ymir. By this point the frontend has had a chance to load the
    // .srm into the pointer returned by GetSRAMData(); copying earlier (in
    // GetSRAMData itself) used the freshly formatted backup RAM contents and erased any .srm.
    if (m_gameLoaded && m_sramInitialized && m_sramFirstLoad) {
        WriteSRAMToYmir();
        m_sramFirstLoad = false;
        m_sramCacheDirty = false;
        m_framesSinceLastSRAMSync = 0;
    }

    m_cpuFrameFromLastRun = false;
    try {
        ScopedTimer timer(m_profiler, "RunFrame_Total");

        // ST-V: the I/O board latches the controls of this frame (SetSTVInput) for the games' reads
        if (m_stv) {
            m_stv->IO().UpdateInputs();
        }

        // The widescreen hack, re-applied every frame once the game has started (games reload the code it patches)
        if (IsWidescreenHackActive() && m_gameStartGate.IsOpen()) {
            ApplyWidescreenHack();
        }

        // Run one frame of emulation
        // VDP callback will update framebuffer via OnFrameComplete()
        // SCSP callback will update audio buffer via OnAudioSample()
        {
            ScopedTimer ymirTimer(m_profiler, "Ymir_RunFrame");
            m_saturn->RunFrame();
        }

        // Whether the BIOS has started the game: sampled where states are saved, between frames
        m_gameStartGate.Sample(m_saturn->masterSH2.GetProbe().PC());

        // Per-frame SH-2 host time, accumulated inside SH2::Advance
        if (m_profiler.IsEnabled()) {
            m_profiler.AddSample("SH2_Master", static_cast<double>(m_saturn->masterSH2.ConsumeHostTimeNs()) / 1e6);
            m_profiler.AddSample("SH2_Slave", static_cast<double>(m_saturn->slaveSH2.ConsumeHostTimeNs()) / 1e6);
        }

        // Track frames for SRAM sync optimization
        m_framesSinceLastSRAMSync++;
        // The frontend may only read the buffer through a pointer it kept: RetroArch's autosave thread writes the .srm
        // from the pointer retro_get_memory_data returned at content load (every 10 s by default on Windows and
        // Android) and calls retro_get_memory_data again only at Close Content. Refresh it in place during play, so
        // in-game saves reach the file without a Close Content (an app killed on Android). Reads Ymir only.
        if (m_gameLoaded && m_sramInitialized && !m_sramFirstLoad && m_framesSinceLastSRAMSync >= kSRAMSyncInterval) {
            ReadSRAMFromYmir();
            m_sramCacheDirty = false;
            m_framesSinceLastSRAMSync = 0;
        }
    } catch (const std::exception& e) {
        // Store exception message for debugging
        m_lastError = std::string("RunFrame exception: ") + e.what();
        // Don't crash the frontend, just stop emulation
        return;
    } catch (...) {
        // Catch any other exceptions
        m_lastError = "RunFrame: Unknown exception";
        return;
    }
}

void CoreWrapper::Reset() {
    if (!m_initialized || !m_saturn) {
        return;
    }

    m_saturn->Reset(false); // Soft reset
    ArmGameStartGate();     // the BIOS boots the disc again, with the game still in work RAM
}

bool CoreWrapper::LoadIPL(std::span<const uint8_t> data) {
    if (!m_initialized || !m_saturn) {
        return false;
    }

    // Ymir expects exactly 512KB for IPL
    constexpr size_t IPL_SIZE = 512 * 1024;
    if (data.size() != IPL_SIZE) {
        return false;
    }

    try {
        // Ymir's LoadIPL requires non-const span, but we won't modify
        auto mutable_data = const_cast<uint8_t*>(data.data());
        std::span<uint8_t, IPL_SIZE> mutableSpan(mutable_data, IPL_SIZE);
        m_saturn->LoadIPL(mutableSpan);
        m_iplLoaded = true;
        if (m_restartAfterIPL) {
            // After ST-V content the CPUs still hold the ST-V BIOS's reset state: they start from this BIOS's vectors
            m_restartAfterIPL = false;
            m_saturn->Reset(true);
        }
        return true;
    } catch (const std::exception& e) {
        (void)e; // Suppress unused variable warning
        m_iplLoaded = false;
        return false;
    }
}

bool CoreWrapper::LoadIPLFromFile(const char* path) {
    if (!path || !m_initialized || !m_saturn) {
        return false;
    }

    constexpr size_t IPL_SIZE = 512 * 1024;
    
    try {
        std::filesystem::path biosPath(path);
        
        // Check if file exists
        if (!std::filesystem::exists(biosPath)) {
            return false;
        }
        
        // Check file size
        auto fileSize = std::filesystem::file_size(biosPath);
        if (fileSize != IPL_SIZE) {
            return false;
        }
        
        // Read BIOS file
        std::ifstream biosFile(biosPath, std::ios::binary);
        if (!biosFile) {
            return false;
        }
        
        std::vector<uint8_t> biosData(IPL_SIZE);
        biosFile.read(reinterpret_cast<char*>(biosData.data()), IPL_SIZE);
        
        if (!biosFile) {
            return false;
        }
        
        // Load into emulator
        return LoadIPL(std::span<const uint8_t>(biosData));
        
    } catch (const std::exception& e) {
        (void)e; // Suppress unused variable warning
        return false;
    }
}

DiscRegion CoreWrapper::GetLoadedIPLRegion() const {
    if (!m_iplLoaded) {
        return DiscRegion::Unknown;
    }
    switch (IPLSystemRegion(m_saturn.get()).value_or(ymir::db::SystemRegion::None)) {
    case ymir::db::SystemRegion::US_EU: return DiscRegion::UsEu;
    case ymir::db::SystemRegion::JP: return DiscRegion::Japan;
    default: return DiscRegion::Unknown;
    }
}

void CoreWrapper::ApplyPreferredRegionOrder() {
    using Region = ymir::core::config::sys::Region;
    std::vector<Region> regions;
    for (const uint8_t area : PreferredAreaOrder(GetLoadedIPLRegion())) {
        switch (area) {
        case 0x1: regions.push_back(Region::Japan); break;
        case 0x2: regions.push_back(Region::AsiaNTSC); break;
        case 0x4: regions.push_back(Region::NorthAmerica); break;
        case 0xC: regions.push_back(Region::EuropePAL); break;
        }
    }
    m_saturn->configuration.system.preferredRegionOrder = regions; // notifies Saturn::UpdatePreferredRegionOrder
}

uint16_t CoreWrapper::ReadContentAreaCodes(const char* path) const {
    if (!path || path[0] == '\0') {
        return 0;
    }
    try {
        std::filesystem::path discPath(path);
        if (IsM3UPath(discPath)) {
            std::vector<std::filesystem::path> entries;
            if (!ReadM3UEntries(discPath, entries) || entries.empty()) {
                return 0;
            }
            discPath = entries[InitialM3UIndex(m_initialDiscSet, m_initialDiscIndex, entries.size())];
        }
        // Not preloaded: the loaders read only the header and the track layout
        ymir::media::Disc disc;
        if (!ymir::media::LoadDisc(discPath, disc, false, [](ymir::media::MessageType, std::string) {}) ||
            disc.sessions.empty() || !disc.header.IsValid()) {
            return 0;
        }
        return static_cast<uint16_t>(disc.header.compatAreaCode);
    } catch (...) {
        return 0;
    }
}

std::string CoreWrapper::LoadAutoIPL(const char* system_dir, DiscRegion region) {
    if (!system_dir) {
        return {};
    }
    const std::filesystem::path dir(system_dir);
    std::string loaded; // the file in the IPL now
    const auto chosen = ChooseAutoBios(region, [&](const std::string& name) -> std::optional<DiscRegion> {
        if (!LoadIPLFromFile((dir / name).string().c_str())) {
            return std::nullopt;
        }
        loaded = name;
        return GetLoadedIPLRegion();
    });
    if (!chosen) {
        return {};
    }
    if (*chosen != loaded && !LoadIPLFromFile((dir / *chosen).string().c_str())) {
        return {};
    }
    return *chosen;
}

const void* CoreWrapper::GetFramebuffer() const {
    return m_displayPointer ? m_displayPointer : m_framebuffer.data();
}

unsigned int CoreWrapper::GetFramebufferWidth() const {
    return m_fbWidth;
}

unsigned int CoreWrapper::GetFramebufferHeight() const {
    return m_fbHeight;
}

unsigned int CoreWrapper::GetFramebufferPitch() const {
    return m_fbPitch;
}

void CoreWrapper::SetGpuOutputActive(bool active) {
    m_gpuOutputActive = active;
    m_rawWidth = 0;
    m_rawHeight = 0;
}


size_t CoreWrapper::GetAudioSamples(int16_t* buffer, size_t max_samples) {
    if (!m_initialized || !m_saturn || !buffer) {
        return 0;
    }
    // Clamp to a sensible per-frame upper bound to avoid huge copies
    if (max_samples > kAudioRingBufferStereoCapacity) {
        max_samples = kAudioRingBufferStereoCapacity;
    }
    return m_audioRingBuffer.Pop(buffer, max_samples);
}

// Size of the cartridge image a state holds for the inserted cartridge (SaveState): SCU::SaveState's DRAM image, the
// backup memory's data bytes, and nothing for a ROM (savestate_codec.hpp, version 8).
static size_t CartDataSize(ymir::Saturn& saturn) {
    auto& cart = saturn.GetCartridge();
    switch (cart.GetType()) {
    case ymir::cart::CartType::DRAM8Mbit: return 1_MiB;
    case ymir::cart::CartType::DRAM32Mbit: return 4_MiB;
    case ymir::cart::CartType::DRAM48Mbit: return 6_MiB;
    case ymir::cart::CartType::BackupMemory:
        return cart.As<ymir::cart::CartType::BackupMemory>()->GetBackupMemory().Size();
    default: return 0;
    }
}

// The save-state cartridge type of the inserted cartridge.
static ymir::savestate::SCUSaveState::CartType InsertedCartType(ymir::Saturn& saturn) {
    using CartType = ymir::savestate::SCUSaveState::CartType;
    switch (saturn.GetCartridge().GetType()) {
    case ymir::cart::CartType::BackupMemory: return CartType::BackupMemory;
    case ymir::cart::CartType::DRAM8Mbit: return CartType::DRAM8Mbit;
    case ymir::cart::CartType::DRAM32Mbit: return CartType::DRAM32Mbit;
    case ymir::cart::CartType::DRAM48Mbit: return CartType::DRAM48Mbit;
    case ymir::cart::CartType::ROM: return CartType::ROM;
    default: return CartType::None;
    }
}

static ymir::savestate::SaveState& Scratch(std::unique_ptr<ymir::savestate::SaveState>& state) {
    if (!state) {
        state = std::make_unique<ymir::savestate::SaveState>();
    }
    return *state;
}

size_t CoreWrapper::GetStateSize() const {
    if (!m_initialized || !m_saturn) {
        return 0;
    }

    // Header (16 bytes: magic, version, payload size, compressed size) + LZ4 bound of the largest
    // payload this session can produce. Stable while a game is loaded (the cartridge is chosen at
    // load), but larger for games with a RAM cartridge than without.
    size_t maxPayload = MaxEncodedSaveStateSize(CartDataSize(*m_saturn));
    if (m_stv) {
        maxPayload += stv::STVStateTailSize(); // the cabinet's block and the trailer (stv_state.hpp)
    }
    return static_cast<size_t>(LZ4_compressBound(static_cast<int>(maxPayload))) + 16;
}

bool CoreWrapper::SaveState(void* data, size_t size) {
    if (!m_initialized || !m_saturn || !data) {
        return false;
    }
    
    // Verify buffer is large enough for header + max compressed data
    size_t requiredSize = GetStateSize();
    if (size < requiredSize) {
        return false;
    }

    m_stateScratchIsSaved = false;
    try {
        // Ymir's software renderer handles its own worker-thread synchronization
        // in VDP::SaveState() via PreSaveStateSync(). The libretro frontend
        // ensures serialize/unserialize do not run concurrently with retro_run().
        // Reset first: Saturn::SaveState does not write every member.
        auto& state = Scratch(m_stateScratch);
        ResetSaveState(state);
        m_saturn->SaveState(state);
        // The ports' input state across frames (version 9; the peripherals' own state is saved by the core)
        for (size_t i = 0; i < m_portInput.size(); ++i) {
            auto& port = state.brimir.peripherals.ports[i];
            port.prevButtons = m_portInput[i].prevButtons;
            port.analogMode = m_portInput[i].analogMode;
            port.throttleLatched = m_portInput[i].throttleLatched;
            port.throttle = m_portInput[i].throttle;
            // The Shuttle Mouse movement built up since its last read (version 12; its report is the core's)
            state.brimir.mouse.ports[i].accumX = m_portInput[i].mouseX;
            state.brimir.mouse.ports[i].accumY = m_portInput[i].mouseY;
        }
        // The session's accuracy settings (version 11; compared on load for a warning only)
        state.brimir.settings.valid = true;
        state.brimir.settings.sh2CacheEmulation = IsSH2CacheEmulationActive();
        state.brimir.settings.scspStepGranularity = static_cast<uint8_t>(m_scspStepGranularity);
        // Whether the BIOS had started the game, and the Widescreen Hack setting (version 13)
        state.brimir.bridge.valid = true;
        state.brimir.bridge.gameStarted = m_gameStartGate.IsOpen();
        state.brimir.bridge.widescreenHack = m_widescreenHackEnabled;
        // The cartridge image of the state format (savestate_codec.hpp, version 8): SCU::SaveState holds no backup
        // memory, which games write while running (run-ahead and netplay need it), and the ROM is the inserted dump.
        if (auto* bup = m_saturn->GetCartridge().As<ymir::cart::CartType::BackupMemory>()) {
            auto& memory = CartBackupMemory(*bup);
            state.scu.cartData.resize(memory.Size());
            memory.BrimirReadData(state.scu.cartData);
        } else if (state.scu.cartType == ymir::savestate::SCUSaveState::CartType::ROM) {
            state.scu.cartData.clear();
        }
#ifdef BRIMIR_GPU_RENDERER
        // VDP1 on the GPU: no state with framebuffers older than the emulation (the renderer logged why)
        if (m_gpuRenderer && m_gpuRenderer->SaveSyncFailed()) {
            return false;
        }
#endif

        // The struct holds std::vectors, so it is serialized field by field rather than copied raw.
        if (!EncodeSaveState(state, m_statePayload)) {
            return false;
        }
        if (m_stv) {
            stv::STVStateBlock block;
            m_stv->SaveState(block);
            stv::EncodeSTVState(block, m_statePayload);
        }

        // Write 16-byte header: magic + version + payload size + placeholder compressed size
        const uint32_t magic = kNewStateMagic;
        const uint32_t version = kSaveStateVersion;
        const uint32_t uncompSize = static_cast<uint32_t>(m_statePayload.size());
        auto* out = static_cast<uint8_t*>(data);
        std::memcpy(out, &magic, 4);
        std::memcpy(out + 4, &version, 4);
        std::memcpy(out + 8, &uncompSize, 4);

        // Compress with LZ4 (LZ4_compress_default's output: it runs LZ4_compress_fast_extState with acceleration 1
        // on a stack state; this one is allocated once)
        int srcSize = static_cast<int>(m_statePayload.size());
        int dstCapacity = static_cast<int>(std::min<size_t>(size - 16, static_cast<size_t>(INT32_MAX)));
        if (m_lz4State.empty()) {
            m_lz4State.resize((static_cast<size_t>(LZ4_sizeofState()) + sizeof(uint64_t) - 1) / sizeof(uint64_t));
        }
        int compressedSize = LZ4_compress_fast_extState(
            m_lz4State.data(),
            reinterpret_cast<const char*>(m_statePayload.data()),
            reinterpret_cast<char*>(out + 16),
            srcSize,
            dstCapacity,
            1
        );

        if (compressedSize <= 0) {
            return false;
        }

        // Fill in the actual compressed payload size so LoadState can ignore
        // any trailing bytes that the frontend may have written.
        std::memcpy(out + 12, &compressedSize, 4);

        m_savedStateBytes.assign(out, out + 16 + static_cast<size_t>(compressedSize));
        m_stateScratchIsSaved = true;
        return true;
    } catch (const std::exception& e) {
        (void)e;
        return false;
    }
}

bool CoreWrapper::CaptureSTVState(stv::STVStateBlock& block) const {
    if (!m_stv) {
        return false;
    }
    m_stv->SaveState(block);
    return true;
}

bool CoreWrapper::RestoreSTVState(const stv::STVStateBlock& block) {
    return m_stv && m_stv->LoadState(block);
}

// The core's CDBlock::ValidateState() does not range-check the read FIFO cursors, so a crafted state
// could index outside the queue. The core is kept upstream-verbatim, so the bridge rejects it here.
static bool HasValidCDBlockCursors(const ymir::savestate::SaveState& state) {
    const size_t queueSize = state.cdblock.xferQueue.size();
    return state.cdblock.xferQueueWritePos < queueSize && state.cdblock.xferQueueReadPos < queueSize;
}

bool CoreWrapper::LoadState(const void* data, size_t size) {
    if (!m_initialized || !m_saturn || !data) {
        return false;
    }

    m_lastStateError.clear();
    m_lastStateWarning.clear();
    try {
        // Ymir's VDP::LoadState() uses PostLoadStateSync() to refresh the
        // worker-thread copies after the main state is restored.
        const auto* in = static_cast<const uint8_t*>(data);

        if (size < 8) {
            return false;
        }

        uint32_t magic = 0;
        std::memcpy(&magic, in, 4);

        // [magic:4][version:4][payloadSize:4][compressedSize:4] followed by the LZ4-compressed payload
        // (see savestate_codec.hpp). Versions before 4 held the raw SaveState struct, whose std::vector
        // members were stored as heap pointers: they cannot be loaded safely. Version 4 has the version 5
        // layout and is converted after decoding (UpgradeVersion4SaveState); versions 4 and 5 lack the Brimir
        // extension that version 6 appends (savestate_brimir.hpp) and load as they did.
        if (magic == kNewStateMagic && size >= 16) {
            uint32_t version = 0;
            uint32_t payloadSize = 0;
            uint32_t compressedSize = 0;
            std::memcpy(&version, in + 4, 4);
            std::memcpy(&payloadSize, in + 8, 4);
            std::memcpy(&compressedSize, in + 12, 4);

            if (version < kOldestLoadableSaveStateVersion || version > kSaveStateVersion) {
                return false;
            }
            // An ST-V state (format 12, the first with ST-V games, or later) carries the cabinet's block after the
            // Saturn payload. The session
            // decides what to expect, never the bytes. The block's size is its version's (stv_state.hpp): read from
            // the trailer once the payload is decompressed.
            const bool stvSession = m_stv != nullptr;
            size_t stvTail = 0;
            if (payloadSize > MaxEncodedSaveStateSize(kMaxSaveStateCartDataSize) +
                                  (stvSession ? stv::STVStateTailSize() : 0)) {
                return false;
            }
            if (stvSession && version < 12) {
                m_lastStateError = "the state is older than the first ST-V state format (12)";
                return false;
            }
            if (stvSession && payloadSize < stv::STVStateTailSize(stv::kSTVStateOldestVersion)) {
                m_lastStateError = "the state is not an ST-V state (saved by a Saturn session?)";
                return false;
            }
            if (compressedSize > size - 16 || compressedSize > static_cast<uint32_t>(INT32_MAX)) {
                return false;
            }

            // The bytes the last SaveState wrote: the scratch state still holds what they decode to (DecodeSaveState
            // reads back every member EncodeSaveState wrote, and the bools of a saved state are 0 or 1), so only
            // DecodeSaveState's checks of the decoded members run. The scratch is changed below either way.
            const bool reuse = m_stateScratchIsSaved && compressedSize + 16 == m_savedStateBytes.size() &&
                               std::memcmp(in, m_savedStateBytes.data(), m_savedStateBytes.size()) == 0;
            m_stateScratchIsSaved = false;
            auto& state = Scratch(m_stateScratch);
            // An ST-V session reads the cabinet's block off the end of the payload first: the Saturn part is only
            // decoded for a state that is this game's
            stv::STVStateBlock stvBlock;
            const auto checkSTVBlock = [&]() {
                stvTail = stv::STVStateTailSizeIn(m_statePayload);
                if (stvTail == 0) {
                    m_lastStateError = "the state is not an ST-V state (saved by a Saturn session?)";
                    return false;
                }
                const std::span<const uint8_t> tail = std::span<const uint8_t>(m_statePayload).last(stvTail);
                std::string why;
                if (!stv::DecodeSTVState(tail, stvBlock, &why)) {
                    m_lastStateError = why;
                    return false;
                }
                if (stvBlock.gameHash != stv::STVGameHash(m_stv->Game()->shortName)) {
                    m_lastStateError = "the state is of another ST-V game than " + std::string(m_stv->Game()->shortName);
                    return false;
                }
                if (!m_stv->ValidateState(stvBlock)) {
                    m_lastStateError = "the state's ST-V cabinet data is not valid";
                    return false;
                }
                return true;
            };
            if (reuse) {
                ++m_reusedStateLoads;
                // m_statePayload still holds the payload the saved bytes decompress to (only SaveState and the
                // decoding below write it)
                if (stvSession && (m_statePayload.size() != payloadSize || !checkSTVBlock())) {
                    return false;
                }
#ifndef NDEBUG
                {
                    // Debug builds: the reused scratch is what the bytes decode to (both encode to the same payload)
                    std::vector<uint8_t> payload(payloadSize);
                    const int result = LZ4_decompress_safe(reinterpret_cast<const char*>(in + 16),
                                                           reinterpret_cast<char*>(payload.data()),
                                                           static_cast<int>(compressedSize),
                                                           static_cast<int>(payloadSize));
                    auto decoded = std::make_unique<ymir::savestate::SaveState>();
                    std::vector<uint8_t> decodedPayload;
                    std::vector<uint8_t> scratchPayload;
                    const std::span<const uint8_t> saturnPart = std::span<const uint8_t>(payload).first(payloadSize - stvTail);
                    const bool same = result == static_cast<int>(payloadSize) &&
                                      payload == m_statePayload && DecodeSaveState(saturnPart, *decoded, version) &&
                                      EncodeSaveState(*decoded, decodedPayload) &&
                                      EncodeSaveState(state, scratchPayload) && decodedPayload == scratchPayload &&
                                      std::equal(scratchPayload.begin(), scratchPayload.end(), payload.begin(),
                                                 payload.begin() + static_cast<std::ptrdiff_t>(saturnPart.size())) &&
                                      scratchPayload.size() == saturnPart.size();
                    assert(same && "the reused state is what the saved bytes decode to");
                    (void)same;
                }
#endif
                if (!ValidDecodedSaveState(state, version)) {
                    return false;
                }
            } else {
                m_statePayload.resize(payloadSize);
                int result = LZ4_decompress_safe(
                    reinterpret_cast<const char*>(in + 16),
                    reinterpret_cast<char*>(m_statePayload.data()),
                    static_cast<int>(compressedSize),
                    static_cast<int>(payloadSize)
                );
                if (result != static_cast<int>(payloadSize)) {
                    return false;
                }
                if (stvSession && !checkSTVBlock()) {
                    return false;
                }
                // DecodeSaveState writes or clears every member for any version, so the scratch state needs no reset.
                // A Saturn session decodes the whole payload, so an ST-V state's bytes after the Saturn part fail it.
                const std::span<const uint8_t> saturnPart = std::span<const uint8_t>(m_statePayload).first(payloadSize - stvTail);
                if (!DecodeSaveState(saturnPart, state, version)) {
                    if (!stvSession && stv::HasSTVTrailer(m_statePayload)) {
                        m_lastStateError = "the state is an ST-V state and this session is not running an ST-V game";
                    }
                    return false;
                }
            }
            if (version == 4) {

                UpgradeVersion4SaveState(state);
            }
            if (!HasValidCDBlockCursors(state)) {
                return false;
            }
            // SCU::LoadState inserts the state's cartridge and nothing compares disc hashes, so a state
            // from another game could swap the cartridge mid-session: GetStateSize() would change under
            // the frontend's rewind and run-ahead buffers, and the cartridge RAM file would no longer
            // match.
            using CartType = ymir::savestate::SCUSaveState::CartType;
            if (state.scu.cartType != InsertedCartType(*m_saturn)) {
                if (state.scu.cartType == CartType::None) {
                    // e.g. a Brimir 0.6.x state of a game that now gets a cartridge under Auto
                    m_lastStateError = "the state was saved without a cartridge and this session has one (set the "
                                       "Cartridge core option to None and reload the content to load it)";
                } else {
                    m_lastStateError =
                        "the state's cartridge differs from the inserted one (state from another game?)";
                }
                return false;
            }
            auto* bupCart = m_saturn->GetCartridge().As<ymir::cart::CartType::BackupMemory>();
            if (bupCart != nullptr && !state.scu.cartData.empty() &&
                state.scu.cartData.size() != bupCart->GetBackupMemory().Size()) {
                m_lastStateError = "the state's backup cartridge differs in size from the inserted one";
                return false;
            }
            if (stvSession && state.system.iplRomHash != m_saturn->GetIPLHash()) {
                // The BIOS is not in the state and the CPUs run its code: another ST-V BIOS (region) cannot continue it
                m_lastStateError = "the state was saved with another ST-V BIOS than the loaded one";
                return false;
            }
            if (state.scu.cartType == CartType::ROM) {
                // The inserted ROM stays (it is the content's dump; version 8 states hold none, and SCU::LoadState
                // would read a version 7 state's 2 MiB image through a 4 MiB span, and replace the ST-V cartridge with
                // a plain ROM one): SCU::LoadState leaves the slot alone for no cartridge.
                state.scu.cartType = CartType::None;
            }
            // A state of the other CD Block mode switches the system to it (Saturn::LoadState). A low-level state needs
            // the SH-1 to hold the ROM it was saved with: the ROM is not in the state, and Saturn::LoadState is told to
            // skip the ROM checks (the IPL ROM may differ).
            if (state.cdblockLLE && !m_cdblockROMLoaded) {
                m_lastStateError = "the state uses low-level CD Block emulation (" + CDBlockROMName(state.sh1.romHash) +
                                   "), which needs CD Block LLE enabled with that ROM in the system directory "
                                   "and the content reloaded";
                return false;
            }
            if (state.cdblockLLE && state.sh1.romHash != m_cdblockROMHash) {
                m_lastStateError = "the state was saved with another CD Block ROM (" +
                                   CDBlockROMName(state.sh1.romHash) + ") than the loaded one (" +
                                   CDBlockROMName(m_cdblockROMHash) + ")";
                return false;
            }
            if (m_rtcMode == RTCMode::Virtual &&
                (version <= 5 || state.smpc.rtcTimestamp == 0 ||
                 state.smpc.rtcTimestamp == util::datetime::to_timestamp(util::datetime::kDefaultDateTime))) {
                // A state saved in Host mode (every version 5 state: Brimir 0.6.x had no virtual clock) never advanced
                // the virtual timestamp, which still holds 0 or Ymir's default date: loading it would move the virtual
                // clock to 1970 or 1994 and persist that at unload. The session's clock stays. Virtual-mode states
                // (run-ahead, rewind, netplay) always hold a seeded timestamp, so they restore as saved.
                // The clock is brought up to now first; it then counts from the state's own uptime (the scheduler count
                // the load restores), since the RTC advances by the difference between the two.
                m_saturn->SMPC.SyncVirtualRTC();
                ymir::savestate::SMPCSaveState current{};
                m_saturn->SMPC.GetRTC().SaveState(current);
                state.smpc.rtcTimestamp = current.rtcTimestamp;
                state.smpc.rtcSysClockCount = state.scheduler.currCount;
            }
            if (!m_saturn->LoadState(state, true)) {
                return false;
            }
            if (stvSession) {
                // Validated above, so it cannot fail now; the time base (the scheduler count the load restored) and the
                // I/O board's EEPROM timing continue as saved
                [[maybe_unused]] const bool loaded = m_stv->LoadState(stvBlock);
                assert(loaded && "the ST-V block was validated");
            }
            m_cdblockLLEActive = state.cdblockLLE;
            for (unsigned i = 0; i < 2; ++i) {
                const auto& port = state.brimir.peripherals.ports[i];
                const auto& smpcPort = i == 0 ? m_saturn->SMPC.GetPeripheralPort1() : m_saturn->SMPC.GetPeripheralPort2();
                const bool sameType = state.brimir.valid && state.brimir.peripherals.valid &&
                                      port.type == static_cast<uint8_t>(smpcPort.GetPeripheral().GetType());
                // A port whose peripheral changed since the state was saved keeps its own input state, as the
                // peripheral keeps its own (SMPC::LoadBrimirState).
                if (sameType) {
                    m_portInput[i].prevButtons = port.prevButtons;
                    m_portInput[i].analogMode = port.analogMode;
                    m_portInput[i].throttleLatched = port.throttleLatched;
                    m_portInput[i].throttle = port.throttle;
                }
                // The mouse movement built up: as saved, else none (states before version 12, another device)
                const bool mouse = sameType && state.brimir.mouse.valid;
                m_portInput[i].mouseX = mouse ? state.brimir.mouse.ports[i].accumX : 0;
                m_portInput[i].mouseY = mouse ? state.brimir.mouse.ports[i].accumY : 0;
            }
            if (bupCart != nullptr && !state.scu.cartData.empty()) {
                // SCU::LoadState keeps the inserted backup cartridge; its data as saved, like the internal backup RAM
                // in Saturn::LoadState
                RestoreBackupCartData(*bupCart, state.scu.cartData);
            }
            if (state.brimir.valid && state.brimir.backupRAM.valid) {
                // The state's backup RAM is now Ymir's: it replaces a .srm not yet copied down at the first frame,
                // and the frontend's SRAM buffer is refreshed from it.
                m_sramFirstLoad = false;
                m_sramCacheDirty = true;
            }
            if (stvSession) {
                // The backup RAM and the EEPROM cells are the state's now (the .srm not yet copied down at the first
                // frame must not replace them): the frontend's buffer, which keeps its address, takes both
                m_sramFirstLoad = false;
                m_stvSrmRejected = false;
                if (m_sramInitialized) {
                    ReadSRAMFromYmir();
                    m_sramCacheDirty = false;
                    m_framesSinceLastSRAMSync = 0;
                }
            }
            if (state.brimir.valid && state.brimir.settings.valid) {
                // Not emulation state: this session keeps its own settings (the next frames may run differently from
                // the saving session's)
                const auto& saved = state.brimir.settings;
                const bool cache = IsSH2CacheEmulationActive();
                if (saved.sh2CacheEmulation != cache) {
                    m_lastStateWarning = std::string("SH-2 cache emulation was ") +
                                         (saved.sh2CacheEmulation ? "on" : "off") + " in the saving session, " +
                                         (cache ? "on" : "off") + " here";
                }
                if (saved.scspStepGranularity != m_scspStepGranularity) {
                    m_lastStateWarning += std::string(m_lastStateWarning.empty() ? "" : "; ") +
                                          "SCSP step granularity was " + std::to_string(saved.scspStepGranularity) +
                                          " in the saving session, " + std::to_string(m_scspStepGranularity) + " here";
                }
            }
            const bool bridge = state.brimir.valid && state.brimir.bridge.valid;
            if (BootsSaturnDisc()) {
                // Whether the BIOS had started the game: as saved, else (states before version 13) from the state
                bool started = false;
                if (bridge) {
                    started = state.brimir.bridge.gameStarted;
                } else {
                    static constexpr std::string_view kHwId = "SEGA SEGASATURN ";
                    const auto& high = m_saturn->mem.WRAMHigh;
                    const bool ipBinInRam = std::equal(kHwId.begin(), kHwId.end(), high.begin() + 0x2000);
                    started = GameStartFallbackRule(state.msh2.PC, m_saturn->GetDisc().header.ipSize, ipBinInRam);
                }
                m_gameStartGate.Restore(started);
            }
            if (bridge && m_widescreenHack != nullptr && state.brimir.bridge.widescreenHack != m_widescreenHackEnabled) {
                // A hack writes work RAM: the next frames may differ from the saving session's
                m_lastStateWarning += std::string(m_lastStateWarning.empty() ? "" : "; ") +
                                      "Widescreen Hack was " + (state.brimir.bridge.widescreenHack ? "on" : "off") +
                                      " in the saving session, " + (m_widescreenHackEnabled ? "on" : "off") + " here";
            }
            return true;
        }

        // Old Brimir format ("BRIM": [magic:4][uncompSize:4] + LZ4 data, no version word) predates the
        // versioned header and the SaveState layout has changed since, so a size match proves nothing:
        // reject it rather than misread it.
        if (magic == kLegacyStateMagic) {
            return false;
        }

        // Unknown magic: this buffer is not a Brimir state. It may be an
        // incompatible save from another build/version, or corrupt data.
        // Refuse to load rather than treating it as a raw state, which has
        // caused heap corruption when the layout differs from the current
        // ymir::savestate::SaveState struct.
        return false;
    } catch (const std::exception& e) {
        (void)e;
        return false;
    }
}


void CoreWrapper::OnFrameComplete(uint32_t* fb, uint32_t width, uint32_t height) {
    ScopedTimer timer(m_profiler, "OnFrameComplete_Total");
    
    if (!fb || width == 0 || height == 0) {
        return;
    }

    if (m_gpuOutputActive) {
        // The GPU frame output converts, crops and rotates. Copy the frame: the renderer's buffer may be drawn
        // into again before it is presented, while a frame that never completes must re-present this one.
        const size_t pixelCount = static_cast<size_t>(width) * height;
        if (m_rawFrame.size() < pixelCount) {
            m_rawFrame.resize(pixelCount);
        }
        std::memcpy(m_rawFrame.data(), fb, pixelCount * sizeof(uint32_t));
        m_rawWidth = width;
        m_rawHeight = height;
        m_rawSettings.cropH = static_cast<uint32_t>(m_overscanCropH);
        m_rawSettings.cropV = static_cast<uint32_t>(m_overscanCropV);
        m_rawSettings.rotation = static_cast<uint32_t>(GetEffectiveRotation());
        return;
    }

    m_cpuFrameFromLastRun = true;

    // Ymir's software renderer provides the full framebuffer at native resolution
    // No overscan cropping is applied by the VDP - we output the full frame
    m_fbWidth = width;
    m_fbHeight = height;
    m_fbPitch = width * 4; // XRGB8888 = 4 bytes per pixel

    // Resize framebuffer if needed
    size_t pixelCount = static_cast<size_t>(width) * height;
    if (m_framebuffer.size() < pixelCount) {
        m_framebuffer.resize(pixelCount);
    }

    // Convert from Ymir's XBGR8888 (0x00BBGGRR) to libretro XRGB8888 (0x00RRGGBB)
    // This is the exact same composition as Ymir outputs - no modifications
    {
        ScopedTimer convTimer(m_profiler, "PixelConversion");
        
        uint32_t* dst = m_framebuffer.data();
        
        for (uint32_t y = 0; y < height; ++y) {
            const uint32_t* srcLine = fb + (y * width);
            uint32_t* dstLine = dst + (y * width);
            
            size_t i = 0;
            
#if defined(_M_X64) || defined(__x86_64__)
    #if defined(__AVX2__)
            // AVX2: Process 8 pixels at a time (256-bit registers)
            {
                const __m256i maskRB256 = _mm256_set1_epi32(0x00FF00FF);
                const __m256i maskG256  = _mm256_set1_epi32(0x0000FF00);
                
                for (; i + 8 <= width; i += 8) {
                    __m256i pixels = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(&srcLine[i]));
                    __m256i rb = _mm256_and_si256(pixels, maskRB256);
                    __m256i rb_swapped = _mm256_or_si256(_mm256_slli_epi32(rb, 16), _mm256_srli_epi32(rb, 16));
                    rb_swapped = _mm256_and_si256(rb_swapped, maskRB256);
                    __m256i g = _mm256_and_si256(pixels, maskG256);
                    __m256i result = _mm256_or_si256(rb_swapped, g);
                    _mm256_storeu_si256(reinterpret_cast<__m256i*>(&dstLine[i]), result);
                }
            }
    #endif
    #if defined(__SSE2__) || defined(_M_X64)
            // SSE2: Process 4 pixels at a time (handles remaining after AVX2, or all if no AVX2)
            {
                const __m128i maskRB = _mm_set1_epi32(0x00FF00FF);
                const __m128i maskG  = _mm_set1_epi32(0x0000FF00);
                
                for (; i + 4 <= width; i += 4) {
                    __m128i pixels = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&srcLine[i]));
                    __m128i rb = _mm_and_si128(pixels, maskRB);
                    __m128i rb_swapped = _mm_or_si128(_mm_slli_epi32(rb, 16), _mm_srli_epi32(rb, 16));
                    rb_swapped = _mm_and_si128(rb_swapped, maskRB);
                    __m128i g = _mm_and_si128(pixels, maskG);
                    __m128i result = _mm_or_si128(rb_swapped, g);
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(&dstLine[i]), result);
                }
            }
    #endif
#endif
            
            // Scalar fallback for remaining pixels
            for (; i < width; ++i) {
                uint32_t pixel = srcLine[i];
                uint32_t r = pixel & 0x000000FF;
                uint32_t g = pixel & 0x0000FF00;
                uint32_t b = pixel & 0x00FF0000;
                dstLine[i] = (r << 16) | g | (b >> 16);
            }
        }
    }

    // Apply overscan crop and/or TATE rotation to produce final display buffer
    uint32_t srcWidth = width;
    uint32_t srcHeight = height;
    const uint32_t* srcBuf = m_framebuffer.data();

    // Step 1: Overscan crop
    if (m_overscanCropH > 0 || m_overscanCropV > 0) {
        uint32_t cropW = width;
        uint32_t cropH = height;

        if (static_cast<int>(width) > m_overscanCropH + 32 && static_cast<int>(height) > m_overscanCropV + 32) {
            cropW = width - static_cast<uint32_t>(m_overscanCropH);
            cropH = height - static_cast<uint32_t>(m_overscanCropV);
        }

        if (cropW != width || cropH != height) {
            int cropLeft = m_overscanCropH / 2;
            int cropTop = m_overscanCropV / 2;

            size_t cropPixels = static_cast<size_t>(cropW) * cropH;
            if (m_displayFramebuffer.size() < cropPixels) {
                m_displayFramebuffer.resize(cropPixels);
            }

            for (uint32_t y = 0; y < cropH; ++y) {
                const uint32_t* srcRow = m_framebuffer.data() + (static_cast<size_t>(y + cropTop) * width + cropLeft);
                uint32_t* dstRow = m_displayFramebuffer.data() + (static_cast<size_t>(y) * cropW);
                std::memcpy(dstRow, srcRow, cropW * sizeof(uint32_t));
            }

            srcBuf = m_displayFramebuffer.data();
            srcWidth = cropW;
            srcHeight = cropH;
        }
    }

    // Step 2: TATE rotation (the explicit option or, under Auto, the game's)
    const int rotation = GetEffectiveRotation();
    if (rotation != 0) {
        uint32_t rotW = (rotation == 90 || rotation == 270) ? srcHeight : srcWidth;
        uint32_t rotH = (rotation == 90 || rotation == 270) ? srcWidth : srcHeight;

        size_t rotPixels = static_cast<size_t>(rotW) * rotH;
        std::vector<uint32_t>* rotBuf = (srcBuf == m_displayFramebuffer.data())
            ? &m_framebuffer  // Reuse other buffer to avoid extra allocation
            : &m_displayFramebuffer;

        if (rotBuf->size() < rotPixels) {
            rotBuf->resize(rotPixels);
        }

        switch (rotation) {
            case 90:
                for (uint32_t y = 0; y < rotH; ++y) {
                    for (uint32_t x = 0; x < rotW; ++x) {
                        (*rotBuf)[static_cast<size_t>(y) * rotW + x] =
                            srcBuf[static_cast<size_t>(rotW - 1 - x) * srcWidth + y];
                    }
                }
                break;
            case 180:
                for (uint32_t y = 0; y < rotH; ++y) {
                    for (uint32_t x = 0; x < rotW; ++x) {
                        (*rotBuf)[static_cast<size_t>(y) * rotW + x] =
                            srcBuf[static_cast<size_t>(rotH - 1 - y) * rotW + (rotW - 1 - x)];
                    }
                }
                break;
            case 270:
                for (uint32_t y = 0; y < rotH; ++y) {
                    for (uint32_t x = 0; x < rotW; ++x) {
                        (*rotBuf)[static_cast<size_t>(y) * rotW + x] =
                            srcBuf[static_cast<size_t>(x) * srcWidth + (srcWidth - 1 - y)];
                    }
                }
                break;
        }

        m_displayPointer = rotBuf->data();
        m_fbWidth = rotW;
        m_fbHeight = rotH;
        m_fbPitch = rotW * 4;
    } else if (srcBuf != m_framebuffer.data()) {
        m_displayPointer = m_displayFramebuffer.data();
        m_fbWidth = srcWidth;
        m_fbHeight = srcHeight;
        m_fbPitch = srcWidth * 4;
    } else {
        m_displayPointer = nullptr;
    }
}


void CoreWrapper::OnAudioSample(int16_t left, int16_t right) {
    if (m_audioVolumeFixed != 65536) {
        left  = static_cast<int16_t>((static_cast<int64_t>(left)  * m_audioVolumeFixed) >> 16);
        right = static_cast<int16_t>((static_cast<int64_t>(right) * m_audioVolumeFixed) >> 16);
    }

    if (!m_audioRingBuffer.Push(left, right)) {
        // Optional: count overflows; keep branch cold
    }
}

void CoreWrapper::SetControllerState(unsigned int port, uint16_t buttons) {
    InputSnapshot input;
    input.joypad = buttons;
    SetPeripheralInput(port, input);
}

void CoreWrapper::SetPeripheral(unsigned port, PeripheralKind kind) {
    if (port > 1 || m_portKind[port] == kind) {
        return;
    }
    m_portKind[port] = kind;
    if (m_saturn) {
        ConnectPeripheral(port);
    }
}

PeripheralKind CoreWrapper::GetPeripheral(unsigned port) const {
    return m_portKind[port & 1];
}

void CoreWrapper::ConnectPeripheral(unsigned port) {
    auto& smpcPort = port == 0 ? m_saturn->SMPC.GetPeripheralPort1() : m_saturn->SMPC.GetPeripheralPort2();
    switch (m_portKind[port]) {
    case PeripheralKind::None: smpcPort.DisconnectPeripherals(); break;
    case PeripheralKind::ControlPad: smpcPort.ConnectControlPad(); break;
    case PeripheralKind::AnalogPad: smpcPort.ConnectAnalogPad(); break;
    case PeripheralKind::ArcadeRacer: smpcPort.ConnectArcadeRacer(); break;
    case PeripheralKind::MissionStick: smpcPort.ConnectMissionStick(); break;
    case PeripheralKind::ShuttleMouse: smpcPort.ConnectShuttleMouse(); break;
    case PeripheralKind::VirtuaGun: smpcPort.ConnectVirtuaGun(); break;
    }
    m_portInput[port] = PortInputState{};
    m_portReport[port] = MapPortReport(port, InputSnapshot{});
}

GunScreen CoreWrapper::GetGunScreen() const {
    GunScreen screen;
    if (m_saturn) {
        const auto resolution = m_saturn->VDP.GetProbe().GetResolution();
        screen.width = resolution.width;
        screen.height = resolution.height;
    }
    screen.cropH = static_cast<uint32_t>(m_overscanCropH);
    screen.cropV = static_cast<uint32_t>(m_overscanCropV);
    screen.rotation = static_cast<uint32_t>(GetEffectiveRotation());
    return screen;
}

ymir::peripheral::PeripheralReport CoreWrapper::MapPortReport(unsigned port, const InputSnapshot& input) const {
    using ymir::peripheral::PeripheralType;
    ymir::peripheral::PeripheralReport report{};
    const PortInputState& state = m_portInput[port];
    switch (m_portKind[port]) {
    case PeripheralKind::None: report.type = PeripheralType::None; break;
    case PeripheralKind::ControlPad:
        report.type = PeripheralType::ControlPad;
        report.report.controlPad = MapControlPad(input);
        break;
    case PeripheralKind::AnalogPad:
        report.type = PeripheralType::AnalogPad;
        report.report.analogPad = MapAnalogPad(input, state, m_inputSettings);
        break;
    case PeripheralKind::ArcadeRacer:
        report.type = PeripheralType::ArcadeRacer;
        report.report.arcadeRacer = MapArcadeRacer(input, m_inputSettings);
        break;
    case PeripheralKind::MissionStick:
        report.type = PeripheralType::MissionStick;
        report.report.missionStick = MapMissionStick(input, state, m_inputSettings);
        break;
    case PeripheralKind::ShuttleMouse:
        report.type = PeripheralType::ShuttleMouse;
        report.report.shuttleMouse = MapShuttleMouse(input);
        break;
    case PeripheralKind::VirtuaGun:
        report.type = PeripheralType::VirtuaGun;
        report.report.virtuaGun = MapVirtuaGun(input, GetGunScreen());
        break;
    }
    return report;
}

void CoreWrapper::SetSTVInput(unsigned player, const stv::STVInputFrame& input) {
    if (!m_stv || player > 1) {
        return;
    }
    m_stv->IO().SetPlayerInput(static_cast<uint8_t>(player), input);
}

void CoreWrapper::SetPeripheralInput(unsigned port, const InputSnapshot& input) {
    if (!m_initialized || !m_saturn || port > 1) {
        return;
    }
    AdvancePortInput(m_portKind[port], input, m_portInput[port], m_inputSettings);
    m_portReport[port] = MapPortReport(port, input);
}

// The peripheral asks for its report whenever the game reads it (INTBACK or a port register access); it gets this
// frame's mapped report when it is the peripheral the report was mapped for. The Shuttle Mouse asks once per read
// (ShuttleMouse::TakeReport), which takes the movement built up since its previous read.
void CoreWrapper::HandPeripheralReport(unsigned port, ymir::peripheral::PeripheralReport& report) {
    // The frame's first controller read takes the frame's input (ArmInputPull), for both ports, before this report
    if (m_inputPull != nullptr) {
        const InputPull pull = std::exchange(m_inputPull, nullptr);
        pull(m_inputPullContext);
    }
    if (report.type != m_portReport[port].type) {
        return;
    }
    report.report = m_portReport[port].report;
    if (report.type == ymir::peripheral::PeripheralType::ShuttleMouse) {
        TakeMouseMovement(m_portInput[port], report.report.shuttleMouse);
    }
}

void CoreWrapper::OnPeripheralReport1(ymir::peripheral::PeripheralReport& report) {
    HandPeripheralReport(0, report);
}

void CoreWrapper::OnPeripheralReport2(ymir::peripheral::PeripheralReport& report) {
    HandPeripheralReport(1, report);
}

void CoreWrapper::SetAudioInterpolation(const char* mode) {
    if (!m_initialized || !m_saturn || !mode) {
        return;
    }

    using InterpolationMode = ymir::core::config::audio::SampleInterpolationMode;
    
    if (strcmp(mode, "linear") == 0) {
        m_saturn->configuration.audio.interpolation = InterpolationMode::Linear;
    } else if (strcmp(mode, "nearest") == 0) {
        m_saturn->configuration.audio.interpolation = InterpolationMode::NearestNeighbor;
    }
}

void CoreWrapper::SetCDReadSpeed(uint8_t speed) {
    if (!m_initialized || !m_saturn) {
        return;
    }

    // Clamp to valid range (2-200)
    if (speed < 2) speed = 2;
    if (speed > 200) speed = 200;

    m_saturn->configuration.cdblock.readSpeedFactor = speed;
}

void CoreWrapper::SetSH2OverclockFactor(uint32_t factor) {
    if (!m_initialized || !m_saturn) {
        return;
    }

    if (factor < 50) factor = 50;
    if (factor > 300) factor = 300;

    m_saturn->SetSH2OverclockFactor(factor);
}

void CoreWrapper::SetAutodetectRegion(bool enable) {
    if (!m_initialized || !m_saturn) {
        return;
    }

    m_saturn->configuration.system.autodetectRegion = enable;
}

void CoreWrapper::SetRenderer(const char* renderer) {
    if (!m_initialized || !m_saturn || !renderer) {
        return;
    }

    // Ymir only supports software rendering (Null and Software types)
    if (strcmp(renderer, "software") == 0) {
        // Software renderer is always active with Ymir hw layer
    }
}

void CoreWrapper::SetDeinterlacing(bool enable) {
    if (!m_initialized || !m_saturn) {
        return;
    }

    m_saturn->VDP.ModifyEnhancements([enable](ymir::vdp::config::Enhancements& enh) {
        enh.deinterlace = enable;
    });
}


const char* CoreWrapper::GetActiveRenderer() const {
    if (!m_initialized || !m_saturn) {
        return "Unknown";
    }
    if (m_gpuRenderer) {
        return m_gpuRendererApi;
    }
    return "Software";
}

void CoreWrapper::SetThreadedVDP1(bool enable) {
    if (!m_initialized || !m_saturn) {
        return;
    }
    m_saturn->configuration.video.threadedVDP1 = enable;
    ApplyGpuRendererThreading();
}

void CoreWrapper::ApplyGpuRendererThreading() {
#ifdef BRIMIR_GPU_RENDERER
    if (m_gpuRenderer && m_saturn) {
        m_gpuRenderer->EnableThreadedVDP1(m_saturn->configuration.video.threadedVDP1);
    }
#endif
}

gpu::GpuVdpRendererCore* CoreWrapper::InstallGpuRenderer(GpuRendererFactory factory, const char* apiName) {
#ifdef BRIMIR_GPU_RENDERER
    if (!m_initialized || !m_saturn || !factory || apiName == nullptr) {
        return nullptr;
    }
    if (m_gpuRenderer) {
        // One GPU renderer at a time: another API's waits for UseSoftwareRenderer
        return std::strcmp(m_gpuRendererApi, apiName) == 0 ? m_gpuRenderer : nullptr;
    }
    auto& vdp = m_saturn->VDP;
    // Renderer-held state (mesh framebuffers, NBG fetchers) is not part of an install: carry it over as a state
    // load does. Both renderers use the software renderer's section.
    auto carried = std::make_unique<ymir::savestate::VDPSaveState::VDPRendererSaveState>();
    vdp.GetRenderer().PreSaveStateSync();
    vdp.GetRenderer().SaveState(*carried);
    gpu::GpuVdpRendererCore* created = nullptr;
    ymir::vdp::IVDPRenderer* installed = vdp.UseExternalRenderer(
        [&created, &factory](ymir::vdp::VDPState& state, ymir::vdp::config::VDP2DebugRender& debugRender,
                             const ymir::vdp::config::VDP2AccessPatternsConfig& accessPatterns) {
            std::unique_ptr<gpu::GpuVdpRendererCore> renderer = factory(state, debugRender, accessPatterns);
            created = renderer.get();
            return renderer;
        });
    if (installed == nullptr || created == nullptr || installed != created) {
        return nullptr;
    }
    m_gpuRenderer = created;
#ifdef BRIMIR_VULKAN
    m_vulkanRenderer = dynamic_cast<gpu::VulkanVDPRenderer*>(created);
#endif
#ifdef BRIMIR_OPENGL
    m_glRenderer = dynamic_cast<gpu::gl::GlVDPRenderer*>(created);
#endif
    m_gpuRendererApi = apiName;
    m_rawWidth = 0; // a kept software frame is older than the renderer's frames
    m_rawHeight = 0;
    m_gpuRenderer->LoadState(*carried);
    m_gpuRenderer->PostLoadStateSync();
    m_gpuRenderer->SetVertexTracker(m_saturn->GetVertexTracker());
    m_deviceFrame = {};
    m_gpuRenderer->FrameReady = [this](uint32_t width, uint32_t height) {
        m_deviceFrame.width = width;
        m_deviceFrame.height = height;
        m_deviceFrame.settings.cropH = static_cast<uint32_t>(m_overscanCropH);
        m_deviceFrame.settings.cropV = static_cast<uint32_t>(m_overscanCropV);
        m_deviceFrame.settings.rotation = static_cast<uint32_t>(GetEffectiveRotation());
    };
    ApplyGpuRendererThreading();
    return m_gpuRenderer;
#else
    (void)factory;
    (void)apiName;
    return nullptr;
#endif
}

gpu::VulkanVDPRenderer* CoreWrapper::InstallVulkanRenderer() {
#ifdef BRIMIR_VULKAN
    return dynamic_cast<gpu::VulkanVDPRenderer*>(InstallGpuRenderer(
        [](ymir::vdp::VDPState& state, ymir::vdp::config::VDP2DebugRender& debugRender,
           const ymir::vdp::config::VDP2AccessPatternsConfig& accessPatterns) {
            return std::make_unique<gpu::VulkanVDPRenderer>(state, debugRender, accessPatterns);
        },
        "Vulkan"));
#else
    return nullptr;
#endif
}

gpu::gl::GlVDPRenderer* CoreWrapper::InstallGlRenderer() {
#ifdef BRIMIR_OPENGL
    return dynamic_cast<gpu::gl::GlVDPRenderer*>(InstallGpuRenderer(
        [](ymir::vdp::VDPState& state, ymir::vdp::config::VDP2DebugRender& debugRender,
           const ymir::vdp::config::VDP2AccessPatternsConfig& accessPatterns) {
            return std::make_unique<gpu::gl::GlVDPRenderer>(state, debugRender, accessPatterns);
        },
        "OpenGL"));
#else
    return nullptr;
#endif
}

gpu::VulkanVDPRenderer* CoreWrapper::GetVulkanRenderer() const {
    return m_vulkanRenderer;
}

gpu::gl::GlVDPRenderer* CoreWrapper::GetGlRenderer() const {
    return m_glRenderer;
}

void CoreWrapper::UseSoftwareRenderer() {
#ifdef BRIMIR_GPU_RENDERER
    if (!m_gpuRenderer || !m_saturn) {
        return;
    }
    auto carried = std::make_unique<ymir::savestate::VDPSaveState::VDPRendererSaveState>();
    m_gpuRenderer->PreSaveStateSync();
    m_gpuRenderer->SaveState(*carried);
    // Applies threadedVDP1/VDP2/Deinterlacer from the configuration and the frame callback (OnFrameComplete).
    ymir::vdp::SoftwareVDPRenderer* software = m_saturn->VDP.UseSoftwareRenderer();
    if (software == nullptr) {
        return; // the GPU renderer stays installed
    }
    m_gpuRenderer = nullptr;
    m_vulkanRenderer = nullptr;
    m_glRenderer = nullptr;
    m_gpuRendererApi = nullptr;
    m_deviceFrame = {};
    m_rawWidth = 0; // the kept software frames predate the GPU renderer's
    m_rawHeight = 0;
    software->LoadState(*carried);
    software->PostLoadStateSync();
#endif
}

void CoreWrapper::SetThreadedVDP2(bool enable) {
    if (!m_initialized || !m_saturn) {
        return;
    }
    m_saturn->configuration.video.threadedVDP2 = enable;
}

void CoreWrapper::SetSH2JitEnabled(bool enable) {
    m_sh2JitEnabled = enable;
    if (!m_saturn) {
        return; // applied in Initialize()
    }
    if (enable && m_sh2JitBackend == jit::BackendKind::A64) {
        for (auto* exec : {&m_a64Master, &m_a64Slave}) {
            if (!*exec) {
                *exec = jit::MakeA64Executor();
            }
        }
        m_saturn->masterSH2.SetJitExecutor(m_a64Master.get());
        m_saturn->slaveSH2.SetJitExecutor(m_a64Slave.get());
    } else if (enable) {
        if (!m_jitWorker && !m_jitWorkerFailed && m_sh2JitCompileThread && jit::CompileThreadSupported() &&
            m_sh2JitBackend == jit::BackendKind::X64) {
            try {
                m_jitWorker = std::make_unique<jit::CompileWorker>();
            } catch (const std::system_error& e) {
                // No thread: compile on the emulation thread, as without the option.
                m_jitWorkerFailed = true;
                m_jitWorkerWarning = std::string("SH-2 JIT compile thread could not start (") + e.what() +
                                     "); compiling on the emulation thread";
            }
        }
        if (!m_jitMaster) {
            m_jitMaster = std::make_unique<jit::Executor>(m_sh2JitBackend, jit::kNativeCompileThreshold,
                                                          m_jitWorker.get());
        }
        if (!m_jitSlave) {
            m_jitSlave = std::make_unique<jit::Executor>(m_sh2JitBackend, jit::kNativeCompileThreshold,
                                                         m_jitWorker.get());
        }
        m_saturn->masterSH2.SetJitExecutor(m_jitMaster.get());
        m_saturn->slaveSH2.SetJitExecutor(m_jitSlave.get());
    } else {
        m_saturn->masterSH2.SetJitExecutor(nullptr);
        m_saturn->slaveSH2.SetJitExecutor(nullptr);
    }
}

bool CoreWrapper::SetVertexTracking(bool enable) {
    if (!m_saturn) {
        return !enable;
    }
#ifdef BRIMIR_GPU_RENDERER
    if (m_gpuRenderer && !enable) {
        m_gpuRenderer->SetVertexTracker(nullptr); // before it goes
    }
#endif
    const bool done = m_saturn->SetVertexTracking(enable);
#ifdef BRIMIR_GPU_RENDERER
    if (m_gpuRenderer) {
        m_gpuRenderer->SetVertexTracker(m_saturn->GetVertexTracker());
    }
#endif
    return done;
}

bool CoreWrapper::IsVertexTrackingActive() const {
    return m_saturn && m_saturn->GetVertexTracker() != nullptr;
}

bool CoreWrapper::IsSH2CacheEmulationActive() const {
    return m_saturn && m_saturn->IsSH2CacheEmulationEnabled();
}

bool CoreWrapper::IsCDBlockROMRecognised() const {
    return m_cdblockROMLoaded && ymir::db::GetCDBlockROMInfo(m_cdblockROMHash) != nullptr;
}

void CoreWrapper::SetSCSPStepGranularity(uint32_t granularity) {
    m_scspStepGranularity = std::min<uint32_t>(granularity, 5);
    if (m_saturn) {
        if (m_scspStepGranularity != 0) {
            m_saturn->configuration.audio.threadedSCSP = false;
        }
        m_saturn->SCSP.SetStepGranularity(m_scspStepGranularity);
        SetThreadedSCSP(m_threadedSCSP);
    }
}

void CoreWrapper::SetThreadedSCSP(bool enable) {
    m_threadedSCSP = enable;
    if (m_saturn) {
        m_saturn->configuration.audio.threadedSCSP = enable && m_scspStepGranularity == 0;
    }
}

std::string CoreWrapper::TakeStateWarningToReport() {
    if (m_lastStateWarning.empty() || std::find(m_reportedStateWarnings.begin(), m_reportedStateWarnings.end(),
                                                m_lastStateWarning) != m_reportedStateWarnings.end()) {
        return {};
    }
    m_reportedStateWarnings.push_back(m_lastStateWarning);
    return m_lastStateWarning;
}

void CoreWrapper::ApplyLoadTimeOptions(const char* systemDirectory) {
    m_reportedStateWarnings.clear();
    if (!m_saturn) {
        return;
    }
    // LoadDisc adds the game database's forced cache emulation on top (Saturn::ForceSH2CacheEmulation)
    m_saturn->configuration.system.emulateSH2Cache = m_sh2CacheRequested;

    m_cdblockMessage.clear();
    bool lle = false;
    if (m_cdblockLLERequested) {
        const std::filesystem::path dir = systemDirectory ? systemDirectory : "";
        std::string problems;
        for (const char* name : kCDBlockROMFileNames) {
            const std::filesystem::path path = dir / name;
            std::error_code ec;
            if (dir.empty() || !std::filesystem::is_regular_file(path, ec)) {
                continue;
            }
            std::vector<uint8_t> rom;
            uintmax_t size = 0;
            if (!ReadFileUpTo(path, ymir::sh1::kROMSize, rom, size)) {
                problems += std::string(" ") + name + " could not be read.";
                continue;
            }
            if (size != ymir::sh1::kROMSize) {
                problems += std::string(" ") + name + " is " + std::to_string(size) + " bytes, not " +
                            std::to_string(ymir::sh1::kROMSize) + " (64 KiB).";
                continue;
            }
            m_saturn->LoadCDBlockROM(std::span<uint8, ymir::sh1::kROMSize>(rom.data(), ymir::sh1::kROMSize));
            m_cdblockROMHash = m_saturn->SH1.GetROMHash();
            m_cdblockROMLoaded = true;
            m_cdblockDescription = std::string("low-level (") + name + ", " + CDBlockROMName(m_cdblockROMHash) + ")";
            lle = true;
            break;
        }
        if (!lle) {
            m_cdblockMessage = std::string("CD Block LLE needs the CD Block ROM (") + kCDBlockROMFileNames[0] + ", " +
                               kCDBlockROMFileNames[1] + " or " + kCDBlockROMFileNames[2] +
                               ", 64 KiB) in the system directory." + problems +
                               " Using high-level CD Block emulation.";
        }
    }
    if (!lle) {
        m_cdblockROMLoaded = false;
        m_cdblockDescription = "high-level";
    }
    const bool wasLLE = m_cdblockLLEActive;
    m_saturn->configuration.cdblock.useLLE = lle; // a change hard-resets (Saturn::SetCDBlockLLE)
    if (lle && wasLLE) {
        m_saturn->Reset(true); // the SH-1 starts the newly loaded ROM from its reset vector
    }
    if (lle || wasLLE) {
        ArmGameStartGate(); // hard reset: the BIOS boots the disc again
    }
    m_cdblockLLEActive = lle;
}

void CoreWrapper::SetSH2JitBackend(jit::BackendKind kind) {
    if (!jit::IsBackendAvailable(kind)) {
        kind = jit::BackendKind::Ir;
    }
    if (kind == m_sh2JitBackend) {
        return;
    }
    m_sh2JitBackend = kind;
    m_jitWorkerFailed = false;
    DropSH2JitExecutors();
    if (m_sh2JitEnabled) {
        SetSH2JitEnabled(true); // recreates both with the new backend (or waits for Initialize)
    }
}

void CoreWrapper::SetSH2JitCompileThread(bool enable) {
    if (enable == m_sh2JitCompileThread) {
        return;
    }
    m_sh2JitCompileThread = enable;
    m_jitWorkerFailed = false;
    DropSH2JitExecutors();
    if (m_sh2JitEnabled) {
        SetSH2JitEnabled(true); // recreates both, and the worker if it is wanted
    }
}

void CoreWrapper::DropSH2JitExecutors() {
    // Detach before dropping the executors: the CPUs must never point at a freed executor.
    if (m_saturn) {
        m_saturn->masterSH2.SetJitExecutor(nullptr);
        m_saturn->slaveSH2.SetJitExecutor(nullptr);
    }
    m_a64Master.reset();
    m_a64Slave.reset();
    m_jitMaster.reset();
    m_jitSlave.reset();
    // Last: each executor's block cache cancels its queued compiles on the worker when destroyed.
    m_jitWorker.reset();
}

void CoreWrapper::SetAudioVolume(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 200) percent = 200;
    m_audioVolume = percent;
    m_audioVolumeFixed = (percent * 65536) / 100;
}

void CoreWrapper::SetRotation(int degrees) {
    if (degrees != 0 && degrees != 90 && degrees != 180 && degrees != 270) {
        degrees = 0;
    }
    m_rotation = degrees;
    m_rotationAuto = false;
}

void CoreWrapper::SetRotationAuto() {
    m_rotationAuto = true;
}

int CoreWrapper::GetEffectiveRotation() const {
    if (!m_rotationAuto) {
        return m_rotation;
    }
    const stv::GameInfo* game = GetSTVGame();
    if (game == nullptr) {
        return 0;
    }
    return static_cast<int>(game->rotation);
}

float CoreWrapper::GetDisplayAspectRatio() const {
    // Auto: 16:9 once the game runs the code the hack patches (not during the BIOS boot, not for another revision of a
    // verified game)
    const bool hackShown = IsWidescreenHackActive() && m_gameStartGate.IsOpen() &&
                           WidescreenHackMatches(*m_widescreenHack,
                                                 std::span<const uint8_t, 0x100000>(m_saturn->mem.WRAMLow),
                                                 std::span<const uint8_t, 0x100000>(m_saturn->mem.WRAMHigh));
    const bool wide = m_aspectRatioMode == AspectRatioMode::Wide ||
                      (m_aspectRatioMode == AspectRatioMode::Auto && hackShown);
    const float ratio = wide ? 16.0f / 9.0f : 4.0f / 3.0f;
    const int rotation = GetEffectiveRotation();
    return (rotation == 90 || rotation == 270) ? 1.0f / ratio : ratio;
}

bool CoreWrapper::BootsSaturnDisc() const {
    return m_saturn && !m_stv && m_gameLoaded && !m_saturn->GetDisc().sessions.empty();
}

void CoreWrapper::ArmGameStartGate() {
    m_gameStartArmedForDisc = BootsSaturnDisc();
    if (m_gameStartArmedForDisc) {
        m_gameStartGate.Arm(m_saturn->GetDisc().header.ipSize);
    } else {
        m_gameStartGate.OpenAlways();
    }
}

void CoreWrapper::UpdateWidescreenHack() {
    const WidescreenHack* hack = nullptr;
    if (BootsSaturnDisc()) {
        const auto& header = m_saturn->GetDisc().header;
        hack = FindWidescreenHack(header.productNumber, header.deviceInfo);
    }
    if (hack != m_widescreenHack && IsWidescreenHackActive()) {
        RevertWidescreenHack();
    }
    m_widescreenHack = hack;
}

void CoreWrapper::SetWidescreenHack(bool enabled) {
    if (!enabled && IsWidescreenHackActive()) {
        RevertWidescreenHack();
    }
    m_widescreenHackEnabled = enabled;
}

void CoreWrapper::ApplyWidescreenHack() {
    brimir::ApplyWidescreenHack(*m_widescreenHack, std::span<uint8_t, 0x100000>(m_saturn->mem.WRAMLow),
                                std::span<uint8_t, 0x100000>(m_saturn->mem.WRAMHigh));
}

void CoreWrapper::RevertWidescreenHack() {
    // Only while the game runs: before it starts (after a reset, another disc) that memory is the BIOS's or another
    // program's
    if (m_saturn && m_widescreenHack != nullptr && m_gameStartGate.IsOpen()) {
        brimir::RevertWidescreenHack(*m_widescreenHack, std::span<uint8_t, 0x100000>(m_saturn->mem.WRAMLow),
                                     std::span<uint8_t, 0x100000>(m_saturn->mem.WRAMHigh));
    }
}

void CoreWrapper::SetOverscanCrop(int horizontal, int vertical) {
    if (horizontal < 0) horizontal = 0;
    if (vertical < 0) vertical = 0;
    m_overscanCropH = horizontal;
    m_overscanCropV = vertical;
}

// --- Disk control (multi-disc support) ---

size_t CoreWrapper::GetNumDiscs() const {
    return m_discList.size();
}

size_t CoreWrapper::GetCurrentDiscIndex() const {
    return m_currentDiscIndex;
}

bool CoreWrapper::GetDiscPath(unsigned index, char* s, size_t len) const {
    // An ST-V game has no disc: image 0 answers with an empty path, so the frontend's check of the initial disc
    // (RetroArch: get_image_path of the current index after the load) does not report an error.
    if (IsSTVLoaded() && index == 0 && s && len > 0) {
        s[0] = '\0';
        return true;
    }
    if (index >= m_discList.size() || !s || len == 0) {
        return false;
    }
    std::string path = m_discList[index].string();
    if (path.size() >= len) {
        return false;
    }
    std::memcpy(s, path.c_str(), path.size() + 1);
    return true;
}

bool CoreWrapper::GetDiscLabel(unsigned index, char* s, size_t len) const {
    if (index >= m_discList.size() || !s || len == 0) {
        return false;
    }
    std::string label = m_discList[index].stem().string();
    if (label.size() >= len) {
        return false;
    }
    std::memcpy(s, label.c_str(), label.size() + 1);
    return true;
}

// An ST-V game has no disc drive to control: eject, insert and the image list are refused while one runs (inserting a
// disc would load it as a Saturn disc and change the area code under the board).
bool CoreWrapper::SetEjectState(bool ejected) {
    if (!m_initialized || !m_saturn || !m_gameLoaded || IsSTVLoaded()) {
        return false;
    }
    if (ejected) {
        m_saturn->OpenTray();
    } else {
        m_saturn->CloseTray();
    }
    return true;
}

bool CoreWrapper::GetEjectState() const {
    if (!m_initialized || !m_saturn) {
        return false;
    }
    return m_saturn->IsTrayOpen();
}

bool CoreWrapper::SetDiscIndex(unsigned index) {
    if (!m_initialized || !m_saturn || IsSTVLoaded()) {
        return false;
    }
    // Eject is equivalent to "remove disc" from drive
    if (index >= m_discList.size()) {
        m_saturn->EjectDisc();
        m_currentDiscIndex = m_discList.size();
        UpdateWidescreenHack();
        return true;
    }
    m_lastError.clear();
    const auto& discPath = m_discList[index];
    // Error codes: the file system can fail for more than a missing file (permissions, link loops, a name too long)
    std::error_code existsError;
    if (!std::filesystem::exists(discPath, existsError)) {
        m_lastError = existsError ? "Cannot access disc file " + PathToUtf8(discPath) + ": " + existsError.message()
                                  : "Disc file not found: " + PathToUtf8(discPath);
        return false;
    }
    // Validate that we can parse the disc before ejecting the current one
    ymir::media::Disc disc;
    auto loaderCallback = [this](ymir::media::MessageType type, std::string message) {
        if (type == ymir::media::MessageType::Error) {
            if (!m_lastError.empty()) m_lastError += "; ";
            m_lastError += message;
        }
    };
    bool loaded = false;
    try {
        loaded = ymir::media::LoadDisc(discPath, disc, m_discPreload, loaderCallback);
    } catch (const std::exception& e) {
        m_lastError = std::string("Exception during disc load: ") + e.what();
        return false;
    } catch (...) {
        m_lastError = "Unknown exception during disc load";
        return false;
    }
    if (!loaded) {
        if (m_lastError.empty()) {
            m_lastError = "Failed to load disc: " + PathToUtf8(discPath);
        }
        return false;
    }
    // Now eject the current disc and insert the new one
    m_saturn->EjectDisc();
    m_saturn->LoadDisc(std::move(disc));
    m_currentDiscIndex = index;
    m_sramCacheDirty = true;
    UpdateWidescreenHack(); // the hack of the disc now in the drive (a set's discs differ: Last Bronx (Japan))
    if (!m_gameStartArmedForDisc) {
        ArmGameStartGate(); // reset with no disc (the BIOS menu): the BIOS boots this one
    }
    return true;
}

bool CoreWrapper::AddDiscIndex() {
    if (IsSTVLoaded()) {
        return false;
    }
    m_discList.emplace_back();
    return true;
}

bool CoreWrapper::ReplaceDiscIndex(unsigned index, const char* path) {
    if (IsSTVLoaded() || index >= m_discList.size()) {
        return false;
    }
    if (!path || path[0] == '\0') {
        // Removal: shift everything down
        m_discList.erase(m_discList.begin() + index);
        if (m_currentDiscIndex > index) {
            m_currentDiscIndex--;
        } else if (m_currentDiscIndex == index) {
            // Currently loaded disc was removed from playlist
            m_currentDiscIndex = m_discList.size();
        }
        return true;
    }
    m_discList[index] = std::filesystem::path(path);
    return true;
}

bool CoreWrapper::SetInitialDisc(unsigned index, const char* path) {
    if (!path) {
        m_initialDiscSet = false;
        return false;
    }
    // Store initial disc info; validation happens in LoadGame when M3U is parsed
    m_initialDiscSet = true;
    m_initialDiscIndex = index;
    m_initialDiscPath = std::filesystem::path(path);
    return true;
}


} // namespace brimir
