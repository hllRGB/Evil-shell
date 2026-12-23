#!/bin/sh
# Generate the large, never-committed workload inputs.
set -e
d=$(dirname "$0")/workloads
yes : | head -200000 > "$d/parse_noop.sh"
seq 1 200000 | awk '{printf "line_%05d_abcdef\n", $1}' > "$d/data.txt"
