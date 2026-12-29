# Targeted regression tests for recent security fixes.

# SEC-03: restricted mode must not allow path execution through builtins.
"$BASH" -r -c 'command /bin/echo hi; echo "command=$?"'
"$BASH" -r -c 'jobs -x /bin/echo hi; echo "jobs=$?"'
"$BASH" -r -c 'hash -p /bin/echo foo; echo "hash=$?"'
"$BASH" -r -c 'hash -p echo foo; echo "hash2=$?"'

# SEC-04: trap/alias listings must be safely reusable shell input.
"$BASH" -c 'trap -- "echo '\''hi'\''" INT; trap -p INT'
"$BASH" -c 'trap -- "-x" INT; trap -p INT'
"$BASH" -c 'alias q="printf '\''x'\''"; alias q'
echo "Execution finish:t_fix_security.sh"
