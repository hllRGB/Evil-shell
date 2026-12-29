echo "== prefix nameref temp assignment =="
(
x=old
declare -n r=x
f() { echo "in=$x"; declare -p x; }
r=new f
echo "after=$x"
declare -p x r
r+=new f
echo "after2=$x"
r=new :
echo "after3=$x"
)

echo "== local/declare shadow outer nameref =="
(
x=1
declare -n r=x
f() { local r=plain; echo "in=$r x=$x"; }
f
echo "x=$x r=$r"
declare -p r x
y=2
g() { local -n r=y; echo "in=$r"; declare -p r; }
g
declare -p y
h() { local -n r; echo "in=[$r]"; declare -p r; }
h
declare -p r
d() { declare r=plain2; echo "in=$r x=$x"; }
d
declare -p x r
)

echo "== readonly enforcement =="
(
readonly x=old
printf -v x new; echo "pv=$? x=$x"
printf 'ab%n' x; echo " pn=$? x=$x"
readonly -a a=(old)
read 'a[0]' <<< elem; echo "rd=$? a=${a[*]}"
set -- -a
readonly OPTIND=1
getopts a o; echo "go=$? o=$o ind=$OPTIND"
)
(
set -- -a
readonly OPTARG=old2
getopts a o2; echo "go2=$? o2=$o2 arg=$OPTARG"
)
(
readonly pv=old
sleep 0.01 &
wait -n -p pv
echo "wp=$? pv=$pv"
readonly fd=5
exec {fd}> "${TMPDIR:-/tmp}/evil_regress_fd"
echo "fdst=$? fd=$fd"
)

echo "== readonly -A compound =="
(
readonly -A m=([k]=v)
declare -p m
)

echo "== array element conversion =="
(
declare -ua a=(abc def)
declare -ia b=(1+2 3+4)
declare -ca c=(foo bar)
declare -p a b c
declare -ia arr
read -a arr <<< '1+2 3+4'
declare -p arr
declare -ia arr2
mapfile -t arr2 <<< $'1+2\n3+4'
declare -p arr2
)

echo "== circular nameref =="
declare -n ca=cb
declare -n cb=ca
ca=1
echo "st=$?"
declare -p ca cb
unset ca
echo "ust=$?"
declare -p ca; echo "pa=$?"
declare -p cb
unset -n cb

echo "== exit/return usage errors =="
(
echo pre
exit abc
echo after:$?
)
f_ret1() { return 1 2; }
f_ret1
echo "ret=$?"
f_ret2() { return abc; }
f_ret2
echo "ret2=$?"

echo "== special variable attrs =="
(
OPTIND=2
OPTIND+=1
echo "opt=$OPTIND"
SECONDS=10
SECONDS+=2
echo "sec=$SECONDS"
declare -p SECONDS OPTIND
(( RANDOM=1 ))
echo "rr=$RANDOM $RANDOM"
d=$(declare -p RANDOM)
echo "rattr=${d%%=*}"
)

echo "== mapfile explicit -O 0 =="
(
a=(keep more)
mapfile -t -O 0 a <<< x
declare -p a
)

echo "== wait -p without -n =="
(
sleep 0.01 &
p=$!
wait -p pv "$p"
if [[ $pv == "$p" ]]; then echo same; else echo diff; fi
echo "st=$?"
)

echo "== prefix array subscript =="
(
f() { echo "arr=${a[*]-U}"; }
a[2]=x f
echo "st=$?"
echo "a=${a[*]-U}"
)

echo "== printf missing numeric =="
(
printf '%d\n'
echo "st=$?"
)
(
set -e
printf '%d\n'
echo after
)

echo "== empty and malformed subscripts =="
a1=(a b)
a1[]=x
echo "st=$?"
declare -p a1
declare -A am
am['']=v
echo "st=$?"
declare -p am
unset 'am[""]'
echo "st=$?"
declare -p am
a2=(a b)
unset 'a2[]'
echo "st=$?"
declare -p a2
unset 'a2[0]x'
echo "st=$?"
declare -p a2
printf -v 'a2[]' '%s' v
echo "st=$?"
declare -p a2

echo "== assoc key quote and compound append =="
(
declare -A m
m['a]b']=v
echo "st=$?"
declare -p m
a=([2]=x)
a+=([2]+=z [4]=y)
declare -p a
declare -A q=([k]=v)
q+=([k]+=x [j]=y)
declare -p q
)

echo "== unset -n =="
(
f() { echo hi; }
unset -n f
echo "st=$?"
f
echo "run=$?"
x=1
declare -n r=x
unset -n 'r[0]'
echo "sub=$?"
declare -p r
)

echo "== local -I inheritance =="
(
declare -iu x=5
declare -A m=([k]=v)
declare -a arr=(one two)
f() { local -I x; local -I -A m; local -I -a arr; declare -p x m arr; }
f
)

echo "== readonly function =="
(
f() { echo old; }
readonly -f f
f() { echo new; }
echo "st=$?"
f
)

echo "== declare conversions and lookups =="
(
a=()
declare -A a; echo "st=$?"; declare -p a
a=(1 2)
declare -p 'a[1]'; echo "dp=$?"
declare -n r='a[1'; echo "ref=$?"; declare -p r
)

echo "== declare -c =="
(
declare -c x=FOO
echo "x=$x"
declare -c y="FOO BAR"
echo "y=$y"
declare -c c=hello
c=WORLD
echo "c=$c"
declare -c d=foo
d+=bar
echo "d=$d"
)

echo "== read and mapfile validation =="
(
read -Z x <<< abc; echo "st=$? x=${x-U}"
read -d; echo "st=$?"
printf 'a\n' > "${TMPDIR:-/tmp}/evil_regress_mf"
mapfile -d < "${TMPDIR:-/tmp}/evil_regress_mf"; echo "st=$?"
read -a 'a[1]' <<< x; echo "ra=$?"
mapfile 'b[1]' < "${TMPDIR:-/tmp}/evil_regress_mf"; echo "ma=$?"
mapfile -u 2 < "${TMPDIR:-/tmp}/evil_regress_mf"; echo "mu=$?"
)

echo "== printf formatting =="
(
printf 'a%Zb\n' x; echo "st=$?"
printf '<%.*s>\n' -1 hello
printf '%f\n' bad; echo "st=$?"
printf 'ab%n' 'a-b'; echo "st=$?"
a=(x)
printf 'ab%n' 'a[1]'; echo "st=$?"
declare -p a
)

echo "== export options =="
(
export -i x=1; echo "st=$?"; declare -p x >/dev/null; echo "dp=$?"
export -n nope; echo "st=$?"; declare -p nope >/dev/null; echo "dp=$?"
export +i y=1; echo "st=$?"
)

echo "== set options =="
(
set -o nosuch; echo "st=$?"
)
(
set -k
echo x=1
echo " opts=$-"
)
(
set -a
f() { local y=2; declare -p y; env | grep '^y='; }
f
)

echo "== test and [[ -v ]] =="
(
set -- a
test -v 1; echo "t1=$?"
[[ -v 1 ]]; echo "b1=$?"
test -v 0; echo "t0=$?"
test -v 2; echo "t2=$?"
test x -a y z; echo "st=$?"
test ! ! x; echo "st2=$?"
)

echo "== set listing =="
(
x='a b'
y=$'a\nb'
a=(x 'y z')
set | grep -E '^(x|y|a)='
)

echo "== local listing order =="
(
f() { local zz=1 aa=2 mm=3 bb=4 qq=5; local; }
f
)

echo "== command/type/hash/source =="
(
command -v echo nosuch; echo "st=$?"
mkdir -p "${TMPDIR:-/tmp}/evil_regress_bin"
printf '#!/bin/sh\n' > "${TMPDIR:-/tmp}/evil_regress_bin/noexec"
chmod 644 "${TMPDIR:-/tmp}/evil_regress_bin/noexec"
out=$(PATH="${TMPDIR:-/tmp}/evil_regress_bin" command -v noexec); cc=$?; echo "cv=$cc name=${out##*/}"
PATH="${TMPDIR:-/tmp}/evil_regress_bin" type -t noexec; echo "tt=$?"
hash /bin/echo; echo "h=$?"
hash -r
hash -l; echo "l=$?"
mkdir -p "${TMPDIR:-/tmp}/evil_regress_sp"
printf 'echo found\n' > "${TMPDIR:-/tmp}/evil_regress_sp/xx.sh"
source -p"${TMPDIR:-/tmp}/evil_regress_sp" xx.sh; echo "st=$?"
f() { :; }
type f
declare -f f
)

echo "== DIRSTACK and scalar negative index =="
(
DIRSTACK=(/tmp /var)
declare -p DIRSTACK
DIRSTACK[0]=/etc
declare -p DIRSTACK
x=abc
x[-1]=def
echo "st=$?"
declare -p x
)

echo "== quoted arithmetic subscript =="
(
a=(x y)
a['1+0']=z
echo "st=$?"
declare -p a
)

echo "== temp prefix export listing =="
(
unset x
x=1 export | grep '^declare -x x='
echo "st=$? after=${x-U}"
)

echo "Execution finish:t_regress_19.sh"
