echo "== declaration arrays expand before the new local shadows the name =="
g() { local a=("${a[@]}" two); declare -p a; }
f() { local a=(one); g; declare -p a; }
f

g2() { local a=("${a[@]}"); declare -p a; }
f2() { local a=(one two); g2; }
f2

g3() { declare -a a=("${a[@]}" two); declare -p a; }
f3() { local a=(one); g3; }
f3

g4() { local -a a=("${a[@]}" two); declare -p a; }
f4() { local -a a=(one); g4; }
f4

g5() { local -A a=(["x"]="${a[x]}y"); declare -p a; }
f5() { local -A a=([x]=z); g5; declare -p a; }
f5

echo "== ebuild-style caller local array survives callee local =="
defaultcmakeargs=(-Ddefault=1)
caller() {
	local mycmakeargs=(-Dfoo=bar -Dbaz=qux)
	callee
}
callee() {
	local mycmakeargs=("${defaultcmakeargs[@]}" "${mycmakeargs[@]}")
	printf 'args:'; printf ' %s' "${mycmakeargs[@]}"; echo
}
caller

echo "Execution finish:t_regress_15.sh"
