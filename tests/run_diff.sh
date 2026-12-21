#!/bin/bash
# Differential test runner: run each test under bash and under evil and
# compare stdout and exit status. Each run gets its own TMPDIR, so the
# same suite can run in parallel against several builds. stderr is kept
# aside and shown only on failure.
# usage: run_diff.sh <evil-binary> <test.sh>...

evil=$1
shift
fail=0
for t in "$@"; do
	name=$(basename "$t")
	tmp=$(mktemp -d)
	bo=$(mktemp)
	eo=$(mktemp)
	be=$(mktemp)
	ee=$(mktemp)
	TMPDIR=$tmp bash "$t" > "$bo" 2> "$be"
	bs=$?
	# the arena keeps memory on purpose (leaks are not test failures);
	# keep the inherited core limit so ulimit -c matches bash
	ASAN_OPTIONS=detect_leaks=0:disable_coredump=0 TMPDIR=$tmp "$evil" "$t" > "$eo" 2> "$ee"
	es=$?
	if diff -q "$bo" "$eo" > /dev/null && [ "$bs" = "$es" ]; then
		echo "PASS $name"
	else
		echo "FAIL $name (status bash=$bs evil=$es)"
		diff -u "$bo" "$eo" | head -20
		head -20 "$ee"
		fail=1
	fi
	rm -rf "$tmp" "$bo" "$eo" "$be" "$ee"
done
exit $fail
