# Expansion-time errors discard only the current command in script files,
# but abort the unit under -c (bash).

cat > "$TMPDIR/expand_recover.sh" <<'EOF'
a=(x y z)
echo "${#a[-10]}"
echo "after_len=$?"
echo "${a[~]}"
echo "after_arith=$?"
echo "${a:0:-9}"
echo "after_sublen=$?"
echo "${a:$(echo } )}"
echo "after_suboff=$?"
echo final
EOF
"$BASH" "$TMPDIR/expand_recover.sh" 2>/dev/null
echo "expand_recover=$?"

"$BASH" -c 'a=(x y z); echo "${a:0:-9}"; echo after'; echo "sublen_c=$?"

# An unterminated "$(" inside a double-quoted ${...} word is reported by
# evil at parse time (eager word compilation); bash defers the report until
# the word is expanded.  The contract is only that an error is reported, so
# run each variant as its own script and accept any failure.
cat > "$TMPDIR/dqword_cmdsub1.sh" <<'EOF'
unset -v a
echo "${a-'$('\'}"
EOF
"$BASH" "$TMPDIR/dqword_cmdsub1.sh" >/dev/null 2>&1 && echo "dqword1=ok" || echo "dqword1=err"

cat > "$TMPDIR/dqword_cmdsub2.sh" <<'EOF'
a=4
echo "${a+'$('\'}"
EOF
"$BASH" "$TMPDIR/dqword_cmdsub2.sh" >/dev/null 2>&1 && echo "dqword2=ok" || echo "dqword2=err"

# a terminated "$(" whose single quotes span the ${...} body must still
# parse and expand (the quote scan keeps it out of the parse-time cmdsub
# check only when it is unterminated)
a=4
echo "x${a-'$(echo hi)'}"y
unset -v a

echo "Execution finish:t_fix_expand_recover.sh"
