# Syntax errors in compound array assignments discard only that line.

"$BASH" -c $'echo before\ntest=(first & second)\necho status=$?\necho after'
echo "recover=$?"

echo "Execution finish:t_fix_array.sh"
