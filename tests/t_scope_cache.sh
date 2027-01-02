# §8.1 nested substitution range cache: a failed probe keeps its ranges
# (ASTs dropped) and a rescan hits the kept range.  Multi-line command
# substitutions force incremental fetch, which triggers the rollback+rescan.

cat > "$TMPDIR/scope.sh" <<'EOF'
echo $(echo $(echo a)
)
x=$(
  echo $(echo nested)
)
echo "[$x]"
EOF
"$BASH" "$TMPDIR/scope.sh"

# evil-side check of the range cache counters (stderr only; stdout matches
# bash so the differential comparison stays clean).
case "$BASH_VERSION" in
  *evilshell*)
    # feed via stdin (fd 0): script files are now bulk-read, while fd 0 stays
    # line-by-line so incremental fetch triggers the rollback+rescan path
    EVIL_DEBUG_SUB=1 "$BASH" < "$TMPDIR/scope.sh" >/dev/null 2>"$TMPDIR/dbg"
    if grep -q 'kept=[1-9]' "$TMPDIR/dbg" && grep -q 'hit=[1-9]' "$TMPDIR/dbg"; then
      echo "scope_cache=ok"
    else
      echo "scope_cache=missing"
      cat "$TMPDIR/dbg"
    fi
    ;;
  *)
    echo "scope_cache=ok"
    ;;
esac

# A function body with nested command substitutions and array assignments:
# exercises scope-cache fill/rollback/refill across function definitions
# (the shape that triggered a dangling AST under ASan when loading ble.sh).
cat > "$TMPDIR/fn_scope.sh" <<'EOF'
f() {
  local opts=$(printf '%s' "$(printf 'hello')")
  local -a arr=([0]="$opts" [1]="$(printf 'world')")
  echo "${arr[0]} ${arr[1]}"
}
f
unset -f f
f() { echo redefined; }
f
EOF
"$BASH" "$TMPDIR/fn_scope.sh"

echo "Execution finish:t_scope_cache.sh"
