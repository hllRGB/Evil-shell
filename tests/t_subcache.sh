#!/bin/bash
# nested substitutions and the shared sub-parse cache (differential)
x=$(
  echo $(
    echo deep
  )
); echo "$x"
echo $(echo one
echo two)
echo "pre $(echo a
b) post"
echo $(echo AA) $(echo BB)
echo $(echo A)
cat <<EOF
$(echo B)
EOF
echo `echo $(echo bt)`
echo ${ echo fun; }
echo ${ echo $(echo nested-fun); }
echo '$(dead)' "$(echo dq)"
echo $(echo $(echo $(echo deep)))
cat <(echo $(echo proc-inner))
cat <(echo proc
proc2)
[[ $(echo a) == a ]] && echo cond-ok
shopt -s expand_aliases
alias a2='echo IN'
echo $(a2)
alias e='echo '
e $(echo z)
echo $(
  a2
)
for i in $(seq 1 20000); do :; done; echo $(echo tail)
echo done

echo "Execution finish:t_subcache.sh"
