# Arith-for requires exactly three semicolon-separated fields.

"$BASH" -c 'for ((i=0; i<2; i++)); do echo ok$i; done'
echo "valid=$?"
"$BASH" -c 'for ((i=0; ; )); do echo empty; break; done'
echo "empty=$?"
"$BASH" -c 'for ((i=0; "i < 2"; i++)); do echo q$i; done'
echo "quoted=$?"

"$BASH" -c 'for ((i=0)); do echo bad; break; done'; echo "one=$?"
"$BASH" -c 'for ((i=0; i<2)); do echo bad; done'; echo "two=$?"
"$BASH" -c 'for ((i=0; "i < 2")); do echo bad; done'; echo "quoted_two=$?"
"$BASH" -c 'for ((i=0; i<1; i++; )); do echo bad; done'; echo "extra=$?"

# Arithmetic errors in init/cond/step stop the loop with status 1.
"$BASH" -c 'for ((i=2/0; i<4; i++)); do echo bad; done; echo "init_err=$?"'
"$BASH" -c 'for ((j=; ;)); do echo bad; done; echo "empty_init=$?"'
"$BASH" -c 'for ((i=0; 4/0; i++)); do echo bad; done; echo "cond_err=$?"'
"$BASH" -c 'for ((i=0; i<2; 7++)); do echo $i; done; echo "step_err=$?"'

echo "Execution finish:t_fix_arith_for.sh"
