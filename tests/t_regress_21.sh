#!/usr/bin/env bash
# Pattern substitution replacement quoting and patsub_replacement shopt.

v=abc
for opt in on off; do
        if [[ $opt == on ]]; then
                shopt -s patsub_replacement
        else
                shopt -u patsub_replacement
        fi
        echo "== $opt"
        printf 'amp=<%s>\n' "${v/b/&}"
        printf 'qamp=<%s>\n' "${v/b/"&"}"
        printf 'samp=<%s>\n' "${v/b/'&'}"
        printf 'escamp=<%s>\n' "${v/b/\&}"
        printf 'escbs=<%s>\n' "${v/b/\\}"
        printf 'escesc=<%s>\n' "${v/b/\\\\}"
        x='&'
        printf 'var=<%s>\n' "${v/b/$x}"
        printf 'qvar=<%s>\n' "${v/b/"$x"}"
        printf 'pre=<%s>\n' "${v/%/"-=a&&b"}"
        printf 'pre2=<%s>\n' "${v/%/=a&&b}"
        arr=(foo)
        arr=("${arr[@]/%/"=a&&b"}")
        printf 'arr=<%s>\n' "${arr[0]}"
        P='\'
        S=
        printf 'esc=<%s>\n' "${v/b/"$P"&"$S"}"
done

echo "Execution finish:t_regress_21.sh"
