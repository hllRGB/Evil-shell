# Targeted regression tests for semantics, glob, read and input fixes.

# SEM-03: trap reset and leading-dash actions.
"$BASH" -c 'trap -- "-x" INT; trap -p INT'
"$BASH" -c 'trap "echo hi" INT; trap - INT; trap -p INT; kill -INT $$; echo alive'; echo "trap_reset=$?"

# SEM-04: glob with duplicate slashes and quoted wildcards.
mkdir -p "$TMPDIR/gd"
touch "$TMPDIR/gd/a.txt"
( cd "$TMPDIR"; echo gd//*.txt )
shopt -u globstar
echo "*.txt"
shopt -s globstar
echo "**"
echo "*.txt"

# SEM-07: read -r/-N must preserve literal 0x01 bytes.
printf 'a\001b\n' | { IFS= read -r x; printf '%s' "$x" | od -An -t x1; }
printf 'a\001b\n' | { IFS= read x; printf '%s' "$x" | od -An -t x1; }
printf 'a\001b\n' | { IFS= read -r -N 3 x; printf '%s' "$x" | od -An -t x1; }

# SEM-07: read -t uses one deadline across reads.
sleep 0.3 | { read -t 0.1 x; echo "read_t=$?"; }

# SEM-07: compgen -V respects readonly/noassign.
readonly ro_var=1
"$BASH" -c 'readonly ro_var=1; compgen -V ro_var >/dev/null; echo "ro=$?"'
"$BASH" -c 'compgen -V 1bad >/dev/null; echo "bad=$?"'

# Parser: digits after >& are a dup target, not the next IO number.
"$BASH" -c 'sh -c "echo err >&2" 2>&1>/dev/null; echo "dup_chain=$?"'

# SEM-08: kill rejects values that truncate into pid_t.
"$BASH" -c 'kill -0 4294967295; echo "kill=$?"'

# SEM-08: directories and binary scripts are rejected, pipe input is preserved.
mkdir -p "$TMPDIR/adir"
"$BASH" "$TMPDIR/adir"; echo "dir=$?"
printf 'echo hi\0\n' > "$TMPDIR/bin.sh"
"$BASH" "$TMPDIR/bin.sh"; echo "bin=$?"
printf 'echo one\necho two\n' | "$BASH"; echo "pipe=$?"
echo "Execution finish:t_fix_semantics.sh"
