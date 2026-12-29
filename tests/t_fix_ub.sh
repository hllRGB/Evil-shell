# Targeted regression tests for remaining MEM-07 UB fixes.

# printf format parsing: invalid star placement, invalid flags, overflow.
printf '<%1*s>\n' 5 hi; echo "fmt1=$?"
printf '<%1*d>\n' 5 hi; echo "fmt2=$?"
printf '<%#s>\n' 5 hi; echo "fmt3=$?"
printf '<%05s>\n' 5 hi; echo "fmt4=$?"
printf '<%+s>\n' 5 hi; echo "fmt5=$?"
printf '<%.*s>\n' -1 hi; echo "fmt6=$?"
printf '<%.*s>\n' 2147483648 hi; echo "fmt7=$?"
printf '<%*s>\n' 2147483648 hi; echo "fmt8=$?"
printf '<%999999999999999999999s>\n' x; echo "fmt9=$?"
printf '<%.999999999999999999999s>\n' x; echo "fmt10=$?"

# Signed overflow in arithmetic increment/decrement wraps (bash).
x=9223372036854775807
echo "postinc=$((x++)) $x"
x=-9223372036854775808
echo "postdec=$((x--)) $x"
x=9223372036854775807
echo "preinc=$((++x))"
x=-9223372036854775808
echo "predec=$((--x))"

# Negative subscript with INTMAX_MAX array max must not overflow.
a=(1)
a[9223372036854775807]=2
echo "arrmax=${a[-1]-unset}"

# qsort with zero elements and shift with empty positional list.
( declare -f; echo "qsort0=ok" )
( set --; shift 0; echo "shift_null=ok" )

echo "Execution finish:t_fix_ub.sh"
