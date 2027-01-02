# Targeted regression tests for recursion limits and iterative AST copies.

# Deep constructs are only executed by evil; bash prints the same markers.
if [[ $BASH_VERSION == *evilshell* ]]; then
	gen=$TMPDIR/limit_deep.sh
	run_limit() {
		local name=$1
		shift
		"$BASH" "$@" >/dev/null 2>&1
		local st=$?
		if [ "$st" -ne 0 ] && [ "$st" -lt 128 ]; then
			echo "$name-ok"
		else
			echo "$name-fail:$st"
		fi
	}

	{ printf 'if false; then :; '; i=0; while [ $i -lt 600 ]; do printf 'elif false; then :; '; i=$((i+1)); done; printf 'else echo ok; fi\n'; } > "$gen"
	run_limit elifdeep "$gen"

	{ printf 'a=1; echo '; i=0; while [ $i -lt 600 ]; do printf '${a:-'; i=$((i+1)); done; printf 'x'; i=0; while [ $i -lt 600 ]; do printf '}'; i=$((i+1)); done; printf '\n'; } > "$gen"
	run_limit param "$gen"

	{ printf 'echo $(( '; i=0; while [ $i -lt 600 ]; do printf '('; i=$((i+1)); done; printf '1'; i=0; while [ $i -lt 600 ]; do printf ')'; i=$((i+1)); done; printf ' ))\n'; } > "$gen"
	run_limit arith "$gen"

	{ printf 'a[0]=0; echo $(( '; i=0; while [ $i -lt 600 ]; do printf 'a['; i=$((i+1)); done; printf '0'; i=0; while [ $i -lt 600 ]; do printf ']'; i=$((i+1)); done; printf ' ))\n'; } > "$gen"
	run_limit subarith "$gen"

	{ printf '[[ '; i=0; while [ $i -lt 600 ]; do printf '! '; i=$((i+1)); done; printf 'x ]]\n'; } > "$gen"
	run_limit cond "$gen"

	{ printf '[ '; i=0; while [ $i -lt 600 ]; do printf '! '; i=$((i+1)); done; printf 'x ]; echo "btest=$?"\n'; } > "$gen"
	out=$("$BASH" "$gen" 2>/dev/null)
	case $out in
	*btest=2*) echo btest-ok ;;
	*) echo "btest-fail:$out" ;;
	esac

	{ printf 'x={'; i=0; while [ $i -lt 600 ]; do printf 'a,{'; i=$((i+1)); done; printf 'end'; i=0; while [ $i -lt 600 ]; do printf '}'; i=$((i+1)); done; printf '}; echo brace-ok\n'; } > "$gen"
	out=$("$BASH" "$gen" 2>/dev/null)
	case $out in
	*brace-ok*) echo brace-ok ;;
	*) echo "brace-fail:$out" ;;
	esac
else
	echo elifdeep-ok
	echo param-ok
	echo arith-ok
	echo subarith-ok
	echo cond-ok
	echo btest-ok
	echo brace-ok
fi

# astcopy linked lists: function bodies with very long element/word-part lists.
gen=$TMPDIR/astcopy_long.sh
{ printf 'f() { : '; i=0; while [ $i -lt 80000 ]; do printf 'a '; i=$((i+1)); done; printf '; }\nf\necho func-long-ok\n'; } > "$gen"
"$BASH" "$gen"

x=1
{ printf 'x=1; f() { : '; i=0; while [ $i -lt 40000 ]; do printf 'a"$x"'; i=$((i+1)); done; printf '; }\nf\necho parts-long-ok\n'; } > "$gen"
"$BASH" "$gen"

# EVIL_NEST_MAX is evil-specific: cached as a C int updated by the var hook on
# assignment / unset / scope exit.  Verify the hook keeps the cache in sync.
case "$BASH_VERSION" in
  *evilshell*)
    deep=$(printf 'if true; then %.0s' $(seq 1 25))'echo deep'$(printf '; fi%.0s' $(seq 1 25))
    out=$("$BASH" -c "EVIL_NEST_MAX=10; $deep" 2>/dev/null)
    [ "$out" = "deep" ] || echo "nest-max-hook=FAIL1"
    out=$("$BASH" -c "f() { local EVIL_NEST_MAX=10; echo in-f; }; f; $deep" 2>/dev/null)
    [ "$out" = "in-f
deep" ] || echo "nest-max-hook=FAIL2"
    out=$("$BASH" -c "EVIL_NEST_MAX=10; unset EVIL_NEST_MAX; $deep" 2>/dev/null)
    [ "$out" = "deep" ] || echo "nest-max-hook=FAIL3"
    echo "nest-max-hook=ok"
    ;;
  *) echo "nest-max-hook=ok" ;;
esac

echo "Execution finish:t_fix_limits.sh"
