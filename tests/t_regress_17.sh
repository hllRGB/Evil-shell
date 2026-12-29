echo "== sourced env cannot replace BASH_SOURCE/BASH_LINENO/ARGC/ARGV =="
mkdir -p ${TMPDIR:-/tmp}/evil_regress_calls
cat > ${TMPDIR:-/tmp}/evil_regress_calls/env_stack.sh <<'EOF'
declare -a BASH_SOURCE=([0]="/wrong/save-ebuild-env.sh" [1]="/wrong/phase-functions.sh")
declare -a BASH_LINENO=([0]="1211" [1]="848")
declare -a BASH_ARGC=([0]="9")
declare -a BASH_ARGV=([0]="badarg")
f_stack() {
	printf 'src=%s\n' "${BASH_SOURCE[0]##*/}"
	printf 'fn=%s\n' "${FUNCNAME[0]}"
	caller
	caller 0
}
EOF
( cd ${TMPDIR:-/tmp}/evil_regress_calls && source ./env_stack.sh && f_stack )
rm -rf ${TMPDIR:-/tmp}/evil_regress_calls

echo "== noassign assignments are ignored =="
BASH_SOURCE=(x); echo "st=$?"
BASH_LINENO=(x); echo "st=$?"
BASH_ARGC=(x); echo "st=$?"
BASH_ARGV=(x); echo "st=$?"
FUNCNAME=(x); echo "st=$?"
GROUPS[0]=-1; echo "st=$?"
BASH_SOURCE=x; BASH_SOURCE[0]=x; declare -a BASH_SOURCE=(x); echo "st=$?"
BASH_LINENO=x; BASH_ARGV[0]=x; declare BASH_ARGC=x; echo "st=$?"
f_check() {
	printf 'src=%s fn=%s\n' "${BASH_SOURCE[0]##*/}" "${FUNCNAME[0]}"
}
f_check
[[ ${GROUPS[0]} != -1 ]] && echo groups-unchanged
( shopt -s extdebug; f_args() { echo "A=${BASH_ARGC[*]} V=${BASH_ARGV[*]}"; }; f_args p q; BASH_ARGC=(z); BASH_ARGV=(z); f_args p q )

echo "== export and readonly keep attributes =="
( export BASH_SOURCE=x; d=$(declare -p BASH_SOURCE); [[ $d == "declare -ax BASH_SOURCE="* ]] && echo export-ok )
( readonly BASH_LINENO=x; d=$(declare -p BASH_LINENO); [[ $d == "declare -ar BASH_LINENO="* ]] && echo readonly-ok )

echo "== local and declare reject noassign in functions =="
f_local() { local BASH_SOURCE=x; echo "local=$?"; }
f_local
f_decl() { declare BASH_LINENO=x; echo "declare=$?"; }
f_decl
f_local_arr() { local -a BASH_SOURCE=(x y); echo "local_arr=$?"; }
f_local_arr
f_decl_arr() { declare -a BASH_LINENO=(x y); echo "decl_arr=$?"; }
f_decl_arr
f_decl_g_arr() { declare -ga BASH_SOURCE=(x y); echo "decl_g_arr=$?"; }
f_decl_g_arr

echo "== unset rules =="
( unset BASH_SOURCE; echo "st=$?" )
( unset BASH_LINENO; echo "st=$?" )
( unset BASH_ARGC; echo "st=$?" )
( unset BASH_ARGV; echo "st=$?" )
( unset FUNCNAME; FUNCNAME=x; echo "F=$FUNCNAME" )
( unset GROUPS; GROUPS=(a b); echo "G=${GROUPS[*]}" )

echo "== assigning builtins return failure =="
( read BASH_SOURCE <<< x; echo "read=$?" )
( printf -v BASH_SOURCE x; echo "printf=$?" )
( mapfile BASH_SOURCE </dev/null; echo "mapfile=$?" )
( for BASH_SOURCE in x; do echo body; done; echo "for=$?" )
( (( BASH_SOURCE=5 )); echo "arith=$?" )
( let BASH_SOURCE=5; echo "let=$?" )
( set -- -a; getopts a BASH_SOURCE; echo "getopts=$?" )

echo "Execution finish:t_regress_17.sh"
