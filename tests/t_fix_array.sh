# Syntax errors in compound array assignments discard only that line.

"$BASH" -c $'echo before\ntest=(first & second)\necho status=$?\necho after'
echo "recover=$?"

# A list cannot be assigned to one array element.
"$BASH" -c $'d=(x)\nd[7]=(abc)\necho status=$? d0=${d[0]}'
echo "elemlist=$?"

# eval and let accept compound-assignment-shaped arguments.
"$BASH" -c 'eval foo=() bar=() qux=( "bash" ); declare -p foo bar qux'
echo "eval_array=$?"
"$BASH" -c 'let a=(5 + 3) b=(4 + 7); echo "$a $b"'
echo "let_array=$?"
"$BASH" -c 'declare -i a; a=(4*3)/2; echo "$a"'
echo "scalar_after_paren=$?"
"$BASH" -c 'set -o posix; a=(1 2); readonly a; readonly -a | grep " a="'
echo "readonly_posix=$?"
"$BASH" -c $'d=(orig)\nd=([]=abcde [1]="test test" [*]=last [-65]=negative )\ndeclare -p d\nd=(orig)\nd=([0]=abcde [1]="test test" [*]=last )\ndeclare -p d\nd=(orig)\nd=([1]="test test" [-65]=negative )\ndeclare -p d'
echo "bad_compound_elem=$?"
"$BASH" -c 'x=(0 1 2 3 4 5); x+=( [-1]=foo ); b=(0 1 2 3 4); b=( [10]=hi [-1]=Y ); declare -p x b'
echo "compound_neg_sub=$?"
"$BASH" -c 'declare -a | grep -E "^declare -a (BASH_ARGC|BASH_ARGV|DIRSTACK|FUNCNAME)(=|$)"'
echo "special_arrays=$?"
"$BASH" -c 'cd /tmp; echo "${DIRSTACK[0]}"'
echo "dirstack_lazy=$?"
"$BASH" -c "declare -a e[10]=test; declare -a e[10]='(test)'; declare -p e"
echo "declare_compound_sub=$?"
"$BASH" -c 'a=(x y z); echo "${#a[-4]}"; echo after'; echo "bad_len_sub=$?"
"$BASH" -c 'a=(x y z); echo "${a[-4]}x"'; echo "bad_elem_sub=$?"
cat > "$TMPDIR/bad_sub_recover.sh" <<'EOF'
a=(x y z)
echo "${#a[-10]}"
echo "after_len=$?"
echo "${a[-10]}x"
echo "after_elem=$?"
echo final
EOF
"$BASH" "$TMPDIR/bad_sub_recover.sh"
echo "bad_sub_recover=$?"
cat > "$TMPDIR/bad_arith_sub_recover.sh" <<'EOF'
a=(x y z)
HOME=2
echo "${a[~]}"
echo "after_tilde=$?"
index='$( echo >&2 INJECTED )'
echo "${a[$index]}"
echo "after_cmdsub=$?"
echo final
EOF
"$BASH" "$TMPDIR/bad_arith_sub_recover.sh" 2>/dev/null
echo "bad_arith_sub_recover=$?"
# Arithmetic subscript expansion keeps literal single quotes/backslashes but
# strips double quotes, for both reads and assignments.
cat > "$TMPDIR/subscript_quotes.sh" <<'EOF'
a=(x y z)
v=' '
q="'0'"
dq='"0"'
echo "${a[' ']}"
echo "r_sq=$?"
echo "${a[" "]}"
echo "r_dq=$?"
echo "${a[$q]}"
echo "r_q=$?"
echo "${a[$dq]}"
echo "r_dqvar=$?"
echo "${a[$v]}"
echo "r_v=$?"
a['0']=HIT
echo "a_sq=$?"
a["0"]=HIT
echo "a_dq=$?"
declare -p a
EOF
"$BASH" "$TMPDIR/subscript_quotes.sh" 2>/dev/null
echo "subscript_quotes=$?"
# [[ -v array ]] without subscript checks element 0 (implicit [0]).
"$BASH" -c 'declare -a a; a[1]=set; [[ -v a ]] && echo a:SET || echo a:UNSET; a[0]=zero; [[ -v a ]] && echo a:SET || echo a:UNSET; declare -A c; c[1]=set; [[ -v c ]] && echo c:SET || echo c:UNSET; c[0]=zero; [[ -v c ]] && echo c:SET || echo c:UNSET'
echo "nounset_array=$?"
# Parameter-expansion assignment applies variable attributes (-i, -u).
"$BASH" -c 'declare -ai a; echo ${a[42]=4+3}; declare -p a; declare -Au A; echo ${A[1]=foo}; declare -p A'
echo "assign_attrs=$?"
d=$TMPDIR/arrglob
mkdir "$d"
( cd "$d"; touch '[3]=abcde' r s t; x=(*); echo "${x[0]}"; echo "${x[3]}"; echo "${x[@]}" )
rm -rf "$d"
echo "glob_assign_form=$?"

echo "Execution finish:t_fix_array.sh"
