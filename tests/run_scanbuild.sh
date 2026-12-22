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

# always analyze from scratch: an up-to-date build dir skips everything
rm -rf "$build"

# opt-in checkers that are meaningful for a plain C program
# (kept in sync with the EVIL_ANALYZER_CHECKERS list in CMakeLists.txt)
checkers=(
	-analyzer-config mode=deep
	-enable-checker core.BitwiseShift
	-enable-checker deadcode.DeadStores
	-enable-checker optin.core.EnumCastOutOfRange
	-enable-checker optin.core.FixedAddressDereference
	-enable-checker optin.core.UnconditionalVAArg
	-enable-checker optin.performance.Padding
	-enable-checker optin.portability.UnixAPI
	-enable-checker optin.taint.GenericTaint
	-enable-checker optin.taint.TaintedAlloc
	-enable-checker optin.taint.TaintedDiv
	-enable-checker security.insecureAPI.DeprecatedOrUnsafeBufferHandling
	-enable-checker security.insecureAPI.UncheckedReturn
	-enable-checker unix.Errno
	-enable-checker unix.StdCLibraryFunctions
	-enable-checker unix.Stream
	-enable-checker unix.cstring.BadSizeArg
	-enable-checker unix.cstring.NotNullTerminated
	-enable-checker unix.cstring.NullArg
)

scan-build --status-bugs -o "$report" "${checkers[@]}" \
	cmake -S "$src" -B "$build" -G Ninja \
	-DCMAKE_C_COMPILER=clang \
	-DCMAKE_C_FLAGS=-std=gnu23 \
	-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld \
	-DCMAKE_BUILD_TYPE=Debug || exit $?

scan-build --status-bugs -o "$report" "${checkers[@]}" cmake --build "$build"
status=$?
echo "scan-build report: $report"
exit $status
