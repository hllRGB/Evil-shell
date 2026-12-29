#!/usr/bin/env bash
# Array slice/subscript, function defs, arithmetic short-circuit, DEBUG trap, history -p.

echo "== array slices and subscripts =="
unset data
printf 'a=<%s>\n' "${data[@]:10}"
data=()
printf 'b=<%s>\n' "${data[@]:10}"
a=(1 2)
printf 'c=<%s>\n' "${a[@]:10}" "${a[@]:10:-1}"
key=
arr=()
arr[$key]=x
declare -p arr
unset key
arr2=()
arr2[$key]=y
declare -p arr2

echo "== function definitions and declare -f =="
ble/function#suppress-stderr:ble/util/clock() { local x=1; echo clock; }
declare -F ble/function#suppress-stderr:ble/util/clock
ble/function#suppress-stderr:ble/util/clock
function foo { local x=1; echo hi; }
def=$(declare -f -- foo)
printf 'hdr=<%s>\n' "${def%% *}"
lambda=${def/#foo/bar#baz:qux}
builtin eval "$lambda"
bar#baz:qux

echo "== arithmetic short-circuit =="
M=0 C=0 A=() i=0
E='M=0,A[i++]=1073741824|C'
((M&&E,A[i++]=101))
declare -p A i M
x=0
((1||a[x++],x))
echo x=$x
y=0
((1&&(y=5)))
echo y=$y
s=1
((s<<=1,1+2))
echo s=$s
t=8
((t>>=1,1+2))
echo t=$t
u=1
((u=0,u&&(u=9)))
echo u=$u

echo "== DEBUG trap =="
showdbg() { printf 'DBG[%s]<%s>\n' "$#" "$*"; }
trap showdbg DEBUG
true
echo hi
trap - DEBUG
shopt -s extdebug
skipdbg() {
        if [[ $BASH_COMMAND == 'echo SKIP_ME' ]]; then
                echo skip >&2
                return 1
        fi
        return 0
}
trap skipdbg DEBUG
echo SKIP_ME
echo KEPT
trap - DEBUG
shopt -u extdebug
echo done

echo "== history -p -- =="
history -s 'echo buildin'
printf 'hp1=<'
history -p -- 'echo'
printf '>\n'
printf 'hp2=<'
history -p -- ''
printf '>\n'
printf 'hp3=<'
history -p -- '!echo'
printf '>\n'

echo "Execution finish:t_regress_20.sh"
