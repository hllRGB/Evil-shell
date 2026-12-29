echo "== echo: escapes =="
echo -e '\x' | od -An -c
echo -e 'a\' | od -An -c
echo -e '\u00e9 \U0001F600 \u \U'
echo -e '\x41 \0101'

echo "== eval: -- and options =="
eval -- echo hi
eval -; echo "st=$?"
eval -- -- echo hi; echo "st=$?"
( eval -x ); echo "st=$?"
eval; echo "st=$?"

echo "== unset: -fv is rejected =="
( f_ufv(){ :; }; v=1; unset -fv f_ufv v; echo "st=$?"; declare -F f_ufv; echo "v=[${v-unset}]" )

echo "== test: -v -o -R =="
a=(x y); test -v a[1]; echo "a1=$?"; test -v a[5]; echo "a5=$?"
test -o pipefail; echo "pf-off=$?"
set -o pipefail; test -o pipefail; echo "pf-on=$?"; set +o pipefail
test -o nosuchopt; echo "bad=$?"
declare -n r=x; test -R r; echo "R-r=$?"; test -R x; echo "R-x=$?"
unset -n r
test -t abc; echo "t=$?"

echo "== exec: ENOEXEC fallback keeps the path =="
mkdir -p ${TMPDIR:-/tmp}/evil_regress_en
printf 'echo ran\n' > ${TMPDIR:-/tmp}/evil_regress_en/noshebang
chmod +x ${TMPDIR:-/tmp}/evil_regress_en/noshebang
( PATH=${TMPDIR:-/tmp}/evil_regress_en:$PATH; noshebang; echo "st=$?" )
rm -rf ${TMPDIR:-/tmp}/evil_regress_en

echo "== parse: array subscript with blanks is one word =="
a[5 + 1]=x
echo "${a[6]-unset}"
a[5 / 1]=y
echo "${a[5]-unset}"

echo "== glob: GLOBIGNORE =="
mkdir -p ${TMPDIR:-/tmp}/evil_regress_gi
touch ${TMPDIR:-/tmp}/evil_regress_gi/{one.md,one.txt,two.txt,.env}
( cd ${TMPDIR:-/tmp}/evil_regress_gi; GLOBIGNORE='*.txt'; echo *.* )
( cd ${TMPDIR:-/tmp}/evil_regress_gi; GLOBIGNORE='*'; echo * )
( cd ${TMPDIR:-/tmp}/evil_regress_gi; GLOBIGNORE=''; echo *.* | sort )
rm -rf ${TMPDIR:-/tmp}/evil_regress_gi

echo "== glob: empty field with glob options =="
( shopt -s globstar; x=; echo "[$x]" )
( shopt -s nocaseglob; x=; echo "[$x]" )
( shopt -s extglob; x=; echo "[$x]" )

echo "== split: literal words are never split =="
( IFS='.-'; printf '<%s>' /tmp/some.file-name; echo )
( x=; IFS=' '; printf '<%s>' ${x:-a b}; echo )
( x=; IFS=' '; printf '<%s>' "${x:-a b}"; echo )

echo "== param: replacement backslashes =="
x=abc
echo "${x/b/\'}" "${x/b/\\}" "${x/b/\q}" "${x/b/&}" "${x/b/\&}"
v='\e[1m'
echo "${x/b/$v}"

echo "== keywords in word positions =="
( for if in a; do echo "name=$if"; done )
( for i in if while until {; do echo "w=$i"; done )
( case if in if) echo "subj=$?";; esac )
( case x in if) echo pat;; (while) echo p2;; esac )
( function f_kw { echo fn; }; f_kw )

echo "== case: pattern list lexing =="
( case b in a|b) echo hit;; esac )
( case b in (a|b) echo hit;; esac )
( case "a)b" in "a)b") echo hit;; esac )
( case b in a | b ) echo hit;; esac )
( shopt -s extglob; eval 'case ab in @(a|b)b) echo hit;; esac' )

echo "== nested constructs =="
( case x in x) while false; do :; done; echo cw;; esac )
( while true; do case a in a) echo wc; break;; esac; done )
( case a in a) if true; then echo ci; fi;; esac )
( case a in a) for i in 1 2; do echo "cf$i"; done;; esac )
( for i in 1; do case $i in 1) echo fc;; esac; done )
( case a in a) case b in b) echo cc;; esac;; esac )
( case a in a) [[ a == a ]] && echo cond;; esac )
( case a in a) f_n(){ echo fn; }; f_n;; esac )
( case 1 in 1) while [[ -n x ]]; do echo l; break; done;; esac )
( case a in a) while read l; do echo "r=$l"; done <<< "hi";; esac )
( if true; then while false; do :; done; echo ifw; fi )
( while true; do if true; then echo wif; break; fi; done )
( case a in a) until true; do echo u; break; done;; esac )
( case a in a) for i in 1; do while false; do :; done; echo fw; done;; esac )
( { case a in a) echo g;; esac; } )
( ( case a in a) echo ss;; esac ) )
( true && case a in a) echo andcase;; esac || echo no )
( false || while false; do :; done; echo orwhile )
( case a in a) true | while read x; do echo "pw=$x"; done;; esac )
( x=$(case a in a) echo cmdsub;; esac); echo "$x" )
( f_n2(){ case a in a) echo fcase;; esac; }; while false; do :; done; f_n2 )
( case a in a) (( 1 + 1 )) && echo arith;; esac )
( while [[ -n x ]]; do case a in a) echo condcase; break;; esac; done )
( case a in a) { while false; do :; done; echo brace; };; esac )
( if case a in a) true;; esac; then echo ifcase; fi )
( for i in 1; do if [ "$i" = 1 ]; then continue; fi; echo no; done; echo cont )
( while true; do for i in 1 2; do [ $i = 2 ] && break 2; done; done; echo brk )
( case a in a) cat <<EOF
hd
EOF
;; esac )
( case a in a) while false; do :; done > /dev/null; echo redir;; esac )

echo "== nested word constructs =="
( echo "$(echo "$(echo deep)")" )
( y=inner; echo ${x:-$(echo "${y:-d}")} )
( n=2; echo $(( (n+1) * (n-1) )) )
( x=abc; case $x in a*) echo wc;; esac )
( shopt -s extglob; eval 'case ab in @(a|$(echo b))) echo eg;; esac' )
( echo `echo \`echo bq\`` )
( x=$(cat <<EOF
heredoc
EOF
); echo "$x" )
( cat <(echo <(echo inner)) ) | sed 's|/dev/fd/[0-9]*|/dev/fd/N|'
( echo "${x:-"$(echo q)"}" )

echo "== heredoc: IR expansion details =="
( cat <<EOF
$'a' $"b"
EOF
)
( cat <<'EOF'
$x $(echo no)
EOF
)
( cat <<EOF
\$x \\ \` \q
EOF
)
( cat <<EOF
$(case a in a) echo c;; esac)
EOF
)
( cat <<EOF
$(
EOF
); echo "st=$?"

echo "== param: empty pattern operand =="
( x=abc; echo "[${x#}] [${x##}] [${x%}] [${x%%}] [${x//}]" )

echo "== cond: backslash-newline =="
( [[ -n x && \
     -n y ]] && echo yes )
( [[ a \
     == a ]] && echo eq )

echo "== LINENO in eval and traps =="
( eval 'echo L=$LINENO' )
( trap 'echo T=$LINENO' ERR; false )

echo "== stdin script shares the stream =="
"$BASH" <<'EOF'
read x
echo "read=$x"
cat
EOF
"$BASH" <<'EOF'
cat
data
EOF

echo "== parse: unterminated words =="
( eval 'echo `' ); echo "st=$?"
( eval 'echo $(' ); echo "st=$?"
( eval 'echo <(' ); echo "st=$?"
( eval "echo '" ); echo "st=$?"
( eval 'echo "' ); echo "st=$?"

echo "== declare: readonly arrays keep their value =="
( declare -a -r C=(x y z); declare -p C )
( declare -A -g -r M=([k]=v); declare -p M )
( readonly R=(1 2); declare -p R )
( export -a E=(3 4); declare -p E )
( f_ro() { local -r L=(x y); declare -p L; }; f_ro )
( B=(1 2); readonly B; declare -r B=(3 4); echo "st=$? B=${B[*]}" )

echo "== array assignment only where allowed =="
( eval 'echo a=(1 2)'; echo "st=$?" )
( a=(1 2); echo "${a[*]}" )
( declare -a d=(1 2); echo "${d[*]}" )
( declare -A m=([k]=v); echo "${m[k]}" )

echo "== source frames in BASH_ARGC/BASH_ARGV =="
printf 'echo "src: [${BASH_ARGC[*]}] [${BASH_ARGV[*]}]"\n' > ${TMPDIR:-/tmp}/evil_regress_ac.sh
( shopt -s extdebug; source ${TMPDIR:-/tmp}/evil_regress_ac.sh )
( shopt -s extdebug; source ${TMPDIR:-/tmp}/evil_regress_ac.sh A B )
( shopt -s extdebug; f_ac() { source ${TMPDIR:-/tmp}/evil_regress_ac.sh; }; f_ac )
( shopt -s extdebug; f_ac2() { g_ac() { echo "g: [${BASH_ARGC[*]}] [${BASH_ARGV[*]}]"; }; g_ac x y; }; f_ac2 p q )
rm -f ${TMPDIR:-/tmp}/evil_regress_ac.sh


echo "Execution finish:t_regress_07.sh"
