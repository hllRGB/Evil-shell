echo "== redirect: failed list rolls back =="
( : > ${TMPDIR:-/tmp}/evil_regress_ok; x=1 > ${TMPDIR:-/tmp}/evil_regress_ok 2> /nonexistent/x; echo "still-here st=$?"; echo "file=[$(cat ${TMPDIR:-/tmp}/evil_regress_ok)]" )
rm -f ${TMPDIR:-/tmp}/evil_regress_ok

echo "== arith: shifts, compound assignment, subscripts =="
echo $((1<<64)) $((1<<-1)) $((8>>64)) $((8>>-1)) $((-8>>1))
( echo $((4<<=1)) $((7>>=1)) ); echo "st=$?"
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
( cd /tmp; d=${TMPDIR:-/tmp}/evil_regress_del1; mkdir -p "$d"; cd "$d"; rmdir "$d"; pwd; echo "st=$?" )
( d=${TMPDIR:-/tmp}/evil_regress_del2; mkdir -p "$d"; cd "$d"; rmdir "$d"; cd /tmp; echo "$(basename "$OLDPWD")"; echo "st=$?" )
rm -rf ${TMPDIR:-/tmp}/evil_regress_del1 ${TMPDIR:-/tmp}/evil_regress_del2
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

echo "== param: replace on empty value =="
ev=
for mode in / // /# /%; do
    for pat in '*' '?' 'a'; do
        eval "printf '[%s]' \"\${ev${mode}${pat}/X}\""
    done
    echo
done
printf '[%s][%s]\n' "${ev/""/X}" "${ev//""/X}"
ev=abc
printf '[%s][%s][%s][%s]\n' "${ev/*/X}" "${ev//*/X}" "${ev/#*/X}" "${ev/%*/X}"

echo "== param: substring offset past end =="
sv=abc
printf '[%s]\n' "${sv:10:-3}" "${sv:4:-1}" "${sv:1:-2}"; echo "st=$?"
printf '[%s]\n' "${sv:10:-3}"; echo "st=$?"

echo "== special vars: SRANDOM EPOCHREALTIME BASH_ARGV0 DIRSTACK =="
echo "${SRANDOM:+set} ${EPOCHREALTIME:+set}"
[[ $SRANDOM =~ ^[0-9]+$ ]] && echo srandom-num
[[ $EPOCHREALTIME =~ ^[0-9]+\.[0-9]{6}$ ]] && echo realtime-fmt
[ "$BASH_ARGV0" = "$0" ] && echo argv0-same
[ "${DIRSTACK[0]}" = "$PWD" ] && echo dirstack-cwd
( cd /tmp; [ "${DIRSTACK[0]}" = "/tmp" ] && echo dirstack-cd )

echo "== param: @K @k @A transforms =="
v="a b"; printf '[%s]\n' "${v@K}" "${v@k}"
unset v; printf '[%s]\n' "${v@K}" "${v@k}"
va=(1 2); printf '[%s]\n' "${va@A}" "${va@K}" "${va@k}"
printf '<%s>\n' "${va[@]@A}" "${va[*]@A}"
printf '<%s>\n' "${va[@]@K}" "${va[*]@K}"
printf '<%s>\n' "${va[@]@k}" "${va[*]@k}"
printf '<%s>\n' "${va[@]@a}" "${va[*]@a}"
set -- a "b c"
printf '<%s>\n' "${@@A}" "${*@A}" "${@@K}" "${*@K}"

echo "== tilde: after = in ordinary words =="
echo x=~ x=~/foo x=a:~ x=~:y
echo x=a=~ x=~=y x=~root/x=~ x=~root=z
echo x=~$HOME x=~"a" ~"a" ~$HOME

echo "== arith: ++/-- tokenization =="
echo $((1++2)) $((1--2)) $((1+++2)) $((1++++2))
echo $((1-- -2)) $((1 + +2)) $((x=1, x++ + 2))

echo "== arith: expansion error continues script =="
echo $((4<<=1))
echo after-arith-error

echo "== split: unquoted @/* with non-default and empty IFS =="
(
show() { printf '<%s>' "$@"; echo; }
set -- "a b" "" c
for ifs in default '' ':' ' :' ': '; do
    if [ "$ifs" = default ]; then unset IFS; else IFS=$ifs; fi
    printf 'pos[%s] @: ' "$ifs"; show $@
    printf 'pos[%s] *: ' "$ifs"; show $*
done
a=("a b" "" c)
for ifs in default '' ':' ' :' ': '; do
    if [ "$ifs" = default ]; then unset IFS; else IFS=$ifs; fi
    printf 'arr[%s] @: ' "$ifs"; show ${a[@]}
    printf 'arr[%s] *: ' "$ifs"; show ${a[*]}
done
a=("a:b" "" ":x:"); IFS=:
printf 'arr boundary @: '; show ${a[@]}
printf 'arr boundary *: '; show ${a[*]}
set -- "" a ""; IFS=:
printf 'pos empty-a-empty @: '; show $@
printf 'pos empty-a-empty *: '; show $*
set -- a "" ""; IFS=:
printf 'pos a-empty-empty @: '; show $@
set -- "a b" "" c; IFS=:
printf 'pos prefix @: '; show x${@}y
printf 'pos prefix *: '; show x${*}y
IFS=
printf 'pos emptyifs prefix @: '; show x${@}y
printf 'pos emptyifs prefix *: '; show x${*}y
printf 'pos quoted @: '; show "$@"
printf 'pos quoted *: '; show "$*"
)

echo "== split: mixed IFS whitespace and non-whitespace =="
(
show() { printf '<%s>' "$@"; echo; }
for ifs in ': ' ' :'; do
    IFS=$ifs
    for s in 'a b:c' 'a b: c' 'a:b c' 'a :b' 'a : :b' 'a::b' 'a  b:c' 'a b::c'; do
        printf 'var[%s][%s]: ' "$ifs" "$s"; show $s
    done
done
a=("a b:c" "" d)
IFS=': '; printf 'arr colon-space @: '; show ${a[@]}
printf 'arr colon-space *: '; show ${a[*]}
IFS=' :'; printf 'arr space-colon @: '; show ${a[@]}
printf 'arr space-colon *: '; show ${a[*]}
)

echo "== failglob: abort current unit, not the rest of the file =="
hf=${TMPDIR:-/tmp}/evil_fg_st
( eval 'shopt -s failglob; echo /nonexistent_zz*; echo after' ) 2> $hf
echo "st=$?"
rm -f $hf

echo "== BASH_COMMAND: current, function, loop, trap, arith, cond =="
(
echo "bc1=[$BASH_COMMAND]"
f() { echo "fn=[$BASH_COMMAND]"; }
f arg
for i in 1 2; do echo "loop=[$BASH_COMMAND]"; done
trap 'printf "exit=[%s]\n" "$BASH_COMMAND"' EXIT
i=42; echo $i
)
( trap 'printf "ar=[%s]\n" "$BASH_COMMAND"' EXIT; ((1+1)) )
( trap 'printf "cd=[%s]\n" "$BASH_COMMAND"' EXIT; [[ 1 == 1 ]] )

echo "== GROUPS: initialized group array =="
echo "${GROUPS[*]}|${#GROUPS[@]}|${GROUPS[0]}"
( cd /tmp; echo "${GROUPS[0]}|${#GROUPS[@]}" )

echo "== case: @/* expansion join =="
(
D=$(printf '\177')
set -- "a b" "" c
a=("a b" "" c)
IFS=:
case $@ in "a b  c") echo "1 two";; esac
case $@ in "a b ${D} c") echo "2 del";; esac
case "$@" in "a b  c") echo "3 q two";; esac
case "$@" in "a b ${D} c") echo "4 q del";; esac
case ${a[@]} in "a b  c") echo "5 arr two";; esac
case ${a[@]} in "a b ${D} c") echo "6 arr del";; esac
case "${a[@]}" in "a b  c") echo "7 qarr two";; esac
case "${a[@]}" in "a b ${D} c") echo "8 qarr del";; esac
case x${@}y in "xa b  cy") echo "9 comp two";; esac
case x${@}y in "xa b ${D} cy") echo "10 comp del";; esac
case x${a[@]}y in "xa b  cy") echo "11 comparr two";; esac
case x${a[@]}y in "xa b ${D} cy") echo "12 comparr del";; esac
case "x${@}y" in "xa b  cy") echo "13 qcomp two";; esac
case "x${@}y" in "xa b ${D} cy") echo "14 qcomp del";; esac
unset IFS
case $@ in "a b  c") echo "15 def two";; esac
case $@ in "a b ${D} c") echo "16 def del";; esac
case ${a[@]} in "a b  c") echo "17 defarr two";; esac
case ${a[@]} in "a b ${D} c") echo "18 defarr del";; esac
IFS=
case $@ in "a b  c") echo "19 null two";; esac
case $@ in "a b${D}c") echo "20 null delnc";; esac
case ${a[@]} in "a b  c") echo "21 nullarr two";; esac
case ${a[@]} in "a bc") echo "22 nullarr concat";; esac
)

echo done

echo "Execution finish:t_regress_08.sh"
