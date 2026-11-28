#!/bin/sh
# Run every benchmark workload, one process each (peak memory is per process).
#   bench/run.sh PATH/TO/lyra_bench [N]
set -e
bin=${1:?usage: bench/run.sh PATH/TO/lyra_bench [N]}
n=${2:-100000}
for w in tail-loop fn-loop map; do
    "$bin" "$w" "$n"
done
