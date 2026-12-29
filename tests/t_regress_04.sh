echo "== ulimit =="
( ulimit -p )
( ulimit -c; ulimit -Hc )
( ulimit -n 1024; echo "S=$(ulimit -Sn) H=$(ulimit -Hn)" )
( ulimit -n unlimited; echo "S=$(ulimit -Sn)" )
( ulimit -n abc ); echo "st=$?"
( ulimit -Z ); echo "st=$?"

echo "== globstar =="
rm -rf ${TMPDIR:-/tmp}/evil_regress_gs
mkdir -p ${TMPDIR:-/tmp}/evil_regress_gs/a/b ${TMPDIR:-/tmp}/evil_regress_gs/c
touch ${TMPDIR:-/tmp}/evil_regress_gs/f1 ${TMPDIR:-/tmp}/evil_regress_gs/a/f2 ${TMPDIR:-/tmp}/evil_regress_gs/a/b/f3
ln -s ${TMPDIR:-/tmp}/evil_regress_gs/a ${TMPDIR:-/tmp}/evil_regress_gs/link
( cd ${TMPDIR:-/tmp}/evil_regress_gs; shopt -s globstar; echo **; echo **/; echo a/**/f*; echo a/** )
rm -rf ${TMPDIR:-/tmp}/evil_regress_gs

echo "== nocaseglob =="
mkdir -p ${TMPDIR:-/tmp}/evil_regress_nc/Sub
( shopt -s nocaseglob; echo ${TMPDIR:-/tmp}/evil_regress_nc/su*; echo /TMP/evil_regress_nc/Sub; echo ${TMPDIR:-/tmp}/evil_regress_nc/SU[B] )
rm -rf ${TMPDIR:-/tmp}/evil_regress_nc

echo "== shopt -o namespace =="
( shopt -o braceexpand | cat -A )
( shopt -o braceexpand; echo "st=$?" )
( shopt -so braceexpand; echo "st=$?" )
( shopt -so extglob; echo "st=$?" )
( shopt -o pipefail; echo "st=$?" )

echo "== file tests: nanosecond timestamps =="
touch -d '2020-01-01 00:00:00.1' ${TMPDIR:-/tmp}/evil_regress_na
touch -d '2020-01-01 00:00:00.2' ${TMPDIR:-/tmp}/evil_regress_nb
( [[ ${TMPDIR:-/tmp}/evil_regress_nb -nt ${TMPDIR:-/tmp}/evil_regress_na ]] && echo y1 || echo n1; [[ ${TMPDIR:-/tmp}/evil_regress_na -ot ${TMPDIR:-/tmp}/evil_regress_nb ]] && echo y2 || echo n2 )
( test ${TMPDIR:-/tmp}/evil_regress_nb -nt ${TMPDIR:-/tmp}/evil_regress_na && echo y3 || echo n3; test ${TMPDIR:-/tmp}/evil_regress_na -ot ${TMPDIR:-/tmp}/evil_regress_nb && echo y4 || echo n4 )
rm -f ${TMPDIR:-/tmp}/evil_regress_na ${TMPDIR:-/tmp}/evil_regress_nb

echo "== [[ ]] newline placement =="
[[ -n x
 ]]; echo "st=$?"
eval '[[ a
 == a ]]'; echo "st=$?"
[[ a == a
 ]]; echo "st=$?"
eval '[[ a ==
 a ]]'; echo "st=$?"
[[ -n x &&
 -n y ]]; echo "st=$?"

echo "== [[ ]] comments =="
[[ -n x # c
 ]]; echo "st=$?"
[[ a#b == a#b ]] && echo m
[[ -n x ]]; echo "st=$? # trailing"

echo "== [[ ]]: RHS tilde, multi-word operands =="
( HOME=/abc; [[ /abc == ~ ]] && echo m1 || echo n1 )
( HOME=/abc; [[ "~" == "~" ]] && echo m3 || echo n3 )
( a=(x y); [[ ${a[@]} == "x y" ]] && echo j1 || echo j2 )
( set -- x y; [[ $@ == "x y" ]] && echo m1 || echo m2 )

echo "== [[ -o ]] option set =="
( set -a; [[ -o allexport ]]; echo "st=$?"; [[ -o hashall ]]; echo "st=$?"; [[ -o extglob ]]; echo "st=$?"; [[ -o nosuchopt ]]; echo "st=$?"; set +a )

echo "== parse: keywords split by line continuation =="
( eval 'i\
f true; th\
en echo T; fi' )
( eval 'fo\
r x in a; d\
o echo $x; do\
ne' )

echo "== exec: options =="
( exec -a renamed "$BASH" -c 'echo $0' )
( MYVAR=1; exec -c "$BASH" -c 'echo ${MYVAR-unset}' )
( exec -c "$BASH" -c 'echo [${PATH-unset}]' )
( exec -- echo hi )
( exec; echo "st=$?" )
( exec -Z true ); echo "st=$?"

echo "== builtin: no-op and options =="
( builtin ); echo "st=$?"
( builtin -x ); echo "st=$?"
builtin echo hi
builtin -- echo hi
( builtin nosuch ); echo "st=$?"

echo "== command: options and -p =="
( command -vV ls; command -Vv ls )
( PATH=/nonexistent; command -pv ls )
( command -v if; command -V . )
( command -z true ); echo "st=$?"

echo "== type: -p/-P/-a/-t =="
( type -p cd; echo "st=$?"; type -P cd; echo "st=$?" )
( f_ty(){ :; }; type -p f_ty; echo "st=$?"; type -P f_ty; echo "st=$?"; type -t f_ty )
( type -t if )
( type -ap ls | wc -l; type -p ls )
( type -zt ); echo "st=$?"

echo "== set: -P, -a, - keeps positionals =="
( cd /bin; set -P; cd ..; pwd )
( set -a; x_al=1; env | grep -c '^x_al=' )
( set -- a b; set -; echo "n=$# 1=$1" )
( set -- a b; set - c d; echo "n=$# 1=$1" )

echo "== export -f keeps the original body text =="
( f_xif(){ if true; then echo hi; fi; }; export -f f_xif; "$BASH" -c 'f_xif' )
( f_xif2(){ if true; then echo hi; fi; }; export -f f_xif2; /usr/bin/bash -c 'f_xif2' )
( env 'BASH_FUNC_g_imp%%=() { if true; then echo gg; fi; }' "$BASH" -c 'g_imp; "$BASH" -c g_imp' )

echo "== export -f =="
( f_ef(){ :; }; export -f f_ef; export -pf f_ef | grep -c 'declare -fx f_ef'; "$BASH" -c 'f_ef; echo ran'; export -nf f_ef; "$BASH" -c 'f_ef; echo st=$?' )

echo "== declare: name[sub] without a value =="
( a=(1 2); declare -i a[0]; declare -p a )
( declare a[5]; declare -p a )
( declare -A A; declare -x A[k]; declare -p A )
( declare -p nosuch[0] ); echo "st=$?"
( declare "A[k2" ); echo "st=$?"

echo "== declare: write through an unresolved nameref =="
( declare -n r=x; unset x; declare r=7; declare -p r x )
( declare -n r2=y; unset y; declare -i r2=1+1; declare -p r2 y )

echo "== readonly -f protects functions =="
( f_rf(){ :; }; g_rf(){ :; }; readonly -f f_rf; declare -F; unset -f f_rf; echo "st=$?"; f_rf(){ echo redef; }; f_rf; echo "done" )
( readonly -f nosuch_rf ); echo "st=$?"

echo "== unset: readonly specials =="
for v in UID EUID PPID BASH_VERSINFO; do ( unset $v ); echo "$v st=$?"; done

echo "== dirs/pushd/popd =="
mkdir -p ${TMPDIR:-/tmp}/evil_regress_d1 ${TMPDIR:-/tmp}/evil_regress_d2
( cd /tmp; pushd ${TMPDIR:-/tmp}/evil_regress_d1; pushd ${TMPDIR:-/tmp}/evil_regress_d2; dirs; dirs -v; dirs -p; echo "p1=$(dirs +1)"; echo "m1=$(dirs -1)"; popd; dirs; pushd; dirs; popd +1; dirs; pushd -n /tmp; dirs; echo "DS0=${DIRSTACK[0]}" )
( cd /tmp; pushd "$HOME"; dirs )
( pushd /tmp; pushd /nonexistent-xyz; echo "st=$?"; dirs )
rm -rf ${TMPDIR:-/tmp}/evil_regress_d1 ${TMPDIR:-/tmp}/evil_regress_d2

echo "== signal tables =="
trap -l
( set -o posix; kill -l )

echo "== trap: options and signal names =="
( trap -- 'echo x' INT; trap -p INT; trap -P INT; echo "st=$?" )
( trap 'echo x' sigint; trap -p INT )
( trap 'echo x' 999; echo "st=$?" )
( trap 'echo x' BOGUS; echo "st=$?" )

echo "== RETURN trap with extdebug =="
( shopt -s extdebug; trap 'echo rt' RETURN; f_re2(){ :; }; f_re2; echo end )
( trap 'echo rt' RETURN; f_re3(){ :; }; f_re3; echo end )

echo "== RETURN trap scope =="
( trap 'echo R' RETURN; f_rt(){ :; }; f_rt; echo end )
( f_rt(){ trap 'echo R' RETURN; :; }; f_rt; echo end )
( set -T; trap 'echo R' RETURN; f_rt(){ :; }; f_rt; echo end )
( trap 'echo R' RETURN; source /dev/null; echo end )

echo "== DEBUG trap scope =="
( trap 'echo D' DEBUG; f_dt(){ echo in; }; f_dt; echo out )
( set -T; echo "T=$?"; set -o | grep functrace )

echo "== trap: subshell inheritance =="
( trap "echo EXIT" EXIT; trap "echo INT" INT; ( trap -p ); ( trap -p INT ); ( trap ); echo end )
( trap "echo EXIT" EXIT; ( echo sub ); echo done )
( trap "" INT; ( trap -p INT ); echo end )

echo "== time: -- and repeated options =="
( time -p true ) 2>&1 | grep -c '^real '
( time -- true ) 2>&1 | grep -c '^real '
( time -p -p true ) 2>&1 | grep -c '^real '

echo "== time: nested =="
( TIMEFORMAT='T=%0R'; time time true ) 2>&1 | head -1
( TIMEFORMAT='T=%0R'; time -p time true ) 2>&1 | head -3

echo "== time: TIMEFORMAT =="
( TIMEFORMAT='R=%0R'; time : ) 2>&1 | head -1
( TIMEFORMAT='%2lR'; time : ) 2>&1 | head -1
( TIMEFORMAT=''; time : ) 2>&1 | wc -l

echo "== hash: table, -p, -t, -d, -l =="
( hash -r; hash; ls >/dev/null; hash | grep ls; hash -l | grep ls; hash -t ls )
( hash -p /bin/echo foo; foo hi; command -v foo; type -t foo; hash -t foo )
( hash ls; hash -d ls; echo "st=$?"; hash -t ls; echo "st=$?" )
( hash -r; hash )
( hash ls nosuch; echo "st=$?" )
( set +h; hash ls; echo "st=$?" )

echo "== set -t and -v =="
echo 'echo one' > ${TMPDIR:-/tmp}/evil_regress_one.sh
echo 'echo two' >> ${TMPDIR:-/tmp}/evil_regress_one.sh
"$BASH" -t ${TMPDIR:-/tmp}/evil_regress_one.sh
"$BASH" -t -c 'echo one; echo two'
"$BASH" -v -c 'echo hi' 2>&1
rm -f ${TMPDIR:-/tmp}/evil_regress_one.sh


echo "Execution finish:t_regress_04.sh"
