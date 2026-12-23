declare -A m
for ((i = 0; i < 200000; i++)); do
  m["k$i"]=$i
done
s=0
for ((i = 0; i < 100000; i++)); do
  s=$((s + m["k$((i % 2000))"]))
done
