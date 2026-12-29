# Targeted regression tests for explicit return/break/continue propagation.

# Temporary assignment scope must be cleaned on break/continue/return.
for x in 1; do FOO=1 break; done
echo "temp_break=${FOO-unset}"
for x in 1 2; do BAR=1 continue; done
echo "temp_continue=${BAR-unset}"

# Nested break/continue counts.
for i in 1 2; do
  for j in a b; do
    echo "c=$i$j"
    continue 2
  done
  echo bad
done
for i in 1 2; do
  for j in a b; do
    echo "b=$i$j"
    break 2
  done
  echo bad
done

# Explicit return status and errexit suppression cleanup.
f_ret(){ return 7; }
f_ret
echo "ret=$?"
( set -e; f(){ ! return; }; f; false; echo bad ); echo "neg=$?"
( set -e; f(){ false || return; }; f; false; echo bad ); echo "or=$?"

# Source-level return stops the sourced file only.
printf 'return 4\necho bad\n' > "$TMPDIR/flow_src.sh"
. "$TMPDIR/flow_src.sh"
echo "src=$?"

# Zero counts break all loops instead of continuing forever.
( while true; do break 0; done; echo "break0=$?" )
( while true; do continue 0; done; echo "cont0=$?" )

# Lastpipe return must restore fd 0 and leave the function.
shopt -s lastpipe
f_pipe(){ printf 'v\n' | { read pv; return 5; }; echo bad; }
f_pipe
echo "pipe_ret=$? pv=${pv-unset}"
echo "Execution finish:t_fix_flow.sh"
