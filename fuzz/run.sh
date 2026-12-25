#!/bin/bash
# Build a libFuzzer target and run it (#298). Linux with clang and
# compiler-rt; from Windows, run it in WSL on a clone of HEAD:
#
#   .claude/bin/wsl.sh run -- fuzz/run.sh TARGET [SECONDS] [-- LIBFUZZER_ARGS...]
#   .claude/bin/wsl.sh run -- fuzz/run.sh TARGET --repro FILE [-- LIBFUZZER_ARGS...]
#
# TARGET is reader, roundtrip or number (fuzz/fuzz_TARGET.c). SECONDS
# defaults to 60. --repro runs the target once on FILE (a crash artifact)
# and prints the full report; add `-- -minimize_crash=1 -runs=100000` to
# shrink it instead (the smallest input is written to minimized-from-*).
#
# State persists across runs, outside the (temporary) clone, in
# ${LYRA_FUZZ_HOME:-~/.cache/lyra-fuzz}/TARGET/:
#   corpus/      inputs that found new coverage; each run starts from them
#   artifacts/   crash-*, leak-*, timeout-*, oom-* inputs, one per failure
# Each run also reads the committed seeds in fuzz/corpus/ and the repo's
# .lyra files, and uses the token dictionary fuzz/lyra.dict.
#
# A crash, leak or timeout saves its input and fuzzing starts again, so one
# run can find several. LYRA_FUZZ_JOBS (default 1) runs that many fuzzing
# processes on the shared corpus; the machine is shared, so raise it only
# when it is idle.
#
# LYRA_FUZZ_GC_STRESS=1 builds with -DLYRA_GC_STRESS=ON (src/gc/README.md):
# every allocation collects, so a value the parser forgot to root is freed
# under it and ASan reports the use after free. Several times slower.

set -euo pipefail

usage() {
    sed -n '2,27p' "$0" >&2
    exit 2
}

[ $# -ge 1 ] || usage
target=$1
shift
seconds=60
repro=
if [ "${1:-}" = --repro ]; then
    [ $# -ge 2 ] || usage
    repro=$(realpath "$2")
    shift 2
elif [ $# -ge 1 ] && [ "$1" != -- ]; then
    seconds=$1
    shift
fi
[ "${1:-}" = -- ] && shift

root=$(cd "$(dirname "$0")/.." && pwd)
[ -f "$root/fuzz/fuzz_$target.c" ] || { echo "run.sh: no target fuzz/fuzz_$target.c" >&2; exit 2; }

# The vcpkg toolchain: this checkout's submodule, else $VCPKG_ROOT's (wsl.py
# sets it). The fuzz targets need none of vcpkg's libraries, but configuring
# the project does.
toolchain=$root/external/vcpkg/scripts/buildsystems/vcpkg.cmake
if [ ! -f "$toolchain" ] && [ -n "${VCPKG_ROOT:-}" ]; then
    toolchain=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake
fi
# libFuzzer's runtime is in compiler-rt, which a clang install may lack.
if ! ls "$(clang -print-resource-dir 2>/dev/null)"/lib/*/libclang_rt.fuzzer*.a >/dev/null 2>&1; then
    echo "run.sh: clang's libFuzzer runtime is missing; install compiler-rt" \
         "(Fedora: dnf install compiler-rt)" >&2
    exit 1
fi

build=$root/build-fuzz
stress=OFF
if [ "${LYRA_FUZZ_GC_STRESS:-0}" = 1 ]; then
    build=$root/build-fuzz-stress
    stress=ON
fi
log=$build/build.log
if [ ! -f "$build/CMakeCache.txt" ]; then
    # -O1: libFuzzer's usual level, several times faster than -O0 under ASan.
    mkdir -p "$build"
    cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS=-O1 \
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
        -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DLYRA_FUZZ=ON -DLYRA_GC_STRESS=$stress \
        >"$log" 2>&1 || { tail -40 "$log"; exit 1; }
fi
cmake --build "$build" --target "fuzz_$target" -j "$(nproc)" >>"$log" 2>&1 ||
    { tail -40 "$log"; exit 1; }
bin=$build/fuzz/fuzz_$target

if [ -n "$repro" ]; then
    exec "$bin" "$@" "$repro"
fi

state=${LYRA_FUZZ_HOME:-$HOME/.cache/lyra-fuzz}/$target
mkdir -p "$state/corpus" "$state/artifacts"
seeds=$(mktemp -d)
trap 'rm -rf "$seeds"' EXIT
cp "$root"/fuzz/corpus/* "$seeds/"
n=0
while IFS= read -r -d '' f; do
    n=$((n + 1))
    cp "$f" "$seeds/lyra-$n.lyra"
done < <(cd "$root" && git ls-files -z '*.lyra')

command -v llvm-symbolizer >/dev/null ||
    echo "run.sh: no llvm-symbolizer, so stacks will show addresses, not functions" \
         "(Fedora: dnf install llvm)" >&2

jobs=${LYRA_FUZZ_JOBS:-1}
echo "fuzz: $target for ${seconds}s, $jobs job(s), GC stress $stress;" \
     "corpus $state/corpus ($(ls "$state/corpus" | wc -l) inputs)"
before=$(ls "$state/artifacts" | wc -l)
deadline=$(($(date +%s) + seconds))

# One fuzzing process, restarted after each crash, leak or timeout until the
# deadline, so one run can find several bugs. (libFuzzer's own -fork mode
# would do this, but its parent process segfaults in
# GlobalEnv::secondsSinceProcessStartUp with clang 23.) The first corpus
# directory is where new inputs go; the seeds are read-only, and -reload
# picks up what the other jobs add. -close_fd_mask=2 silences the parser's
# diagnostics (libFuzzer keeps its own report on a copy of stderr); --repro
# shows them.
worker() {
    local status=0 left start
    while left=$((deadline - $(date +%s))); [ "$left" -gt 0 ]; do
        status=0
        start=$(date +%s)
        "$bin" "$state/corpus" "$seeds" -dict="$root/fuzz/lyra.dict" \
            -max_total_time="$left" -timeout=10 -max_len=4096 -close_fd_mask=2 \
            -artifact_prefix="$state/artifacts/" -print_final_stats=1 "$@" || status=$?
        [ "$status" -ne 0 ] || break
        # Failing again at once means a corpus or seed input fails, or the
        # same shallow bug was found again: stop rather than save artifacts
        # for it over and over.
        # With under 5s left there was no restart to give up on, so say
        # nothing: the artifact list below reports what was found.
        if [ $(($(date +%s) - start)) -lt 5 ]; then
            [ "$left" -lt 5 ] ||
                echo "run.sh: failed within 5s of starting: a corpus input fails, or the same bug was found again at once (see above)" >&2
            break
        fi
    done
    return "$status"
}

status=0
if [ "$jobs" -eq 1 ]; then
    worker "$@" || status=$?
else
    # Each job logs to its own file; their interleaved output is unreadable.
    mkdir -p "$state/logs"
    pids=()
    for k in $(seq "$jobs"); do
        worker "$@" >"$state/logs/job-$k.log" 2>&1 &
        pids+=($!)
    done
    for pid in "${pids[@]}"; do wait "$pid" || status=$?; done
    for k in $(seq "$jobs"); do
        echo "--- job $k ($state/logs/job-$k.log)"
        grep -E '^(#[0-9]+.*(DONE|pulse)|stat::)' "$state/logs/job-$k.log" | tail -6
    done
fi
after=$(ls "$state/artifacts" | wc -l)
echo "fuzz: $target done; corpus $(ls "$state/corpus" | wc -l) inputs;" \
     "$((after - before)) new artifact(s) in $state/artifacts"
if [ "$after" -ne "$before" ]; then
    ls -t "$state/artifacts" | head -n $((after - before))
    # A clean restart after a failure resets the worker's status; new
    # artifacts still mean this run found something.
    [ "$status" -ne 0 ] || status=1
fi
exit $status
