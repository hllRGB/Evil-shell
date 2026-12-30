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

echo "Execution finish:t_fix_array.sh"
