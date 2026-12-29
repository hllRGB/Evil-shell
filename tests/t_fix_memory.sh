# Targeted regression tests for recent memory-safety and UB fixes.

# MEM-03: brace sequence with maximum zero-padded width.
echo {0000000000000000000000000000001..2}

# MEM-06: substring length overflow.
set -- a b c
: "${@:1:9223372036854775807}"
echo "slice=$?"
echo "[${@:1:2}]"

# MEM-06: getopts must not read past a shortened argument.
( OPTIND=1; getopts ab o -a; echo "first=$o/$OPTIND"; getopts ab o ""; echo "second=$?/$o/$OPTIND" )

# MEM-06: conflicting nameref subscript must not crash.
declare -n r1='a[0]'
declare -n r2='r1[1]'
r2=1 >/dev/null 2>&1 || :
echo "nameref_ok a=${a-unset}"

# MEM-06: UTF-8 nocasematch mask remapping.
LC_ALL=C.UTF-8 shopt -s nocasematch
[[ 'Ⱥ' == 'ⱥ' ]]
echo "nocase=$?"

# MEM-05: arithmetic expansion may unset the variable while reading it.
a=1
echo "arith=$(( a + ${ unset a; echo 0; } ))"
echo "after=${a-unset}"

# MEM-05: mapfile callback may unset the target array.
cb(){ unset MAPFILE; }
printf '1\n2\n3\n' | { mapfile -C cb -c 1 -t MAPFILE; declare -p MAPFILE; }

# locale_var_touched: unset through a nameref must not read freed name.
x=5
declare -n r=x
unset r
echo "x=${x-unset}"

# MEM-04: debug arena poisoning must stay inside block capacity.
EVIL_DEBUG_ARENA=1 "$BASH" -c 'for i in 1 2 3; do x=$(printf "%01000d" 0); done; echo "poison_ok"'
echo "Execution finish:t_fix_memory.sh"
