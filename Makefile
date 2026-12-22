# convenience wrapper around the CMake presets

CLANG := $(shell command -v clang)

.PHONY: dev release staticrelease san test test-san test-leak scan format clean oils

dev:
	cmake --preset dev
	cmake --build --preset dev

release:
	cmake --preset release -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset release

staticrelease:
	cmake --preset static -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset static

san:
	cmake --preset asan -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset asan

test:
	cmake --preset release -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset release
	@/usr/bin/time -v cmake --build --preset release --target check
	@/usr/bin/time -v cmake --build --preset release --target check-bash
	@/usr/bin/time -v cmake --build --preset release --target check-oils
	@$(MAKE) --no-print-directory test-san
	@$(MAKE) --no-print-directory scan

# ASan + UBSan; UBSan errors are fatal and stack use-after-return is on
test-san:
	cmake --preset asan -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset asan
	@/usr/bin/time -v env UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	EVIL_ASAN_OPTIONS=detect_leaks=0:disable_coredump=0:detect_stack_use_after_return=1 \
	cmake --build --preset asan --target check

# diagnostic: report leaks (arena and shell-lifetime state suppressed);
# exitcode=0 keeps it non-gating while leaks remain
test-leak:
	cmake --preset asan -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset asan
	@/usr/bin/time -v env UBSAN_OPTIONS=halt_on_error=1 \
	LSAN_OPTIONS=suppressions=$(CURDIR)/tests/lsan.supp:exitcode=0 \
	EVIL_ASAN_OPTIONS=detect_leaks=1:disable_coredump=0 \
	cmake --build --preset asan --target check
	cmake --preset dev
	cmake --build --preset dev --target scan-build

scan:
	cmake --preset dev
	cmake --build --preset dev --target scan-build

# oils spec suite (report only), needs OILS_DIR (default /mnt/data/git/oils)
oils:
	cmake --preset release -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset release
	cmake --build --preset release --target check-oils

format:
	cmake --preset dev
	cmake --build --preset dev --target format

clean:
	rm -rf build 
