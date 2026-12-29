# brute-force inputs: each section runs in its own evil, all in parallel

tmp=${TMPDIR:-/tmp}/evil_stress_$$
mkdir -p "$tmp"

# 1: long flat list and and-or chain
# default 30000: bash itself segfaults past ~40000 on these chains.
# EVIL_STRESS_N=100000 is for evil-only runs.
cat > "$tmp/1.sh" <<'EOF'
n=${EVIL_STRESS_N:-30000}
{
	printf ':'
	i=1
	while [ $i -lt $n ]; do
		printf ';:'
		i=$((i + 1))
	done
	printf '\n'
} > "$TMPDIR/evil_stress_list.sh"
"$BASH" "$TMPDIR/evil_stress_list.sh"
echo "list-status=$?"
{
	printf 'true'
	i=1
	while [ $i -lt $n ]; do
		printf ' && true'
		i=$((i + 1))
	done
	printf '\n'
} > "$TMPDIR/evil_stress_and.sh"
"$BASH" "$TMPDIR/evil_stress_and.sh"
echo "and-status=$?"
EOF

# 2: arithmetic overflow
cat > "$tmp/2.sh" <<'EOF'
echo $((9223372036854775807 + 1))
echo $((-9223372036854775807 - 2))
echo $((1 << 63))
echo $((0x7fffffffffffffff * 2))
EOF

# 3: long arithmetic chain
cat > "$tmp/3.sh" <<'EOF'
e=1
i=0
while [ $i -lt 5000 ]; do
	e="$e+1"
	i=$((i + 1))
done
echo $((e))
EOF

# 4: large parameter
cat > "$tmp/4.sh" <<'EOF'
printf -v big '%*s' 100000 ''
echo ${#big}
EOF

# 5: huge brace expansion
cat > "$tmp/5.sh" <<'EOF'
set -- {1..20000}
echo $#
EOF

# 6: nested command substitution
# depth 12: parsing nested $() currently doubles per level (exponential);
# raise this after the parser refactor.
cat > "$tmp/6.sh" <<'EOF'
c='echo x'
i=0
while [ $i -lt 12 ]; do
	c="\$( $c )"
	i=$((i + 1))
done
eval "echo $c"
EOF

i=1
while [ $i -le 6 ]; do
	"$BASH" "$tmp/$i.sh" > "$tmp/$i.out" &
	i=$((i + 1))
done
wait

i=1
while [ $i -le 6 ]; do
	cat "$tmp/$i.out"
	i=$((i + 1))
done
rm -rf "$tmp"
echo done

echo "Execution finish:t_stress.sh"
