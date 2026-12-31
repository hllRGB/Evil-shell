echo a{,}
echo {,}x
echo x{,}
printf '<%s>' {,}; echo
printf '<%s>' {,,}; echo
printf '<%s>' {a,}; echo
printf '<%s>' x{a,}; echo
echo {1..1}
echo {01..05..2}
echo {a..e..2}
echo {10..2..3}
echo {2..10..3}
echo {e..a..2}
echo {1..2..0}
echo {a..}
echo {..b}
echo {1..3..}
echo {-3..3}
echo {-03..03}
echo {a,b}{,c}
echo {,}{,}
x=1
echo "$x"{a,b}
echo '{a,b}'{,}
echo {1..3}{1..3}

# sequence-generated chars: the backtick of {a..A} must stay literal, the
# lone backslash quote-removes to an empty retained field (bash).
echo {a..A}
echo {A..a}
printf '[%s]' {a..A}; echo

echo "Execution finish:t_brace_edge.sh"
