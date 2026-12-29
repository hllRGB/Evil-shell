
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


echo "Execution finish:t_regress_06.sh"
