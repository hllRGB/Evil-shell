echo "== expansion: braces inside command substitution =="
f_decl_arg() { local m=$(echo A{1,2}B); echo "[$m]"; }; f_decl_arg
f_decl_declare() { declare m=$(echo {a,b}); echo "[$m]"; }; f_decl_declare
f_decl_typeset() { typeset m=$(echo A{1..2}B); echo "[$m]"; }; f_decl_typeset
f_decl_export() { export m=$(echo X{1,2}Y); echo "[$m]"; }; f_decl_export
f_decl_readonly() { readonly m=$(echo P{1,2}Q); echo "[$m]"; }; f_decl_readonly
f_decl_nested() { local m=$(echo $(echo A{1,2}B)); echo "[$m]"; }; f_decl_nested
f_decl_param() { local m=${U:-$(echo A{1,2}B)}; echo "[$m]"; }; f_decl_param
f_decl_seq() { local -a a='(A{1..2}B)'; declare -p a; }; f_decl_seq
x=A{1,2}B; echo "[$x]"
x=$(echo A{1,2}B); echo "[$x]"

echo "== heredoc: braces inside command substitution =="
cat <<EOF
$(echo A{1,2}B)
EOF
cat <<EOF
A{1,2}B
EOF
x=$(cat <<EOF
$(echo {a,b})
EOF
); echo "[$x]"

echo "Execution finish:t_regress_11.sh"
