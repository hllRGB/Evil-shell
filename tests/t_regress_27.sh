#!/usr/bin/env bash
# bind should stay quiet once emacs/vi line editing mode is selected,
# even in a non-interactive shell.

d=${TMPDIR:-/tmp}/evil_bind_err.$$
set -o emacs
bind 'TAB: menu-complete' 2>"$d"
echo "emacs rc=$? bytes=$(wc -c < "$d")"
set -o vi
bind '"\e[Z": menu-complete-backward' 2>"$d"
echo "vi rc=$? bytes=$(wc -c < "$d")"
rm -f "$d"

echo "Execution finish:t_regress_27.sh"
