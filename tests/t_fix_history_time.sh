#!/usr/bin/env bash
# HISTTIMEFORMAT display, read, write, and append behavior.

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
printf '#1700000000\nalpha\n#1700000123\nbeta\n' > "$TMP/in"
export TZ=UTC
export HISTFILE="$TMP/h"
export HISTTIMEFORMAT='%Y-%m-%d %H:%M:%S '

echo "== read and display"
history -c
history -r "$TMP/in"
history
history -w "$TMP/withts"
cat "$TMP/withts"

echo "== empty format"
HISTTIMEFORMAT=
history
history -w "$TMP/emptyts"
cat "$TMP/emptyts"

echo "== unset format"
unset HISTTIMEFORMAT
history
history -w "$TMP/nots"
cat "$TMP/nots"

echo "== added entry timestamps"
export HISTTIMEFORMAT='%s '
history -c
history -s 'new cmd'
history | sed 's/[0-9][0-9]*/N/g'
history -w "$TMP/new"
sed 's/^#[0-9][0-9]*$/#TS/' "$TMP/new"

echo "== append"
export HISTTIMEFORMAT='%s '
history -c
history -r "$TMP/in"
history -s 'appended'
history -a "$TMP/app"
sed 's/^#[0-9][0-9]*$/#TS/' "$TMP/app"

echo "Execution finish:t_fix_history_time.sh"
