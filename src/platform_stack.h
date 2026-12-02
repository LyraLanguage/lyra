#pragma once

#include <stdint.h>

// The lowest address of the calling thread's stack, i.e. the point the stack
// overflows at (every supported platform grows the stack downward), or 0 if
// it can't be determined. Hides the Win32 / pthread difference behind a
// plain C API.
//
// This may be slow (on Linux it reads /proc/self/maps for the main thread),
// so call it once and cache the result; see stack_guard.c.
uintptr_t platform_stack_low_limit(void);
