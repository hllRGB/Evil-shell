for ((i = 0; i < 2000000; i++)); do
  printf -v x '%d:%s:%04x' "$i" abc "$i"
done
