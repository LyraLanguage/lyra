#include "bench_mem.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>

size_t bench_peak_memory_bytes(void) {
    PROCESS_MEMORY_COUNTERS counters;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        return 0;
    }
    return counters.PeakPagefileUsage;
}

#else
#include <sys/resource.h>

size_t bench_peak_memory_bytes(void) {
    struct rusage usage;
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0;
    }
#ifdef __APPLE__
    return (size_t)usage.ru_maxrss;          // bytes on macOS
#else
    return (size_t)usage.ru_maxrss * 1024;   // kilobytes on Linux
#endif
}

#endif
