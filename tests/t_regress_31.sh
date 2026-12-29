#!/usr/bin/env bash
# autocd is tracked by shopt and only applies to interactive shells.

shopt -u autocd
shopt -q autocd
echo "off=$?"
shopt -s autocd
shopt -q autocd
echo "on=$?"

mkdir -p d
d
echo "st=$? pwd=$PWD"

echo "Execution finish:t_regress_31.sh"
