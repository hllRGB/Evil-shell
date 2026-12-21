# convenience wrapper around the CMake presets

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
	cmake --preset dev
	cmake --build --preset dev --target check

scan:
	cmake --preset dev
	cmake --build --preset dev --target scan-build

format:
	cmake --preset dev
	cmake --build --preset dev --target format

clean:
	rm -rf build release-build
