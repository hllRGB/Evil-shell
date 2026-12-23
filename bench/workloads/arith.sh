s=0
for ((i = 0; i < 3000000; i++)); do
  s=$((s + i * 3 - i / 7 + (i % 13)))
done
