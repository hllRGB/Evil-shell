#!/usr/bin/env bash
# Locale variable changes update multibyte behavior immediately.

export LANG=C.UTF-8
unset LC_ALL LC_CTYPE LC_NUMERIC LC_TIME LC_COLLATE LC_MONETARY LC_MESSAGES

s='あ'
echo "base=${#s}"

f() {
 local LC_ALL=C
 local t='あ'
 echo "allC=${#t}"
 LC_ALL=
 echo "allEmpty=${#t}"
 unset LC_ALL
 local LC_CTYPE=C
 echo "ctypeC=${#t}"
 LC_CTYPE=
 echo "ctypeEmpty=${#t}"
}
f

echo "after=${#s}"
LC_ALL=C
echo "topC=${#s}"
unset LC_ALL
echo "topBack=${#s}"
unset LANG
echo "noLang=${#s}"

echo "Execution finish:t_regress_30.sh"
