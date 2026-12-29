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


echo "Execution finish:t_regress_02.sh"
