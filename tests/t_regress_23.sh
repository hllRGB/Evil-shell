#!/usr/bin/env bash
# WORD-embedded main-syntax protection spans used by brace scanning.

echo "== cmdsub strict boundary in brace =="
echo {$(case x in x) echo hi;; esac),b}
echo {$(echo "}"),x}
echo {$(echo "{\"a\":1}"),b}
echo 123{$(echo a,b),c}456

echo "== cmdsub inside double quotes =="
echo "$(echo "{\"a\":1,\"b\":2}")"

echo "== procsub strict boundary in brace =="
set -- {<(case x in x) echo ps;; esac),x}
echo "n=$# second=$2"
set -- {>(case x in x) true;; esac),x}
echo "n=$# second=$2"

echo "== funsub strict boundary in brace =="
echo {${ echo a,b; },x}
echo {${ case x in x) echo hi;; esac; },x}

echo "Execution finish:t_regress_23.sh"
