#!/bin/sh
# Run every benchmark workload once under the given shell. This is the
# training corpus for PGO / AutoFDO builds: usage: train.sh <shell>
shell=${1:?usage: train.sh <shell>}
d=$(dirname "$0")
for w in "$d"/workloads/*.sh; do
        "$shell" "$w" || true
done
