echo "== errexit: compound redirect failure =="
( set -e; { :; } > /nonexistent/x; echo after ); echo "st=$?"
( set -e; while :; do break; done > /nonexistent/x; echo after ); echo "st=$?"
( set -e; { :; } > /nonexistent/x || true; echo after ); echo "st=$?"

echo "== dirs: logical PWD and DIRSTACK assignment =="
( cd /tmp; pushd /usr; DIRSTACK[1]=/bin; dirs; popd; pwd )
( DIRSTACK[0]=/tmp; pwd )
( cd /; pushd /usr; pushd -n +0; dirs )

echo "== kill: pid validation =="
( kill -s 0 0abc ); echo "st=$?"
( kill -s 0 12x ); echo "st=$?"
( kill -s 0 %foo ); echo "st=$?"
( kill -s 0 -1 ); echo "st=$?"
( kill -s 0 -- -1 ); echo "st=$?"

echo "== coproc: lifecycle =="
( coproc { echo hi; }; echo "pid=${COPROC_PID:+set} fds=${#COPROC[@]}"; read -u ${COPROC[0]} x; echo "x=$x"; wait; echo "after pid=${COPROC_PID-unset} arr=${COPROC[*]-unset}" )
( coproc 1x { :; } ); echo "st=$?"

echo "== realtime signal traps =="
( trap 'echo RT' RTMIN; kill -RTMIN $BASHPID; echo after )
( trap 'echo RT' 64; kill -64 $BASHPID; echo after )
( trap 'echo x' RTMIN; trap -p RTMIN )

echo "== realtime signal names =="
( kill -l 34 49 50 64 )
( kill -l RTMIN RTMIN+2 RTMAX RTMAX-3 )
( kill -l RTMIN+99 ); echo "st=$?"

echo "== kill: options =="
( kill ); echo "st=$?"
( kill -s 0 ); echo "st=$?"
( kill -s 0 $$ ); echo "st=$?"
( kill -n 0 $$ ); echo "st=$?"
( kill -s 0 999999 $$ ); echo "st=$?"
( kill -s 0 999999 ); echo "st=$?"
( kill --help > /dev/null ); echo "st=$?"

echo "== source searches PATH for readable files =="
mkdir -p ${TMPDIR:-/tmp}/evil_regress_sp
echo 'echo SOURCED' > ${TMPDIR:-/tmp}/evil_regress_sp/sf
chmod 644 ${TMPDIR:-/tmp}/evil_regress_sp/sf
( PATH=${TMPDIR:-/tmp}/evil_regress_sp:$PATH; source sf; echo "st=$?" )
rm -rf ${TMPDIR:-/tmp}/evil_regress_sp

echo "== source: directory and positional args =="
printf 'echo "in: $# [$1]"\n' > ${TMPDIR:-/tmp}/evil_regress_sa.sh
( set -- a b; source ${TMPDIR:-/tmp}/evil_regress_sa.sh x y; echo "out: $# [$1]" )
f_sa(){ source ${TMPDIR:-/tmp}/evil_regress_sa.sh; }
( f_sa one two; echo "out: $# [$1]" )
( source /tmp ); echo "st=$?"
rm -f ${TMPDIR:-/tmp}/evil_regress_sa.sh

echo "== source -p, getopts --, readonly BASHOPTS =="
( getopts -- a o -a; echo "st=$? o=$o" )
mkdir -p ${TMPDIR:-/tmp}/evil_regress_srcdir
echo 'echo SOURCED' > ${TMPDIR:-/tmp}/evil_regress_srcdir/myfile
( cd /; source -p ${TMPDIR:-/tmp}/evil_regress_srcdir myfile; echo "st=$?" )
( source -p ); echo "st=$?"
( BASHOPTS=x ); echo "st=$?"
rm -rf ${TMPDIR:-/tmp}/evil_regress_srcdir

echo "== help topics =="
help cd
help -s pwd
help -d cd
help cd pwd
help 'e?ho'
help -d 'c*'
( help nosuchtopic ); echo "st=$?"

echo "== job specs =="
( false & wait %+; echo "st=$?" )
( ( sleep 0.1; exit 3 ) & ( sleep 0.2; exit 4 ) & wait %-; echo "st=$?"; wait; echo done )
( sleep 5 & p=$!; kill %-; wait $p; echo "st=$?" )
( sleep 5 & a=$!; sleep 5 & b=$!; kill %-; wait $a; echo "a=$?"; wait $b; echo "b=$?" )
( sleep 5 & p=$!; kill %slee; wait; echo done )

echo "== \$! after process substitution =="
( exec {fd}< <(echo hi); [ -n "$!" ] && echo procsub-bang; read -u $fd x; echo "x=$x"; wait )

echo "== coproc fds are close-on-exec =="
( coproc { sleep 0.1; }; ( ls /proc/self/fd | tr "\n" " "; echo ) )
( coproc { echo hi; }; read -u ${COPROC[0]} x; echo "x=$x"; wait )
( coproc { echo hi; }; cat <&${COPROC[0]}; wait )

echo "== subshells start with an empty job table =="
( sleep 0.2 & ( jobs ); wait )
( true & sleep 0.2; ( false & true & wait %1; echo "sub=$?"; wait ); wait )

echo "== %N counts from the oldest job =="
( ( sleep 0.1; exit 3 ) & ( sleep 0.2; exit 4 ) & wait %1; echo "st=$?"; wait; echo done )
( ( sleep 0.2; exit 4 ) & ( sleep 0.1; exit 3 ) & wait %1; echo "st=$?"; wait; echo done )

echo "== cdable_vars =="
( myvar=/tmp; shopt -s cdable_vars; cd myvar; pwd )
( myrel=opencode; cd /tmp; shopt -s cdable_vars; cd myrel; pwd )
( myvar=/tmp; cd myvar; echo "st=$?" )
( myvar=/nonexistent_zz; shopt -s cdable_vars; cd myvar; echo "st=$?" )

echo "== localvar_inherit / localvar_unset =="
( x=global; f_lv(){ local x=outer; g_lv; echo "f: ${x-unset}"; }; g_lv(){ unset x; echo "g: ${x-unset}"; }; f_lv; echo "top: ${x-unset}" )
( shopt -s localvar_unset; x=global; f_lv(){ local x=outer; g_lv; echo "f: ${x-unset}"; }; g_lv(){ unset x; echo "g: ${x-unset}"; }; f_lv; echo "top: ${x-unset}" )
( shopt -s localvar_inherit; y=9; f_li(){ local y; echo "y=[$y]"; }; f_li )

echo "== execfail and shift_verbose =="
( shopt -s execfail; exec nosuchcmd_zz; echo "after st=$?" )
( set -- a; shopt -s shift_verbose; shift 2; echo "st=$?" )
( set -- a; shift 2; echo "st=$?" )

echo "== disown =="
( disown ); echo "st=$?"
( sleep 0.1 & disown -h %+; jobs | grep -c Running; wait )
( sleep 0.1 & sleep 0.1 & disown -r; jobs; echo done )
( disown -r; echo "st=$?" )
( disown %9 ); echo "st=$?"

echo "== jobs =="
( sleep 0.2 & jobs | grep -c '^\[1\]+  Running'; jobs -l | grep -cE '^\[1\]\+ +[0-9]+ Running'; jobs -p | grep -cE '^[0-9]+$'; wait )
( sleep 0.2 & jobs | sed 's/sleep 0.2/sleep CMD/'; wait )
( sleep 0.2 & sleep 0.2 & jobs | sed 's/sleep.*//' ; wait )

echo "== wait: repeated pid and -n ids =="
( (exit 3) & p=$!; wait $p; echo "1:$?"; wait $p; echo "2:$?"; (exit 4) & q=$!; wait $q; echo "3:$?"; wait $p; echo "4:$?" )
( sleep 0.05 & a=$!; sleep 0.01 & b=$!; wait -n $a; echo "n=$?"; wait $b; echo "b=$?"; wait $a; echo "a=$?" )

echo "== EXIT trap does not fire from SIGCHLD =="
( trap 'echo exit-trap' EXIT; /bin/true; echo "after=$?" )

echo "== wait: invalid arguments =="
( wait bad; echo "st=$?" )
( wait 999999; echo "st=$?" )
( wait -n bad; echo "st=$?" )

echo "== wait: options =="
( sleep 0.02 & wait -n; echo "st=$?" )
( wait -n; echo "st=$?" )
( wait -Z ); echo "st=$?"
( sleep 0.02 & wait -n -p who; echo "st=$? who=${who:+set}" )

echo "== BASH_SOURCE for -c functions =="
"$BASH" -c 'f(){ if [[ ${BASH_SOURCE[0]} == "$0" ]]; then echo same; else echo diff; fi; }; f'

echo "== SECONDS is dynamic =="
( SECONDS=100; [ $SECONDS -ge 100 ] && echo ok )
( SECONDS=0; sleep 1.1; [ $SECONDS -ge 1 ] && echo tick )

echo "== BASH_ARGV0 =="
( BASH_ARGV0=xyz; echo "0=[$0] A=[$BASH_ARGV0]" )
( BASH_ARGV0=; echo "0=[$0] A=[$BASH_ARGV0]" )

echo "== BASH_ARGC/BASH_ARGV =="
f_av(){ echo "A=[${BASH_ARGC[*]}] V=[${BASH_ARGV[*]}]"; }
f_av p q
( shopt -s extdebug; f_av p q; echo "A0=${BASH_ARGC[0]} V0=${BASH_ARGV[0]}" )
( f_av p q )

echo "== test: argument-count rules =="
( test a -a ); echo "st=$?"
( test 1 -eq ); echo "st=$?"
( test x y z ); echo "st=$?"
( test ! x y ); echo "st=$?"
( test ! -n x ); echo "st=$?"
( test x = x ); echo "st=$?"

echo "== test: numeric operands =="
( test 1 -eq abc ); echo "st=$?"
( [ 1 -eq x ] ); echo "st=$?"
( test " 1" -eq 1 ); echo "st=$?"
( test "1 " -eq 1 ); echo "st=$?"
( test 1 -eq 1+1 ); echo "st=$?"

echo "== let: no assignment after an error =="
( let "a=1/0"; echo "st=$? a=${a-unset}" )
( a=5; let "a/=0"; echo "a=$a" )
( let "a=08"; echo "st=$? a=${a-unset}" )
( let "x=1, 1/0"; echo "x=$x" )

echo "== declare: integer append on elements =="
( declare -ia a=(1); declare a[0]+=3; declare -p a )
( declare -iA A; A[k]=1; declare A[k]+=3; declare -p A )
( declare -i n=5; n+=3; echo $n )

echo "== readonly: -p with names, -a without value =="
( readonly -p x; echo "st=$?"; declare -p x )
( readonly -ap y; echo "st=$?"; declare -p y )
( a=(1); readonly -a a; declare -p a )

echo "== unset: -n acts only on namerefs =="
( x=1; unset -n x; echo "x=[${x-unset}]" )
( x=1; declare -n r=x; unset -n r; echo "r=[${r-unset}] x=[${x-unset}]" )

echo "== unset: assoc subscript is expanded =="
( declare -A A=([k]=v [j]=w); key=k; unset "A[$key]"; declare -p A )

echo "== unset: scalar subscripts =="
( x=1; unset "x[0]"; echo "st=$? x=[${x-unset}]" )
( x=1; unset "x[1]"; echo "st=$? x=[${x-unset}]" )
( x=1; unset "x[@]"; echo "st=$? x=[${x-unset}]" )

echo "== declare: -i arithmetic errors =="
declare -i x_ar=1/0
echo "st=$?"
declare -p x_ar
declare -i y_ar=08
echo "st=$?"
declare -p y_ar
declare -i z_ar=1+2
echo "st=$?"
declare -p z_ar
unset x_ar y_ar z_ar

echo "== declare: -l/-u are exclusive =="
( declare -u x=abc; declare -p x; declare -l x=ABC; declare -p x; declare -u x; declare -p x )

echo "== declare: -n validation and +n =="
( x="a b"; declare -n x; echo "st=$?"; declare -p x )
( declare -n zz=zz; echo "st=$?"; declare -p zz )
( x=1; declare -n r=x; declare +n r; echo "st=$?"; declare -p r x )

echo "== read: -a target checks =="
( declare -A m; echo x | read -a m ); echo "st=$?"
( r=(1); readonly r; echo x | read -a r; echo "st=$?"; declare -p r )

echo "== getopts: name validation =="
( getopts a "x-y" -a ); echo "st=$?"
( readonly o=v; getopts a o -a ); echo "st=$?"
( getopts a o -a; echo "st=$? o=$o" )


echo "Execution finish:t_regress_03.sh"
