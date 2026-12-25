#pragma once

/**
@file
@brief VDP1 and VDP2 implementation.
*/

#include "vdp_configs.hpp"
#include "vdp_state.hpp"

#include "vdp_callbacks.hpp"
#include "vdp_internal_callbacks.hpp"

#include "vdp_devlog.hpp"

#include <ymir/core/configuration.hpp>
#include <ymir/core/scheduler.hpp>
#include <ymir/sys/bus.hpp>
#include <ymir/sys/system.hpp>

#include <ymir/savestate/savestate_brimir.hpp>
#include <ymir/savestate/savestate_vdp.hpp>

#include <ymir/hw/smpc/smpc_internal_callbacks.hpp>

#include <ymir/hw/hw_defs.hpp>

#include "renderer/vdp_renderer.hpp"

#include <ymir/util/bit_ops.hpp>
#include <ymir/util/data_ops.hpp>
#include <ymir/util/event.hpp>
#include <ymir/util/inline.hpp>
#include <ymir/util/unreachable.hpp>

#include <blockingconcurrentqueue.h>

#include <array>
#include <functional> // Brimir: ExternalRendererFactory
#include <iosfwd>
#include <memory>
#include <span>
#include <thread>
#include <utility>

namespace ymir::sh2 {

class VertexTracker; // Brimir: vertex_tracker.hpp

} // namespace ymir::sh2

namespace ymir::vdp {

// Contains both VDP1 and VDP2
class VDP {
public:
    VDP(core::Scheduler &scheduler, core::Configuration &config);
    ~VDP();

    void Reset(bool hard);

    void MapCallbacks(CBHBlankStateChange cbHBlankStateChange, CBVBlankStateChange cbVBlankStateChange,
                      CBTriggerEvent cbSpriteDrawEnd, CBTriggerEvent cbOptimizedINTBACKRead,
                      CBTriggerEvent cbSMPCVBlankIN) {
        m_cbHBlankStateChange = cbHBlankStateChange;
        m_cbVBlankStateChange = cbVBlankStateChange;
        m_cbTriggerSpriteDrawEnd = cbSpriteDrawEnd;
        m_cbTriggerOptimizedINTBACKRead = cbOptimizedINTBACKRead;
        m_cbTriggerSMPCVBlankIN = cbSMPCVBlankIN;
    }

    void MapMemory(sys::SH2Bus &bus);

    // TODO: replace with scheduler events
    void Advance(uint64 cycles);

    /// @brief Retrieves the current VDP2 vertical phase.
    /// @return the current VDP2 vertical phase
    VerticalPhase GetVerticalPhase() const {
        return m_state.VPhase;
    }

    /// @brief Retrieves the current VDP2 horizontal phase.
    /// @return the current VDP2 horizontal phase
    HorizontalPhase GetHorizontalPhase() const {
        return m_state.HPhase;
    }

    // -------------------------------------------------------------------------
    // Configuration

    /// @brief Configures the software renderer frame callback to use whenever the software renderer is in use.
    ///
    /// @param[in] callback the callback to register
    void SetSoftwareRenderCallback(CBSoftwareFrameComplete callback) {
        if (auto *swRenderer = m_renderer->As<VDPRendererType::Software>()) {
            // Apply directly to renderer
            swRenderer->SwCallbacks.FrameComplete = callback;
        } else {
            // Remember for next instantiation.
            m_swRendererCallbacks.FrameComplete = callback;
        }
    }

    /// @brief Retrieves a reference to the current VDP renderer.
    /// @return a reference to the current VDP renderer instance, guaranteed to be valid
    IVDPRenderer &GetRenderer() {
        assert(m_renderer.get() != nullptr); // should always be valid
        return *m_renderer;
    }

    /// @brief Retrieves a reference to the current VDP renderer.
    /// @return a reference to the current VDP renderer instance, guaranteed to be valid
    const IVDPRenderer &GetRenderer() const {
        return const_cast<VDP *>(this)->GetRenderer();
    }

    /// @brief If the current renderer has the specified `VDPRendererType`, returns a pointer to it cast to the
    /// corresponding concrete type. Returns `nullptr` otherwise.
    ///
    /// @tparam type the type to cast as
    /// @return a pointer to the instance cast to the concrete type corresponding to the given `VDPRendererType`, or
    /// `nullptr` if this renderer's type doesn't match.
    template <VDPRendererType type>
    FORCE_INLINE typename detail::VDPRendererType_t<type> *GetRendererAs() {
        return m_renderer->As<type>();
    }

    /// @brief If the current renderer has the specified `VDPRendererType`, returns a pointer to it cast to the
    /// corresponding concrete type. Returns `nullptr` otherwise.
    ///
    /// @tparam type the type to cast as
    /// @return a pointer to the instance cast to the concrete type corresponding to the given `VDPRendererType`, or
    /// `nullptr` if this renderer's type doesn't match.
    template <VDPRendererType type>
    FORCE_INLINE typename detail::VDPRendererType_t<type> *GetRendererAs() const {
        return const_cast<VDP *>(this)->GetRendererAs<type>();
    }

    /// @brief Switches to the null renderer.
    /// @return a pointer to the renderer, or `nullptr` if it failed to instantiate
    NullVDPRenderer *UseNullRenderer() {
        return UseRenderer<NullVDPRenderer>();
    }

    /// @brief Switches to the software renderer.
    /// @return a pointer to the renderer, or `nullptr` if it failed to instantiate
    SoftwareVDPRenderer *UseSoftwareRenderer() {
        auto *renderer = UseRenderer<SoftwareVDPRenderer>(m_state, vdp2DebugRenderOptions, vdp2AccessPatternsConfig);
        if (renderer != nullptr) {
            renderer->EnableThreadedVDP1(m_config.video.threadedVDP1);
            renderer->EnableThreadedVDP2(m_config.video.threadedVDP2);
            renderer->EnableThreadedDeinterlacer(m_config.video.threadedDeinterlacer);
        }
        return renderer;
    }

    // Brimir: creates a renderer outside src/core. Receives the VDP state and the debug/access-pattern configs the
    // built-in renderers get. Runs after the old renderer has been drained (`PreSaveStateSync()`), so it may read the
    // state. Derived or bulk state uploads belong in the renderer's `PostLoadStateSync()` (called on install and after
    // every state load), not in its constructor. Built-in renderers' constructors must not read the state either:
    // `UseRenderer<T>` constructs the renderer before draining the old one.
    using ExternalRendererFactory = std::function<std::unique_ptr<IVDPRenderer>(
        VDPState &state, config::VDP2DebugRender &vdp2DebugRenderOptions,
        const config::VDP2AccessPatternsConfig &vdp2AccessPatternsConfig)>;

    /// @brief Brimir: switches to a renderer created outside src/core by `factory`.
    /// Call on the emulator thread, between frames. The current renderer is drained (`PreSaveStateSync()`) before
    /// `factory` is called.
    /// @param[in] factory creates the renderer
    /// @return a pointer to the installed renderer, or `nullptr` (current renderer kept) if `factory` is empty or
    /// returned `nullptr` or an invalid renderer
    IVDPRenderer *UseExternalRenderer(const ExternalRendererFactory &factory);

    /// @brief Retrieves the enhancements configured for this VDP instance.
    /// @return the current enhancements configuration
    const config::Enhancements &GetEnhancements() const {
        return m_enhancements;
    }

    /// @brief Applies the graphics enhancements configuration to this VDP instance.
    /// @param[in] enhancements the enhancements configuration to apply
    void SetEnhancements(const config::Enhancements &enhancements) {
        m_enhancements = enhancements;
        m_renderer->ConfigureEnhancements(enhancements);
    }

    /// @brief Modifies the graphics enhancements configuration in this VDP instance.
    /// @tparam TFnConfig the configuration function type, which must be an invocable object accepting a
    /// `config::Enhancements &`
    /// @param[in] fnConfig the configuration function, which can modify the given enhancements object
    template <typename TFnConfig>
        requires std::is_invocable_v<TFnConfig, config::Enhancements &>
    void ModifyEnhancements(TFnConfig &&fnConfig) {
        fnConfig(m_enhancements);
        m_renderer->ConfigureEnhancements(m_enhancements);
    }

    // Enable or disable VDP1 drawing stall on VRAM writes.
    void SetStallVDP1OnVRAMWrites(bool enable) {
        m_stallVDP1OnVRAMWrites = enable;
    }

    bool IsStallVDP1OnVRAMWrites() const {
        return m_stallVDP1OnVRAMWrites;
    }

    // Enable or disable VDP1 slowdown.
    void SetSlowVDP1(bool enable) {
        m_VDP1CyclesShift = enable ? 0 : 2;
    }

    bool IsSlowVDP1() const {
        return m_VDP1CyclesShift == 0;
    }

    // Enable or disable VDP1 command processing skip if the first 0x400 bytes are zeros.
    void SetSkipEmptyVDP1CommandTable(bool enable) {
        m_skipEmptyVDP1Table = enable;
    }

    bool IsSkipEmptyVDP1CommandTableVDP1() const {
        return m_skipEmptyVDP1Table;
    }

    // Introduce a small amount of jitter to latched Virtua Gun coordinates.
    //
    // Death Crimson is the only known game that detects perfectly stable shots as reloads. Enabling this option
    // introduces a small amount of jitter to gun coordinates to make the game recognize on-screen shots as such.
    void SetVirtuaGunJitter(bool enable) {
        m_virtuaGunJitter = enable;
    }

    bool IsVirtuaGunJitterEnabled() const {
        return m_virtuaGunJitter;
    }

    // -------------------------------------------------------------------------
    // Memory dumps

    void DumpVDP1VRAM(std::ostream &out) const;
    void DumpVDP2VRAM(std::ostream &out) const;
    void DumpVDP2CRAM(std::ostream &out) const;

    // Dumps draw framebuffer followed by display framebuffer.
    // If transparent mesh rendering is enabled, also dumps the transparent mesh framebuffer in the same order.
    void DumpVDP1Framebuffers(std::ostream &out) const;

    // -------------------------------------------------------------------------
    // VDP1 framebuffer access

    std::span<const uint8> VDP1GetDisplayFramebuffer() const {
        return m_state.mem1.FBRAM[m_state.fbIndex.display];
    }

    std::span<const uint8> VDP1GetDrawFramebuffer() const {
        return m_state.mem1.FBRAM[m_state.fbIndex.draw];
    }

    // -------------------------------------------------------------------------
    // Save states

    void SaveState(savestate::VDPSaveState &state) const;
    [[nodiscard]] bool ValidateState(const savestate::VDPSaveState &state) const;
    // Brimir: `ext` (state upstream omits, savestate_brimir.hpp) is applied when given; null keeps the upstream
    // behaviour (states from older Brimir versions).
    void LoadState(const savestate::VDPSaveState &state, const savestate::BrimirSaveState *ext = nullptr);
    // Brimir: fills the VDP and VDP renderer parts of the save state extension (after SaveState)
    void SaveBrimirState(savestate::BrimirSaveState &ext) const;

private:
    // Brimir: the VDP part of SaveBrimirState (also read by Probe::GetBrimirState)
    void SaveBrimirVDPState(savestate::BrimirSaveState::VDP &ext) const;

    VDPState m_state;

    core::Configuration &m_config;

    bool m_virtuaGunJitter = false;
    uint32 m_virtuaGunLastJitterX = 0u;
    uint32 m_virtuaGunLastJitterY = 0u;
    // Brimir: the jitter's random numbers (xorshift32, never zero) instead of the global rand(), so that they are
    // emulation state: saved in BrimirSaveState::VirtuaGun with the last jitter values, reset by a hard reset.
    static constexpr uint32 kVirtuaGunJitterSeed = 0x2545F491u;
    uint32 m_virtuaGunJitterState = kVirtuaGunJitterSeed;

    std::unique_ptr<IVDPRenderer> m_renderer;

    /// @brief Attempts to replaces the renderer with an instance of the given renderer.
    ///
    /// This method copies over the callbacks from the current to the new renderer, including software renderer
    /// callbacks via `m_swRendererCallbacks`. This is for convenience, as it allows the frontend to configure these
    /// callbacks only once to be reused across all renderers.
    ///
    /// The callbacks are stored directly in the renderers for performance.
    ///
    /// This method also configures the enhancements on the new renderer.
    ///
    /// Returns `nullptr` if the renderer fails to instantiate.
    ///
    /// @tparam T the renderer types
    /// @tparam ...Args argument types for the constructor
    /// @param[in] ...args arguments for the constructor
    /// @return a pointer to the newly created renderer, or `nullptr` it if failed to instantiate
    template <typename T, typename... Args>
        requires std::derived_from<T, IVDPRenderer>
    T *UseRenderer(Args &&...args) {
        // Brimir: shares the install steps with UseExternalRenderer
        return static_cast<T *>(InstallRenderer(std::make_unique<T>(std::forward<Args>(args)...)));
    }

    /// @brief Brimir: installs `renderer` in place of the current one, unless it is `nullptr` or invalid.
    ///
    /// Syncs the current renderer (draining a threaded renderer's queues), carries over the callbacks, applies the
    /// enhancements, resolution and field, then calls `PostLoadStateSync()` on the new renderer so it builds its
    /// derived state (such as the software renderer's CRAM colour cache) from the current VDP state.
    ///
    /// @param[in] renderer the renderer to install
    /// @return a pointer to the installed renderer, or `nullptr` if `renderer` was `nullptr` or invalid
    IVDPRenderer *InstallRenderer(std::unique_ptr<IVDPRenderer> renderer);

    CBHBlankStateChange m_cbHBlankStateChange;
    CBVBlankStateChange m_cbVBlankStateChange;
    CBTriggerEvent m_cbTriggerSpriteDrawEnd;
    CBTriggerEvent m_cbTriggerOptimizedINTBACKRead;
    CBTriggerEvent m_cbTriggerSMPCVBlankIN;

    core::Scheduler &m_scheduler;
    core::EventID m_phaseUpdateEvent;

    static void OnPhaseUpdateEvent(core::EventContext &eventContext, void *userContext);

    using VideoStandard = core::config::sys::VideoStandard;
    void SetVideoStandard(VideoStandard videoStandard);

    // -------------------------------------------------------------------------
    // Configuration

    // Current enhancements configuration.
    config::Enhancements m_enhancements;

    /// @brief The current software renderer callbacks configuration.
    SoftwareRendererCallbacks m_swRendererCallbacks;

    // -------------------------------------------------------------------------
    // VDP1 memory/register access

    template <mem_primitive_16 T>
    T VDP1ReadVRAM(uint32 address) const;

    template <mem_primitive_16 T>
    void VDP1WriteVRAM(uint32 address, T value);

    template <mem_primitive_16 T, bool peek>
    T VDP1ReadFB(uint32 address) const;

    template <mem_primitive_16 T>
    void VDP1WriteFB(uint32 address, T value);

    template <bool peek>
    uint16 VDP1ReadReg(uint32 address) const;

    template <bool poke>
    void VDP1WriteReg(uint32 address, uint16 value);

    // -------------------------------------------------------------------------
    // VDP2 memory/register access

    template <mem_primitive_16 T>
    T VDP2ReadVRAM(uint32 address) const;

    template <mem_primitive_16 T>
    void VDP2WriteVRAM(uint32 address, T value);

    template <mem_primitive_16 T, bool peek>
    T VDP2ReadCRAM(uint32 address) const;

    template <mem_primitive_16 T, bool poke>
    void VDP2WriteCRAM(uint32 address, T value);

    template <bool peek>
    uint16 VDP2ReadReg(uint32 address) const;

    template <bool poke>
    void VDP2WriteReg(uint32 address, uint16 value);

    // -------------------------------------------------------------------------

    FORCE_INLINE uint32 MapCRAMAddress(uint32 address) const {
        return kVDP2CRAMAddressMapping[m_state.regs2.vramControl.colorRAMMode >> 1][address & 0xFFF];
    }

    // -------------------------------------------------------------------------
    // Timings and signals

    // Display resolution (derived from TVMODE)
    uint32 m_HRes; // Horizontal display resolution
    uint32 m_VRes; // Vertical display resolution
    bool m_exclusiveMonitor;

    // Display timings
    std::array<uint32, 4> m_HTimings;                // [phase]
    std::array<std::array<uint32, 6>, 2> m_VTimings; // [even/odd][phase]
    uint32 m_VTimingField;
    uint16 m_VCounterSkip;
    uint16 m_appliedTVMD = 0;  // Brimir: TVMD the timings above were derived from (saved in BrimirSaveState)
    bool m_appliedPAL = false; // Brimir: TVSTAT.PAL they were derived with
    uint64 m_VBlankEraseCyclesPerLine;        // cycles per line for VBlank erase
    std::array<uint64, 2> m_VBlankEraseLines; // [even/odd] lines in VBlank erase

    // Moves to the next phase.
    void UpdatePhase();

    // Returns the number of cycles between the current and the next phase.
    uint64 GetPhaseCycles() const;

    // Updates the display resolution and timings based on TVMODE if it is dirty
    //
    // `verbose` enables dev logging
    template <bool verbose>
    void UpdateResolution();

    void IncrementVCounter();

    // Phase handlers
    void BeginHPhaseActiveDisplay();
    void BeginHPhaseRightBorder();
    void BeginHPhaseSync();
    void BeginHPhaseLeftBorder();

    void BeginVPhaseActiveDisplay();
    void BeginVPhaseBottomBorder();
    void BeginVPhaseBlankingAndSync();
    void BeginVPhaseVCounterSkip();
    void BeginVPhaseTopBorder();
    void BeginVPhaseLastLine();

    // -------------------------------------------------------------------------
    // VDP1 state

    struct VDP1ControlState {
        VDP1ControlState() {
            Reset();
        }

        void Reset() {
            drawing = false;
            doDisplayErase = false;
            doVBlankErase = false;
            spilloverCycles = 0;

            lastJumpAddress = 0xFFFFFFFF;
            // Brimir: upstream left these uninitialized. VDP1BeginFrame sets them, but a state saved during a draw
            // (drawing set; upstream states do not hold them) loaded into a fresh system read the garbage: a nonzero
            // inInfiniteLoop stopped the VDP1 (seen on Linux). They are also saved in the Brimir extension.
            loopCount = 0;
            inInfiniteLoop = false;
        }

        // Is the VDP1 currently drawing?
        bool drawing;

        bool doDisplayErase; // Erase scheduled for display period
        bool doVBlankErase;  // Erase scheduled for VBlank period

        // Command processing cycles spilled over from previous executions.
        // Deducted from future executions to compensate for overshooting the target cycle count.
        uint64 spilloverCycles;

        // Infinite loop detection
        uint32 lastJumpAddress; // target address of the last Jump To command
        uint32 loopCount;       // number of jumps taken to the same address
        bool inInfiniteLoop;    // found infinite loop
    } m_VDP1CtlState;

    // Hacky VDP1 command execution timing penalty accrued from external writes to VRAM
    // TODO: count pulled out of thin air
    static constexpr uint64 kVDP1TimingPenaltyPerWrite = 22;
    uint64 m_VDP1TimingPenaltyCycles; // accumulated cycle penalty
    bool m_stallVDP1OnVRAMWrites = false;
    bool m_skipEmptyVDP1Table = false; // skip processing empty tables (first 0x400 bytes in VDP1 VRAM == 0x00)
    uint64 m_VDP1CyclesShift = 2;

    // Brimir: the system clipping area the command timing uses, set when the VDP processes a Set System Clipping
    // command. Upstream reads VDPState::state1, which the renderer writes: the threaded software VDP1 render thread
    // (also the software VDP1 inside the Vulkan renderer) when it gets to the queued command (a race); the Vulkan
    // renderer's GPU VDP1 front on the emulator thread, in command order (not racy); the null renderer never. Reset
    // with state1 on a hard reset, taken from the state's vdp1State on a load.
    struct VDP1TimingClip {
        uint16 sysClipH = kVDP1DefaultFBSizeH;
        uint16 sysClipV = kVDP1DefaultFBSizeV;
    } m_VDP1TimingClip;

    void VDP1SwapFramebuffer();
    void VDP1BeginFrame();
    void VDP1EndFrame();
    uint64 VDP1ProcessCommand();
    uint64 VDP1CalcCommandTiming(uint32 cmdAddress, VDP1Command::Control control);

    // -------------------------------------------------------------------------
    // Callbacks

private:
    void ExternalLatch(uint16 x, uint16 y);

public:
    const smpc::CBExternalLatch CbExternalLatch = util::MakeClassMemberRequiredCallback<&VDP::ExternalLatch>(this);

public:
    // -------------------------------------------------------------------------
    // Debugger

    // Enables or disables a layer.
    // Useful for debugging and troubleshooting.
    void SetLayerEnabled(Layer layer, bool enabled);

    // Detemrines if a layer is forcibly disabled.
    bool IsLayerEnabled(Layer layer) const;

    config::VDP2DebugRender vdp2DebugRenderOptions;
    config::VDP2AccessPatternsConfig vdp2AccessPatternsConfig;

    class Probe {
    public:
        explicit Probe(VDP &vdp);

        [[nodiscard]] Dimensions GetResolution() const;
        [[nodiscard]] InterlaceMode GetInterlaceMode() const;

        [[nodiscard]] const VDP1Regs &GetVDP1Regs() const;
        [[nodiscard]] const VDP2Regs &GetVDP2Regs() const;
        [[nodiscard]] const VDP1State &GetVDP1State() const;
        // Brimir: the state BrimirSaveState::VDP holds, for tests
        [[nodiscard]] savestate::BrimirSaveState::VDP GetBrimirState() const;
        [[nodiscard]] const VDP2State &GetVDP2State() const;

        [[nodiscard]] uint16 GetLatchedEraseWriteValue() const;
        [[nodiscard]] uint16 GetLatchedEraseX1() const;
        [[nodiscard]] uint16 GetLatchedEraseY1() const;
        [[nodiscard]] uint16 GetLatchedEraseX3() const;
        [[nodiscard]] uint16 GetLatchedEraseY3() const;

        template <mem_primitive T>
        void VDP1WriteVRAM(uint32 address, T value);

        void VDP1WriteReg(uint32 address, uint16 value);

        Color555 VDP2GetCRAMColor555(uint32 index) const;
        Color888 VDP2GetCRAMColor888(uint32 index) const;
        void VDP2SetCRAMColor555(uint32 index, Color555 color);
        void VDP2SetCRAMColor888(uint32 index, Color888 color);
        uint8 VDP2GetCRAMMode() const;

    private:
        VDP &m_vdp;
    };

    Probe &GetProbe() {
        return m_probe;
    }

    const Probe &GetProbe() const {
        return m_probe;
    }

private:
    Probe m_probe{*this};

    // Brimir: vertex tracker (see src/core/BRIMIR_FORK.md)
    sh2::VertexTracker *m_vertexTracker = nullptr;

public:
    /// @brief Tells the tracker when the VDP1 starts drawing, and what (for its corner log). Pass nullptr to stop.
    void SetVertexTracker(sh2::VertexTracker *tracker) {
        m_vertexTracker = tracker;
    }
};

} // namespace ymir::vdp
