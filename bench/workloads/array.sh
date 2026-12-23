a=()
for ((i = 0; i < 100000; i++)); do
  a[i]=$i
done
s=0
for ((i = 0; i < 3000000; i++)); do
  idx=$((i % 10000))
  s=$((s + a[idx]))
done
