echo "== {fd}> redirects =="
( f(){ echo hi; } {fd}> ${TMPDIR:-/tmp}/evil_regress_fd; f; echo "fd=${fd:+set}" )
( exec {fd}> ${TMPDIR:-/tmp}/evil_regress_fd; echo "fd=${fd:+set}"; exec {fd}>&-; echo "after=${fd:+set}" )
rm -f ${TMPDIR:-/tmp}/evil_regress_fd

echo "== |& order =="
rm -f ${TMPDIR:-/tmp}/evil_regress_pe
ls /nonexistent-zz 2>${TMPDIR:-/tmp}/evil_regress_pe |& cat
echo "file=[$(cat ${TMPDIR:-/tmp}/evil_regress_pe)]"
ls /nonexistent-qq |& cat
rm -f ${TMPDIR:-/tmp}/evil_regress_pe

echo "== ENOEXEC fallback =="
printf 'echo "script 0=$0 1=$1"\n[ -n "${x:-}" ] && echo x=$x\nexit 3\n' > ${TMPDIR:-/tmp}/evil_regress_ns
chmod +x ${TMPDIR:-/tmp}/evil_regress_ns
( ${TMPDIR:-/tmp}/evil_regress_ns a b; echo "st=$?" )
( x=1 export x; ${TMPDIR:-/tmp}/evil_regress_ns a b; echo "st=$?" )
( exec ${TMPDIR:-/tmp}/evil_regress_ns aa bb ); echo "st=$?"
rm -f ${TMPDIR:-/tmp}/evil_regress_ns

echo "== pipeline: fd aliasing =="
( exec 0<&-; echo x | cat ); echo "st=$?"
( echo x | cat )
( echo x | cat | cat )

echo "== getopts: local OPTIND in recursive functions =="
( f_go(){ local OPTIND=1; local opt; while getopts ":ab" opt; do echo "opt=$opt"; [ "$opt" = a ] && f_go -b; done; }; f_go -ab )
( set -- -a; f_go2(){ getopts a o; echo "in=$o"; }; f_go2; getopts a o; echo "out=$o st=$?" )

echo "== mapfile: callback for a partial last line =="
printf 'a\nb' | { mapfile -C 'echo' -c 1 arr; declare -p arr; }

echo "== mapfile: option forms =="
( mapfile -tn2 arr <<< $'a\nb\nc'; declare -p arr )
( mapfile -td: arr <<< "x:y:z"; declare -p arr )
( mapfile -tO5 arr <<< 'a'; declare -p arr )

echo "== mapfile: validation =="
( declare -A m; printf 'x\n' | mapfile m ); echo "st=$?"
( readonly a; printf 'x\n' | mapfile a ); echo "st=$?"
( mapfile -n abc < /dev/null ); echo "st=$?"
( mapfile -Z < /dev/null ); echo "st=$?"
( printf 'x\n' | mapfile -O -1 ); echo "st=$?"
( mapfile -u 99 < /dev/null ); echo "st=$?"

echo "== read: identifier and readonly checks =="
( echo x | { read "a b"; echo "st=$?"; } )
( readonly x=1; echo new | { read x; echo "st=$? x=$x"; } )
( readonly y; echo new | { read z y; echo "st=$? y=$y z=$z"; } )
( readonly REPLY; echo new | { read; echo "st=$?"; } )

echo "== cd: options =="
( cd -Z ); echo "st=$?"
( cd -Pe /tmp; pwd )
( cd -e /tmp; pwd )

echo "== cd: arguments and CDPATH =="
( cd /tmp / ); echo "st=$?"
( cd "" ); echo "st=$?"
( cd /tmp; readonly PWD; cd /; echo "st=$?"; pwd )
mkdir -p ${TMPDIR:-/tmp}/evil_regress_cdp/sub ${TMPDIR:-/tmp}/evil_regress_cdp2/sub
( CDPATH=:${TMPDIR:-/tmp}/evil_regress_cdp; cd sub; pwd )
( CDPATH="${TMPDIR:-/tmp}/evil_regress_cdp2"; cd sub; echo "st=$?"; pwd )
( cd ${TMPDIR:-/tmp}/evil_regress_cdp2; CDPATH=:; cd sub; pwd )
( cd ${TMPDIR:-/tmp}/evil_regress_cdp2; CDPATH=:; x=$(cd ./sub && pwd); printf 'x=<%s>\n' "$x" )
mkdir -p ${TMPDIR:-/tmp}/evil_regress_cdp3/work ${TMPDIR:-/tmp}/evil_regress_cdp4/sub
( cd ${TMPDIR:-/tmp}/evil_regress_cdp3/work; CDPATH=${TMPDIR:-/tmp}/evil_regress_cdp4; cd ./sub; echo "st=$?"; pwd )
rm -rf ${TMPDIR:-/tmp}/evil_regress_cdp ${TMPDIR:-/tmp}/evil_regress_cdp2 \
       ${TMPDIR:-/tmp}/evil_regress_cdp3 ${TMPDIR:-/tmp}/evil_regress_cdp4

echo "== pwd -L uses the internal logical path =="
( cd /bin; PWD=/bin/. pwd )
( cd /bin; PWD=/usr/bin pwd )
( cd /bin; unset PWD; pwd )
( cd /tmp; PWD=/tmp/. pwd )
( cd /bin; PWD=/usr/bin; cd ..; pwd )

echo "== pwd: options and write errors =="
( pwd -Z ); echo "st=$?"
( pwd -LP )
( pwd -- -P )
( pwd > /dev/full ); echo "st=$?"
( set -o posix; PWD=/bin; pwd -P > /dev/null; echo "$PWD" )

echo "== enable/disable builtins =="
( enable -n echo; echo hi; enable echo; echo hi )
( enable -n echo; enable -n | grep -c '^enable -n echo$'; enable -a | grep -c '^enable -n echo$'; enable -a | grep -c '^enable cd$' )
( enable nosuch ); echo "st=$?"

echo "Execution finish:t_regress_05.sh"
