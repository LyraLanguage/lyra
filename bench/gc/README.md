# GC measurements (issue #62)

Workloads and a driver for measuring how Lyra's allocator and collector behave:
allocation volume and mix, live-set size, collection count and pause time,
the share of time spent collecting, and **survival rate** (how much of what is
allocated is still reachable at the next collection), which is what decides
whether a generational collector pays off.

| workload | what it exercises |
|---|---|
| `loop.lyra` | a 300,000-iteration tail loop with two arguments; keeps nothing |
| `lists.lyra` | `filter` / `map` / `foldl` over a 2,000-element list that stays live, 40 passes |
| `dicts.lyra` | 15 rounds of building a 2,000-entry dict and set by path-copying inserts, then 2,000 lookups |
| `tiny.lyra` | a ~60-line Lisp interpreter written in Lyra, running `fact`, `fib 15` and friends |

## Instrumented build

The counters and probes live in `src/gc_stats.c` and are compiled in only with
`LYRA_GC_STATS` (see the comment at the top of `src/gc_stats.h`):

```bash
cmake -S . -B build-stats -DLYRA_GC_STATS=ON      # plus the usual toolchain flags
cmake --build build-stats --config Release --target lyra
# Makefile: make CFLAGS+=-DLYRA_GC_STATS (use a separate build directory)
```

An instrumented `lyra` prints one `LYRA_GC_STATS {json}` line to stderr at exit.
Environment variables select the mode:

- none: count only. Allocations by GC object type and by Value type, bytes
  (including each object's `GCObject` header, the same definition as
  `gc->total_bytes`), a sampled estimate of time spent in `malloc`, and the
  cost of the ordinary top-level `gc_collect`.
- `LYRA_GC_PROBE_SWEEP=1`: also collect **during** evaluation, whenever the
  ordinary threshold (2x the last live set) is reached. Roots are the global
  closure plus a conservative scan of the C stack. This previews mid-evaluation
  mark-and-sweep before precise roots (#60) exist.
- `LYRA_GC_PROBE_SWEEP=1 LYRA_GC_PROBE_EVERY=N`: collect every N allocations
  instead. That simulates a nursery of N objects: what survives to the next
  collection is what a minor GC would copy.

The conservative scan is measurement scaffolding, not a design option: precise
roots are the plan (DESIGN.md, "Constraints the C backend must respect"). It
can over-retain, which biases survival slightly upward. On Windows x64 it scans
up to the thread's real stack base. Elsewhere it scans to an address in
`main`'s frame plus a small slack, which an optimizer that inlines into `main`
can defeat (it did on MSVC `/O2` before the stack-base fix); if a collecting
run crashes or prints a different answer, suspect that first.

## Running

```bash
python bench/gc/run.py --plain build/Release/lyra.exe \
    --stats build-stats/Release/lyra.exe --label Release --json release.json
```

`--plain` is an ordinary build, used for wall time (best of `--repeat`) and peak
memory. `--stats` is the instrumented build, run once per mode. The driver
checks that every collecting run prints the same answer as the non-collecting
one, and prints Markdown tables.

#61's `bench/` (`lyra_bench`) measures per-iteration allocation of the
evaluator's call path through `gc->total_allocs`/`total_bytes`. This directory
complements it with whole-program runs and survival; both count bytes the same
way.
