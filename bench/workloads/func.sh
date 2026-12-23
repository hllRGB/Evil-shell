f() {
  g=$(($1 + 1))
}
for ((i = 0; i < 3000000; i++)); do
  f "$i"
done
