# Evil Shell

**A blazing-fast, lightweight, Bash-compatible shell written in pure C (C23).**

Evil Shell (`evil`) aims to run real-world Bash scripts and interactive setups without the weight — or the startup cost — of a full Bash implementation.

## Highlights && Limitations

- **Bash compatibility** — runs everyday scripts, interactive prompts, completion, and shell frameworks.
- **Interactive shell IS READY** — supports line editing, history, programmable completion, prompts, job control, and `ble.sh`.
- **Small & fast** — pure C23 implementation, no runtime dependencies beyond libc (readline is optional).
- **Drop-in workflow** — invoke it as `evil` or use it as your interactive/login shell.
---
- Still in EARLY development — the code changes rapidly. **Master is rolling release.**
- CURRENTLY EXPERIMENTAL, not ready for production use.
- **Memory safety issues stiil needs my effort**

### Works with

| Project / Tool | Status |
| --- | --- |
| `ble.sh` | Works (We need your test!) |
| `oh-my-bash` | Works (We need your test!) |
| `bash-completion` | Works |
| Portage | Works (most components; `.ebuild`s still need testing) |
| `bashtop` / `neofetch` | Works |
| Arch Linux tools (`mkinitcpio`, `makepkg`, `genfstab`) | Works |
| `ldd` | Works |

**And more!**

Tested Evil Shell with something? Please add it to [`COMPATIBILITY.md`](COMPATIBILITY.md) so we can track verified software and packages — see the format in the file header.

Found a compatibility issue? Please [open an issue](https://github.com/hllRGB/Evil-shell/issues) — reports are very welcome.

## Performance

Evil Shell is incredibly fast — even **2x faster than `dash`** under certain workloads.

<img width="1321" height="372" alt="Evil Shell is faster than dash" src="https://github.com/user-attachments/assets/5dad5eb3-1782-44d6-a749-7ff71317b7ee" />

## Build

### Requirements

- `clang`
- `llvm`
- `lld`
- `cmake`
- `ninja`
- `bash`
- `python`
- `make` (optional, for convenience targets)

Tested with clang/llvm/lld 23.1.7/8.

### Build with Make

```bash
make dev       # Debug build
make release   # Release build
make test      # Run tests
make bench     # Run benchmarks
make clean     # Remove build artifacts
```

For the full set of targets, see the [`Makefile`](Makefile). The Make targets wrap `cmake` and friends; you can also drive the build directly with CMake presets.

## License

Evil Shell is licensed under the `GNU General Public License v2 or later`. See [`LICENSE`](LICENSE) for details.
