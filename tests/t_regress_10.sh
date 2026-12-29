echo "== declare: quoted compound array assignments =="
unset U
declare -a a='(${U})'; declare -p a
U=xz; declare -a a='(${U})'; declare -p a
U='a b'; declare -a a='(${U})'; declare -p a
( U='a,b'; IFS=,; declare -a a='(${U})'; declare -p a )
declare -a a='()'; declare -p a
declare -a a='(x y)'; declare -p a
declare -A A='([k]=v)'; declare -p A
declare -a a='(x y)'; declare -a a+='(z)'; declare -p a
declare -a a='(x y)z'; declare -p a
f_decl() { local -a b='(p q)'; declare -p b; }; f_decl

echo "== param: array and positional substring lengths =="
a=(x y z)
echo "[${a[*]:3:-1}]"; echo "st=$?"
echo "[${a[*]:4:-5}]"; echo "st=$?"
( echo "${a[*]:0:-1}" ); echo "st=$?"
( echo "${a[*]:2:-1}" ); echo "st=$?"
b=([5]=x)
echo "[${b[*]:6:-1}]"; echo "st=$?"
( echo "${b[*]:5:-1}" ); echo "st=$?"
comp=( "" 1 "" 2 ); start=5; end=2
echo "[${comp[*]:start:end*2-start}]"; echo "st=$?"
set -- x y z
( echo "${@:4:-1}" ); echo "st=$?"
echo "[${@:5:-1}]"; echo "st=$?"

echo "Execution finish:t_regress_10.sh"
