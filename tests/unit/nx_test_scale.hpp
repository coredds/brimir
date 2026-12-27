#pragma once

// The largest VDP1 upscaling scale the [nx] pass and fuzz tests run at: BRIMIR_NX_MAX_SCALE (2 to 4; for devices where
// larger ones must not run), else 4.

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace brimir::test {

inline uint32_t MaxNxTestScale() {
    const char *env = std::getenv("BRIMIR_NX_MAX_SCALE");
    return env != nullptr ? std::clamp<uint32_t>(static_cast<uint32_t>(std::strtoul(env, nullptr, 10)), 2, 4) : 4;
}

} // namespace brimir::test
