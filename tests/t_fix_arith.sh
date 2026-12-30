# Arithmetic expansion quoting/escaping and lvalue/error semantics.

"$BASH" -c 'foo=1; echo $(( "1+$foo" ))'
"$BASH" -c 'echo $(( "1 + 2" ))'
"$BASH" -c "foo=1; echo \$(( 'foo' ))"; echo "sq=$?"
"$BASH" -c "echo \$(( '1 + 2' ))"; echo "sq_expr=$?"
"$BASH" -c "echo \$(( 1\\ +\\ 2 ))"; echo "esc_space=$?"
"$BASH" -c "foo=1; echo \$(( '1+\$foo' ))"; echo "sq_expand=$?"
"$BASH" -c "foo=1; x='\$foo'; echo \$(( x ))"; echo "val_dollar=$?"
"$BASH" -c "foo=1; let '\$foo'; echo rc=\$?"; echo "let_dollar=$?"
"$BASH" -c "echo \$(( \$'\\x31' ))"; echo "ansi_c=$?"

# Invalid assignment to an inc/dec result must not mutate the variable.
"$BASH" -c 'x=4; echo $(( --x=7 )); echo "x=$x"'; echo "pre_dec_assign=$?"
"$BASH" -c 'x=4; echo $(( ++x=7 )); echo "x=$x"'; echo "pre_inc_assign=$?"
"$BASH" -c 'x=4; echo $(( x++=7 )); echo "x=$x"'; echo "post_inc_assign=$?"
"$BASH" -c 'x=4; echo $(( x--=7 )); echo "x=$x"'; echo "post_dec_assign=$?"
"$BASH" -c 'x=4; echo $(( x++ + 1 )); echo "x=$x"'; echo "valid_inc=$?"

# Array subscripts in assignments are evaluated after the RHS.
"$BASH" -c 'n=0; (( a[n]=++n )); echo "rc=$? n=$n ${a[0]-} ${a[1]-}"'
"$BASH" -c 'n=0; (( (a[n]=++n)<7&&a[0] )); echo "rc=$? n=$n ${a[*]}"'
"$BASH" -c 'n=0 a="(a[n]=++n)<7&&a[0]"; ((a[0])); echo "rc=$? n=$n ${a[*]}"'
"$BASH" -c 'n=0 a="(a[n]=n++)<7&&a"; ((a)); echo "rc=$? n=$n ${a[*]}"'

# Integer += evaluates the old value and RHS as separate arithmetic expressions.
"$BASH" -c 'x="2+3"; declare -i x; x+=4; echo "x=$x"'
printf 'x=4+\ndeclare -i x\nx+=7 y=4\necho "x=$x y=${y-unset}"\n' > "$TMPDIR/arith_iadd.sh"
"$BASH" "$TMPDIR/arith_iadd.sh"; echo "iadd_file=$?"
"$BASH" -c 'x=4+; declare -i x; x+=7 y=4; echo "x=$x y=${y-unset}"'; echo "iadd_c=$?"
"$BASH" -c 'x=2; declare -i x; x+="4+"; echo "x=$x"'; echo "iadd_bad_rhs=$?"
"$BASH" -c 'x=2; declare -i x; x+=""; echo "x=$x"'; echo "iadd_empty_rhs=$?"

# Empty quoted subscripts and array_expand_once/assoc_expand_once.
cat > "$TMPDIR/arith_sub.sh" <<'EOF'
declare -a a
a[0]=5
(( a[""]=24 )); echo "empty_cmd=$? a0=${a[0]}"
: $(( a[""]=25 )); echo "empty_sub=$? a0=${a[0]}"
(( a[" "]=11 )); echo "space=$? a0=${a[0]}"
let 'a[""]=26'; echo "let_empty=$? a0=${a[0]}"
let "a[\" \"]"=18; echo "let_space=$? a0=${a[0]}"
shopt -s assoc_expand_once
let 'a[""]=27'; echo "let_empty_on=$? a0=${a[0]}"
let "a[\" \"]"=19; echo "let_space_on=$? a0=${a[0]}"
(( a[\" \"]=16 )); echo "esc_space_on=$? a0=${a[0]}"
(( a[""]=28 )); echo "empty_cmd_on=$? a0=${a[0]}"
EOF
"$BASH" "$TMPDIR/arith_sub.sh"

# Self-referential arithmetic values report recursion, not a generic syntax error.
r=$("$BASH" -c 'a=b; b=a; echo $(( a + 7 ))' 2>&1)
case $r in
*"expression recursion level exceeded"*) echo "recursion_msg=ok" ;;
*) echo "recursion_msg=bad" ;;
esac
"$BASH" -c 'a=b; b=a; echo $(( a + 7 ))'; echo "recursion_rc=$?"

echo "Execution finish:t_fix_arith.sh"
