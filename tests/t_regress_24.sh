#!/usr/bin/env bash
# xtrace formatting: quoting, PS4 expansion/depth, eval/substitution, xtracefd.

echo "== quoting =="
"$BASH" --norc --noprofile -xc $'echo "\\e[6n"; echo "a b"; echo "a\'b"; echo "a\\\\b"; echo "a;b"; echo "~"' 2>&1

echo "== ps4 and indirection =="
"$BASH" --norc --noprofile -xc $'PS4="P> "; echo hi; PS4="[$LINENO] "; echo hi2; eval "echo eval"; f(){ g; }; g(){ echo fn; }; f' 2>&1

echo "== assignments and substitutions =="
"$BASH" --norc --noprofile -xc $'x=$(echo sub); y="a b"; z=q; echo "$x $y $z"; (echo sub2)' 2>&1

echo "== cond and arith =="
"$BASH" --norc --noprofile -xc '((1+1)); [[ x == x ]]; echo ok' 2>&1

echo "== xtracefd =="
tf="$TMPDIR/xtracefd.out"
"$BASH" --norc --noprofile -xc "exec 9>$tf; BASH_XTRACEFD=9; echo hi; set +x; echo done" 2>&1
printf 'fd-file:'
cat "$tf"
printf '\n'

echo "Execution finish:t_regress_24.sh"
