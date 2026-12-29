echo "== words =="
echo a{b,c}d
echo {1..3}
echo {3..1}
echo {a..c}
echo {01..03}
echo pre{1..5..2}post
echo {a,{b,c}}
echo "{a,b}"
echo a"{b,c}"d
echo {}
echo {a}
echo x{y,z}{1,2}

echo "== unset x gobbler =="
unset x
echo "${x:-"{1,2}"}"
echo "${x:-{1,2}}"
echo ${x:-a,b}

echo "== contexts =="
a={x,y}; echo "assign=[$a]"
declare b={x,y}; echo "declare=[$b]"
set -- {p,q}; echo "args=$#"
for i in {m,n}; do echo "for=$i"; done
arr=({1..3} {a,b}); declare -p arr
if echo hi > {r1,r2} 2>/dev/null; then echo "redir=ok"; else echo "redir=$?"; fi
cat <<< {u,v}
case {s,t} in {s,t}) echo "case-lit";; *) echo "case-other";; esac
echo "[${x:-{q,r}}]"

echo "== quoted/escaped =="
echo \{a,b\}
echo '{a,b}'
echo {a\,b}
echo "a b"{c,d}

echo done

echo "Execution finish:t_brace.sh"
