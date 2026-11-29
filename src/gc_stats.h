#pragma once

// GC measurement instrumentation (issue #62). Compiled in only with
// -DLYRA_GC_STATS (CMake: -DLYRA_GC_STATS=ON); every hook below is an empty
// macro otherwise, so a normal build is unchanged. See bench/gc/README.md.
//
// It counts allocations by object type and size, samples the cost of malloc,
// times the mark and sweep phases of every collection, and records survival:
// at each collection, how much of what was allocated since each earlier
// collection is still reachable (survival by age, in collections). At exit it
// prints a one-line JSON report to stderr ("LYRA_GC_STATS {...}").
//
// Environment variables, read at startup:
//   LYRA_GC_GROWTH=F        heap growth factor: after a collection, the next
//                           one runs when the heap reaches F x the live set
//                           (default 2, as in gc.c).
//   LYRA_GC_MIN_OBJECTS=M   ...but never below M objects (default 1000).
//                           These two exist to measure the time/memory
//                           tradeoff of the threshold policy; they are not a
//                           user-facing tuning knob.
//   LYRA_GC_SURVIVAL=0      skip the per-collection survival walk, so the
//                           run's time is closer to an uninstrumented one.
//   LYRA_GC_PROBE_EVERY=N   collect every N allocations instead of at the
//                           ordinary threshold. This simulates a nursery
//                           of N objects: the share of each N-object cohort
//                           still reachable at the next collection is what a
//                           minor GC would have to copy. Without it,
//                           collections happen when they ordinarily would.

#ifdef LYRA_GC_STATS

#include <stdbool.h>
#include <stddef.h>
#include "types/value.h"

// gc_init / gc_collect: the next collection threshold, given the live object
// count after a collection (0 at startup) and gc.c's own choice; it differs
// only when LYRA_GC_GROWTH or LYRA_GC_MIN_OBJECTS is set.
size_t gc_stats_threshold(size_t live, size_t ordinary);

// gc_maybe_collect: whether LYRA_GC_PROBE_EVERY is set (it then replaces the
// ordinary threshold), and if so whether a collection is due.
bool gc_stats_fixed_interval(void);
bool gc_stats_collect_due(void);

// gc_alloc_block_nocollect, before the malloc. Counts the allocation and
// returns whether to time this malloc (one in 64).
bool gc_stats_on_alloc(size_t size, GCObjectType type);
void gc_stats_note_malloc(double seconds);
// The epoch stamped on new objects (collections so far).
unsigned gc_stats_epoch(void);

// Count a Value by ValueType.
void gc_stats_value_type(ValueType type);

// gc_collect: after marking (before sweeping), with the mark time; then after
// sweeping, with the sweep time.
void gc_stats_after_mark(GC *gc, double mark_seconds);
void gc_stats_after_sweep(double sweep_seconds);

// Wall-clock seconds.
double gc_stats_now(void);

// Print the report. Called from gc_free_all; also registered with atexit so
// runs that exit early still report. Prints only once.
void gc_stats_report(void);
// gc->peak_objects at exit, for the report.
void gc_stats_note_peak(size_t peak_objects);

#define GC_STATS_VALUE_TYPE(t) gc_stats_value_type(t)
#define GC_STATS_REPORT(gc) (gc_stats_note_peak((gc)->peak_objects), gc_stats_report())

#else

#define GC_STATS_VALUE_TYPE(t) ((void)0)
#define GC_STATS_REPORT(gc) ((void)0)

#endif
