s=0
for ((i = 0; i < 60000; i++)); do
  x=${ echo "$i"; }
  s=$((s + x))
done
