# function AST storage: definitions survive input-arena reuse and refresh

echo "== redefine and keep old callers valid =="
f() { echo old; }
g() { f; }
f() { echo new; }
g

echo "== unset/redefine while running =="
f() { echo start; unset -f f; echo end; }
f
type -t f

f() {
        echo "level=$1"
        if (( $1 > 0 )); then
                f $(( $1 - 1 ))
        else
                f() { echo replaced; }
        fi
}
f 2
f

echo "== complex body =="
f() {
        local a=(x y)
        local s=${a[@]}
        [[ $s == *y* ]] && echo cond
        echo "sub=$(echo inner)"
        echo "proc=$(cat <(echo proc))"
        case $1 in
        one) echo case-one ;;
        *) echo case-other ;;
        esac
        cat <<EOF
heredoc $1
EOF
}
f one
f two

echo "== arithmetic for has no loop variable =="
f() { for (( ; ; )); do echo arith-for; break; done; }
f

echo "== eval/source definition survives =="
eval 'ev() { echo eval-ok; }'
ev

echo "Execution finish:t_func_lifetime.sh"
