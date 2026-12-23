s=0
for ((i=0; i<6000; i++)); do
  x=$(printf '%s' "$i")
  s=$((s + x))
done
