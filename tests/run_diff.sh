#!/bin/bash
# Differential test runner: run each test under bash and under evil and
# compare stdout. stderr is intentionally discarded: the shells word their
# diagnostics differently, only the observable stdout matters.
# usage: run_diff.sh <evil-binary> <test.sh>...

evil=$1
shift
fail=0
for t in "$@"; do
	name=$(basename "$t")
	bo=$(mktemp)
	eo=$(mktemp)
	bash "$t" > "$bo" 2>/dev/null
	"$evil" "$t" > "$eo" 2>/dev/null
	if diff -q "$bo" "$eo" > /dev/null; then
		echo "PASS $name"
	else
		echo "FAIL $name"
		diff -u "$bo" "$eo" | head -20
		fail=1
	fi
	rm -f "$bo" "$eo"
done
exit $fail
