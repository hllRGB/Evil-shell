# ${ cmd; } / ${| cmd; }: nofork command substitution (bash function_substitute)

echo "== funsub: assignments persist =="
x=1; y=${ x=2; echo hi; }; echo "x=$x y=$y"
x=1; y=${| x=2; REPLY=hi; }; echo "x=$x y=$y"
v=; ${ v=set; }; echo "v=$v"
a=(); ${ a+=(x y); }; echo "a=${a[@]}"

echo "== funsub: output capture =="
echo "[${ echo hi; }]"
echo "[${ echo a; echo b; }]"
echo "[${ :; }]"
y="${ echo 'a b'; }"; echo "[$y]"
y="${ printf 'a\nb\n'; }"; echo "[$y]"
echo "[${ echo a; }${ echo b; }]"

echo "== funsub: no fork (same pid) =="
p=$$; c=${ echo $$; }; [ "$c" = "$p" ] && echo same-pid || echo forked

echo "== funsub: nested =="
echo "[${ echo ${ echo inner; }; }]"
echo "[${ echo ${| REPLY=nested; }; }]"
echo "[${| REPLY=outer-${ echo in; }; }]"

echo "== funsub: status and \$? =="
x=${ false; }; echo "st=$?"
echo ${ false; }$?
false; echo ${ echo hi; }$?
x=${ false; true; }; echo "st=$?"
x=${ echo $?; }; echo "x=$x"
x=${ echo hi; }; echo "st=$? x=$x"

echo "== funsub: return =="
x=${ return 3; echo no; }; echo "x=[$x] st=$?"
false; x=${ return; }; echo "x=[$x] rc=$?"
x=${ echo hi; return; }; echo "x=$x rc=$?"
f(){ x=${ return 5; echo no; }; echo "x=[$x] rc=$?"; }; f; echo "after rc=$?"

echo "== funsub: errexit =="
(set -e; x=${ false; echo after; }; echo "x=$x")
(set -e; x=${ false; }; echo unreached); echo "rc=$?"
(set +e; x=${ set -e; }; false; echo after)
(set -e; x=${ set -e; false; echo after; }; echo unreached); echo "rc=$?"

echo "== funsub: redirections inside =="
fo=${TMPDIR:-/tmp}/evil_funsub_out
x=${ echo inner > $fo; echo outer; }; cat $fo; echo "x=$x"
rm -f $fo
x=${ echo hi; } > $fo; echo "x=[$x]"; cat $fo; rm -f $fo
x=${ echo err >&2; echo out; }; echo "x=$x"

echo "== funsub: exit =="
(x=${ exit 3; echo no; }; echo unreached); echo "rc=$?"
(x=${ echo one; exit 4; echo two; }; echo unreached); echo "rc=$?"

echo "== funsub: NUL bytes are dropped =="
x=${ printf 'a\0b'; }; echo "x=[$x]"

echo "== funsub: REPLY handling =="
REPLY=outer; y=${| REPLY=inner; }; echo "REPLY=$REPLY y=$y"
REPLY=keep; x=${ REPLY=changed; echo hi; }; echo "REPLY=$REPLY x=$x"

echo "== funsub: pipeline inside =="
x=${ echo hi | cat; }; echo "x=$x"

echo "== funsub: loop inside =="
x=${ for i in 1 2 3; do echo $i; done; }; echo "$x"

echo "== funsub: subshell inside =="
x=${ (echo subshell); echo after; }; echo "x=$x"

echo "== funsub: read inside =="
x=${ read v <<< hi; echo $v; }; echo "x=$x"

echo "== funsub: if condition =="
if x=${ false; }; then echo t; else echo f; fi

echo "== funsub: big output =="
x=${ seq 1 100000; }; echo "${#x}"

echo "Execution finish:t_funsub.sh"
