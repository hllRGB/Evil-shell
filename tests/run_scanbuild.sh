#!/bin/bash
# Run clang's scan-build (static analyzer with HTML report) over a fresh
# build directory. Reports land in design/findings/scan-build/.
# usage: run_scanbuild.sh [build-dir]
set -u

src=$(cd "$(dirname "$0")/.." && pwd)
build=${1:-$src/build/scan}
report=$src/design/findings/scan-build

if ! command -v scan-build >/dev/null; then
	echo "scan-build not installed"
	exit 2
fi

mkdir -p "$report"

scan-build --status-bugs -o "$report" \
	cmake -S "$src" -B "$build" -G Ninja \
	-DCMAKE_C_COMPILER=clang \
	-DCMAKE_C_FLAGS=-std=gnu23 \
	-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld \
	-DCMAKE_BUILD_TYPE=Debug || exit $?

scan-build --status-bugs -o "$report" cmake --build "$build"
status=$?
echo "scan-build report: $report"
exit $status
