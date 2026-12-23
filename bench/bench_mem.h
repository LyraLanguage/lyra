#pragma once

#include <stddef.h>

// Peak memory this process has committed so far, in bytes (PeakPagefileUsage
// on Windows, ru_maxrss elsewhere), or 0 if unavailable. Kept behind a plain
// header so bench.c never sees windows.h, which defines many short names
// (src/platform/README.md).
size_t bench_peak_memory_bytes(void);
