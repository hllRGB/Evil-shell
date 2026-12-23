s=0
for ((i = 0; i < 300000; i++)); do
  s=$((s + i * 3 - i / 7 + (i % 13)))
done
