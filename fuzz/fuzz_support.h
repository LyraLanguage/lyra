// Shared by the libFuzzer targets in fuzz/ (#298). Header-only: each target
// is its own executable, so everything here is static.
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include "types/value.h"

// The C types of Lyra's int and float, taken from the Value fields, so a
// change of width (float becomes double, #328) reaches every check. Use
// sizeof(LyraFloat), never a literal, for the float's width.
typedef __typeof__(((Value *)0)->data.as_int) LyraInt;
typedef __typeof__(((Value *)0)->data.as_float) LyraFloat;

// strtof or strtod, whichever reads a LyraFloat.
#define lyra_strtofloat(s, end) _Generic((LyraFloat)0, float: strtof, double: strtod)(s, end)

// ASan's defaults for every target, so running a binary by hand behaves as
// run.sh does. ASAN_OPTIONS still overrides them.
//
// detect_stack_use_after_return=0: with it on (clang's default on Linux),
// locals live on ASan's heap-allocated "fake stack", and the stack guard
// (panic/stack_guard.h), which compares a local's address with the real
// stack's bounds, would see an address outside the stack and switch itself
// off. Deep nesting would then overflow the real stack instead of failing
// with "nesting too deep".
//
// quarantine_size_mb=16: freed memory waits in ASan's quarantine before
// reuse, so a use after free is caught. One input allocates far less than
// 16 MB, so this still covers its whole lifetime; the 256 MB default made
// fuzzing about a quarter slower and grew the process past 1 GB.
const char *__asan_default_options(void);
const char *__asan_default_options(void) {
    return "detect_stack_use_after_return=0:quarantine_size_mb=16";
}

// A property failed: print what and where, show the input (abort() makes
// libFuzzer save it as a crash-* artifact), and abort.
#define FUZZ_CHECK(cond, ...)                                                   \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "fuzz property failed at %s:%d: %s\n  ", __FILE__,  \
                    __LINE__, #cond);                                           \
            fprintf(stderr, __VA_ARGS__);                                       \
            fprintf(stderr, "\n");                                              \
            abort();                                                            \
        }                                                                       \
    } while (0)
