#!/bin/bash
# Run bash's own test suite against evsh.
#
# The suite is taken from the unpacked bash source (ref/bash/tests), which is
# gitignored: unpack bash with `eb bash unpack` first. Each `run-*' script
# starts the shell under test via $THIS_SH and diffs its output against the
# expected `.right' file.
#
# usage: run_bash_suite.sh <evsh-binary> [name ...]   (name = run- suffix)
# env:
#   BASH_SUITE_TIMEOUT  per-test timeout in seconds (default 10)
#   BASH_SUITE_STRICT   1 = exit nonzero when a test fails (default 0)
#   BASH_SUITE_DIR     override the suite directory
set -u

evsh=$1
shift
# the suite cd's elsewhere: THIS_SH must be absolute
case $evsh in
	/*) ;;
	*/*) evsh=$(cd "$(dirname "$evsh")" && pwd)/$(basename "$evsh") ;;
	*) evsh=$(command -v "$evsh" || echo "$evsh") ;;
esac

here=$(cd "$(dirname "$0")" && pwd)
suite=${BASH_SUITE_DIR:-$here/../ref/bash/tests}
if [ ! -d "$suite" ]; then
	echo "bash test suite not found at $suite (unpack bash into ref/ first)"
	exit 2
fi

timeout_s=${BASH_SUITE_TIMEOUT:-10}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# build the helper programs the suite expects (recho, zecho, printenv, xcase)
helper_src=${BASH_SUITE_SUPPORT:-$here/../ref/bash/support}
if [ -d "$helper_src" ]; then
	mkdir -p "$tmp/bin"
	for h in recho zecho printenv xcase; do
		if [ -f "$helper_src/$h.c" ]; then
			${CC:-clang} -O1 -o "$tmp/bin/$h" "$helper_src/$h.c" || true
		fi
	done
	PATH=$tmp/bin:$PATH
	export PATH
fi

export THIS_SH=$evsh
export BASH_TSTOUT=$tmp/tstout
export BUILD_DIR=$tmp

cd "$suite" || exit 2

if [ $# -gt 0 ]; then
	tests=""
	for pat in "$@"; do
		for t in run-$pat; do
			[ -e "$t" ] && tests="$tests $t"
		done
	done
else
	tests=$(ls run-* | grep -v -e '^run-all$' -e '^run-minimal$' -e '^run-gprof$')
fi

pass=0
fail=0
failed=""
for t in $tests; do
	# stderr is merged: the diff output is the failure report
	out=$(timeout "$timeout_s" bash "$t" 2>&1)
	st=$?
	printf '%s' "$out" > "$tmp/$t.out"
	if [ $st -eq 0 ] && [ -z "$out" ]; then
		pass=$((pass + 1))
	else
		fail=$((fail + 1))
		failed="$failed $t"
	fi
done

echo "bash test suite: PASS=$pass FAIL=$fail"
[ -n "$failed" ] && echo "failed:$failed"

# keep the per-test output for inspection
mkdir -p "$here/../design/findings/bash-suite"
cp "$tmp"/run-*.out "$here/../design/findings/bash-suite/" 2>/dev/null

if [ "${BASH_SUITE_STRICT:-0}" = 1 ] && [ $fail -gt 0 ]; then
	exit 1
fi
exit 0
