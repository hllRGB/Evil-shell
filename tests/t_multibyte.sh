s='√abc'
echo "len=${#s}"
echo "sub=${s:1:2}"
echo "neg=${s: -2}"
[[ √ == ? ]] && echo qmatch
[[ √abc == ?abc ]] && echo qabc
echo "pat=${s#?}"
echo "suf=${s%?}"
echo "rep=${s/√/X}"
t='中文测试'
echo "cn=${#t} ${t:1:2}"
echo "cls=${t//[[:alpha:]]/_}"

echo "Execution finish:t_multibyte.sh"
