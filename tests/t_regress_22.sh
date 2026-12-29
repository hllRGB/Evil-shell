#!/usr/bin/env bash
# bash-compatible rc/startup file behavior (except .evilrc precedence).

BIN=$BASH
TMPROOT=$(mktemp -d "${TMPDIR:-/tmp}/evil_rc.XXXXXX")
trap 'chmod -R u+rwX "$TMPROOT"; rm -rf "$TMPROOT"' EXIT
CASE=0
BENV=
ENVF=

setup() {
	CASE=$((CASE + 1))
	H="$TMPROOT/c$CASE"
	mkdir -p "$H"
	MARK="$H/mark"
	: > "$MARK"
	printf 'echo bashrc >> "$MARK"\n' > "$H/.bashrc"
	printf 'echo bash_profile >> "$MARK"\n' > "$H/.bash_profile"
	printf 'echo bash_login >> "$MARK"\n' > "$H/.bash_login"
	printf 'echo profile >> "$MARK"\n' > "$H/.profile"
	printf 'echo rcfile >> "$MARK"\n' > "$H/rcfile"
	printf 'echo bash_env >> "$MARK"\n' > "$H/bashenv"
	printf 'echo env_file >> "$MARK"\n' > "$H/envfile"
	BENV=
	ENVF=
}

runc() {
	(
		cd "$H" || exit 1
		exec env -i HOME="$H" PATH=/usr/bin:/bin TERM=dumb LC_ALL=C \
			FINISH=1 MARK="$MARK" \
			BASH_ENV="${BENV-bashenv}" ENV="${ENVF-envfile}" \
			"$BIN" "$@"
	) >"$H/out" 2>"$H/err"
	ST=$?
}

show() {
	printf '== %s\n' "$1"
	printf 'status=%s out=<%s> mark=<%s>\n' "$ST" \
		"$(tr '\n' '|' < "$H/out")" "$(tr '\n' ',' < "$MARK")"
	if grep -q 'Permission denied' "$H/err"; then
		echo err_perm=yes
	fi
	if grep -q 'is a directory' "$H/err"; then
		echo err_isdir=yes
	fi
}

setup; runc -i -c 'echo CMD'; show "interactive non-login"
setup; runc -l -i -c 'echo CMD'; show "interactive login"
setup; runc -l -c 'echo CMD'; show "login noninteractive BASH_ENV"
setup; runc --noprofile -l -c 'echo CMD'; show "login --noprofile BASH_ENV"
setup; runc --norc -i -c 'echo CMD'; show "interactive --norc"
setup; runc --rcfile rcfile -i -c 'echo CMD'; show "interactive --rcfile"
setup; runc --norc --rcfile rcfile -i -c 'echo CMD'; show "interactive --norc --rcfile"
setup; runc -c 'echo CMD'; show "noninteractive BASH_ENV"
setup; runc --posix -c 'echo CMD'; show "posix noninteractive"
setup; runc --posix -l -c 'echo CMD'; show "posix login"
setup; runc --posix -i -c 'echo CMD'; show "posix interactive ENV"
setup; runc --posix -l -i -c 'echo CMD'; show "posix login interactive ENV"
setup; runc -p -c 'echo CMD'; show "privileged BASH_ENV"
BENV='~/bashenv'; setup; BENV='~/bashenv'; runc -c 'echo CMD'; show "BASH_ENV tilde"
setup; BENV='$HOME/bashenv'; runc -c 'echo CMD'; show "BASH_ENV variable"
setup
printf 'echo bash_env >> "$MARK"\nfalse\n' > "$H/bashenv"
runc -e -c 'echo AFTER'; show "startup errexit disabled"

setup
printf 'echo snapshot\n' > "$H/snap"
for f in .bashrc .bash_profile; do
	cat > "$H/$f" <<'EOF'
{
	echo "flags=$-"
	set -o | grep -E '^(monitor|posix|privileged|history|histexpand)'
	shopt -q login_shell; echo "login_shell=$?"
	echo "posixly=${POSIXLY_CORRECT-unset}"
	if [[ $HISTFILE == "$HOME/.bash_history" ]]; then
		echo "histfile=default"
	else
		echo "histfile=${HISTFILE-unset}"
	fi
} >> "$MARK"
EOF
done
runc -i -c 'echo CMD'; show "interactive rc startup state"
setup
cat > "$H/.bashrc" <<'EOF'
echo "histfile=$([[ $HISTFILE == "$HOME/.bash_history" ]] && echo default || echo other)" >> "$MARK"
history -s fromrc
EOF
printf 'fromfile\n' > "$H/.bash_history"
runc -i -c 'history'; show "history startup"

setup
printf 'echo snapshot\n' > "$H/snap"
for f in .bashrc .bash_profile; do
	cat > "$H/$f" <<'EOF'
{
	echo "flags=$-"
	set -o | grep -E '^(monitor|posix|privileged|history|histexpand)'
	shopt -q login_shell; echo "login_shell=$?"
	echo "posixly=${POSIXLY_CORRECT-unset}"
	if [[ $HISTFILE == "$HOME/.bash_history" ]]; then
		echo "histfile=default"
	else
		echo "histfile=${HISTFILE-unset}"
	fi
} >> "$MARK"
EOF
done
runc -l -i -c 'echo CMD'; show "login rc startup state"

setup
ln -s "$BIN" "$H/sh"
ORIGBIN=$BIN
BIN="$H/sh"
runc -c 'echo CMD'; show "argv0 sh noninteractive"
setup
ln -s "$BIN" "$H/sh"
BIN="$H/sh"
runc -l -c 'echo CMD'; show "argv0 sh login"
setup
ln -s "$BIN" "$H/sh"
BIN="$H/sh"
runc -i -c 'echo CMD'; show "argv0 sh interactive"
setup
ln -s "$BIN" "$H/sh"
BIN="$H/sh"
runc -l -i -c 'echo CMD'; show "argv0 sh login interactive"
BIN=$ORIGBIN

setup; BENV=; ENVF=; runc --norc --noprofile -c \
	'if export -p | grep -q "declare -x BASH="; then echo exported; else echo not-exported; fi'
show "BASH not exported"

setup; BENV=; ENVF=
(
	cd "$H" || exit 1
	exec env -i HOME="$H" PATH=/usr/bin:/bin TERM=dumb LC_ALL=C \
		FINISH=1 MARK="$MARK" PS1=INHERITED PS2=INHERITED \
		"$BIN" --norc --noprofile -c \
		'printf "PS1=<%s> PS2=<%s>\n" "${PS1-unset}" "${PS2-unset}"'
) >"$H/out" 2>"$H/err"
ST=$?
show "noninteractive PS1 PS2 unset"

setup; BENV=; ENVF=; runc --norc --noprofile --posix -c \
	'printf "POSIXLY_CORRECT=<%s>\n" "${POSIXLY_CORRECT-unset}"'
show "posix sets POSIXLY_CORRECT"

setup
chmod 000 "$H/.bash_profile"
BENV= ENVF=
runc -l -c 'echo CMD'
show "unreadable .bash_profile no fallback"
chmod 644 "$H/.bash_profile"

setup
chmod 000 "$H/.bashrc"
runc -i -c 'echo CMD'
show "unreadable .bashrc"
chmod 644 "$H/.bashrc"

setup
chmod 000 "$H/bashenv"
BENV=bashenv
runc -c 'echo CMD'
show "unreadable BASH_ENV"
chmod 644 "$H/bashenv"

setup
mkdir "$H/bad_dir"
BENV=bad_dir
runc -c 'echo CMD'
show "directory BASH_ENV"

echo "Execution finish:t_regress_22.sh"
