#!/usr/bin/env bash
# DEBUG trap parent-side pipeline/async execution, inheritance, and xtrace depth.

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/pipe.sh" <<'EOF'
trap 'echo "D:[$BASH_COMMAND]"' DEBUG
: | :
EOF
echo "== pipeline parent trap =="
"$BASH" "$TMP/pipe.sh"

cat > "$TMP/side.sh" <<'EOF'
x=0
trap 'x=$((x+1))' DEBUG
: & wait
echo "x=$x"
EOF
echo "== async parent side effect =="
"$BASH" "$TMP/side.sh"

cat > "$TMP/args.sh" <<'EOF'
set -- a b
trap 'echo "D:[$*]:$#"' DEBUG
:
EOF
echo "== positional params =="
"$BASH" "$TMP/args.sh"

cat > "$TMP/sub-noT.sh" <<'EOF'
trap 'echo "D:[$BASH_COMMAND]"' DEBUG
( : )
EOF
cat > "$TMP/sub-T.sh" <<'EOF'
set -T
trap 'echo "D:[$BASH_COMMAND]"' DEBUG
( : )
EOF
echo "== subshell inheritance =="
"$BASH" "$TMP/sub-noT.sh"
"$BASH" "$TMP/sub-T.sh"

cat > "$TMP/func-T.sh" <<'EOF'
set -T
f() { :; }
trap 'echo "D:[$BASH_COMMAND]:[${FUNCNAME[*]:-}]"' DEBUG
f
EOF
echo "== function entry and body =="
"$BASH" "$TMP/func-T.sh"

cat > "$TMP/xtrace.sh" <<'EOF'
D=$1
exec {xfd}>"$D/trace"
BASH_XTRACEFD=$xfd
trap ':' DEBUG
set -x
: | :
set +x
trap - DEBUG
exec {xfd}>&-
sort "$D/trace"
EOF
mkdir -p "$TMP/xt"
echo "== DEBUG trap xtrace nesting =="
"$BASH" "$TMP/xtrace.sh" "$TMP/xt"

echo "== DEBUG trap with unset/redefine of running function =="
cat > "$TMP/dbg_unset.sh" <<'EOF'
trap 'echo dbg' DEBUG
f() { unset -f f; echo inside; }
f
echo after
g() { g() { echo redefined; }; echo old; }
g
g
EOF
"$BASH" "$TMP/dbg_unset.sh" 2>&1 | grep -v '^bash:'

echo "Execution finish:t_fix_debug_trap.sh"
