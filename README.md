This program is currently NOT THAT STABLE as it is still in early development; this repository is for code sync and test only.
DON'T replace your system bash with it unless YOU KNOW WHAT ARE YOU DOING.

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
make (for simpler command)
```
tested: clang/llvm/lld 23.1.(7/8)

Read the `Makefile` to get the build command:
```bash
cat Makefile
```

,or directly run
```bash
make release
make clean
make bench
make dev
```
