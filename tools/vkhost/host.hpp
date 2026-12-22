// Brimir - brimir_vkhost: headless libretro host
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// Loads a libretro core dynamically (LoadLibrary/dlopen, like RetroArch), answers its environment calls and
// hands every displayed frame to a FrameSink. See tools/README.md.

#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <libretro.h>

#include "provider_common.hpp"
#ifdef BRIMIR_VULKAN
#include "vulkan_provider.hpp"
#endif
#ifdef BRIMIR_OPENGL
#include "gl_provider.hpp"
#endif

namespace vkhost {

// One displayed frame as XRGB8888 (0x00RRGGBB, tightly packed: pitch == w * 4).
struct HostFrame {
    uint32_t w = 0;
    uint32_t h = 0;
    std::vector<uint32_t> xrgb;
    // Internal resolution of the frame as the core last logged it ("Internal resolution: frames at Nx"); 0 when the
    // core has not said (the software renderer without a Vulkan output).
    uint32_t scale = 0;
};

// Receives the frames the core displays while recording is on (after the warmup).
class FrameSink {
public:
    virtual ~FrameSink() = default;
    virtual void OnFrame(HostFrame&& frame) = 0;
};

struct HostConfig {
    std::string corePath;  // libretro core library; empty: brimir_libretro next to this executable
    std::string biosPath;  // copied into the system directory under its own file name
    std::string gamePath;  // empty: no content (the BIOS runs on its own)
    std::string systemDir; // empty: a fresh temporary directory
    // --save-dir: an existing save directory (GET_SAVE_DIRECTORY) in which the host also handles the .srm as RetroArch
    // 1.22.2 does (save.c): <content name, or the core's library_name without content>.srm is copied into
    // RETRO_MEMORY_SAVE_RAM after retro_load_game and written back from it before retro_unload_game. Empty: a fresh
    // temporary save directory and no .srm handling.
    std::string saveDir;
    // --autosave-every N: with --save-dir, after every Nth frame (counting warmup frames from 0) the host writes the .srm
    // from the SAVE_RAM pointer it kept after retro_load_game when the buffer changed, as RetroArch's autosave thread
    // does (save.c autosave_thread; every 10 s by default on Windows and Android). 0: off
    int autosaveEvery = 0;
    std::string dumpDir;   // empty: no PPM dump (handled by the CLI layer)
    std::vector<std::pair<std::string, std::string>> options; // --option key=value overrides
    int warmup = 120;
    int frames = 300;
    bool verbose = false; // also log RETRO_LOG_DEBUG and the environment calls

    // Hardware rendering (Vulkan host, see vulkan_provider.hpp; OpenGL host, gl_provider.hpp).
    bool vulkan = false;   // --vulkan: offer a Vulkan context (and select brimir_renderer=vulkan)
    bool opengl = false;   // --opengl: offer an OpenGL core context (and select brimir_renderer=opengl)
    bool refuseHw = false; // --refuse-hw: SET_HW_RENDER returns false (a frontend on a gl/d3d driver)
    int resetAt = -1;      // --reset-at F: context_destroy + context_reset (a driver reinit) before frame F
    // --reset-context-at F: with --opengl, the context lost before frame F: a new one and context_reset, without
    // context_destroy first
    int resetContextAt = -1;
    // --fake-gl-version X.Y: with --opengl, the core's glGetString(GL_VERSION) answers X.Y (0: off)
    unsigned fakeGlMajor = 0;
    unsigned fakeGlMinor = 0;
    // --serialize-context released|other: with --opengl, no context or a second one of the host's current around every
    // retro_serialize (Current: the host's, the default)
    SerializeContext serializeContext = SerializeContext::Current;
    // --fail-serialize-waits: with --opengl, the core's fence waits in retro_serialize answer GL_WAIT_FAILED
    bool failSerializeWaits = false;
    int resetInRun = -1;   // --reset-in-run F: the same from inside frame F's retro_run (as SET_SYSTEM_AV_INFO)
    int resetInPresent = -1; // --reset-in-present F: the same at frame F's GET_AUDIO_VIDEO_ENABLE (after the
                             // emulated frame, before the core records and presents it)
    int hideEvery = 0;       // --hide-every N: before every Nth frame, one extra frame with video disabled
    int stateRoundtrip = 0;  // --state-roundtrip N: retro_serialize + retro_unserialize after every Nth frame
    int saveStateAt = -1;    // --save-state-at F <file>: retro_serialize after frame F into saveStatePath
    std::string saveStatePath;
    // --save-state-every N <dir>: retro_serialize after every Nth recorded frame (recorded frames N-1, 2N-1, ...) into
    // <dir>/state_<recorded frame, 5 digits>.bin (--compare-state)
    int saveStateEvery = 0;
    std::string saveStateDir;
    std::string loadStatePath; // --load-state <file>: retro_unserialize before the first frame
    bool runahead = false; // --runahead: run-ahead simulation (hidden frames, a second instance without context)
    bool rollback = false; // --rollback: RetroArch's single-instance run-ahead (hidden frame, save, frame, load)
    bool preferGl = false; // --preferred-hw gl: GET_PREFERRED_HW_RENDER reports GL (SET_HW_RENDER still accepted)
    // --preferred-hw vulkan: with --opengl, GET_PREFERRED_HW_RENDER reports Vulkan (RetroArch on the vulkan driver;
    // SET_HW_RENDER for OpenGL still accepted)
    bool preferVulkan = false;
    // --runahead's second instance, as RetroArch 1.22.2 creates and destroys it (runahead.c): a failed
    // retro_load_game is followed by retro_unload_game and retro_deinit.
    bool secondInstance = false;
    // ... on RetroArch's vulkan driver: its GET_PREFERRED_HW_RENDER reaches RetroArch's and reports Vulkan.
    // SET_HW_RENDER and the negotiation interface are refused (refuseHw); a SET_HW_RENDER is a problem (1.22.2
    // accepts it and hands this copy's callbacks to the main instance's context).
    bool secondInstanceOnVulkan = false;
    // ... on RetroArch's glcore driver: the same, GET_PREFERRED_HW_RENDER reporting OpenGL core.
    bool secondInstanceOnGl = false;
    uint32_t fakeApi = 0;  // --fake-api X.Y: the core is told the GPU supports only this Vulkan version
    int growMaskAt = -1;   // --grow-mask F: sync mask 0b1 until frame F, then 0b111
    bool noValidation = false;      // --no-validation: no validation layer, or no GL debug context (timing runs)
    bool failComputeOnGrow = false; // --fail-compute-on-grow: the core's pipeline creation fails after the growth
    bool failComputeOnReset = false; // --fail-compute-on-reset: ... from the second context on (a reinit)
    // --probe: collect the core's per-frame VDP2 probe lines (BRIMIR_VDP2_PROBE) and per-retro_run VDP1 probe lines
    // (BRIMIR_VDP1_PROBE) while recording
    bool probe = false;
    // --probe-passes: collect the core's per-frame GPU pass times (BRIMIR_GPU_PASS_PROFILE, "GPU passes:" lines)
    bool probePasses = false;
    // --gpu-vdp1: VDP1 on the GPU in the Vulkan or OpenGL VDP renderer (sets BRIMIR_VDP1_GPU=1 for the core; the
    // default)
    bool gpuVdp1 = false;
    // --software-vdp1: VDP1 in software inside the Vulkan or OpenGL VDP renderer (sets BRIMIR_VDP1_GPU=0, the debug
    // override)
    bool softwareVdp1 = false;
    // --set-option-at F key=value: the option changes before frame F (counting warmup frames from 0, as --reset-at),
    // reported to the core through GET_VARIABLE_UPDATE (a live change, as RetroArch's Quick Menu).
    struct OptionChange {
        int frame = 0;
        std::string key, value;
    };
    std::vector<OptionChange> optionChanges;
    // --fail-alloc-above MiB: with --vulkan, the core's vkAllocateMemory fails (VK_ERROR_OUT_OF_DEVICE_MEMORY) for
    // allocations above this size (0: never); with --opengl, its glBufferData, glTexStorage2D/3D and glTexImage2D are
    // not made and its next glGetError answers GL_OUT_OF_MEMORY (gl_provider.hpp).
    uint64_t failAllocAboveMiB = 0;
    // --fail-alloc-runs A B: --fail-alloc-above applies only in runs A .. B - 1 (counting warmup frames from 0; -1: in
    // every run).
    int failAllocFirst = -1;
    int failAllocEnd = -1;
    // --fail-alloc-total-above MiB: with --vulkan or --opengl, the same for allocations that would take the core's live
    // device memory (with --opengl its GL memory: gl_provider.hpp) above this.
    uint64_t failAllocTotalAboveMiB = 0;
    // --fail-output-images-above N: with --vulkan, the core's output images (set_image) wider than 352 * N fail; with
    // --opengl, its glTexImage2D (the frame output's texture) of a texture wider than that.
    uint32_t failOutputImagesAbove = 0;
    // --fail-output-images-on-grow: with --grow-mask, that limit applies only once the mask has grown.
    bool failOutputImagesOnGrow = false;
    // --fail-output-images-runs A B: with --vulkan or --opengl, the output images fail only in runs A .. B - 1
    // (counting warmup frames from 0): those above the --fail-output-images-above limit, or all of them without one
    // (-1: no window).
    int failOutputImagesFirst = -1;
    int failOutputImagesEnd = -1;
    // --defer-image-read N: with --vulkan, each set_image image is read N displayed frames later (1 or 2: before the
    // core's next wait_sync_index for its sync index, the latest a frontend may read it), as a threaded frontend does.
    int deferImageRead = 0;
    // --fail-submit-at F [--fail-submits N]: with --vulkan, the core's frame submits fail in runs F .. F + N - 1
    // (counting warmup frames from 0; N defaults to 1): the core repeats the frontend's image.
    int failSubmitAt = -1;
    int failSubmits = 1;
    // The core's RETRO_MEMORY_SYSTEM_RAM (retro_get_memory_data), as RetroArch's cheats and achievements see it.
    // --dump-view-at F OFFSET LEN: after frame F (counting warmup frames from 0), print LEN bytes from OFFSET.
    // --write-view-at F OFFSET HEX: before frame F, write the bytes HEX at OFFSET (a frontend cheat or memory editor).
    struct ViewAccess {
        int frame = 0;
        size_t offset = 0;
        size_t length = 0;          // dump
        std::vector<uint8_t> bytes; // write
    };
    std::vector<ViewAccess> viewDumps;
    std::vector<ViewAccess> viewWrites;
    // --dump-ram-at F ADDR LEN: after frame F, print LEN bytes of work RAM from the Saturn address ADDR in Saturn byte
    // order, read through the same view (offset = the address's view offset; the view's 16-bit byte swap undone).
    std::vector<ViewAccess> ramDumps;
    // --cheat CODE (repeatable): retro_cheat_reset, then retro_cheat_set(i, true, CODE) for each after the content
    // is loaded, as RetroArch applies a .cht file.
    std::vector<std::string> cheats;
    // Test-only controller input (determinism checks of the peripherals):
    // --device PORT KIND (repeatable): retro_set_controller_port_device(PORT, device type of KIND) after the content
    // is loaded, as RetroArch does: {port, libretro device type}
    std::vector<std::pair<unsigned, unsigned>> devices;
    // --input-pattern SEED: scripted input for every device type, a function of (SEED, frame index, port, device,
    // index, id) only, so the hidden and the shown frame of an iteration (--rollback, --runahead) get the same input as
    // the plain run's frame of that index; 0: no input (every input_state call returns 0)
    uint32_t inputPattern = 0;
    // --press F BUTTON HOLD: port 1's RetroPad BUTTON (a RETRO_DEVICE_ID_JOYPAD_* id) held for frames F .. F+HOLD-1,
    // counting warmup frames from 0, as --input-pattern counts them (repeatable; not with --input-pattern). For input lag
    // measurements: a run with the press against one without, the first frame that differs.
    struct Press {
        int frame = 0;
        unsigned id = 0;
        int hold = 1;
    };
    std::vector<Press> presses;
    // --input-offset N: frame i reads the scripted input of frame N + i (a run continuing from another run's state
    // saved after frame N - 1, as a second instance in netplay)
    int inputOffset = 0;
};

// One VDP2 frame's "VDP2 probe:" line from the Vulkan VDP renderer (the front half's Vdp2FeatureCounters).
struct ProbeFrame {
    uint32_t batches = 0;
    uint32_t arenaBytes = 0;
    uint32_t copyBytes = 0;
    uint32_t mosaicLines = 0;
    uint32_t vcellLines = 0;
    uint32_t charPatDelayLines = 0;
    uint32_t ddLineScrollLines = 0;
    uint32_t extendedCCLines = 0;
    uint32_t shadowLines = 0;
    uint32_t meshSlices = 0;
    uint32_t cramModeMask = 0;
    double frontMicroseconds = 0;
    // Gpu VDP1 mode, since the previous VDP2 frame: the VDP1 front half's CPU time, the CPU time recording the VDP1 work,
    // and the GPU time of the VDP1 work (timestamps, trailing by the frames in flight)
    double vdp1FrontMicroseconds = 0;
    double vdp1RecordMicroseconds = 0;
    double vdp1GpuMicroseconds = 0;
};

// One retro_run's "VDP1 probe:" line: the VDP1 work the software renderer counted (cores built with
// BRIMIR_VDP1_PROBE=ON; src/core/include/ymir/hw/vdp/renderer/vdp1_probe.hpp).
struct Vdp1ProbeFrame {
    uint64_t commands = 0;
    uint64_t lines = 0;
    uint64_t pixels = 0;
    uint64_t syncs = 0;
    uint64_t dirtySyncs = 0;
    uint64_t fbWrites = 0;
    uint64_t erases = 0;
    // draw batches the GPU VDP1 front half closed, by end reason (op kind, VRAM hazard, framebuffer swap, capacity,
    // frame boundary, take; zero in older cores and without a front half)
    uint64_t batchEnds[6] = {};
    // the N x VDP1 generator (GPU stage 3): spans by kind (rect, quad, replicate), slots, sub-batches and its time;
    // zero in older cores and with VDP1 upscaling off
    uint64_t nxSpans[3] = {};
    uint64_t nxSlots = 0;
    uint64_t nxSubBatches = 0;
    uint64_t nxGenerateNanos = 0;
};

// One VDP2 frame's "GPU passes:" line (--probe-passes): microseconds per pass kind, in the core's order.
struct PassFrame {
    std::vector<double> micros;
    uint64_t overflow = 0;
};

// What a run did, for the CLI summary and the checks.
struct RunReport {
    uint64_t recordedFrames = 0;
    uint64_t recordedHardwareFrames = 0; // read back from set_image images
    uint64_t contextResets = 0;          // context_reset calls
    uint64_t coreSubmits = 0;            // the core's vkQueueSubmit calls
    uint64_t lockViolations = 0;
    uint64_t hiddenGpuCalls = 0; // presentation calls or hardware frames in frames with video disabled
    uint64_t hiddenSubmits = 0;  // command buffer submits in frames with video disabled (the core's VDP2 work)
    uint64_t maxRunSubmits = 0;  // most command buffer submits in one retro_run (must stay at most 1; sync ones aside)
    SubmitWaitStats submitWaits; // the core's submits and waits by kind
    uint64_t serializeCalls = 0;
    double serializeSeconds = 0, maxSerializeSeconds = 0, unserializeSeconds = 0;
    uint64_t unreadableFrames = 0;
    bool validation = false;
    uint32_t validationErrors = 0;
    uint64_t secondaryFrames = 0;          // run-ahead: frames the second instance ran
    uint64_t secondaryHardwareFrames = 0;  // run-ahead: must stay 0
    bool secondaryHadContext = false;      // run-ahead: must stay false
    uint64_t secondaryDeclines = 0;        // run-ahead: the second instance's retro_load_game failed (held context)
    double recordSeconds = 0;   // wall time of the recorded frames' retro_run calls (sink time included)
    double sinkSeconds = 0;     // of which in FrameSink::OnFrame (hash, PPM)
    double readbackSeconds = 0; // of which in the host's set_image readback (Vulkan)
    uint64_t systemAvInfoCalls = 0; // SET_SYSTEM_AV_INFO (a frontend may reinit its video driver)
    uint64_t geometryCalls = 0;     // SET_GEOMETRY
    std::vector<ProbeFrame> probeFrames; // --probe: the VDP2 frames that ended while recording
    std::vector<Vdp1ProbeFrame> vdp1ProbeFrames; // --probe: the recorded retro_run calls' VDP1 counters
    std::vector<double> frameGpuMicros;          // --probe on OpenGL: the shown frames' GPU times collected (us)
    std::vector<std::string> passNames;          // --probe-passes: the pass kinds of the core's lines
    std::vector<PassFrame> passFrames;           // --probe-passes: the VDP2 frames that ended while recording
    // --opengl (gl_provider.hpp): context_reset calls without a context_destroy before them (--reset-context-at), the
    // core's GL calls and the checks on them, and the debug output
    uint64_t contextLosses = 0;
    bool glDebugOutput = false;
    uint64_t glDebugErrors = 0;
    uint64_t glRunCalls = 0;
    uint64_t glContextCalls = 0;
    uint64_t glSerializeCalls = 0; // the allowed ones in retro_serialize (GlCallStats::serializeCalls)
    uint64_t glSerializeWaits = 0;
    uint64_t glSerializeMaps = 0;
    uint64_t glOutsideCalls = 0;
    uint64_t glHiddenDraws = 0;
    uint64_t glHiddenFramebufferBinds = 0;
    uint64_t glUnwrappedFunctions = 0;
    uint64_t glFakedOutCalls = 0; // GL 4.x calls under an older fake version
    uint64_t glHiddenFramesWithoutWork = 0; // frames with video disabled and no compute dispatch of the core
    std::vector<std::string> problems; // anything that fails the run
};

// Loads a core and drives it. At most two instances at a time (the run-ahead simulation's second one); each
// needs its own copy of the library, as RetroArch makes for run-ahead.
class LibretroHost {
public:
    LibretroHost();
    ~LibretroHost();
    LibretroHost(const LibretroHost&) = delete;
    LibretroHost& operator=(const LibretroHost&) = delete;

    // Loads the library, retro_set_environment/retro_init and the content, then (Vulkan, OpenGL) creates the context
    // and calls context_reset. Returns false (and logs why) on failure. Throws VulkanUnavailable for --vulkan without
    // a usable device, GlUnavailable for --opengl without a GL 4.3 core context.
    bool Load(const HostConfig& config, const std::string& systemDir, const std::string& saveDir);
    // context_destroy, retro_unload_game, destroy_device, retro_deinit, unloads the library. Safe to call twice.
    void Unload();

    // Runs one frame. Frames the core displays go to `sink` while it is non-null.
    bool RunFrame(FrameSink* sink);

    // --autosave-every: RetroArch's autosave of the kept SAVE_RAM pointer (writes the .srm if the buffer changed).
    void Autosave(int frame);

    // A video driver reinit: context_destroy, a new device through the negotiation interface (OpenGL: a new context),
    // context_reset.
    bool ResetContext();
    // --reset-context-at (OpenGL): the context lost, a new one and context_reset without context_destroy first.
    bool LoseContext();

    // retro_serialize / retro_unserialize.
    bool Serialize(std::vector<uint8_t>& state);
    bool Unserialize(const std::vector<uint8_t>& state);

    // retro_get_memory_data / retro_get_memory_size (RETRO_MEMORY_*).
    uint8_t* MemoryData(unsigned id, size_t& size) const;
    // The descriptors of the last SET_MEMORY_MAPS, and the last SET_SUPPORT_ACHIEVEMENTS value.
    const std::vector<retro_memory_descriptor>& MemoryMap() const { return m_memoryMap; }
    bool AchievementsSupported() const { return m_achievements; }
    // --dump-view-at / --write-view-at: false (a problem is recorded) if the range is outside the memory.
    bool DumpView(int frame, size_t offset, size_t length);
    bool WriteView(int frame, size_t offset, const std::vector<uint8_t>& bytes);
    // --dump-ram-at: false (a problem is recorded) if the range is not inside Work RAM Low or High.
    bool DumpRam(int frame, uint32_t address, size_t length);

    // Number of video_refresh calls that delivered pixels / no new frame (NULL data) / a frame we cannot read.
    uint64_t DisplayedFrames() const { return m_displayed; }
    uint64_t DuplicateFrames() const { return m_duplicate; }
    uint64_t UnreadableFrames() const { return m_unreadable; }
    uint64_t HardwareFrames() const { return m_hardwareFrames; }
    double ReadbackSeconds() const { return m_readbackSeconds; }
    // --fail-alloc-above: the core's allocations refused (complete after Unload).
    uint64_t FailedAllocations() const;
    // With --vulkan or --opengl: the peak of the core's live device memory and its successful allocations (complete
    // after Unload).
    uint64_t CoreMemoryPeak() const;
    // The core's live device memory now (0 after Unload).
    uint64_t CoreMemoryLive() const;
    uint64_t CoreMemoryAllocations() const;
    // With --vulkan: the compute pipelines the core created (complete after Unload).
    uint64_t ComputePipelines() const;
    bool HadContext() const { return m_contextResets > 0; }
    // retro_unserialize calls that reused the state just saved (CoreWrapper::GetReusedStateLoads; the core logs it at
    // retro_unload_game, so complete after Unload).
    uint64_t ReusedStateLoads() const { return m_reusedStateLoads; }

    // Adds this instance's counters and problems (Vulkan ones too; complete after Unload).
    void FillReport(RunReport& report) const;

    // What the core last reported through SET_GEOMETRY / SET_SYSTEM_AV_INFO.
    const retro_system_av_info& AvInfo() const { return m_avInfo; }
    const retro_game_geometry& Geometry() const { return m_geometry; }

    // Value of GET_AUDIO_VIDEO_ENABLE (RETRO_AV_ENABLE_* flags); the core sees it on its next query.
    void SetAvEnable(int flags) { m_avEnable = flags; }

    // A "VDP2 probe:" log line (--probe); kept only while recording. False if it does not parse.
    bool ProbeLine(const char* text);
    // A "VDP1 probe:" log line (--probe); kept only while recording. False if it does not parse.
    bool Vdp1ProbeLine(const char* text);
    // An "OpenGL probe: frame_gpu_us" log line (--probe on OpenGL: GlOutput's frame GPU time); kept only while
    // recording. False if it does not parse.
    bool FrameGpuLine(const char* text);
    // A "GPU passes:" log line (--probe-passes); kept only while recording. False if it does not parse.
    bool PassLine(const char* text);
    // A core log line; follows "Internal resolution: frames at Nx" (HostFrame::scale).
    void CoreLogLine(const char* text);

    // --set-option-at: a live option change, reported by the next GET_VARIABLE_UPDATE.
    void SetOption(const std::string& key, const std::string& value);

    // --input-pattern: the frame index (counting warmup frames from 0) whose scripted input every instance reads from
    // now on (shared by all instances, as the frontend's input is).
    static void SetInputFrame(int frame);

private:
    struct Api;

    template <int Slot>
    static bool RETRO_CALLCONV EnvironmentThunk(unsigned cmd, void* data);
    template <int Slot>
    static void RETRO_CALLCONV VideoThunk(const void* data, unsigned width, unsigned height, size_t pitch);
    static void RETRO_CALLCONV AudioSampleThunk(int16_t left, int16_t right);
    static size_t RETRO_CALLCONV AudioBatchThunk(const int16_t* data, size_t frames);
    static void RETRO_CALLCONV InputPollThunk();
    static int16_t RETRO_CALLCONV InputStateThunk(unsigned port, unsigned device, unsigned index, unsigned id);

    bool Environment(unsigned cmd, void* data);
    void Video(const void* data, unsigned width, unsigned height, size_t pitch);
    void LogUnsupportedOnce(unsigned cmd);
    void StoreOptionDefaults(const retro_core_options_v2& options);
    bool StartContext();
    // context_reset / context_destroy, attributed to the context callbacks (the providers' checks).
    void CallContextReset();
    void CallContextDestroy();
    // Sets the call into the core the providers attribute GPU work to; returns the previous one.
    CorePhase SetPhase(CorePhase phase);
    void Problem(const std::string& text);
    // --defer-image-read: reads (and delivers) the oldest deferred frames until at most `keep` are left.
    void ProcessDeferred(size_t keep);
    void DeliverFrame(HostFrame&& frame, FrameSink* sink, bool hardware);

    std::unique_ptr<Api> m_api;
    int m_slot = -1;
    bool m_coreInitialized = false;
    bool m_contentLoaded = false;

#ifdef BRIMIR_VULKAN
    // Vulkan host. The provider calls into the core (destroy_device), so it goes after retro_deinit and before
    // the library is unloaded.
    std::unique_ptr<VulkanProvider> m_vulkan;
    using DeferredImage = VulkanProvider::DeferredImage;
#else
    struct DeferredImage {}; // --defer-image-read is Vulkan's
#endif
#ifdef BRIMIR_OPENGL
    // OpenGL host. Destroyed with the Vulkan provider (after retro_deinit).
    std::unique_ptr<GlProvider> m_gl;
#endif
    bool m_refuseHw = false;
    bool m_preferGl = false;
    bool m_preferVulkan = false;
    bool m_secondInstance = false;
    bool m_secondInstanceOnVulkan = false;
    bool m_secondInstanceOnGl = false;
    bool m_loadGameFailed = false; // retro_load_game returned false (a second instance is still unloaded)
    int m_growMaskAt = -1;
    HostFrame m_lastFrame; // repeated for video_refresh(NULL)
    struct DeferredFrame {
        DeferredImage image;
        bool dupe = false;  // video_refresh(NULL): repeat the frame before it
        FrameSink* sink = nullptr; // where it goes (null during warmup and hidden frames)
        uint32_t scale = 0;
    };
    std::vector<DeferredFrame> m_deferred; // oldest first
    DeferredImage m_lastCaptured; // the image a dupe repeats (read again, not copied)
    uint32_t m_lastCapturedScale = 0;
    bool m_haveCaptured = false;
    int m_deferImageRead = 0;
    int m_resetInRun = -1;
    bool m_resetInRunPending = false;
    int m_resetInPresent = -1;
    bool m_resetInPresentPending = false;
    int m_frameIndex = 0;
    bool m_hwAccepted = false;
    retro_hw_render_callback m_hwRender{};
    const retro_hw_render_context_negotiation_interface* m_negotiation = nullptr;
    bool m_contextLive = false;
    uint64_t m_contextResets = 0;
    // retro_serialize (with retro_serialize_size) and retro_unserialize wall time
    uint64_t m_serializeCalls = 0;
    double m_serializeSeconds = 0;
    double m_maxSerializeSeconds = 0;
    double m_unserializeSeconds = 0;
    uint64_t m_hardwareFrames = 0;
    uint64_t m_recordedFrames = 0;
    uint64_t m_recordedHardware = 0;
    uint64_t m_hiddenFrames = 0;
    // Copied from the provider before it is destroyed.
    uint64_t m_coreSubmits = 0;
    uint64_t m_lockViolations = 0;
    uint64_t m_hiddenGpuCalls = 0;
    uint64_t m_hiddenSubmits = 0;
    uint64_t m_maxRunSubmits = 0;
    SubmitWaitStats m_submitWaits;
    uint64_t m_failedAllocations = 0;
    uint64_t m_computePipelines = 0;
    uint64_t m_coreMemoryPeak = 0;
    uint64_t m_coreMemoryAllocations = 0;
    bool m_validation = false;
    uint32_t m_validationErrors = 0;
    // Copied from the OpenGL provider before it is destroyed.
    uint64_t m_contextLosses = 0;
    bool m_glDebugOutput = false;
    uint64_t m_glDebugErrors = 0;
    uint64_t m_glRunCalls = 0;
    uint64_t m_glContextCalls = 0;
    uint64_t m_glSerializeCalls = 0;
    uint64_t m_glSerializeWaits = 0;
    uint64_t m_glSerializeMaps = 0;
    uint64_t m_glOutsideCalls = 0;
    uint64_t m_glHiddenDraws = 0;
    uint64_t m_glHiddenFramebufferBinds = 0;
    uint64_t m_glUnwrappedFunctions = 0;
    uint64_t m_glFakedOutCalls = 0;
    uint64_t m_glHiddenFramesWithoutWork = 0;
    std::vector<std::string> m_problems;

    std::string m_systemDir;
    std::string m_saveDir;
    std::filesystem::path m_srmPath; // --save-dir: the frontend's .srm (empty: no .srm handling)
    const uint8_t* m_autosaveData = nullptr; // --autosave-every: the SAVE_RAM pointer kept after retro_load_game
    std::vector<uint8_t> m_autosaveCopy;      // ... and the autosave's copy of the buffer
    uint64_t m_autosaveWrites = 0;
    bool WriteSrm(const uint8_t* data, size_t size);
    std::map<std::string, std::string> m_defaults;  // from SET_CORE_OPTIONS_V2
    std::map<std::string, std::string> m_overrides; // --option, --set-option-at
    bool m_optionsUpdated = false;                  // GET_VARIABLE_UPDATE reports true once
    uint32_t m_frameScale = 0;                      // "Internal resolution: frames at Nx"
    uint64_t m_reusedStateLoads = 0;                // "Save states: N loads reused the state just saved"
    uint64_t m_systemAvInfoCalls = 0;
    bool m_inRun = false; // inside retro_run (libretro.h allows SET_SYSTEM_AV_INFO only there)
    uint64_t m_geometryCalls = 0;
    uint64_t m_messages = 0; // RETRO_ENVIRONMENT_SET_MESSAGE calls ("vkhost: messages: N" at unload)
    std::set<unsigned> m_unsupportedLogged;
    bool m_verbose = false;
    std::vector<retro_memory_descriptor> m_memoryMap;
    bool m_achievements = false;
    bool m_memoryMapLogged = false;

    retro_pixel_format m_pixelFormat = RETRO_PIXEL_FORMAT_0RGB1555;
    retro_system_av_info m_avInfo{};
    retro_game_geometry m_geometry{};
    int m_avEnable = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;

    FrameSink* m_sink = nullptr;
    uint64_t m_displayed = 0;
    uint64_t m_duplicate = 0;
    uint64_t m_unreadable = 0;
    double m_readbackSeconds = 0;
    std::vector<ProbeFrame> m_probeFrames;
    std::vector<Vdp1ProbeFrame> m_vdp1ProbeFrames;
    std::vector<double> m_frameGpuMicros;
    std::vector<std::string> m_passNames;
    std::vector<PassFrame> m_passFrames;
};

// Loads the core per `config`, runs `warmup` unrecorded frames then `frames` recorded ones, and returns the recorded
// frames (one HostFrame per displayed frame). Throws std::runtime_error on setup failure (VulkanUnavailable when
// --vulkan has no device, GlUnavailable when --opengl has no context). `report` (optional) receives the run's counters
// and problems.
std::vector<HostFrame> RunCore(const HostConfig& config, RunReport* report = nullptr);
// Same, delivering the frames to `sink` instead of keeping them.
RunReport RunCore(const HostConfig& config, FrameSink& sink);

} // namespace vkhost
