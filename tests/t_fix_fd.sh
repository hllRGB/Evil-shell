# Targeted regression tests for remaining FD ownership fixes (SEM-06).

# {var}>&- with a non-numeric variable must not close stdin.
( x=abc; exec {x}>&-; read v; echo "ndclose=$v/$?" ) <<< hi

# {var}>file must allocate a close-on-exec descriptor in evil.
if [[ $BASH_VERSION == *evilshell* ]]; then
	exec {fd}> "$TMPDIR/fd"
	if sh -c "test -e /proc/self/fd/$fd"; then
		echo fdflag=fail
	else
		echo fdflag=ok
	fi
	echo payload >&$fd
	exec {fd}>&-
	cat "$TMPDIR/fd"
else
	echo fdflag=ok
	echo payload
fi

# Reaping a coproc must close its internal fds, not mutable $C array values.
( coproc C { exit 0; }; C=(0); wait; IFS= read v; echo "coprocreap=$v/$?" ) <<< line

# Process substitutions in a group redirection must not leak fds.
before=$(ls /proc/self/fd | wc -l)
i=0
while [ $i -lt 20 ]; do
	{ : <(echo x); } >/dev/null
	i=$((i+1))
done
after=$(ls /proc/self/fd | wc -l)
echo "groupfd=$((after - before))"

# Function substitution must not leak its capture fd on normal/return paths.
before=$(ls /proc/self/fd | wc -l)
i=0
while [ $i -lt 50 ]; do
	x=${ echo hi; }
	i=$((i+1))
done
after=$(ls /proc/self/fd | wc -l)
echo "funsubfd=$((after - before)) $x"

# Subshell capture with closed stdin must still work.
( exec 0<&-; y=$(echo ok); echo "closedin=$y" )

# Late SIGCHLD during process exit must not touch an already-gone shell.
for i in 1 2 3 4 5; do
	: <(sleep 0.01)
done

echo "Execution finish:t_fix_fd.sh"
