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
    EVIL_DEBUG_SUB=1 "$BASH" "$TMPDIR/scope.sh" >/dev/null 2>"$TMPDIR/dbg"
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

echo "Execution finish:t_scope_cache.sh"
