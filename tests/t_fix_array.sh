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
"$BASH" -c 'declare -a | grep -E "^declare -a (BASH_ARGC|BASH_ARGV|DIRSTACK|FUNCNAME)(=|$)"'
echo "special_arrays=$?"
"$BASH" -c 'cd /tmp; echo "${DIRSTACK[0]}"'
echo "dirstack_lazy=$?"
"$BASH" -c "declare -a e[10]=test; declare -a e[10]='(test)'; declare -p e"
echo "declare_compound_sub=$?"
"$BASH" -c 'a=(x y z); echo "${#a[-4]}"; echo after'; echo "bad_len_sub=$?"
"$BASH" -c 'a=(x y z); echo "${a[-4]}x"'; echo "bad_elem_sub=$?"
d=$TMPDIR/arrglob
mkdir "$d"
( cd "$d"; touch '[3]=abcde' r s t; x=(*); echo "${x[0]}"; echo "${x[3]}"; echo "${x[@]}" )
rm -rf "$d"
echo "glob_assign_form=$?"

echo "Execution finish:t_fix_array.sh"
