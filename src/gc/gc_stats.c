// GC measurement instrumentation; see gc_stats.h. Empty unless LYRA_GC_STATS.
#include "gc/gc_stats.h"
#include "gc/heap.h"

#ifdef LYRA_GC_STATS

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_AGE 16           // survival is tracked for ages 1..MAX_AGE-1
#define GC_TYPES 10          // GCObjectType count
#define VALUE_TYPES 13       // ValueType count
#define MALLOC_SAMPLE 64     // time one malloc in this many

static const char *gc_type_names[GC_TYPES] = {
    "value", "cons", "closure", "callable", "variable", "utstring", "champ_node",
    "record", "record_type", "variant"};
static const char *value_type_names[VALUE_TYPES] = {
    "cons", "int", "float", "boolean", "string", "symbol",
    "function", "macro", "dict", "set", "variadic_marker", "eval_env", "record"};

typedef struct {
    uint64_t count, bytes;
} Tally;

static struct {
    bool initialized, reported;
    uint64_t probe_every;    // 0: collect only at the ordinary threshold
    double growth;           // LYRA_GC_GROWTH, 0 if unset
    uint64_t min_objects;    // LYRA_GC_MIN_OBJECTS, 0 if unset
    bool survival;           // run the survival walk (LYRA_GC_SURVIVAL, default on)
    double start;

    Tally alloc_by_type[GC_TYPES];
    uint64_t values_by_type[VALUE_TYPES];
    Tally alloc_total;
    uint64_t since_collect;

    uint64_t malloc_samples;
    double malloc_seconds;   // over the sampled mallocs
    double clock_overhead;   // one gc_stats_now() call, subtracted from each sample

    // Collections
    unsigned epoch;          // collections completed; stamped on new objects
    Tally *allocated_in;     // per epoch: what was allocated during it
    size_t allocated_cap;
    uint64_t collections;
    double mark_seconds, sweep_seconds;
    double walk_seconds;     // the stats walk over the heap (instrumentation cost)
    double max_pause;        // mark + sweep of one collection
    double pending_mark;     // this collection's mark time, until its sweep ends
    Tally live_last, live_max;
    Tally heap_max;          // largest heap seen at a collection (before sweeping)
    size_t peak_objects;     // gc->peak_objects at exit
    // Survival by age: at a collection, a cohort's age is 1 if it was
    // allocated since the previous collection, 2 if before that, and so on.
    // alive_at_age[a] sums what was still reachable at age a; cohort_at_age[a]
    // sums what those cohorts originally allocated.
    Tally alive_at_age[MAX_AGE], cohort_at_age[MAX_AGE];
    Tally young_survivors_by_type[GC_TYPES];  // age-1 survivors, by GC type
} st;

double gc_stats_now(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void report_at_exit(void) {
    gc_stats_report();
}

static void init(void) {
    if (st.initialized) return;
    st.initialized = true;
    st.start = gc_stats_now();
    const char *every = getenv("LYRA_GC_PROBE_EVERY");
    if (every) st.probe_every = strtoull(every, NULL, 10);
    const char *growth = getenv("LYRA_GC_GROWTH");
    if (growth) st.growth = strtod(growth, NULL);
    const char *min_objects = getenv("LYRA_GC_MIN_OBJECTS");
    if (min_objects) st.min_objects = strtoull(min_objects, NULL, 10);
    const char *survival = getenv("LYRA_GC_SURVIVAL");
    st.survival = !(survival && survival[0] == '0');
    // Calibrate the clock's own cost, so malloc samples measure malloc.
    double c0 = gc_stats_now(), c1 = c0;
    for (int i = 0; i < 10000; i++) c1 = gc_stats_now();
    st.clock_overhead = (c1 - c0) / 10000;
    atexit(report_at_exit);
}

static void tally_add(Tally *t, uint64_t bytes) {
    t->count++;
    t->bytes += bytes;
}

size_t gc_stats_threshold(size_t live, size_t ordinary) {
    init();
    if (!st.growth && !st.min_objects) return ordinary;
    double growth = st.growth > 0 ? st.growth : 4.0;
    size_t min_objects = st.min_objects ? (size_t)st.min_objects : 1000;
    size_t next = (size_t)((double)live * growth);
    return next < min_objects ? min_objects : next;
}

bool gc_stats_fixed_interval(void) {
    init();
    return st.probe_every != 0;
}

bool gc_stats_collect_due(void) {
    return st.since_collect >= st.probe_every;
}

bool gc_stats_on_alloc(size_t size, GCObjectType type) {
    init();
    if (st.epoch >= st.allocated_cap) {
        size_t old = st.allocated_cap;
        st.allocated_cap = old ? old * 2 : 1024;
        st.allocated_in = realloc(st.allocated_in, st.allocated_cap * sizeof(Tally));
        memset(st.allocated_in + old, 0, (st.allocated_cap - old) * sizeof(Tally));
    }
    uint64_t bytes = sizeof(GCObject) + size;
    if ((unsigned)type < GC_TYPES) tally_add(&st.alloc_by_type[type], bytes);
    tally_add(&st.alloc_total, bytes);
    tally_add(&st.allocated_in[st.epoch], bytes);
    st.since_collect++;
    return st.alloc_total.count % MALLOC_SAMPLE == 0;
}

void gc_stats_note_malloc(double seconds) {
    st.malloc_samples++;
    st.malloc_seconds += seconds - st.clock_overhead;
}

unsigned gc_stats_epoch(void) {
    return st.epoch;
}

void gc_stats_value_type(ValueType type) {
    if ((unsigned)type < VALUE_TYPES) st.values_by_type[type]++;
}

// What one collection found, counted between mark and sweep
typedef struct {
    Tally live, heap;
    Tally alive[MAX_AGE];
} Survivors;

static void count_survivor(GCObject *o, void *arg) {
    Survivors *s = arg;
    uint64_t bytes = sizeof(GCObject) + o->size;
    tally_add(&s->heap, bytes);
    if (!o->marked) return;
    tally_add(&s->live, bytes);
    unsigned age = st.epoch - o->epoch + 1;
    if (age < MAX_AGE) tally_add(&s->alive[age], bytes);
    if (age == 1 && (unsigned)o->type < GC_TYPES) tally_add(&st.young_survivors_by_type[o->type], bytes);
}

void gc_stats_after_mark(GC *gc, double mark_seconds) {
    init();
    st.mark_seconds += mark_seconds;
    st.pending_mark = mark_seconds;
    if (!st.survival) return;
    double t0 = gc_stats_now();
    unsigned now = st.epoch;
    Survivors s;
    memset(&s, 0, sizeof s);
    gc_heap_each(gc->heap, count_survivor, &s);
    for (unsigned age = 1; age < MAX_AGE && age <= now + 1; age++) {
        unsigned e = now + 1 - age;
        if (e >= st.allocated_cap) continue;
        st.alive_at_age[age].count += s.alive[age].count;
        st.alive_at_age[age].bytes += s.alive[age].bytes;
        st.cohort_at_age[age].count += st.allocated_in[e].count;
        st.cohort_at_age[age].bytes += st.allocated_in[e].bytes;
    }
    st.live_last = s.live;
    if (s.live.bytes > st.live_max.bytes) st.live_max = s.live;
    if (s.heap.bytes > st.heap_max.bytes) st.heap_max = s.heap;
    st.walk_seconds += gc_stats_now() - t0;
}

void gc_stats_after_sweep(double sweep_seconds) {
    st.sweep_seconds += sweep_seconds;
    double pause = st.pending_mark + sweep_seconds;
    if (pause > st.max_pause) st.max_pause = pause;
    st.collections++;
    st.epoch++;
    st.since_collect = 0;
}

void gc_stats_note_peak(size_t peak_objects) {
    st.peak_objects = peak_objects;
}

// ---- Report ----------------------------------------------------------------

static void print_tally(const char *name, Tally t, bool comma) {
    fprintf(stderr, "\"%s\":[%llu,%llu]%s", name, (unsigned long long)t.count,
            (unsigned long long)t.bytes, comma ? "," : "");
}

void gc_stats_report(void) {
    if (!st.initialized || st.reported) return;
    st.reported = true;
    double total = gc_stats_now() - st.start;
    double malloc_est = st.malloc_samples
        ? st.malloc_seconds / (double)st.malloc_samples * (double)st.alloc_total.count : 0;

    fprintf(stderr, "LYRA_GC_STATS {");
    fprintf(stderr, "\"probe_every\":%llu,\"growth\":%g,\"min_objects\":%llu,\"survival_walk\":%s,\"total_s\":%.6f,",
            (unsigned long long)st.probe_every, st.growth, (unsigned long long)st.min_objects,
            st.survival ? "true" : "false", total);
    print_tally("alloc", st.alloc_total, true);
    fprintf(stderr, "\"alloc_by_type\":{");
    for (int i = 0; i < GC_TYPES; i++) print_tally(gc_type_names[i], st.alloc_by_type[i], i + 1 < GC_TYPES);
    fprintf(stderr, "},\"values_by_type\":{");
    for (int i = 0; i < VALUE_TYPES; i++)
        fprintf(stderr, "\"%s\":%llu%s", value_type_names[i], (unsigned long long)st.values_by_type[i],
                i + 1 < VALUE_TYPES ? "," : "");
    fprintf(stderr, "},\"malloc_est_s\":%.6f,\"malloc_samples\":%llu,\"clock_overhead_ns\":%.1f,", malloc_est,
            (unsigned long long)st.malloc_samples, st.clock_overhead * 1e9);
    fprintf(stderr, "\"collections\":%llu,\"mark_s\":%.6f,\"sweep_s\":%.6f,\"walk_s\":%.6f,\"max_pause_s\":%.6f,",
            (unsigned long long)st.collections, st.mark_seconds, st.sweep_seconds, st.walk_seconds, st.max_pause);
    print_tally("live_last", st.live_last, true);
    print_tally("live_max", st.live_max, true);
    print_tally("heap_max", st.heap_max, true);
    fprintf(stderr, "\"peak_objects\":%zu,", st.peak_objects);
    // [age, alive objects, cohort objects, alive bytes, cohort bytes]
    fprintf(stderr, "\"survival\":[");
    for (int a = 1; a < MAX_AGE; a++)
        fprintf(stderr, "[%d,%llu,%llu,%llu,%llu]%s", a,
                (unsigned long long)st.alive_at_age[a].count, (unsigned long long)st.cohort_at_age[a].count,
                (unsigned long long)st.alive_at_age[a].bytes, (unsigned long long)st.cohort_at_age[a].bytes,
                a + 1 < MAX_AGE ? "," : "");
    fprintf(stderr, "],\"young_survivors_by_type\":{");
    for (int i = 0; i < GC_TYPES; i++)
        print_tally(gc_type_names[i], st.young_survivors_by_type[i], i + 1 < GC_TYPES);
    fprintf(stderr, "}}\n");
}

#else

typedef int gc_stats_disabled;  // keeps the translation unit non-empty (MSVC C4206)

#endif  // LYRA_GC_STATS
