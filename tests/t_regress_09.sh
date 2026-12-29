echo "== trap: EXIT override in child shells =="
( trap 'exit 0' 0 && exit 1 ); echo "st=$?"
( trap 'exit 7' 0; exit 1 ); echo "st=$?"
( trap 'exit 0' EXIT; exit 1 ); echo "st=$?"
( trap 'true' 0; exit 1 ); echo "st=$?"
v=$(trap 'exit 5' EXIT; exit 1); echo "st=$? v=$v"
( trap 'exit 5' EXIT; false; exit 1 ) | cat; echo "ps=${PIPESTATUS[*]}"

echo "== trap: package-style shell self-check =="
min_posix='test / -ef / && path=Bad && case $PATH in (Bad) exit 1;; esac && '\
'PWD=Bad && cd -P -- / && case $PWD in (/) ;; (*) exit 1;; esac && '\
'! { ! case x in ( x ) : ${0##*/} || : $( : ) ;; esac; } && '\
'trap "exit 0" 0 && exit 1'
if (eval "$min_posix"); then echo "selfcheck=good"; else echo "selfcheck=bad"; fi

echo "Execution finish:t_regress_09.sh"
