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
| `binary_trees.lyra` | Benchmarks Game binary-trees, max depth 10: many short-lived complete trees beside one long-lived tree (the canonical GC stress test) |
| `fannkuch.lyra` | Benchmarks Game fannkuch-redux, n = 7, list version: all 5,040 permutations stay live while each flip sequence allocates short-lived copies |
| `spectral_norm.lyra` | Benchmarks Game spectral-norm, n = 60: float-heavy, every result a boxed float, vectors as lists |
| `k_nucleotide.lyra` | Benchmarks Game k-nucleotide on 20,000 nucleotides generated with fasta's generator: string slices counted in persistent dicts |

The Benchmarks Game programs are written in idiomatic Lyra rather than ported
line by line, at sizes that run in about a second. binary-trees prints exactly
the Game's output for its depth, and fannkuch prints the correct maximum flip
count, but not the Game's checksum, which depends on the Game's permutation
order. spectral-norm computes in doubles, as the Game does, but takes its
final square root by Newton steps, so the last digit or two can differ.
k-nucleotide prints its counts unsorted. Skipped for now:
- **pidigits** needs bignums.
- **regex-redux** needs regular expressions.
- **n-body** and **mandelbrot** are float workloads like spectral-norm. There's
  no `sqrt` intrinsic either, which n-body needs every step (spectral-norm
  needs it once).
- **reverse-complement** and standalone **fasta** are mostly string I/O.
  fasta's generator is already in `k_nucleotide.lyra`.

## Instrumented build

The counters live in `src/gc/gc_stats.c` and are compiled in only with
`LYRA_GC_STATS` (see the comment at the top of `src/gc/gc_stats.h`):

```bash
cmake -S . -B build-stats -DLYRA_GC_STATS=ON      # plus the usual toolchain flags
cmake --build build-stats --config Release --target lyra
```

An instrumented `lyra` prints one `LYRA_GC_STATS {json}` line to stderr at exit:
allocations by GC object type and by Value type, bytes (including each
object's `GCObject` header, the same definition as `gc->total_bytes`; the
header is 16 bytes in this build and 8 in an ordinary one), a
sampled estimate of time spent in `malloc`, every collection's mark and sweep
time, the largest pause, the live set, and survival by age.

Collections are the real, precise ones (the shadow-stack roots from #60), run
from `gc_maybe_collect` during evaluation. By default they happen at the
ordinary threshold (4x the last live set). With `LYRA_GC_PROBE_EVERY=N` the
instrumented build collects every N allocations instead, which simulates a
nursery of N objects: what survives to the next collection is what a minor GC
would copy.

The stats walk between mark and sweep is timed separately and excluded from
the reported GC times, but it does slow the instrumented run down; take wall
time and peak memory from a plain build, or turn the walk off with
`LYRA_GC_SURVIVAL=0`.

`LYRA_GC_GROWTH=F` and `LYRA_GC_MIN_OBJECTS=M` replace the threshold policy.
The next collection runs when the heap reaches max(F x live objects, M); gc.c's
own policy is F = 4, M = 1,000. They exist only in the instrumented build, to
measure the time/memory tradeoff. They are not a user-facing knob: one is to
be added only if a low-memory program ever needs a factor of 2 (#411).

## Running

```bash
python bench/gc/run.py --plain build/Release/lyra.exe \
    --stats build-stats/Release/lyra.exe --label Release --json release.json
```

`--sweep` runs the threshold sweep instead: each workload under every
combination of growth factor and minimum (`GROWTHS` x `MIN_OBJECTS` in
`run.py`), with the survival walk off, reporting wall time, process peak memory
and collection count per setting:

```bash
python bench/gc/run.py --stats build-stats/Release/lyra.exe --sweep --repeat 2
```

`--plain` is an ordinary build, used for wall time (best of `--repeat`) and peak
memory. `--stats` is the instrumented build, run once at the ordinary threshold
and once per nursery size. The driver checks that every run prints the same
output as the plain one (pointer values blanked, `LYRA_HASH_SEED=1`), and prints
Markdown tables.

#61's `bench/` (`lyra_bench`) measures per-iteration allocation of the
evaluator's call path through `gc->total_allocs`/`total_bytes`. This directory
complements it with whole-program runs and survival; both count bytes the same
way.
