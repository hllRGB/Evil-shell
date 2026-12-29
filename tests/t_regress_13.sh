echo "== job control: jobs filters, status, stable ids =="
( sleep 0.3 & sleep 0.3 & jobs -r; jobs -s; jobs -n; echo --; wait )
set -m
sleep 0.3 & p=$!; kill -STOP "$p"; sleep 0.1; jobs -r; echo stopped; jobs -s; kill -CONT "$p"; wait
set +m
( ( sleep 0.05; exit 3 ) & sleep 0.2; jobs; echo again; jobs )
( sleep 0.5 & sleep 0.5 & wait %1; sleep 0.5 & jobs | sed 's/\].*/]/'; wait )
( sleep 0.3 & sleep 0.3 & jobs %2 %1; wait )
( sh -c 'sleep 0.05; exit 4' & sleep 0.2; jobs )
( sleep 5 & kill %1; sleep 0.2; jobs )

echo "== job control: pipeline jobs, coproc, kill group, disown pid =="
( sleep 0.2 | sleep 0.2 & jobs -l | sed 's/[0-9][0-9]*/N/g'; jobs -p | wc -l; wait )
( sleep 5 | sleep 5 & kill %1; sleep 0.2; jobs; wait )
( coproc sleep 0.2; jobs; wait )
( sleep 0.2 & p=$!; disown "$p"; echo dis=$?; jobs; wait )

echo "== job control: fg/bg, signals, auto_resume =="
( set -m; sleep 0.2 & p=$!; bg %1; echo bg=$?; bg -s %1; echo opt=$?; kill %1; wait )
( sleep 0.2 & p=$!; sleep 0.05; kill -QUIT "$p"; wait "$p"; echo quit=$? )
( set -m; sleep 0.3 & p=$!; kill -STOP "$p"; sleep 0.1; ( sleep 0.15; kill -CONT "$p" ) & auto_resume=prefix; sleep; echo resumed; wait )
( sleep 0.2 | sleep 0.2 & fg %1; echo fg=$? )

echo "== wait -n =="
( for x in a b c d; do ( exit 0 ) & done; wait -n; echo a=$?; wait -n; echo b=$?; wait -n; echo c=$?; wait -n; echo d=$?; wait )
( ( exit 4 ) & ( exit 0 ) & sleep 0.05; wait -n; echo e=$?; wait )

echo "Execution finish:t_regress_13.sh"
