# convenience wrapper around the CMake presets

CLANG := $(shell command -v clang)

.PHONY: dev release nrelease staticrelease san test test-san test-leak test-pty scan format clean oils pgo autofdo release++ bench

dev:
	cmake --preset dev
	cmake --build --preset dev

nrelease:
	cmake --preset nrelease -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset nrelease

release:
	cmake --preset release -DCMAKE_C_COMPILER=$(CLANG) -DEVIL_ENABLE_DEBUG=ON -DEVIL_ENABLE_HELP=ON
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

test-pty:
	cmake --preset release -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset release
	@cmake --build --preset release --target check-pty

scan:
	cmake --preset dev
	cmake --build --preset dev --target scan-build

# oils spec suite (report only), needs OILS_DIR (default /mnt/data/git/oils)
oils:
	cmake --preset release -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset release
	cmake --build --preset release --target check-oils

# profile-guided build: train on the test suites, then rebuild with the profile
PGO_DIR := build/pgo
PGO_PROF := $(PGO_DIR)/evil.profdata
PGO_OPT := -O3 -flto=full -march=native -fno-omit-frame-pointer

pgo:
	rm -rf $(PGO_DIR)
	mkdir -p $(PGO_DIR)/profraw $(PGO_DIR)/tmp
	cmake -S . -B $(PGO_DIR)/gen -G Ninja -DCMAKE_C_COMPILER=$(CLANG) \
	  -DCMAKE_BUILD_TYPE=Release \
	  -DCMAKE_C_FLAGS="-std=gnu23 $(PGO_OPT) -fprofile-instr-generate" \
	  -DCMAKE_EXE_LINKER_FLAGS="-fuse-ld=lld -flto=full -fprofile-instr-generate"
	cmake --build $(PGO_DIR)/gen
	for t in tests/t_*.sh; do \
	  TMPDIR=$(CURDIR)/$(PGO_DIR)/tmp \
	  LLVM_PROFILE_FILE=$(CURDIR)/$(PGO_DIR)/profraw/$$(basename $$t).profraw \
	    $(PGO_DIR)/gen/evil $$t >> $(PGO_DIR)/train.log 2>&1 || true; \
	done
	bench/gen.sh
	for w in bench/workloads/*.sh; do \
	  TMPDIR=$(CURDIR)/$(PGO_DIR)/tmp \
	  LLVM_PROFILE_FILE=$(CURDIR)/$(PGO_DIR)/profraw/bench-$$(basename $$w).profraw \
	    $(PGO_DIR)/gen/evil $$w >> $(PGO_DIR)/train.log 2>&1 || true; \
	done
	llvm-profdata merge -o $(PGO_PROF) $(PGO_DIR)/profraw/*.profraw
	cmake -S . -B $(PGO_DIR)/use -G Ninja -DCMAKE_C_COMPILER=$(CLANG) \
	  -DCMAKE_BUILD_TYPE=Release \
	  -DCMAKE_C_FLAGS="-std=gnu23 $(PGO_OPT) -fprofile-instr-use=$(CURDIR)/$(PGO_PROF)" \
	  -DCMAKE_EXE_LINKER_FLAGS="-fuse-ld=lld -flto=full -fprofile-instr-use=$(CURDIR)/$(PGO_PROF)"
	cmake --build $(PGO_DIR)/use
	@echo "PGO binary: $(PGO_DIR)/use/evil"

# AutoFDO: sample the training runs with perf, convert with llvm-profgen
AUTOFDO_DIR := build/autofdo
AUTOFDO_PROF := $(AUTOFDO_DIR)/evil.afdo

autofdo:
	rm -rf $(AUTOFDO_DIR)
	mkdir -p $(AUTOFDO_DIR)/tmp
	cmake -S . -B $(AUTOFDO_DIR)/gen -G Ninja -DCMAKE_C_COMPILER=$(CLANG) \
	  -DCMAKE_BUILD_TYPE=Release \
	  -DCMAKE_C_FLAGS="-std=gnu23 $(PGO_OPT) -g" \
	  -DCMAKE_EXE_LINKER_FLAGS="-fuse-ld=lld -flto=full"
	cmake --build $(AUTOFDO_DIR)/gen
	bench/gen.sh
	perf record -q -o $(AUTOFDO_DIR)/perf.data -e cycles:u -b -- \
	  bash -c 'for t in tests/t_*.sh; do \
	    TMPDIR=$(CURDIR)/$(AUTOFDO_DIR)/tmp $(CURDIR)/$(AUTOFDO_DIR)/gen/evil $$t; \
	  done; \
	  for w in bench/workloads/*.sh; do \
	    TMPDIR=$(CURDIR)/$(AUTOFDO_DIR)/tmp $(CURDIR)/$(AUTOFDO_DIR)/gen/evil $$w; \
	  done' >> $(AUTOFDO_DIR)/train.log 2>&1
	llvm-profgen --binary=$(CURDIR)/$(AUTOFDO_DIR)/gen/evil \
	  --perfdata=$(CURDIR)/$(AUTOFDO_DIR)/perf.data \
	  --output=$(CURDIR)/$(AUTOFDO_PROF)
	cmake -S . -B $(AUTOFDO_DIR)/use -G Ninja -DCMAKE_C_COMPILER=$(CLANG) \
	  -DCMAKE_BUILD_TYPE=Release \
	  -DCMAKE_C_FLAGS="-std=gnu23 $(PGO_OPT) -fauto-profile=$(CURDIR)/$(AUTOFDO_PROF)" \
	  -DCMAKE_EXE_LINKER_FLAGS="-fuse-ld=lld -flto=full -fauto-profile=$(CURDIR)/$(AUTOFDO_PROF)"
	cmake --build $(AUTOFDO_DIR)/use
	@echo "AutoFDO binary: $(AUTOFDO_DIR)/use/evil"

# release with every profile available. Combining -fprofile-instr-use and
# -fauto-profile in one build was measured slower than PGO alone, so each
# profile produces its own binary; PGO is the primary one.
release++: pgo autofdo
	@echo "release++ artifacts:"
	@echo "  PGO (primary):    $(PGO_DIR)/use/evil"
	@echo "  AutoFDO:          $(AUTOFDO_DIR)/use/evil"

# benchmark the current release build against bash (see bench/bench.py)
bench: release
	@python3 bench/bench.py

format:
	cmake --preset dev
	cmake --build --preset dev --target format

clean:
	rm -rf build 
