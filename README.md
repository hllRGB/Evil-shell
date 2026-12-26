# Evil Shell

**Blazing fast & lightweight bash-compatible modern shell**, written in pure C (C23).

## Compatibility

These projects/programs run directly and correctly under `evil` (with more to be explored):

```text
portage (all components)
bashtop
neofetch
mkinitcpio (Arch Linux)
makepkg (Arch Linux)
genfstab
ldd
```

## Performance

Incredibly fast — even 2x faster than dash under certain circumstances.

<img width="1321" height="372" alt="evil_is_faster_than_dash" src="https://github.com/user-attachments/assets/5dad5eb3-1782-44d6-a749-7ff71317b7ee" />

## Limitations

- Still in early development; the code changes rapidly.
- No interactive-mode builtins yet (e.g. `complete`, `bind`), but there is readline support for basic line editing.
- Not very stable.
- Android/Termux builds need manual adaptation (Android API 31 required).
- Not ready for production use.

## How to run

You need:

```text
clang
llvm
lld
cmake
ninja
bash
python
make (optional, for convenience commands)
```

Tested with clang/llvm/lld 23.1.7/8.

See the `Makefile` for build commands:

```bash
cat Makefile
```

Or simply use these `make` targets, which invoke `cmake` and friends:

```bash
make dev       # Debug build
make release   # Release build
make test      # Run tests
make bench     # Run benchmarks
make clean     # Remove build artifacts
```
