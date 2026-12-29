x=abcabc
echo "${x:-d}"
echo "${y:-d}"
echo "${y-d}"
echo "${x#a}" "${x##a*}" "${x%c}" "${x%%c*}"
echo "${x/a/X}" "${x//a/X}" "${x/#a/X}" "${x/%c/X}"
echo "${x:1:3}" "${x: -2}" "${x:1:-1}"
echo "${x^}" "${x^^}" "${x,}" "${x,,}"
v=""
echo "${v:-empty}" "${v-empty}" "${v:+set}" "${v+set}"
unset v
echo "${v:=assigned}" "$v"
echo "${x@Q}"
n=x
echo "${!n}"
arr=(one two three)
echo "${arr[1]}" "${arr[@]}" "${#arr[@]}" "${arr[*]}" "${arr[@]:1:2}"
declare -A m=([k1]=v1 [k2]=v2)
echo "${m[k1]}" "${#m[@]}"
echo "${x:$(echo 2):$(echo 2)}"
echo "${y:-$(echo default)}"
echo "${y:-"quoted arg"}"
p='a*'
echo "${x#$p}" "${x#a*}" "${x#"a*"}"
echo "${x/$p/Z}"
printf '<%s>' "${y:-{1,2}}"; echo
EVILT_A=1 EVILT_B=2
echo "${!EVILT_@}" "${!EVILT_*}"
unset EVILT_A EVILT_B
echo "${!EVILT_@}"
echo done

echo "Execution finish:t_param.sh"
