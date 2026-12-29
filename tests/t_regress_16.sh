echo "== backtick inside double quotes strips escaped quotes =="
v=abc
printf '<%s>\n' "`echo \"$v\"`"
printf '<%s>\n' "${y:-`echo \"$v\"`}"
cat <<EOF
`echo \"$v\"`
EOF

echo "== configure-style backtick with escaped quotes and sed =="
devsearch="/dev/pts:/dev/vt:/dev/term:/dev/zcons:/dev/pty:/dev"
ds="`echo \"$devsearch\"|sed 's@/dev/*\([[^:]]*:*\)@_PATH_DEV \"\1\" @g'`"
printf '<%s>\n' "$ds"

echo "== backtick cd inside double quotes =="
mkdir -p ${TMPDIR:-/tmp}/evil_regress_bt/sub
( cd ${TMPDIR:-/tmp}/evil_regress_bt; srcdir=sub; p="`cd \"${srcdir}\"; pwd`/"; printf '<%s>\n' "$p" )
rm -rf ${TMPDIR:-/tmp}/evil_regress_bt

echo "== set option clusters =="
( set -euo pipefail; echo "SHELLOPTS=$SHELLOPTS" )
( set -oeu pipefail; echo "st=$?" )
( set +euo pipefail; echo "st=$?" )
( unset u; set -u; echo "${u-fallback}" )

echo "== type -P and type -p with pathnames =="
type -P /usr/bin/rm; echo "st=$?"
type -p /usr/bin/rm; echo "st=$?"
type -P /no/such/path; echo "st=$?"
type -P /tmp; echo "st=$?"
t=${TMPDIR:-/tmp}/evil_regress_type
: > "$t"; chmod +x "$t"
type -P "$t"; echo "st=$?"
type -p "$t"; echo "st=$?"
chmod -x "$t"
type -P "$t"; echo "st=$?"
rm -f "$t"

echo "== parameter replacement with slash inside quoted pattern =="
plugin_path="/a/b/ext/foo/lib.so"
build_dir=/a/b
p="${plugin_path/"${build_dir}/"/}"
printf '<%s>\n' "$p"
d=/a/b
printf '<%s>\n' "${plugin_path/"$d/"/}"
p="a/b/c"
printf '<%s>\n' "${p/"a/b"/X}"

echo "Execution finish:t_regress_16.sh"
