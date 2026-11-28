#!/usr/bin/env python3
"""GC measurements for Lyra (issue #62). See README.md in this directory.

Runs each workload under:
  - a plain build: wall time (best of --repeat) and peak memory
  - an instrumented build (-DLYRA_GC_STATS): allocation counts, then
    mid-evaluation collection at the ordinary threshold, then collection every
    N allocations for each nursery size N (survival rates)

Usage:
  python bench/gc/run.py --plain build/Release/lyra.exe \
      --stats build-stats/Release/lyra.exe [--label Release] [--json out.json]
"""
import argparse
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
WORKLOADS = ["loop", "lists", "dicts", "tiny"]
NURSERIES = [10_000, 100_000, 1_000_000]


def peak_memory_runner():
    """Return run(cmd, env) -> (seconds, peak_bytes, stdout, stderr)."""
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes

        class PMC(ctypes.Structure):
            _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD),
                        ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
                        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
                        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                        ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t)]

        psapi = ctypes.WinDLL("psapi")

        def run(cmd, env):
            t0 = time.perf_counter()
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
            out, err = p.communicate()
            secs = time.perf_counter() - t0
            pmc = PMC()
            pmc.cb = ctypes.sizeof(PMC)
            psapi.GetProcessMemoryInfo(wintypes.HANDLE(int(p._handle)), ctypes.byref(pmc), pmc.cb)
            return secs, pmc.PeakWorkingSetSize, out.decode(errors="replace"), err.decode(errors="replace"), p.returncode
        return run

    import resource

    def run(cmd, env):
        # ru_maxrss of RUSAGE_CHILDREN is the max over all children so far, so
        # run each measurement in a fresh intermediate process.
        wrapper = ("import resource,subprocess,sys,time;t=time.perf_counter();"
                   "p=subprocess.run(sys.argv[1:],capture_output=True);"
                   "s=time.perf_counter()-t;"
                   "sys.stdout.buffer.write(p.stdout);sys.stderr.buffer.write(p.stderr);"
                   "r=resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss;"
                   "sys.stderr.write('\\nPEAK %d %f %d\\n'%(r,s,p.returncode))")
        p = subprocess.run([sys.executable, "-c", wrapper] + cmd, capture_output=True, env=env)
        err = p.stderr.decode(errors="replace")
        peak_line = [l for l in err.splitlines() if l.startswith("PEAK ")][-1].split()
        scale = 1 if sys.platform == "darwin" else 1024
        return (float(peak_line[2]), int(peak_line[1]) * scale, p.stdout.decode(errors="replace"),
                err, int(peak_line[3]))
    return run


RUN = peak_memory_runner()


def normalize(out):
    """Program output with pointer values (printed functions) blanked."""
    return re.sub(r"0x[0-9a-fA-F]+", "0x?", out.strip())


def base_env():
    env = dict(os.environ)
    env["LYRA_HASH_SEED"] = "1"  # same dict iteration order in every run
    return env


def stats_of(stderr):
    for line in stderr.splitlines():
        if line.startswith("LYRA_GC_STATS "):
            return json.loads(line[len("LYRA_GC_STATS "):])
    raise RuntimeError("no LYRA_GC_STATS line in output:\n" + stderr[-2000:])


def run_stats(lyra, workload, **env_extra):
    env = base_env()
    for k in ("LYRA_GC_PROBE_EVERY", "LYRA_GC_PROBE_SWEEP"):
        env.pop(k, None)
    env.update({k: str(v) for k, v in env_extra.items()})
    secs, peak, out, err, rc = RUN([lyra, os.path.join(HERE, workload + ".lyra")], env)
    if rc != 0:
        raise RuntimeError(f"{workload} exited {rc}:\n{err[-2000:]}")
    d = stats_of(err)
    d["wall_s"] = secs
    d["peak_bytes"] = peak
    d["stdout"] = normalize(out)
    return d


def measure(plain, stats, repeat):
    results = {}
    for w in WORKLOADS:
        r = {}
        path = os.path.join(HERE, w + ".lyra")
        if plain:
            best = None
            for _ in range(repeat):
                secs, peak, out, err, rc = RUN([plain, path], base_env())
                if rc != 0:
                    raise RuntimeError(f"{w} exited {rc}:\n{err[-2000:]}")
                if best is None or secs < best[0]:
                    best = (secs, peak, normalize(out))
            r["plain"] = {"wall_s": best[0], "peak_bytes": best[1], "stdout": best[2]}
        if stats:
            r["count"] = run_stats(stats, w)
            r["threshold"] = run_stats(stats, w, LYRA_GC_PROBE_SWEEP=1)
            r["nursery"] = {}
            for n in NURSERIES:
                r["nursery"][n] = run_stats(stats, w, LYRA_GC_PROBE_SWEEP=1, LYRA_GC_PROBE_EVERY=n)
            # The collecting runs must compute the same answer as the plain one.
            ref = r["count"]["stdout"]
            for run in [r["threshold"]] + list(r["nursery"].values()):
                if run["stdout"] != ref:
                    raise RuntimeError(f"{w}: collecting run printed {run['stdout']!r}, expected {ref!r}")
        results[w] = r
        print(f"  measured {w}", file=sys.stderr)
    return results


def mb(b):
    return f"{b / 1e6:.1f} MB"


def pct(x):
    return f"{100 * x:.1f}%" if x >= 0.001 else f"{100 * x:.2f}%"


def survival(d, age=1):
    row = d["survival"][age - 1]
    _, alive_n, cohort_n, alive_b, cohort_b = row
    return (alive_n / cohort_n if cohort_n else 0, alive_b / cohort_b if cohort_b else 0)


def report(results, label):
    lines = [f"### {label}", ""]
    lines.append("| workload | wall (plain) | peak mem (plain) | objects alloc'd | bytes alloc'd | "
                 "alloc rate | malloc share | final collect |")
    lines.append("|---|---|---|---|---|---|---|---|")
    for w, r in results.items():
        c = r.get("count")
        p = r.get("plain", {})
        if not c:
            continue
        wall = p.get("wall_s", c["wall_s"])
        lines.append(
            f"| {w} | {wall:.2f} s | {mb(p['peak_bytes']) if p else '-'} | {c['alloc'][0]:,} | {mb(c['alloc'][1])} | "
            f"{c['alloc'][1] / wall / 1e6:.0f} MB/s | {pct(c['malloc_est_s'] / c['total_s'])} | "
            f"{c['collect_s'] * 1000:.0f} ms |")
    lines += ["", "Collecting mid-evaluation at the ordinary threshold (2x live), conservative roots:", ""]
    lines.append("| workload | collections | live max | mark | sweep | GC share | max pause | peak mem | "
                 "survival to next GC |")
    lines.append("|---|---|---|---|---|---|---|---|---|")
    for w, r in results.items():
        t = r.get("threshold")
        if not t:
            continue
        mutator = t["total_s"] - t["scan_s"] - t["walk_s"]
        gc = t["mark_s"] + t["sweep_s"]
        sv = survival(t)
        lines.append(
            f"| {w} | {t['probes']:,} | {t['live_max'][0]:,} obj / {mb(t['live_max'][1])} | {t['mark_s'] * 1000:.0f} ms | "
            f"{t['sweep_s'] * 1000:.0f} ms | {pct(gc / mutator)} | {t['max_pause_s'] * 1000:.2f} ms | "
            f"{mb(t['peak_bytes'])} | {pct(sv[1])} of bytes |")
    lines += ["", "Survival by nursery size (share of each cohort still reachable at the next collection; "
              "bytes, with objects in parentheses):", ""]
    lines.append("| workload | " + " | ".join(f"N = {n:,}" for n in NURSERIES) +
                 " | 2nd collection (N = 100,000) |")
    lines.append("|---|" + "---|" * (len(NURSERIES) + 1))
    for w, r in results.items():
        if "nursery" not in r:
            continue
        cells = []
        for n in NURSERIES:
            s = survival(r["nursery"][n])
            cells.append(f"{pct(s[1])} ({pct(s[0])})")
        s1 = survival(r["nursery"][100_000], 1)
        s2 = survival(r["nursery"][100_000], 2)
        cond = s2[1] / s1[1] if s1[1] else 0
        cells.append(f"{pct(cond)} of age-1 survivors")
        lines.append(f"| {w} | " + " | ".join(cells) + " |")
    lines += ["", "Allocation mix (objects; Value subtypes in parentheses):", ""]
    for w, r in results.items():
        c = r.get("count")
        if not c:
            continue
        by = {k: v[0] for k, v in c["alloc_by_type"].items() if v[0]}
        vt = {k: v for k, v in c["values_by_type"].items() if v}
        lines.append(f"- **{w}**: " + ", ".join(f"{k} {v:,}" for k, v in by.items()) +
                     " (" + ", ".join(f"{k} {v:,}" for k, v in vt.items()) + ")")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--plain", help="uninstrumented lyra executable")
    ap.add_argument("--stats", help="lyra built with -DLYRA_GC_STATS")
    ap.add_argument("--label", default="results")
    ap.add_argument("--repeat", type=int, default=3)
    ap.add_argument("--json", help="also write raw results here")
    ap.add_argument("--workloads", nargs="*", help=f"subset of {WORKLOADS}")
    args = ap.parse_args()
    if args.workloads:
        WORKLOADS[:] = args.workloads
    args.plain = args.plain and os.path.abspath(args.plain)
    args.stats = args.stats and os.path.abspath(args.stats)
    results = measure(args.plain, args.stats, args.repeat)
    if args.json:
        with open(args.json, "w") as f:
            json.dump(results, f, indent=1)
    print(report(results, args.label))


if __name__ == "__main__":
    main()
