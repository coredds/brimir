#include <ymir/media/binary_reader/binary_reader_preload.hpp>

// Brimir: new file (BRIMIR_FORK.md); not in upstream Ymir.

#ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <unistd.h>
#endif

namespace ymir::media {

uintmax_t PreloadQueue::DefaultBudget() {
#ifdef _WIN32
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    return BudgetFor(GlobalMemoryStatusEx(&status) ? status.ullTotalPhys : 0);
#else
    const long pages = sysconf(_SC_PHYS_PAGES);
    const long pageSize = sysconf(_SC_PAGESIZE);
    return BudgetFor(pages > 0 && pageSize > 0 ? static_cast<uintmax_t>(pages) * static_cast<uintmax_t>(pageSize) : 0);
#endif
}

} // namespace ymir::media
