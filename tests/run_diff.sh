#!/bin/bash
# Differential test runner: run each test under bash and under evil and
# compare stdout and exit status. Each run gets its own TMPDIR, so the
# same suite can run in parallel against several builds. stderr is kept
# aside and shown only on failure.
# usage: run_diff.sh <evil-binary> <test.sh>...

evil=$1
shift
# cap the memory a runaway test may use (0 disables). ASan needs a huge
# virtual address space, so there we use its RSS limit instead.
mem_kb=${EVIL_MEM_LIMIT_KB:-2097152}
asan=0
if readelf -sW "$evil" 2>/dev/null | grep -q __asan_init; then
	asan=1
elif ldd "$evil" 2>/dev/null | grep -q libasan; then
	asan=1
fi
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
	# default: no leak reports (the arena keeps memory on purpose) and the
	# inherited core limit, so ulimit -c matches bash. The caller can
	# override for a leak-checking run.
	asan_opts=${EVIL_ASAN_OPTIONS:-detect_leaks=0:disable_coredump=0}
	if [ "$asan" = 1 ]; then
		ASAN_OPTIONS=$asan_opts:hard_rss_limit_mb=$((mem_kb / 1024)) \
			TMPDIR=$tmp "$evil" "$t" > "$eo" 2> "$ee"
		es=$?
	elif [ "$mem_kb" -gt 0 ]; then
		( ulimit -v "$mem_kb"; TMPDIR=$tmp exec "$evil" "$t" ) > "$eo" 2> "$ee"
		es=$?
	else
		TMPDIR=$tmp "$evil" "$t" > "$eo" 2> "$ee"
		es=$?
	fi
	san_bad=0
	if grep -Eq 'ERROR: .*Sanitizer|SUMMARY: .*Sanitizer|runtime error:' "$ee"; then
		san_bad=1
	fi
	if diff -q "$bo" "$eo" > /dev/null && [ "$bs" = "$es" ] && [ "$san_bad" = 0 ]; then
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
