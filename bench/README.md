# Benchmarks

- `bench.c` builds `lyra_bench` (allocation per iteration and wall time; see ARCHITECTURE.md, "Benchmarks"). `run.sh` runs its workloads.
- `gc/` holds the GC workloads and their driver ([gc/README.md](gc/README.md)).
- `instr.py` counts instructions, the number to judge a change by.

## Instruction counts

Wall time swings with whatever else the machine is doing; the number of instructions a program executes does not. One run of `instr.py` can say whether a GC or evaluator change made Lyra slower, even while other agents build. Wall time is still the number for absolute speed, taken while nothing else runs.

From Windows (commit first: it measures the commit, in WSL; see `.claude/README.md`, "Linux checks in WSL"):

```bash
python bench/instr.py --linux --base origin/main
```

It builds HEAD and the base in Release, runs each benchmark under `perf stat` (user-space instructions), and prints one row per benchmark with both counts and the change from base to HEAD. On Linux, run `python3 bench/instr.py [--base REF]` in a checkout. A run takes a few minutes for two commits, most of it the two builds.

The benchmarks: `startup` (an empty program, i.e. the prelude load), `macros` (1000 macros and functions using them, never called, which is what eager expansion costs), `macro-loop` (a loop whose body is all macro calls, which is what names from templates cost at run time), `floats` (reading 100,000 float literals), the three `lyra_bench` workloads at N=100000, and each `gc/*.lyra`. Add one in `benchmarks()`.

- **Noise.** Counts depend on the stack layout, which the environment, `argv[0]` and the executable's path all shift (by up to 0.4%, measured). So `instr.py` runs both commits' binaries from copies at paths of equal length, with a fixed minimal environment, and sets `LYRA_HASH_SEED` (Lyra's hash key is random per process otherwise). With that, `--base HEAD` and the same commit built twice agree to within 0.01% on every benchmark. A delta of 0.1% or more between two commits is therefore a real difference in the code, though not necessarily one in time: cache misses, branch misprediction and allocator behaviour don't show up in instruction counts, so a GC change that touches memory layout needs wall time too. Keep the numbers comparable: only compare runs made by the same version of `instr.py`, on the same toolchain.
- **`--tool callgrind`** gives valgrind's `Ir` instead. It needs no hardware counter and agrees with perf to within 0.5% on the big benchmarks (3% on `startup`, where perf also counts the dynamic loader), but runs 50 to 100 times slower. With the fixed seed it gave identical counts twice on `gc:dicts`. Use it only if `perf` reports no counter (WSL 2 on this machine has one).
- **`--only SUBSTRING`** limits the benchmarks, for iterating.
- Both tools come from `wsl.py provision`.
