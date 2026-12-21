# convenience wrapper around the CMake presets

CLANG := $(shell command -v clang)

.PHONY: dev release san test scan format clean

dev:
	cmake --preset dev
	cmake --build --preset dev

release:
	cmake --preset release
	cmake --build --preset release

san:
	cmake --preset asan
	cmake --build --preset asan

test:
	cmake --preset release -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset release
	cmake --preset asan -DCMAKE_C_COMPILER=$(CLANG)
	cmake --build --preset asan
	@/usr/bin/time -v sh -c 'set +e; \
	cmake --build --preset release --target check & p1=$$!; \
	cmake --build --preset asan --target check & p2=$$!; \
	wait $$p1; s1=$$?; wait $$p2; s2=$$?; \
	[ $$s1 -eq 0 ] && [ $$s2 -eq 0 ]'
	cmake --preset dev
	cmake --build --preset dev --target scan-build

scan:
	cmake --preset dev
	cmake --build --preset dev --target scan-build

format:
	cmake --preset dev
	cmake --build --preset dev --target format

clean:
	rm -rf build 
