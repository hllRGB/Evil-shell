#!/usr/bin/env bash
# Ambiguous `(((` should fall back to subshell without rescanning to EOF.

echo "== triple paren subshell =="
(((1 < 2)) || ((3 > 4))) && echo ok1
(((1 > 2)) || ((3 > 4))) || echo ok2

echo "== nested and multiline arithmetic =="
(( (1 < 2) && (3 > 2) )) && echo ok3
((
  1 < 2
)) && echo ok4
echo $(( (1 + 2) * 3 ))

echo "Execution finish:t_regress_26.sh"
