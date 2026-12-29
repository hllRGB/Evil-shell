#!/usr/bin/env bash
# Arithmetic simple assignment must not evaluate the old LHS value.

ret="foo bar"
((ret=1)); echo "scalar st=$? ret=$ret"

arr=("bad value")
((arr[0]=5)); echo "elem st=$? val=${arr[0]}"

a="x y" b="z w"
((a=b=3)); echo "chain st=$? a=$a b=$b"

ret="foo bar"
((ret+=1)); echo "compound st=$? ret=$ret"
ret="foo"
((ret+=1)); echo "compound-var st=$? ret=$ret"

echo "Execution finish:t_regress_29.sh"
