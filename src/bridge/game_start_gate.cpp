#include "brimir/game_start_gate.hpp"

#include <algorithm>

namespace brimir {

namespace {

constexpr uint32_t kBusMask = 0x07FF'FFFF;
constexpr uint32_t kIPBinStart = 0x0600'2000;
constexpr uint32_t kHighWorkRamEnd = 0x0610'0000;
constexpr uint32_t kLowWorkRamStart = 0x0020'0000;
constexpr uint32_t kLowWorkRamEnd = 0x0030'0000;

uint32_t IPBinEnd(uint32_t ipSize) {
    return kIPBinStart + std::clamp<uint32_t>(ipSize, 0x1000, 0x8000);
}

} // namespace

void GameStartGate::Arm(uint32_t ipSize) {
    m_ipEnd = IPBinEnd(ipSize);
    m_open = false;
}

void GameStartGate::OpenAlways() {
    m_ipEnd = 0;
    m_open = true;
}

void GameStartGate::Sample(uint32_t masterPC) {
    const uint32_t pc = masterPC & kBusMask;
    if (!m_open && pc >= kIPBinStart && pc < m_ipEnd) {
        m_open = true;
    }
}

bool GameStartFallbackRule(uint32_t masterPC, uint32_t ipSize, bool ipBinInRam) {
    const uint32_t pc = masterPC & kBusMask;
    const uint32_t ipEnd = IPBinEnd(ipSize);
    if (pc >= kIPBinStart && pc < ipEnd) {
        return true;
    }
    const bool gameArea = (pc >= ipEnd && pc < kHighWorkRamEnd) || (pc >= kLowWorkRamStart && pc < kLowWorkRamEnd);
    return ipBinInRam && gameArea;
}

} // namespace brimir
