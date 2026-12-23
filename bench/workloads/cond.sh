s="hello_world"
n=0
for ((i = 0; i < 3000000; i++)); do
  if [[ $s == *world && $s != x* && -n $s ]]; then
    n=$((n + 1))
  fi
done
