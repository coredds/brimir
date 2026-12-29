#include <brimir/jit/a64_executor.hpp>

namespace brimir::jit {

bool IsA64JitAvailable() {
    return false;
}

std::unique_ptr<A64Executor> MakeA64Executor(uint32_t, uint32_t) {
    return nullptr;
}

} // namespace brimir::jit
