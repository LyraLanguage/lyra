// Helpers shared by the Check test binaries. Header-only (every test file is
// its own executable), so everything here is static.
#pragma once

#include <check.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "platform/platform_stack.h"

// --- Where a panic happened ---
//
// The last panic's position and notes on one string: "  at WHERE" if it has a
// position, then a line per note. Empty if nothing is known. Valid until the
// next call.
static inline const char *panic_location(void) {
    static char text[8192];
    const Diagnostic *d = panic_diagnostic();
    size_t n = 0;
    text[0] = '\0';
    if (d->line != 0) {
        n += (size_t)snprintf(text, sizeof text, "  at %s:%zu:%zu", srcpos_source_name(d->source), d->line, d->column);
    }
    for (size_t i = 0; i < d->note_count && n < sizeof text; i++) {
        n += (size_t)snprintf(text + n, sizeof text - n, "%s  %s", n > 0 ? "\n" : "", diagnostic_note_text(d, i));
        if (d->notes[i].at.pos != 0 && n < sizeof text) {
            char where[1024];
            srcpos_format_where(where, sizeof where, d->notes[i].at);
            n += (size_t)snprintf(text + n, sizeof text - n, " at %s", where);
        }
    }
    return text;
}

// --- Sizing "deeper than the stack" tests from the real stack ---
//
// Every nested C call takes at least 16 bytes of stack on each supported
// target (x86-64 keeps 16-byte alignment and pushes a return address, Win64
// adds 32 bytes of shadow space, AArch64 saves a 16-byte frame record). So
// recursing once per level to a depth of (stack left) / 16 is certain to
// exhaust the stack, and a test that nests that deep proves the stack guard
// trips on whatever stack the platform gives the test (1 MiB for Windows test
// binaries, 8 MiB or `ulimit -s` on Linux) without building a fixed, oversized input
// for the platform with the biggest one.
#define TEST_MIN_FRAME_BYTES 16

// Cap for an absurdly large stack (`ulimit -s unlimited` on Linux makes
// glibc report a huge region). The tests then still nest this deep, which
// is what they did before they were sized from the stack.
#define TEST_MAX_DEPTH 10000000

// A nesting depth that exhausts the C stack from the caller's frame.
static inline int depth_to_exhaust_stack(void) {
    char probe;
    uintptr_t low = platform_stack_low_limit();
    ck_assert_msg(low != 0, "stack bounds unknown on this platform; the stack guard is off");
    uintptr_t depth = (STACK_POSITION(probe) - low) / TEST_MIN_FRAME_BYTES + 1;
    return depth > TEST_MAX_DEPTH ? TEST_MAX_DEPTH : (int)depth;
}

// --- A small stack budget for constant-stack tests ---
//
// A test that claims some evaluation runs in constant C stack gives the stack
// guard only TEST_STACK_BUDGET bytes below its own frame, then loops twice as
// many times as it would take to use that up at one minimal frame
// (TEST_MIN_FRAME_BYTES) per iteration. Any per-iteration growth panics, and
// a non-tail control of the same length must panic too, so the claim holds at
// any budget: a bigger one only makes the loops longer. The budget has to
// hold one iteration's own chain of evaluator frames, though, and a sanitizer
// build (CMake's LYRA_SANITIZE, which defines LYRA_SANITIZE_BUILD for the
// tests) pads every frame with redzones and checks, so there it is 8 times
// bigger.
#ifdef LYRA_SANITIZE_BUILD
#define TEST_STACK_BUDGET (64 * 1024)
#else
#define TEST_STACK_BUDGET (8 * 1024)
#endif

// --- Printed uninterned symbols ---
//
// repr prints an uninterned symbol as `<unique NAME SERIAL>` (#103), and the
// serial counts every uninterned symbol the process made, the prelude's
// included. A test that shouldn't depend on that count compares the text with
// the serials dropped: `(<unique G__0 7> <unique x 8>)` becomes
// `(<unique G__0> <unique x>)`. Returns `out`, truncated to `cap`.
static inline const char *without_serials(const char *s, char *out, size_t cap) {
    size_t o = 0;
    while (*s && o + 1 < cap) {
        if (strncmp(s, "<unique ", 8) == 0) {
            const char *end = strchr(s, '>');
            if (end) {
                const char *cut = end;  // drop a trailing " <digits>"
                while (cut > s && cut[-1] >= '0' && cut[-1] <= '9') cut--;
                if (cut < end && cut > s && cut[-1] == ' ') cut--; else cut = end;
                while (s < cut && o + 1 < cap) out[o++] = *s++;
                s = end;
                continue;
            }
        }
        out[o++] = *s++;
    }
    out[o] = '\0';
    return out;
}

// --- Test tiers ---
//
// The default tier is everything run by plain `ctest` and must
// stay fast. A TCase tagged TEST_TIER_HEAVY is a stress test: run only when
// the binary is given --heavy (ctest registers it as `<binary>_heavy`, with
// label `heavy`, when configured with -DLYRA_HEAVY_TESTS=ON). CMake looks
// for the string TEST_TIER_HEAVY in a test's source to decide whether it has a heavy tier.
#define TEST_TIER_HEAVY "heavy"

// Say why a run of no tests failed: the filters that left nothing.
static inline void report_nothing_ran(const char *program, int heavy) {
    static const char *const filters[] = {"CK_RUN_SUITE", "CK_RUN_CASE", "CK_INCLUDE_TAGS", "CK_EXCLUDE_TAGS"};
    // Each tier sets one of the tag filters itself, so Check ignores that variable.
    const char *ignored = heavy ? "CK_INCLUDE_TAGS" : "CK_EXCLUDE_TAGS";
    const char *sep = ": nothing matches ";
    fprintf(stderr, "%s: no tests ran", program);
    if (heavy) {
        fprintf(stderr, "%s--heavy", sep);
        sep = " with ";
    }
    for (size_t i = 0; i < sizeof filters / sizeof filters[0]; i++) {
        const char *value = getenv(filters[i]);
        if (value && strcmp(filters[i], ignored) != 0) {
            fprintf(stderr, "%s%s=%s", sep, filters[i], value);
            sep = " with ";
        }
    }
    fputc('\n', stderr);
}

// Run `sr` for the tier chosen by argv, and return the number of failures.
// Every test binary runs its suite through here: a run of no tests, as from a
// misspelled CK_RUN_CASE, counts as a failure (#363).
static inline int run_test_tier(SRunner *sr, int argc, char **argv) {
    int heavy = argc > 1 && strcmp(argv[1], "--heavy") == 0;
    srunner_run_tagged(sr, NULL, NULL,
                       heavy ? TEST_TIER_HEAVY : NULL,
                       heavy ? NULL : TEST_TIER_HEAVY,
                       CK_NORMAL);
    if (srunner_ntests_run(sr) == 0) {
        report_nothing_ran(argv[0], heavy);
        return 1;
    }
    return srunner_ntests_failed(sr);
}
