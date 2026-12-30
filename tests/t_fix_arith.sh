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

echo "Execution finish:t_fix_arith.sh"
