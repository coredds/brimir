// Brimir - brimir_vkhost: headless libretro host
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// What the host's context providers share (vulkan_provider.hpp with BRIMIR_VULKAN, gl_provider.hpp with BRIMIR_OPENGL):
// the call into the core their checks attribute the GPU work to, the "unavailable" exceptions (exit 4) and the Vulkan
// submit/wait statistics the run report carries in every build.

#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace vkhost {

// The core's submits and waits by kind (the Global Constraints of GPU stage 2: at most one frame submit per retro_run,
// plus an ops-only submit after a refused one; sync submits and their waits inside retro_run; fence waits in
// retro_serialize; nothing else outside retro_run and the context callbacks). A sync submit is one with the fence the
// core logs for its sync command context ("VDP1 sync submit fence 0x...").
struct SubmitWaitStats {
    uint64_t refusedSubmits = 0;   // --fail-submit-at: never reached the queue (not one of the run's submits)
    uint64_t syncSubmits = 0;      // VDP1 sync submits (in retro_run or a context callback; the core's fence)
    uint64_t contextSubmits = 0;   // in context_reset / context_destroy outside retro_run (a detach's sync submit)
    uint64_t extraOpsOnlyRuns = 0; // runs with an accepted submit after a refused one, with the core's ops-only line
    uint64_t outsideSubmits = 0;   // anywhere else (retro_serialize, retro_unserialize, ...): must stay 0
    uint64_t frameWaits = 0;       // in retro_run, for fences of earlier runs (the frame slots, hidden contexts)
    uint64_t syncWaits = 0;        // in retro_run, for a sync submit's fence
    uint64_t serializeWaits = 0;   // in retro_serialize / retro_serialize_size (submitted before it)
    uint64_t contextWaits = 0;     // in context_reset / context_destroy (vkDeviceWaitIdle included)
    uint64_t outsideWaits = 0;     // anywhere else: must stay 0
    void Add(const SubmitWaitStats& o) {
        refusedSubmits += o.refusedSubmits;
        syncSubmits += o.syncSubmits;
        contextSubmits += o.contextSubmits;
        extraOpsOnlyRuns += o.extraOpsOnlyRuns;
        outsideSubmits += o.outsideSubmits;
        frameWaits += o.frameWaits;
        syncWaits += o.syncWaits;
        serializeWaits += o.serializeWaits;
        contextWaits += o.contextWaits;
        outsideWaits += o.outsideWaits;
    }
};

// What the host is calling into the core (for SubmitWaitStats and the OpenGL call checks).
enum class CorePhase { Other, Run, Serialize, Unserialize, Context };
inline constexpr size_t kCorePhaseCount = static_cast<size_t>(CorePhase::Context) + 1; // Context is the last

// --serialize-context (OpenGL): the context current on the host's thread around every retro_serialize. Current: the
// host's (the core's), as RetroArch's main thread has it by default; Released: none; Other: a second context of the
// host's (a threaded frontend's shared context, or another core's).
enum class SerializeContext { Current, Released, Other };

// Hidden frames (video disabled: run-ahead, fast-forward) in which the core recorded no GPU work: a GPU renderer records
// every frame's work, shown or not, so a hidden frame without any is work gone missing. BeginRun / EndRun around each
// retro_run with the provider's count of the core's GPU work inside retro_run (OpenGL: its compute dispatches).
class HiddenFrameWork {
public:
    void BeginRun(bool videoEnabled, uint64_t runWork) {
        m_hidden = !videoEnabled;
        m_runWorkAtBegin = runWork;
    }
    void EndRun(uint64_t runWork) {
        if (m_hidden && runWork == m_runWorkAtBegin) {
            ++m_withoutWork;
        }
        m_hidden = false;
    }
    uint64_t WithoutWork() const { return m_withoutWork; }

private:
    bool m_hidden = false;
    uint64_t m_runWorkAtBegin = 0;
    uint64_t m_withoutWork = 0;
};

// No Vulkan loader or no device meeting the baseline, or a host built without BRIMIR_VULKAN (tests skip on this).
class VulkanUnavailable : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// No OpenGL 4.3 core context on this machine, or a host built without BRIMIR_OPENGL (tests skip on this).
class GlUnavailable : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

} // namespace vkhost
