echo "== arrays =="
a=(one two three)
echo "${a[1]} ${#a[@]} ${a[@]}"
a+=(four)
echo "${a[*]}"
echo "${a[@]:1:2}"
unset 'a[1]'
echo "${a[@]}"
declare -A m=([x]=1 [y]=2)
echo "m[x]=${m[x]}"
for k in "${!m[@]}"; do echo "k=$k v=${m[$k]}"; done | sort

echo "== assoc ops =="
m[z]=3
echo "${#m[@]}"
printf '%s\n' "${m[@]}" | sort

echo "== extglob =="
shopt -s extglob
x=foobar
[[ $x == +(foo|bar) ]] && echo eg1
[[ $x == @(foo|baz)bar ]] && echo eg2
[[ abc == !(x) ]] && echo eg3
case $x in +(foo|bar)) echo eg4 ;; esac
shopt -u extglob

echo "== case =="
for x in a1 b2; do
  case $x in
    a*) echo A ;;
    b*) echo B ;;&
    *2) echo two ;;
    *) echo other ;;
  esac
done

echo "== getopts =="
f() { local OPTIND=1 o; while getopts "ab:c" o; do echo "opt=$o arg=$OPTARG"; done; shift $((OPTIND-1)); echo "rest=$*"; }
f -a -b val -c rest1 rest2

echo "== read =="
printf 'l1 l2\nx y z\n' | while read -r p q; do echo "p=$p q=$q"; done
read -r a b <<< "hello world"
echo "$a/$b"

echo "== printf =="
printf '%s-%d-%05.2f-%q\n' hi 42 3.14159 'a b'
printf '%b' 'x\ty\n'
printf '%s ' one two three; echo

echo "== procsub =="
cat <(echo proc1)
while read -r l; do echo "L=$l"; done < <(printf 'a\nb\n')

echo "== traps =="
( trap 'echo EXITTRAP' EXIT; true )
trap 'echo ERRTRAP' ERR
false || true
trap - ERR

echo "== set -e =="
( set -e; false; echo not-reached ); echo "sub=$?"
( set -e; false || true; echo continued )

echo "== indirect =="
v=abc
n=v
echo "${!n}"
arr=(x y z)
echo "${!arr[@]}"

echo "== arith =="
echo $((2**10)) $((7/2)) $((-7/2)) $((7%3)) $((1<<4)) $((0xff & 0x0f))
i=0; echo $((i++)) $i $((++i)) $i
echo $((1 && 0)) $((1 || 0)) $((!0))
x=5; ((x += 3)); echo $x

echo "== subshell =="
x=outer
( x=inner; echo $x )
echo $x
echo "cmdsub: $(x=cs; echo $x)"

echo "== quoting =="
echo "a b"\ c
echo 'a'"b"'c'
echo "${v:-'lit'}"

echo done

echo "Execution finish:t_advanced.sh"
