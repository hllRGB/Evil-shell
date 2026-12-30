# Syntax errors in compound array assignments discard only that line.

"$BASH" -c $'echo before\ntest=(first & second)\necho status=$?\necho after'
echo "recover=$?"

# A list cannot be assigned to one array element.
"$BASH" -c $'d=(x)\nd[7]=(abc)\necho status=$? d0=${d[0]}'
echo "elemlist=$?"

echo "Execution finish:t_fix_array.sh"
