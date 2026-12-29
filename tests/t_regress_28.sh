#!/usr/bin/env bash
# `read --` ends option parsing.

read -- x <<< "hello"
echo "x=$x st=$?"
read -r -- y <<< 'raw\value'
echo "y=$y st=$?"
read -- <<< "reply"
echo "reply=$REPLY st=$?"

echo "Execution finish:t_regress_28.sh"
