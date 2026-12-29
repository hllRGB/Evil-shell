# bash's quirky `#` parameter parsing: after a leading `#` the next
# character decides whether `#` is a length prefix or `$#` itself.
set -- $(seq 25)

# ${##} is the length of $#; ${###...} is $# with a pattern operator
echo "${##}" "${###}" "${####}" "${#####}" "${######}"
echo "${##2}" "${###2}" "${####2}"
echo "${##x}" "${###x}" "${####x}"
echo "${##?}" "${##*}" "${##[0]}" "${##:2}" "${##%x}" "${##/x/y}"
echo "${##=x}" "${##+x}" "${###?}" "${###*}" "${###-}" "${###@}"

# a single # followed by exactly one of -?@ takes the length of that
# special parameter; ${#} is $# itself
echo "${#}" "${#@}" "${#*}" "${#-}" "${#?}" "${#!}"

# with more text after it, # is $# and the rest is an operator
echo "${#-x}" "${#?x}"
echo "${#%x}" "${#%#}" "${#%%x}" "${#%%%}"
echo "${#/x}" "${#/x/y}" "${#//x/y}" "${#/#x/y}" "${#/%x/y}"
echo "${#:1}" "${#:1:1}" "${#:2}" "${#:0:1}" "${#:-x}" "${#:=x}" "${#:+x}" "${#:?x}"
echo "${#=x}" "${#+x}"
echo "${#@Q}" "${#@a}"

# the length of $# follows its decimal representation
set --
echo "${##}"
set -- a b c
echo "${##}"
set -- $(seq 25)
echo "${##}"

# ordinary length expansions are unchanged
x=hello
arr=(one two)
echo "${#x}" "${#arr[0]}" "${#arr[1]}" "${#arr[@]}" "${#1}" "${#11}"

# error forms: ${#%}, ${#:}, ${#/}, ${#=}, ${#+}, and any operator after a
# real length expression
( echo "${#%}" ); echo "st=$?"
( echo "${#:}" ); echo "st=$?"
( echo "${#/}" ); echo "st=$?"
( echo "${#=}" ); echo "st=$?"
( echo "${#+}" ); echo "st=$?"
( echo "${#x#y}" ); echo "st=$?"
( echo "${#1x}" ); echo "st=$?"

echo "Execution finish:t_hashparam.sh"
