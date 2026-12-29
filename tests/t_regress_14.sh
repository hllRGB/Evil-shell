echo "== reaping: foreground waits and blocking builtins =="
sleep 0.1 &
python3 tests/zombie_probe.py "$$"
wait

sleep 0.1 &
sleep 0.3 | python3 tests/zombie_probe.py "$$"
wait

sleep 0.1 &
x=$(python3 tests/zombie_probe.py "$$")
echo "cmdsub-z=$x"
wait

sleep 0.1 &
(python3 tests/zombie_probe.py "$$")
wait

sleep 0.1 &
coproc { sleep 0.1; }
python3 tests/zombie_probe.py "$$"
wait

set -m
sleep 0.1 &
sleep 0.3 | python3 tests/zombie_probe.py "$$"
wait
set +m

zp=$TMPDIR/zombie.$$
sleep 0.1 &
python3 tests/zombie_probe.py "$$" 0.15 > "$zp" &
read x < <(sleep 0.4; echo ok)
wait
cat "$zp"
rm -f "$zp"
echo "read-x=$x"

echo "== wait: pipeline job semantics =="
sleep 0.05 | (exit 5) & wait $!; echo "p-long-first=$?"; jobs -p
(exit 5) | sleep 0.05 & wait $!; echo "p-long-last=$?"
( (sleep 0.05; exit 5) | sleep 0.15 ) & jobs -p > "$TMPDIR/pipepid.$$"
p=$(cat "$TMPDIR/pipepid.$$")
wait "$p"; echo "p-first-pid=$?"
rm -f "$TMPDIR/pipepid.$$"

sleep 0.05 | false & wait -n %1; echo "wn-last-fail=$?"
false | sleep 0.05 & wait -n %1; echo "wn-last-ok=$?"
(sleep 0.05; exit 5) | sleep 0.15 & wait -n %1; echo "wn-wait-job=$?"
sleep 0.05 | false & wait -n -p v %1; echo "wn-p=$? var=${v:+set}"

echo "== wait -n: procsub / stopped / pid edge =="
: <(sleep 0.1; exit 7); wait -n; echo "ps-run=$?"
: <(sleep 0.05; exit 7); sleep 0.1; wait -n; echo "ps-pruned=$?"
: <(sleep 0.1; exit 7); wait -n -p pv; echo "ps-p=$? var=${pv:+set}"

sleep 0.05 & p=$!
wait 0; echo "pid0=$?"
wait +"$p"; echo "plus=$?"
wait "$p"; echo "pid-ok=$?"
wait; wait "$p"; echo "after-clear=$?"

set -m
sleep 0.2 & sp=$!
kill -STOP "$sp"
sleep 0.05
wait -n; echo "stopped-n=$?"
wait; echo "stopped-all=$?"
wait %1; echo "stopped-job=$?"
kill -CONT "$sp"
sleep 0.05
wait "$sp"; echo "stopped-resume=$?"
set +m

echo "== wait: trapped signal interrupt =="
trap 'echo T' USR1
(sleep 0.05; kill -USR1 $$; sleep 0.15) &
wait -n
echo "trap-n=$?"
wait -n
echo "trap-rest=$?"
wait
trap - USR1

echo "Execution finish:t_regress_14.sh"
