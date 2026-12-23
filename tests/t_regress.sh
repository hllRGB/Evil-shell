echo "== arith: base#digits =="
echo $((16#E6)) $((2#1010)) $((36#Z)) $((0xFF))

echo "== arith: plain reference does not create =="
unset z
echo $((z+1))
echo "z=[${z+set}]"
((z=5)); echo "z=$z"
unset w; ((w++)); echo "w=$w"
a=(); ((a[2]=7)); echo "a2=${a[2]}"

echo "== arith: integer += is arithmetic =="
declare -i n=5
n+=3
echo "n=$n"
f_int() { local -i q=1; q+=2; echo "q=$q"; }
f_int

echo "== arith: errors are fatal =="
( echo $((1/0)); echo not-reached ); echo "status=$?"

echo "== assign: unset local shadows outer =="
o=outer
f_loc() { local o=inner; unset o; echo "in=[$o]"; }
f_loc
echo "out=$o"

echo "== assign: unset nameref unsets target =="
x=5; declare -n r=x
unset r
echo "x=[${x-unset}]"
declare -p r
unset -n r
echo "r=[${r+set}]"

echo "== assign: nameref array append =="
f_na() { local -n h=hist; h+=(a b); }
f_na
declare -p hist

echo "== assign: unset array =="
aa=(x y z); unset 'aa[@]'
echo "n=${#aa[@]}"; aa+=(q); declare -p aa
bb=(1 2 3); unset 'bb[-1]'; echo "bb=${bb[@]}"

echo "== printf: %(fmt)T and 'c =="
printf '%(%Y-%m-%d)T\n' 0
printf '%X %d\n' "'█" "'A"

echo "== read: -N counts characters =="
read -rN1 x <<< "█a"; echo "x=[$x] len=${#x}"
read -rN3 y <<< " a b"; echo "y=[$y]"
read -rN2 m1 m2 <<< "x y z"; echo "m1=[$m1] m2=[$m2]"
read -n5 p1 p2 <<< "x y zz"; echo "p1=[$p1] p2=[$p2]"

echo "== param: @Q always quotes =="
v1='a b'; v2=abc
echo "${v1@Q}" "${v2@Q}"

echo "== param: arithmetic offset expands =="
sx=abcdef
echo "${sx:$(echo 2):$(echo 2)}"

echo "== cmdsub: file read =="
printf 'line1\nline2\n\n' > ${TMPDIR:-/tmp}/evil_regress_file.txt
fv=$(<${TMPDIR:-/tmp}/evil_regress_file.txt); echo "[$fv]"
echo $(<${TMPDIR:-/tmp}/evil_regress_missing) st=$?
rm -f ${TMPDIR:-/tmp}/evil_regress_file.txt

echo "== cmdsub: heredoc with ) in body =="
hv=$(cat <<EOF
)
EOF
)
echo "hv=[$hv]"

echo "== (( vs ( (: fallback =="
((echo hi) )
( ((echo hi)) ); echo "arith-status=$?"

echo "== syntax variants =="
f_args() { for param; do echo "arg=$param"; done; }
f_args one two
for i in a b; { echo "brace-for=$i"; }
for ((j=0;j<2;j++)); { echo "arith-for=$j"; }
! ; echo "bang=$?"
! ! ; echo "double-bang=$?"

echo "== redirect restore after return =="
f_redir() { case x in x) return 3;; esac >&2; }
f_redir; echo "st=$?"; echo "stdout-still-works"

echo "== procsub: fds are released =="
i=0
while ((i<1000)); do read _x < <(echo hi); ((i++)); done
echo "fd-count-small=$([[ $(ls /proc/$$/fd | wc -l) -lt 20 ]] && echo yes || echo no)"

echo "== function syntax =="
function fa() { echo fa; }; fa
function fb ( ) { echo fb; }; fb
function fc { echo fc; }; fc

echo "== arith: file mode resumes after error =="
echo $((1/0))
echo resumed-after-error
eval 'echo $((1/0))'
echo after-eval

echo "== signal trap runs after command =="
trap 'echo got-winch' WINCH
kill -WINCH $$
echo after-kill

echo "== cond: regex with space inside group =="
var="a b"; value=b
[[ $var =~ (^| )"$value"($| ) ]] && echo rx-match || echo rx-no

echo "== empty arithmetic and empty substring offset =="
echo "empty-arith=$(( ))"
x=abcdef
echo "empty-offset=[${x::2}]"

echo "== funsub =="
x=${ echo hi; }; echo "[$x]"
echo "[${ echo a; echo b; }]"
v=1; ${| v=2; }; echo "nofork=$v"

echo "== special option strings =="
echo "bashopts-set=${BASHOPTS:+yes}"
echo "shellopts-set=${SHELLOPTS:+yes}"

echo "== unset: FUNCNAME is gone for good =="
( unset FUNCNAME; f_uf() { echo "in=[${FUNCNAME[*]}]"; }; f_uf; echo "out=[${FUNCNAME[*]}]" )
echo "parent=[${FUNCNAME[*]}]"

echo "== unset: BASH_SOURCE cannot be unset =="
( unset BASH_SOURCE; echo "st=$?" )

echo "== unset: -n FUNCNAME keeps it =="
( unset -n FUNCNAME; f_un() { echo "n=${FUNCNAME[0]}"; }; f_un )

echo "== for/select: unsetting the loop variable is safe =="
( for x in a b; do echo "x=$x"; unset x; done )
( unset x; for x in; do :; done; echo "x=[${x-unset}]" )
( printf '1\n2\n' | { select x in a b; do echo "sel=$x"; unset REPLY; [ "$x" = b ] && break; done; } )

echo "== function: FUNCNEST stops recursion =="
( FUNCNEST=5; f_fn(){ f_fn; }; f_fn; echo after )
echo "rc=$?"
( FUNCNEST=abc; f_ok(){ echo ok; }; f_ok )

echo "== (( )) subscripted assignment makes an array =="
( x=1; (( x[2]=5 )); declare -p x )
( x=1; (( x[0]=2 )); declare -p x )
( unset y; y=3; (( y[0]=2 )); declare -p y )
( a=(1 2); (( a[-1]=9 )); declare -p a )

echo "== arith: deep variable chains =="
( a0=1; for i in $(seq 1 40); do eval "a$i=a$((i-1))"; done; echo $((a40)); echo "st=$?" )
( a=1; b=a; a=b; echo $((a)); echo nope ); echo "st=$?"

echo "== arith: INTMAX_MIN /= -1 wraps =="
a=$(( -9223372036854775807 - 1 )); (( a /= -1 )); echo "a=$a"
b=$(( -9223372036854775807 - 1 )); (( b %= -1 )); echo "b=$b"

echo "== parse: empty loop condition/body is an error =="
for snip in 'while ; do :; done' 'while do :; done' 'until do :; done' 'while true; do done' 'while true; do; done'; do
	timeout 3 "$BASH" -c "$snip"
	echo "st=$?"
done
( while false; do :; done; echo loop-ok )
( until true; do :; done; echo loop-ok )

echo "== loop: break/continue in while/until condition =="
( until break; do echo body; done; echo end )
( until continue; do :; done; echo end )
( while break; do :; done; echo st=$? )
timeout 1 "$BASH" -c 'while continue; do break; done'
echo "rc=$?"

echo "== arith: (( )) errors are soft =="
( (( 1/0 )) ); echo "st=$?"
( (( 1=2 )) ); echo "st=$?"
if (( 1/0 )); then echo T; else echo E; fi; echo "st=$?"
(( 1/0 )) || echo or-run
! (( 1/0 )); echo "st=$?"

echo "== trap: ERR fires once per failing command =="
trap 'echo ERR' ERR
if true; then false; fi
{ false; }
( exit 1 )
true | false
! false
trap - ERR

echo "== errexit: condition suppression doesn't leak =="
( f_ei() { if return 3; then :; fi; }; f_ei; set -e; false; echo after ); echo "st=$?"
( for i in 1; do if break; then :; fi; done; set -e; false; echo after ); echo "st=$?"

echo "== \$- option string =="
echo "$-"
( set -euf; echo "$-" )
( set -eufB; echo "$-" )
( set -o pipefail; echo "$-" )
"$BASH" -c 'echo $-'
printf 'echo $-\n' | "$BASH"

echo "== shopt listing =="
shopt
shopt -p
shopt -o

echo "== BASHOPTS is sorted =="
echo "$BASHOPTS"
( shopt -s extglob; echo "$BASHOPTS" )

echo "== SHELLOPTS and listing formats =="
( echo "$SHELLOPTS" )
( set -o pipefail; echo "$SHELLOPTS" )
set -o | head -2 | cat -A
shopt extglob | cat -A

echo "== set -B: braceexpand =="
eval 'echo {a,b}'
set +B
eval 'echo {a,b}'
set -o braceexpand
eval 'echo {a,b}'
set -B

echo "== for: C-style arithmetic errors =="
( for (( i=0; 1/0; i++ )); do echo body; done; echo end )
( for (( i=0; i<2; x/0 )); do echo body; done; echo end )
( for (( i=0; i<2; i++ )); do echo b$i; done; echo end )

echo "== failglob: command is not executed =="
shopt -s failglob
echo A /nonexistent-xyz*
echo B
shopt -u failglob
echo A /nonexistent-xyz*

echo "== shopt: option handling =="
( shopt -su extglob ); echo "st=$?"
( shopt -s nosuch ); echo "st=$?"
( shopt -q; echo "q=$?" )
( shopt -z ); echo "st=$?"

echo "== getopts: OPTIND reset and clamp =="
( set -- -ab; getopts ab o; OPTIND=1; getopts ab o; echo $o )
( set -- -ab; getopts ab o; getopts ab o; echo $o )
( set -- -a; OPTIND=99; getopts a o; echo "OPTIND=$OPTIND" )

echo "== \$(< <(...)) fast path =="
( [[ $(< <(echo foo) ) == foo ]] && echo match )
( v=$(< <(echo foo)); echo "v=$v" )

echo "== read: escapes with -n/-N =="
printf 'a\\ b\n' | { read -n 4 x; echo "1:[$x]"; }
printf 'a\\ b' | { read -N 3 x; echo "2:[$x]"; }
printf 'a\\ b' | { read -N 4 x; echo "3:[$x] st=$?"; }
printf 'a\\ b c\n' | { read -n 5 x y; echo "4:x=[$x] y=[$y]"; }
printf 'a\\ b c\n' | { read -N 5 -a arr; echo "5:n=${#arr[@]} [${arr[*]}]"; }

echo "== echo: xpg_echo =="
( shopt -s xpg_echo; echo 'a\tb'; echo -n x; echo; echo -E 'a\tb' )
( set -o posix; shopt -s xpg_echo; echo -n 'a\tb' ); echo

echo "== printf: long format specs =="
printf '%0-+ #10d|\n' 42
printf '%00000000010d|\n' 42
printf '%10.3s|\n' abcdef

echo "== printf: width on %b %q %c %T =="
printf '%10b|%10q|%10c|%.2(%Y)T|%-8q|\n' x 'a b' xy 0 'c d'
printf '%b\n' 'a\tb'
printf 'x%by\n' 'a\cb'

echo "== \$'...' escapes =="
printf '%s' $'\cA' | od -An -tx1
printf '%s' $'\c?' | od -An -tx1
printf '%s' $'\x{41}\x{ff}\x{100}' | od -An -tx1
printf '%s' $'\u0041\U0001F600' | od -An -tx1
printf '%s' $'\u{41}\x' | od -An -tx1
printf '%q\n' $'\x1b'
printf '%q\n' 'a~b' '~ab' 'a#b' '#ab' 'a=b~c' 'a:~b'

echo "== printf: long double =="
printf '%.20f|%.20e|%.20g|%.3f\n' 0.1 0.1 0.1 2.5
( set -o posix; printf '%.20f\n' 0.1 )

echo "== printf: %a/%A =="
printf '%a %A %a %a %a\n' 1.5 1 0.1 -2.25 3

echo "== printf: * width and precision =="
printf '%*d|%*s|%.*f\n' 5 42 -6 hi 2 3.14159
printf '%5.2s|%-*d|x\n' abc 4 7

echo "== printf: escapes =="
printf 'one\ctwo\n'
printf -- '--%b--\n' '\"abcd\"' "\'abcd\'"
printf -- '--%b--\n' '\x'
printf -- '--%b--\n' '\081'

echo "== printf: -v name validation =="
( printf -v 'invalid-var' %s x ); echo "st=$?"
( printf -v 'a[1]' %s x; declare -p a )

echo "== printf: -v option parsing =="
( printf -vx '%s' hi; echo "[$x]" )
( printf -v x; echo "st=$?" )
( printf -- -v x; echo " st=$?" )
( printf -v x -- '%s' hi; echo "[$x]" )
( printf -n; echo "st=$?" )

echo "== printf: %(fmt)T width =="
printf '%10(%Y)T|%-10(%m)T|%(%d)T\n' 0 0 0
printf '%(%Y)T %(%m)T\n' 0 0

echo "== printf: %C %S %n =="
printf '%C|%S|%lc|%ls\n' 233 hello 65 world
printf 'abc%n\n' x_pn; echo "x=$x_pn"
printf '%-6.2S|\n' abcdef

echo "== printf: %Q =="
printf '%Q\n' "a b" "a*b" "a'b" "#ab" "~ab" "" "a
b"

echo "== local -p and -I =="
( x=global; f_lp(){ local -p x; }; f_lp ); echo "st=$?"
( x=global; f_lp(){ local -p x=2; echo "in=[$x]"; }; f_lp; echo "out=[$x]" )
( f_lp(){ local x=1; local -p x; }; f_lp )
( y=9; f_li(){ local -I y; echo "y=[$y]"; y=4; }; f_li; echo "out=[$y]" )
( y=9; f_li(){ local y; echo "y=[${y-unset}]"; }; f_li )

echo "== local: no-arg listing =="
( f_ll(){ local a=1; local; }; f_ll )
( f_ll2(){ local; echo "st=$?"; }; f_ll2 )

echo "== if: redirect after elif/fi =="
( rm -f ${TMPDIR:-/tmp}/evil_regress_ifr; if true; then echo hi; elif false; then :; fi > ${TMPDIR:-/tmp}/evil_regress_ifr; cat ${TMPDIR:-/tmp}/evil_regress_ifr; rm -f ${TMPDIR:-/tmp}/evil_regress_ifr )
( if true; then echo hi; elif false; then :; fi > /nonexistent/x; echo "st=$?" )

echo "== export: arrays, unset and identifiers =="
( declare -x a=(1 2); env | grep -c '^a=' )
( declare -x x; env | grep -c '^x=' )
( export "a b"=1 ); echo "st=$?"
( export -p x=1; echo "st=$?"; declare -p x )
( declare "c d"=1 ); echo "st=$?"

echo "== readonly: options =="
( readonly -g y=1 ); echo "st=$?"
( readonly -x x=1 ); echo "st=$?"
( readonly -n r=1; declare -p r )
( readonly q=1; readonly -p | grep -c "declare -r q" )

echo "== declare: -g ignores shadowing locals =="
( x=0; f_dg(){ local x=1; declare -g x=2; echo "in=$x"; }; f_dg; echo "out=$x" )

echo "== declare: empty arrays =="
( a=(); declare -p a; declare -a b; declare -p b; c=(x); unset 'c[0]'; declare -p c; d=(x y); unset 'd[@]'; declare -p d )
( mapfile e </dev/null; declare -p e )
( declare -A f=(); declare -p f; declare -A g; declare -p g; declare -A h=([k]=v); unset 'h[k]'; declare -p h )

echo "== set prints functions =="
( zz_sf(){ :; }; aa_sf(){ :; }; mm_sf(){ :; }; set | grep -cE '^(aa_sf|mm_sf|zz_sf)[ (]' )

echo "== bare declare format =="
( a=(1 2); x="a b"; x1=abc; declare -A m=([k]=v); unset u; declare -a e; declare | grep -E '^(a|x|x1|m|u|e)=' )

echo "== declare: listings are sorted =="
( z_l=1; a_l=2; m_l=3; declare -p | grep -E 'declare -- [zam]_l=' )

echo "== declare -c capitalizes =="
( declare -c x="hello world"; echo "[$x]"; x="again"; echo "[$x]"; declare -p x )
( declare -c y; declare -p y )

echo "== declare: -p/-F formats =="
( declare -A A=(["a b"]=v); declare -p A )
( declare -xl x=ABC; declare -p x )
( f_df(){ :; }; declare -F f_df; declare -pF f_df )
( declare -p nope ); echo "st=$?"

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
[[ a
 == a ]]; echo "st=$?"
[[ a == a
 ]]; echo "st=$?"
[[ a ==
 a ]]; echo "st=$?"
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
( i\
f true; th\
en echo T; fi )
( fo\
r x in a; d\
o echo $x; do\
ne )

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
rm -rf ${TMPDIR:-/tmp}/evil_regress_cdp ${TMPDIR:-/tmp}/evil_regress_cdp2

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

echo "== \$? after command substitution =="
echo "$(false) $?"
echo "$(true) $?"
x=$(false) y=$?; echo "x=$x y=$y"
echo "`false` $?"

echo "== caller =="
( f_cl(){ g_cl; }; g_cl(){ caller; caller 0; caller 1; caller 9; echo "st=$?"; }; f_cl )
( caller x ); echo "st=$?"

echo "== select: column layout =="
( COLUMNS=20; printf '1\n' | { select x in a b c d e; do break; done; } ) 2>&1; echo
( COLUMNS=20; printf '1\n' | { select x in aa bb cc dd ee ff gg hh ii jj; do break; done; } ) 2>&1; echo

echo "== select: menu, PS3, EOF =="
( printf '1\n2\n' | { select x in a b; do echo "x=$x"; [ "$x" = b ] && break; done; } )
( printf '' | { select x in a b; do :; done; }; echo "st=$?" )
( printf '1' | { select x in a b; do echo body; break; done; }; echo "st=$?" )
( printf 'foo\n' | { select x in a; do echo "${x+set}/${x-unset}"; break; done; } )
( printf '1\n' | { select x in a b; do PS3="X> "; [ "$x" = b ] && break; done; } )
( printf '1\n' | { select x; do :; done; echo "st=$?"; } )

echo "== BASH_LINENO =="
f_bl(){ echo "L0=${BASH_LINENO[0]}"; }
f_bl
g_bl(){ echo "g0=${BASH_LINENO[0]} g1=${BASH_LINENO[1]}"; }
f2_bl(){ g_bl; }
f2_bl

echo "== BASH_SUBSHELL =="
echo $BASH_SUBSHELL
( echo $BASH_SUBSHELL; ( echo $BASH_SUBSHELL ) )
echo $BASH_SUBSHELL
x=$(echo $BASH_SUBSHELL); echo "cmd=$x"
echo hi | while read l; do echo "pipe=$BASH_SUBSHELL"; done

echo "== cd/pwd: logical path =="
( cd /bin; pwd; pwd -P; cd ..; pwd )
( cd /bin/../usr/bin; pwd )
( cd /tmp; cd /; cd - > /dev/null; echo "PWD=$PWD OLDPWD=$OLDPWD" )

echo "== type/command: alias, keyword, function =="
( alias aa='echo x'; type aa; echo "st=$?"; shopt -s expand_aliases; type aa; type -t aa; command -v aa; command -V aa )
( type if; type -t if; command -v if; command -V if )
( f_t(){ :; }; type -t f_t; command -V f_t > /dev/null; echo "st=$?" )
( type -t ls; command -v ls > /dev/null; echo "st=$?" )
( type -a ls > /dev/null; echo "st=$?" )
( type -a nosuch > /dev/null; echo "st=$?" )

echo "== break/continue: -- count =="
( for f in 1 2 3; do echo "f=$f"; break -- 5; done; echo end )
( for i in 1 2; do for j in a b; do echo "$i:$j"; continue -- 2; done; echo bad; done; echo end )

echo "== break/continue: counts =="
( while true; do break 0; done; echo "st=$?" )
( while true; do continue 0; done; echo "st=$?" )
( while true; do break; done; echo "st=$?" )
( break; echo "st=$?" )
( continue; echo "st=$?" )
( while true; do break abc; done; echo after ); echo "st=$?"

echo "== shift: validation =="
( set -- a b; shift abc; echo "st=$? n=$#" )
( set -- a b; shift -- 2; echo "st=$? n=$#" )
( set -- a b; shift -1; echo "st=$? n=$#" )
( set -- a; shift 5; echo "st=$? n=$#" )
( set -- a b; shift 0; echo "st=$? n=$#" )

echo "== return: numeric validation =="
( f_r(){ return abc; }; f_r; echo "st=$?" )
( f_r(){ return -- 7; }; f_r; echo "st=$?" )
( f_r(){ return -1; }; f_r; echo "st=$?" )
( return ); echo "st=$?"

echo "== exit: numeric validation =="
( exit abc ); echo "st=$?"
( exit 1 2 ); echo "st=$?"
( exit 99999999999999999999999 ); echo "st=$?"
( exit -1 ); echo "st=$?"
( exit -- 3 ); echo "st=$?"

echo "== times: real values and options =="
times | grep -cE '^[0-9]+m[0-9]+\.[0-9]{3}s [0-9]+m[0-9]+\.[0-9]{3}s$'
( times -x ); echo "st=$?"
times -- > /dev/null; echo "st=$?"

echo "== PIPESTATUS after simple/compound commands =="
false; echo "${PIPESTATUS[@]}"
if false; then :; fi; echo "${PIPESTATUS[@]}"
true; ( false ); echo "${PIPESTATUS[@]}"
(( 0 )); echo "${PIPESTATUS[@]}"
! false; echo "${PIPESTATUS[@]}"
x=1; echo "${PIPESTATUS[@]}"
false | true; echo "${PIPESTATUS[@]}"

echo "== shopt: query status =="
( shopt extglob >/dev/null; echo "st=$?" )
( shopt -s extglob; shopt extglob >/dev/null; echo "st=$?" )
( shopt -o pipefail >/dev/null; echo "st=$?" )
( shopt -p extglob >/dev/null; echo "p=$?" )

echo "== declare: +r/+a are rejected, +x allowed =="
( declare -r x=1; declare +r x; echo "st=$?"; declare -p x )
( declare -a a=(1); declare +a a; echo "st=$?"; declare -p a )
( declare -rx x=1; declare +x x; echo "st=$?"; declare -p x )

echo "== case: multi-word subject =="
( set -- a b; case $@ in "a b") echo joined;; a) echo first;; esac )
( x="a b"; case $x in "a b") echo one;; esac )
( set --; case $@ in "") echo empty;; esac )

echo "== parse: ! after | =="
eval 'true | ! false'; echo "st=$?"
eval 'true | !'; echo "st=$?"
eval 'true && ! false'; echo "st=$?"

echo "== parse: empty [[ ]] is an error =="
eval '[[ ]]'; echo "st=$?"
eval '[[ -n x ]]'; echo "st=$?"

echo "== parse: empty groups are errors =="
eval '{ }'; echo "st=$?"
eval '( )'; echo "st=$?"
eval '{ :; }'; echo "st=$?"
eval '( : )'; echo "st=$?"

echo "== read: EOF status, NUL, -t 0, TMOUT, -u =="
printf abc | { read x; echo "st=$? x=$x"; }
printf 'a\0b\n' | { read x; echo "st=$? x=$x"; }
x=old; read -t 0 x < /dev/null; echo "st=$? x=[$x]"
TMOUT=0.1; sleep 0.5 | { read x; echo "st=$?"; }; unset TMOUT
read -u 99 x; echo "st=$?"

echo "== mapfile: -C callback and -c quantum =="
cb(){ echo "CB i=$1 l=[$2]"; }
printf 'a\nb\nc\nd\n' | { mapfile -C cb -c 2 -t arr; declare -p arr; }
printf 'a\nb\nc\nd\n' | { mapfile -C cb -c 2 -O 5 -s 1 arr; declare -p arr; }

echo "== getopts: OPTERR, OPTIND =="
"$BASH" -c 'echo ${OPTIND-unset}'
( OPTIND=1; OPTERR=0; getopts a o -z; echo "st=$? o=$o" )
( OPTIND=1; getopts a "x-y" -a; echo "st=$? OPTIND=$OPTIND" )

echo "== getopts: OPTARG semantics =="
( getopts ":a:" o -a; echo "o=$o optarg=[${OPTARG-UNSET}]" )
( getopts a o -a; echo "o=$o optarg=[${OPTARG-UNSET}]" )
( getopts a o; echo "o=$o optarg=[${OPTARG-UNSET}]" )
( getopts a: o -a x; echo "o=$o optarg=[${OPTARG-UNSET}]" )

echo "== unalias: no arguments is a usage error =="
( unalias ); echo "st=$?"
alias a=b
unalias a
alias
echo "st=$?"

echo "== umask: options and symbolic modes =="
umask 022
umask
umask -p
umask -S
umask -S 077; umask
umask 999; echo "st=$?"
umask u=rwx,g=rx,o=rx; umask
umask -S u=rw; umask
umask a-w; umask
umask g=u; umask
umask 022

echo "== umask: symbolic mode edge cases match bash =="
for m in 'a-s' 'a+s' 'a=s' 'a-t' 'a+t' 'a=t' '=+=' '+=' '=+rwx+rx' 'a=,a=u' 'a=u' 'u=r,u=g' 'g=,u=g' 'u=,g=u' 'a+X' 'a-X' 'u+r+w+x' 'a+r+w+x,o-w' 'a+x+wr-r' 'u+rw' 'u+'; do
        umask 0124
        umask "$m"; st=$?; mask=$(umask)
        printf '[%s] st=%s mask=%s\n' "$m" "$st" "$mask"
done
umask 0111
( umask '' ); echo "empty st=$?"
( umask ' ' ); echo "space st=$?"
( umask u=, g+, o- ); echo "multi st=$?"
( umask 1 2 ); echo "extra st=$?"
( umask 07777 ); echo "big-octal st=$?"
( umask -Sp ); echo "opts st=$?"
( umask -pS 027 ); echo "set-opts st=$?"
( umask 022; umask -p 027; echo "p-set st=$? mask=$(umask)" )
umask
umask 022

echo "== kill: -l decoding =="
kill -l 130; kill -l 0; kill -l TERM; kill -l 2 15
kill -l 999; echo "st=$?"
kill -l 128; echo "st=$?"

echo "== source: sourcepath defaults on =="
( cd /tmp; shopt -q sourcepath; echo "sp=$?"; source evilinfo >/dev/null; echo "st=$?"; shopt -u sourcepath; source evilinfo >/dev/null; echo "st=$?" )

echo "== echo: escapes =="
echo -e '\x' | od -An -c
echo -e 'a\' | od -An -c
echo -e '\u00e9 \U0001F600 \u \U'
echo -e '\x41 \0101'

echo "== eval: -- and options =="
eval -- echo hi
eval -; echo "st=$?"
eval -- -- echo hi; echo "st=$?"
( eval -x ); echo "st=$?"
eval; echo "st=$?"

echo "== unset: -fv is rejected =="
( f_ufv(){ :; }; v=1; unset -fv f_ufv v; echo "st=$?"; declare -F f_ufv; echo "v=[${v-unset}]" )

echo "== test: -v -o -R =="
a=(x y); test -v a[1]; echo "a1=$?"; test -v a[5]; echo "a5=$?"
test -o pipefail; echo "pf-off=$?"
set -o pipefail; test -o pipefail; echo "pf-on=$?"; set +o pipefail
test -o nosuchopt; echo "bad=$?"
declare -n r=x; test -R r; echo "R-r=$?"; test -R x; echo "R-x=$?"
unset -n r
test -t abc; echo "t=$?"

echo "== exec: ENOEXEC fallback keeps the path =="
mkdir -p ${TMPDIR:-/tmp}/evil_regress_en
printf 'echo ran\n' > ${TMPDIR:-/tmp}/evil_regress_en/noshebang
chmod +x ${TMPDIR:-/tmp}/evil_regress_en/noshebang
( PATH=${TMPDIR:-/tmp}/evil_regress_en:$PATH; noshebang; echo "st=$?" )
rm -rf ${TMPDIR:-/tmp}/evil_regress_en

echo "== parse: array subscript with blanks is one word =="
a[5 + 1]=x
echo "${a[6]-unset}"
a[5 / 1]=y
echo "${a[5]-unset}"

echo "== glob: GLOBIGNORE =="
mkdir -p ${TMPDIR:-/tmp}/evil_regress_gi
touch ${TMPDIR:-/tmp}/evil_regress_gi/{one.md,one.txt,two.txt,.env}
( cd ${TMPDIR:-/tmp}/evil_regress_gi; GLOBIGNORE='*.txt'; echo *.* )
( cd ${TMPDIR:-/tmp}/evil_regress_gi; GLOBIGNORE='*'; echo * )
( cd ${TMPDIR:-/tmp}/evil_regress_gi; GLOBIGNORE=''; echo *.* | sort )
rm -rf ${TMPDIR:-/tmp}/evil_regress_gi

echo "== glob: empty field with glob options =="
( shopt -s globstar; x=; echo "[$x]" )
( shopt -s nocaseglob; x=; echo "[$x]" )
( shopt -s extglob; x=; echo "[$x]" )

echo "== split: literal words are never split =="
( IFS='.-'; printf '<%s>' /tmp/some.file-name; echo )
( x=; IFS=' '; printf '<%s>' ${x:-a b}; echo )
( x=; IFS=' '; printf '<%s>' "${x:-a b}"; echo )

echo "== param: replacement backslashes =="
x=abc
echo "${x/b/\'}" "${x/b/\\}" "${x/b/\q}" "${x/b/&}" "${x/b/\&}"
v='\e[1m'
echo "${x/b/$v}"

echo "== keywords in word positions =="
( for if in a; do echo "name=$if"; done )
( for i in if while until {; do echo "w=$i"; done )
( case if in if) echo "subj=$?";; esac )
( case x in if) echo pat;; (while) echo p2;; esac )
( function f_kw { echo fn; }; f_kw )

echo "== case: pattern list lexing =="
( case b in a|b) echo hit;; esac )
( case b in (a|b) echo hit;; esac )
( case "a)b" in "a)b") echo hit;; esac )
( case b in a | b ) echo hit;; esac )
( shopt -s extglob; case ab in @(a|b)b) echo hit;; esac )

echo "== nested constructs =="
( case x in x) while false; do :; done; echo cw;; esac )
( while true; do case a in a) echo wc; break;; esac; done )
( case a in a) if true; then echo ci; fi;; esac )
( case a in a) for i in 1 2; do echo "cf$i"; done;; esac )
( for i in 1; do case $i in 1) echo fc;; esac; done )
( case a in a) case b in b) echo cc;; esac;; esac )
( case a in a) [[ a == a ]] && echo cond;; esac )
( case a in a) f_n(){ echo fn; }; f_n;; esac )
( case 1 in 1) while [[ -n x ]]; do echo l; break; done;; esac )
( case a in a) while read l; do echo "r=$l"; done <<< "hi";; esac )
( if true; then while false; do :; done; echo ifw; fi )
( while true; do if true; then echo wif; break; fi; done )
( case a in a) until true; do echo u; break; done;; esac )
( case a in a) for i in 1; do while false; do :; done; echo fw; done;; esac )
( { case a in a) echo g;; esac; } )
( ( case a in a) echo ss;; esac ) )
( true && case a in a) echo andcase;; esac || echo no )
( false || while false; do :; done; echo orwhile )
( case a in a) true | while read x; do echo "pw=$x"; done;; esac )
( x=$(case a in a) echo cmdsub;; esac); echo "$x" )
( f_n2(){ case a in a) echo fcase;; esac; }; while false; do :; done; f_n2 )
( case a in a) (( 1 + 1 )) && echo arith;; esac )
( while [[ -n x ]]; do case a in a) echo condcase; break;; esac; done )
( case a in a) { while false; do :; done; echo brace; };; esac )
( if case a in a) true;; esac; then echo ifcase; fi )
( for i in 1; do if [ "$i" = 1 ]; then continue; fi; echo no; done; echo cont )
( while true; do for i in 1 2; do [ $i = 2 ] && break 2; done; done; echo brk )
( case a in a) cat <<EOF
hd
EOF
;; esac )
( case a in a) while false; do :; done > /dev/null; echo redir;; esac )

echo "== nested word constructs =="
( echo "$(echo "$(echo deep)")" )
( y=inner; echo ${x:-$(echo "${y:-d}")} )
( n=2; echo $(( (n+1) * (n-1) )) )
( x=abc; case $x in a*) echo wc;; esac )
( shopt -s extglob; case ab in @(a|$(echo b))) echo eg;; esac )
( echo `echo \`echo bq\`` )
( x=$(cat <<EOF
heredoc
EOF
); echo "$x" )
( cat <(echo <(echo inner)) )
( echo "${x:-"$(echo q)"}" )

echo "== heredoc: IR expansion details =="
( cat <<EOF
$'a' $"b"
EOF
)
( cat <<'EOF'
$x $(echo no)
EOF
)
( cat <<EOF
\$x \\ \` \q
EOF
)
( cat <<EOF
$(case a in a) echo c;; esac)
EOF
)
( cat <<EOF
$(
EOF
); echo "st=$?"

echo "== param: empty pattern operand =="
( x=abc; echo "[${x#}] [${x##}] [${x%}] [${x%%}] [${x//}]" )

echo "== cond: backslash-newline =="
( [[ -n x && \
     -n y ]] && echo yes )
( [[ a \
     == a ]] && echo eq )

echo "== LINENO in eval and traps =="
( eval 'echo L=$LINENO' )
( trap 'echo T=$LINENO' ERR; false )

echo "== stdin script shares the stream =="
"$BASH" <<'EOF'
read x
echo "read=$x"
cat
EOF
"$BASH" <<'EOF'
cat
data
EOF

echo "== parse: unterminated words =="
( eval 'echo `' ); echo "st=$?"
( eval 'echo $(' ); echo "st=$?"
( eval 'echo <(' ); echo "st=$?"
( eval "echo '" ); echo "st=$?"
( eval 'echo "' ); echo "st=$?"

echo "== declare: readonly arrays keep their value =="
( declare -a -r C=(x y z); declare -p C )
( declare -A -g -r M=([k]=v); declare -p M )
( readonly R=(1 2); declare -p R )
( export -a E=(3 4); declare -p E )
( f_ro() { local -r L=(x y); declare -p L; }; f_ro )
( B=(1 2); readonly B; declare -r B=(3 4); echo "st=$? B=${B[*]}" )

echo "== array assignment only where allowed =="
( eval 'echo a=(1 2)'; echo "st=$?" )
( a=(1 2); echo "${a[*]}" )
( declare -a d=(1 2); echo "${d[*]}" )
( declare -A m=([k]=v); echo "${m[k]}" )

echo "== source frames in BASH_ARGC/BASH_ARGV =="
printf 'echo "src: [${BASH_ARGC[*]}] [${BASH_ARGV[*]}]"\n' > ${TMPDIR:-/tmp}/evil_regress_ac.sh
( shopt -s extdebug; source ${TMPDIR:-/tmp}/evil_regress_ac.sh )
( shopt -s extdebug; source ${TMPDIR:-/tmp}/evil_regress_ac.sh A B )
( shopt -s extdebug; f_ac() { source ${TMPDIR:-/tmp}/evil_regress_ac.sh; }; f_ac )
( shopt -s extdebug; f_ac2() { g_ac() { echo "g: [${BASH_ARGC[*]}] [${BASH_ARGV[*]}]"; }; g_ac x y; }; f_ac2 p q )
rm -f ${TMPDIR:-/tmp}/evil_regress_ac.sh

echo "== redirect: failed list rolls back =="
( : > ${TMPDIR:-/tmp}/evil_regress_ok; x=1 > ${TMPDIR:-/tmp}/evil_regress_ok 2> /nonexistent/x; echo "still-here st=$?"; echo "file=[$(cat ${TMPDIR:-/tmp}/evil_regress_ok)]" )
rm -f ${TMPDIR:-/tmp}/evil_regress_ok

echo "== arith: shifts, compound assignment, subscripts =="
echo $((1<<64)) $((1<<-1)) $((8>>64)) $((8>>-1)) $((-8>>1))
echo $((4<<=1)) $((7>>=1))
( y=5; (( y[-1]=9 )); echo "st=$? y=$y" )
( a=(1 2 3); (( a[-5]=9 )); echo "st=$? a=${a[*]}" )
( a=(1 2 3); echo "read=$(( a[-5] ))" )
( y=5; (( y[1]=9 )); declare -p y )
( declare -A m; ((m=5)); declare -p m )
( x=8; (( x/=0 )); echo "st=$?" )

echo "== param: bad substitution and escape decoding =="
( set -u; f_ns() { local x; echo "$x"; }; f_ns ); echo "st=$?"
( a=(1 2); eval 'echo ${a[0]x}'; echo "st=$?" )
( a=(1 2); eval 'echo ${a[0][1]}'; echo "st=$?" )
( x=abc; eval 'echo ${x@Z}'; echo "st=$?" )
( x=abc; echo "${x@Q} ${x@a}" )
( x='a\u b'; echo "${x@E}" )
( x='a\x b'; echo "${x@E}" )

echo "== cond: pattern vs regex word scanning =="
( [[ (1 == 1) ]] && echo group )
( shopt -s extglob; [[ x == @(x) ]] && echo extglob )
( [[ x =~ (x) ]] && echo regex-group )
( [[ x =~ a|b ]] && echo regex-alt )
( eval '[[ 1 == a(b) ]]'; echo "st=$?" )
( eval '[[ 1 == 1) ]]'; echo "st=$?" )
( eval '[[ x == a|b ]]'; echo "st=$?" )

echo "== expansion errors discard the command =="
( echo ${#x:-3}; echo same-line )
echo next-line
( f_be() { echo ${#x:-3}; echo in-f; }; f_be; echo same-line )
( eval 'echo ${#x:-3}; echo in-eval' )
( unset x; echo "[${x@Z}]" )
( x=abc; echo "[${x@Z}]" )
( x="a b"; echo ${!x}; echo same-line )

echo "== assign: shared storage semantics =="
( a=(1 2); declare "a+=x"; declare -p a )
( declare -i b=(1); declare "b[0]+=3"; declare -p b )
( y=5; printf -v "y[1]" v; declare -p y )
( y=5; read "y[1]" <<< v; declare -p y )
( declare -i z; read z <<< "3+4"; declare -p z )
( e=(1); declare "e[-5]=v"; echo "st=$? e=${e[*]}" )

echo "== shopt: -o printable output =="
( shopt -p -o noglob; echo "st=$?" )
( set -f; shopt -p -o noglob; set +f )
( shopt -o noglob; echo "st=$?" )
( shopt -p extglob; echo "st=$?" )
( shopt_save=$(shopt -p -o noglob); set -f; ${shopt_save}; echo "restored st=$?" )

echo "== glob: bracket expressions =="
( d=$(mktemp -d); cd "$d" || exit; touch abc b 'a[1]'; echo [; echo [a; echo [ab; echo [ab]; echo [!b]; echo '[]a]'; echo '[[:digit:]]'; echo [[:digit:]]; rm -rf "$d" )

echo "== cond: comments and regexp word rules =="
( [[ -n $(echo hi # c
) ]] && echo nested )
( [[ "#" == "#" ]] && echo q )
( [[ "a"#"b" == a#b ]] && echo mid )
( [[ a =~ [()] ]]; echo "cls=$?" )
( [[ "a b" =~ (a b) ]] && echo sp )
( eval '[[ a =~ a) ]]'; echo "st=$?" )
( eval '[[ a =~ [)] ]]'; echo "st=$?" )
( eval '[[ a =~ (a)) ]]'; echo "st=$?" )
( eval '[[ # == # ]]'; echo "st=$?" )
( eval '[[ a == # ]]'; echo "st=$?" )

echo "== extglob: parse-time shopt =="
( eval 'echo @(a)'; echo "no-eg=$?" )
( shopt -s extglob; eval 'echo @(a)'; echo "eg=$?" )
( eval 'f_eg() { echo @(a); }; f_eg'; echo "fn-off=$?" )
( shopt -s extglob; eval 'f_eg2() { echo @(a); }'; shopt -u extglob; f_eg2; echo "fn-on=$?" )
( [[ a == @(a) ]] && echo pat )
( eval '[[ -n @(a) ]]'; echo "arg-eg-off=$?" )
( shopt -s extglob; eval '[[ -n @(a) ]]'; echo "arg-eg-on=$?" )

echo "== alias: expansion positions =="
(
shopt -s expand_aliases
alias al_='echo MARK'
alias sp_='echo '
alias mk_=MARK
alias qw_=MARK
A=1 al_
x= al_
3>/dev/null AS=2 al_
AS=3 3>/dev/null al_
echo 3>/dev/null al_
: >/dev/null A=1 al_
AS=4 3>/dev/null BS=5 al_
sp_ 'q' mk_
sp_ "q" mk_
sp_ A=1 mk_
A="1" al_
A=1 "q" al_
time -p al_
time -- al_
alias cs_=ZZZ
case cs_ in cs_) echo CASE-SUBJ-RAW;; *) echo CASE-SUBJ-EXP;; esac
alias ap_='*'
case x in
ap_) echo PAT-NL-EXPANDED;; *) echo PAT-NL-NO;; esac
case x in y) :;; ap_) echo PAT-SEMI-EXPANDED;; *) echo PAT-SEMI-NO;; esac
case x in (ap_) echo PAT-PAREN-EXPANDED;; *) echo PAT-PAREN-NO;; esac
case x in y|ap_) echo PAT-PIPE-EXPANDED;; *) echo PAT-PIPE-NO;; esac
3>/dev/null "printf" '%s\n' qw_ QWORD_REDIR
unalias al_ sp_ mk_ qw_ cs_ ap_
shopt -u expand_aliases
)

echo "== process substitution: reader sees EOF =="
( seq 3 > >(tac); wait )
( cat <(echo one) <(echo two) | sort )

echo "== invocation: option parsing"
( $BASH +c 'echo plus-c'; echo "st=$?" )
( $BASH -c -z 'echo z'; echo "st=$?" )

echo "== cd: logical path edge cases =="
( cd /tmp; d=$(mktemp -d); cd "$d"; rmdir "$d"; pwd; echo "st=$?" )
( d=$(mktemp -d); cd "$d"; rmdir "$d"; cd /tmp; echo "$(basename "$OLDPWD")"; echo "st=$?" )
( cd nonexistent_ZZ/..; echo "st=$?" )

echo "== test: one argument is a truth value"
( [ = ]; echo "eq=$?" )
( [ ! ]; echo "bang=$?" )
( [ '(' ]; echo "paren=$?" )
( [ ']' ]; echo "bracket=$?" )
( [ "" ]; echo "empty=$?" )

echo "== test: three arguments with -a/-o"
( [ -z -a ] ]; echo "a=$?" )
( [ -z -a -a ]; echo "b=$?" )
( [ "" -a x ]; echo "c=$?" )
( [ "" -o x ]; echo "d=$?" )
( [ x -o "" ]; echo "e=$?" )

echo "== arith: nounset reads unset variables as errors =="
( set -o nounset; (( undef1++ )) ); echo "st=$?"
( set -o nounset; x=$(( y + 5 )) ); echo "st=$?"
( set -o nounset; echo $(( undef[0] )) ); echo "st=$?"
( set -o nounset; (( x = 5 )); echo "x=$x" )
( set -o nounset; (( x += 5 )) ); echo "st=$?"
( set -o nounset; (( 0 ? undef : 5 )); echo ok )

echo "== array assignment: invalid tokens do not hang =="
( eval 'a=(1 &)'; echo "st=$?" )
( eval "a=(
1
&
'2 3'
)"; echo "st=$?" )

echo "== parse: truncated heredoc warns once =="
hf=${TMPDIR:-/tmp}/evil_regress_hdw
( eval 'cat <<EOF
abc' ) 2> $hf
echo "st=$?"
sed -e 's/^[^:]*: //' -e 's/line [0-9][0-9]*/line L/g' $hf
rm -f $hf

echo "== heredoc: elif lookahead does not reparse the body =="
( if false; then cat <<XEOF; elif
echo OOPS
XEOF
false; then echo bad; else echo good; fi )

echo "== parse: one line prefix per diagnostic =="
ef=${TMPDIR:-/tmp}/evil_regress_pe
( eval 'echo )' ) 2> $ef
echo "double=$(grep -c 'line [0-9][0-9]*: line [0-9][0-9]*:' $ef)"
rm -f $ef

echo "== read: no read-ahead past the delimiter =="
printf 'a\nb\n' | { read x; echo "x=$x"; cat; }
( f=$(mktemp); printf 'a\nb\n' > "$f"; { read x; echo "x=$x"; cat; } < "$f"; rm -f "$f" )
( f=$(mktemp); printf 'no-newline' > "$f"; { read x; echo "x=$x st=$?"; read y; echo "y=$y st=$?"; } < "$f"; rm -f "$f" )

echo "== alias: injected compound spans input lines =="
shopt -s expand_aliases
alias for_='for i in 1 2 3; do'
alias done_=done
for_
echo "i=$i"
done_
echo "line=$LINENO"
unalias for_ done_

echo "== alias: word continues on the next line =="
alias e_='echo '
alias one='ONE '
e_ one \
  one
unalias e_ one
shopt -u expand_aliases

echo done
