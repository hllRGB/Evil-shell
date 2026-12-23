a=()
for ((i = 0; i < 10000; i++)); do
  a[i]=$i
done
s=0
for ((i = 0; i < 300000; i++)); do
  idx=$((i % 10000))
  s=$((s + a[idx]))
done
