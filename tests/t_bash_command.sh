# BASH_COMMAND is a dynamic var: refreshed before each command, supports
# parameter ops / declare -p / export / traps; unset stops the refresh (bash).
echo "cmd=$BASH_COMMAND"
BASH_COMMAND=XXX; echo "same=$BASH_COMMAND"
echo "next=$BASH_COMMAND"
echo "Q=${BASH_COMMAND@Q} sub=${BASH_COMMAND:0:3} len=${#BASH_COMMAND}"
declare -p BASH_COMMAND
export BASH_COMMAND; env | grep '^BASH_COMMAND=' || true
f() { echo "in_f=$BASH_COMMAND"; }; f
( echo "in_sub=$BASH_COMMAND" )
trap 'echo "dbg=$BASH_COMMAND"' DEBUG
echo hello
trap - DEBUG
# explicit exit: EXIT trap sees the triggering command (bash-compatible)
( trap 'echo "exit=$BASH_COMMAND"' EXIT; echo bye; exit 0 )
unset BASH_COMMAND
echo "unset=[$BASH_COMMAND]"
BASH_COMMAND=YYY; echo "kept1=$BASH_COMMAND"; echo "kept2=$BASH_COMMAND"

# normal EOF: evil intentionally does not capture the last command; the EXIT
# trap sees an explicit "not supported" notice instead (evil-only behavior).
case "$BASH_VERSION" in
  *evilshell*)
    out=$("$BASH" -c 'trap "echo \$BASH_COMMAND" EXIT; echo bye')
    case "$out" in *"not supported"*) echo "eof-notice=ok" ;; *) echo "eof-notice=FAIL" ;; esac
    ;;
  *) echo "eof-notice=ok" ;;
esac
