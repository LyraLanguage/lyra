// Allocation/time benchmark for the evaluator (issues #61, #62).
//
//   lyra_bench WORKLOAD [N]     run one workload with N iterations (default 100000)
//   lyra_bench list             list the workloads
//   bench/run.sh BIN [N]        run them all, one process each
//
// For each workload it reports GC objects and bytes allocated per iteration
// (from the GC's cumulative counters, so exact and deterministic), wall time,
// and the process's peak-memory growth. Peak memory also covers malloc'd
// memory outside GC objects (uthash tables, string buffers), but it is a
// process-wide high-water mark, so run one workload per process.
//
// Nothing is collected during a top-level form, so every byte a workload
// allocates stays live until it finishes: per-iteration bytes are also the
// heap growth per iteration.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "eval/eval.h"
#include "gc/gc.h"
#include "eval/closure.h"
#include "builtins/prelude.h"
#include "builtins/module.h"
#include "bench_mem.h"

typedef struct {
    const char *name;
    const char *description;
    const char *setup;     // evaluated (then collected) before measuring; %d is N
    const char *measured;  // the measured form; %d is N
} Workload;

static const Workload workloads[] = {
    {
        "tail-loop",
        "self-tail-recursive lambda counting N down to 0",
        "(define loop (lambda (n) (if (= n 0) 0 (loop (- n 1)))))",
        "(loop %d)",
    },
    {
        "fn-loop",
        "the same loop defined with `fn`",
        "(fn floop (n) (if (= n 0) 0 (floop (- n 1))))",
        "(floop %d)",
    },
    {
        "map",
        "(map (lambda (x) (+ x 1)) xs) over an N-element list",
        "(begin (define build (lambda (n acc) (if (= n 0) acc (build (- n 1) (cons n acc)))))"
        "       (define xs (build %d nil)))",
        "(map (lambda (x) (+ x 1)) xs)",
    },
};

#define NUM_WORKLOADS (sizeof(workloads) / sizeof(workloads[0]))

static char *format_n(const char *template, int n) {
    size_t size = strlen(template) + 32;
    char *out = malloc(size);
    snprintf(out, size, template, n);
    return out;
}

static double now_seconds(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int run_workload(const Workload *w, int n) {
    GC gc;
    gc_init(&gc);
    Closure *global = module_new_program(&gc);  // the program shape main.c runs
    GC_ROOT(&gc, global);

    char *setup = format_n(w->setup, n);
    eval(&gc, global, setup);
    free(setup);
    gc_collect(&gc, global);

    char *measured = format_n(w->measured, n);
    size_t allocs_before = gc.total_allocs;
    size_t bytes_before = gc.total_bytes;
    size_t peak_before = bench_peak_memory_bytes();
    double start = now_seconds();

    Value *result = eval(&gc, global, measured);

    double elapsed = now_seconds() - start;
    size_t peak_after = bench_peak_memory_bytes();
    size_t allocs = gc.total_allocs - allocs_before;
    size_t bytes = gc.total_bytes - bytes_before;
    free(measured);

    printf("%-10s N=%d  %s\n", w->name, n, result ? "ok" : "no result");
    printf("  GC objects/iter  %10.2f\n", (double)allocs / n);
    printf("  GC bytes/iter    %10.1f\n", (double)bytes / n);
    printf("  peak mem/iter    %10.1f   (all malloc, incl. outside the GC)\n",
           (double)(peak_after - peak_before) / n);
    printf("  wall time        %10.3f s  (%.2f us/iter)\n", elapsed, elapsed * 1e6 / n);

    gc_free_all(&gc);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "list") == 0) {
        printf("usage: %s WORKLOAD [N]\n\nworkloads:\n", argv[0]);
        for (size_t i = 0; i < NUM_WORKLOADS; i++) {
            printf("  %-10s %s\n", workloads[i].name, workloads[i].description);
        }
        return argc < 2 ? 1 : 0;
    }
    int n = argc >= 3 ? atoi(argv[2]) : 100000;
    if (n <= 0) {
        fprintf(stderr, "N must be a positive integer\n");
        return 1;
    }
    for (size_t i = 0; i < NUM_WORKLOADS; i++) {
        if (strcmp(argv[1], workloads[i].name) == 0) {
            return run_workload(&workloads[i], n);
        }
    }
    fprintf(stderr, "unknown workload: %s (try `%s list`)\n", argv[1], argv[0]);
    return 1;
}
