echo "== quotes =="
a="hello world"
echo "$a"
echo '$a'
echo \$a
echo "a=$a"
x='single $a'
echo "$x"

echo "== expansion =="
set -- one two three
echo $#
echo "$@"
echo "$*"
echo $1 $2
shift
echo "$@"
unset a
echo "${a:-default}"
echo "${a:=assigned}"
echo $a
b="foo/bar/baz"
echo "${b#*/}"
echo "${b##*/}"
echo "${b%/*}"
echo "${b%%/*}"
echo "${b/bar/XXX}"
echo "${b//\//-}"
echo "${#b}"
c=abcdef
echo "${c:2}"
echo "${c:2:3}"
echo "${c: -2}"

echo "== cmdsub =="
v=$(echo hi)
echo "$v"
echo "pre$(echo mid)post"
echo `echo backtick`

echo "== arithmetic =="
echo $((1+2*3))
n=5
echo $((n*n))
((n++))
echo $n
echo $((n > 3 ? 10 : 20))

echo "== loops =="
for i in a b; do echo $i; done
i=0
while [ $i -lt 3 ]; do echo "w$i"; i=$((i+1)); done
until [ $i -ge 5 ]; do i=$((i+1)); done
echo $i

echo "== case =="
for x in foo bar baz; do
  case $x in
    f*) echo "F $x" ;;
    b*) echo "B $x" ;&
    *) echo "fall $x" ;;
  esac
done

echo "== functions =="
g() { local y=inner; echo "$y $1"; return 3; }
g arg
echo "status=$?"

echo "== pipelines =="
echo hello | tr a-z A-Z
false | true
echo "pipe=$?"
true | false
echo "pipe2=$?"

echo "== redirect =="
echo filecontent > ${TMPDIR:-/tmp}/evil_test.txt
cat ${TMPDIR:-/tmp}/evil_test.txt
echo append >> ${TMPDIR:-/tmp}/evil_test.txt
cat < ${TMPDIR:-/tmp}/evil_test.txt
rm -f ${TMPDIR:-/tmp}/evil_test.txt

echo "== heredoc =="
cat <<EOF
line1 $a
line2 $(echo sub)
EOF
cat <<'EOF'
literal $a
EOF

echo "== test =="
[ -n "x" ] && echo nonempty
[ -z "" ] && echo empty
[ 3 -gt 2 ] && echo gt
[[ abc == a* ]] && echo matches
[[ abc == "a*" ]] || echo nomatch
[[ $b =~ bar ]] && echo regex
[[ -f /etc/passwd ]] && echo file

echo done

echo "Execution finish:t_basic.sh"
