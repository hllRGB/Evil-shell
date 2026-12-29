#!/usr/bin/env bash
# Programmable completion: complete, compgen, compopt.

complete -W 'alpha beta alf' -- mycmd
complete -f -X '!*.+(ps|PS)' gs
complete -o dirnames -o filenames -o nospace -d pushd popd
complete -v -S '=' declare export
complete -A signal kill
complete -A shopt shopt
complete -p mycmd gs pushd popd declare kill shopt

complete -D -W 'default words'
complete -E -W 'empty words'
complete -I -W 'initial words'
complete -p -D -E -I

compgen -k
compgen -A setopt
compgen -A shopt
compgen -b
compgen -A enabled
compgen -A helptopic
compgen -A signal

alias ca1=one ca2=two ca3=three
compgen -A alias
f1() { :; }
f2() { :; }
compgen -A function
arr1=(a b)
compgen -A arrayvar | grep -E '^(arr1|BASH_VERSINFO)$'

compgen -W 'alpha beta alf' -- al
compgen -W '"a b" c' -- ''
compgen -W '{foo,bar} baz' -- ''
compgen -W 'a b c' -X 'b' -- ''
compgen -W 'a b c' -X '!b' -- ''
compgen -W 'one two' -P pre -S suf -- o
compgen -W 'aa ab ba' -X 'a*' -V compout -- ''
printf '<%s>\n' "${compout[@]}"

compgen -V compempty -W '' -- ''
printf 'empty=%s\n' "${#compempty[@]}"

cd "$TMPDIR" || exit 1
mkdir -p dir1 dir2 foo
: > file1
: > foofile
: > .hidden
for cmd in 'compgen -f' 'compgen -f foo' 'compgen -d' 'compgen -d foo' \
           'compgen -f ./' 'compgen -f .' 'compgen -f .h' \
           'compgen -c foo'; do
        printf '=== %s\n' "$cmd"
        eval "$cmd" | sort
done

_comp_fn() {
        printf '%s|%s|%s|%s|%s\n' "$1" "$2" "$3" "${COMP_WORDS[*]}" "$COMP_CWORD"
        printf 'line=%s point=%s type=%s key=%s\n' \
               "$COMP_LINE" "$COMP_POINT" "$COMP_TYPE" "$COMP_KEY"
        COMPREPLY=(aaa aab)
}
printf '%s\n' '=== compgen -F'
compgen -F _comp_fn -- a

_comp_cmd() {
        printf 'cmd=%s word=%s prev=%s\n' "$1" "$2" "$3"
        printf 'one\ntwo\n'
}
printf '%s\n' '=== compgen -C'
compgen -C _comp_cmd -- o

complete -W 'a b' mycmd2
compopt -o nospace -o default -o bashdefault mycmd2
compopt mycmd2
complete -p mycmd2

compopt +o default -o nosort mycmd2
complete -p mycmd2
compopt mycmd2

complete -r mycmd2
if complete -p mycmd2; then
        echo 'unexpected remaining spec'
else
        echo 'removed mycmd2'
fi

echo "Execution finish:t_complete.sh"
