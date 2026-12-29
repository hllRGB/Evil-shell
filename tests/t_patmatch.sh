# pattern operators: globs, brackets, extglob, quoted patterns, multibyte
x=abcabcabc
echo "${x#a*c}" "${x##a*c}" "${x%a*c}" "${x%%a*c}"
echo "${x#*b}" "${x##*b}" "${x%*b}" "${x%%*b}"
echo "${x/}" "${x//}" "${x/#/X}" "${x/%/X}"
echo "${x/a/X}" "${x//a/X}" "${x/*b/X}" "${x//*b/X}"
echo "${x/b*/X}" "${x//c*/X}" "${x/[ab]*/X}" "${x//[ab]*/X}"
echo "${x/[!a]/X}" "${x//[!a]/X}" "${x/[a]]/X}" "${x//[a-c]*/X}"
echo "${x/[[:alpha:]]/X}" "${x//[[:lower:]]/X}" "${x/[[:digit:]]/X}"
echo "${x/&/X}" "${x/\\&/X}"
echo "${x#"a*"}" "${x#"*c"}" "${x%'c'}" "${x/"b"*}"
y='a*b?c'
echo "${y#*\\*}" "${y##*\\?}" "${y/\\*/X}" "${y//\\?/X}"
z=''
echo "${z#*}" "${z##*}" "${z%?}" "${z%%?}" "${z/ */X}" "${z//?/X}"
s='√abc√'
echo "${s#?}" "${s##?*}" "${s%?}" "${s%%?*}"
echo "${s/√/X}" "${s//√/X}" "${s/?/X}" "${s//?/X}"
echo "${s/[[:alpha:]]/X}" "${s//[[:alpha:]]/X}"
t='中文测试中文'
echo "${t#?}" "${t##?*}" "${t%?}" "${t%%?*}"
echo "${t/中文/X}" "${t//文/X}" "${t/??/X}" "${t//??/X}"
echo "${t#[中测]}" "${t//中/X}" "${t/中文*/X}" "${t//*试/X}"
shopt -s extglob
echo "${x#@(a|b)}" "${x##*(ab)}" "${x%+(a|b)}" "${x%%?(a)}"
echo "${x/@(a|b)c/X}" "${x/+(a|b)/X}" "${x/?(a)/X}"
echo "${x/!(a)/X}" "${x//!(a)b/X}"
echo "${t#@(中文|abc)}" "${t/+(文|测)/X}"

echo "Execution finish:t_patmatch.sh"
