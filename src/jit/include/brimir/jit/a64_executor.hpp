#pragma once
// Lean ARM64 SH-2 JIT: runs the common SH-2 instructions as native code and leaves everything else to the
// interpreter. It stops at the same instruction as the interpreter for every cycle target.
#include <ymir/hw/sh2/sh2_jit_iface.hpp>

#include <cstdint>
#include <memory>

namespace brimir::jit {

class A64Executor : public ymir::sh2::ISH2Executor {
public:
    struct Stats {
        uint64_t entries = 0;     // times native code was entered from C++
        uint64_t interpreted = 0; // instructions run by the interpreter
        uint64_t sideExits = 0;   // native code met an access or state it leaves to the interpreter
        uint64_t misses = 0;      // native code reached a PC without native code
        uint64_t stale = 0;       // blocks whose guest code had changed
        uint64_t compiled = 0;    // blocks compiled
        uint64_t reused = 0;      // stale blocks replaced by an earlier version that matches again
        uint64_t codeBytes = 0;   // native code held
        uint64_t flushes = 0;     // times all native code was dropped
        uint64_t compileNs = 0;   // host time spent compiling
    };
    virtual const Stats &GetStats() const = 0;

    // The system gave no memory for native code: everything runs on the interpreter.
    virtual bool HasFailed() const = 0;
};

// Whether this build has the JIT (ARM64 builds with BRIMIR_JIT_A64).
bool IsA64JitAvailable();

// heatThreshold: runs of a block start on the interpreter before it is compiled (1 to 254). compileRest: after a
// compile no other one starts for that many times its duration (0: at once), so that code which gets hot all at once
// does not hold up a frame. nullptr when the JIT is not built or the code memory cannot be set up.
std::unique_ptr<A64Executor> MakeA64Executor(uint32_t heatThreshold = 24, uint32_t compileRest = 4);

} // namespace brimir::jit
