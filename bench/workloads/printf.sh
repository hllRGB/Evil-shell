for ((i = 0; i < 200000; i++)); do
  printf -v x '%d:%s:%04x' "$i" abc "$i"
done
