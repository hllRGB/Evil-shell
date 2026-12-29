# ${...} termination and quote removal (design/quoting-quirks.md 5.1)
# Each case is eval'ed so a syntax error does not kill the script; the
# marker records the status. stderr is not compared by the harness.

t() { eval "$(cat)"; echo "st=$?"; }

# quote opens a string that swallows the closing brace
t <<'EOF'
echo ${v:-'}
EOF
t <<'EOF'
echo ${v:-"}
EOF
t <<'EOF'
echo "${v:-'}"
EOF
t <<'EOF'
echo "${v:-"}"
EOF

# quotes pair during scanning; single quotes are only removed outside ""
t <<'EOF'
echo ${v:-a'b'c}
EOF
t <<'EOF'
echo "${v:-a'b'c}"
EOF
t <<'EOF'
echo ${v:-a"b"c}
EOF
t <<'EOF'
echo "${v:-a"b"c}"
EOF

# the } inside a paired quote does not end the expansion
t <<'EOF'
echo "${x:-'}'}"
EOF
t <<'EOF'
echo ${x:-'}'}
EOF
t <<'EOF'
echo "${x:-"}"}"
EOF

# backslash always quotes the next character, including }
t <<'EOF'
echo ${x:-\}}
EOF
t <<'EOF'
echo "${x:-\}}"
EOF
t <<'EOF'
echo ${x:-a\}b}
EOF
t <<'EOF'
echo "${x:-a\}b}"
EOF

# $'...' is ANSI-C expanded while scanning
t <<'EOF'
echo ${x:-$'a}b'}
EOF

echo "Execution finish:t_dolbrace.sh"
