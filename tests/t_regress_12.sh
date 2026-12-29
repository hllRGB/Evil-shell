echo "== wait: foreground child SIGSTOP blocks until continued =="
pidf="$TMPDIR/evil-stop-test.pid"
rm -f "$pidf"
( while [ ! -s "$pidf" ]; do sleep 0.02; done; sleep 0.2; kill -CONT "$(cat "$pidf")" ) &
helper=$!
sh -c 'echo $$ > "$1"; kill -STOP $$; echo resumed' sh "$pidf"
echo after
wait "$helper"
rm -f "$pidf"

echo "Execution finish:t_regress_12.sh"
