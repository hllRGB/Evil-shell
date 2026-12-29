#!/bin/bash
# [[ ]] differential matrix: every row must behave like bash
s="hello_world"

# unary and string tests
( [[ -n $s ]]; echo "st=$?" )
( [[ -z "" ]]; echo "st=$?" )
( [[ -z $s ]]; echo "st=$?" )
( [[ $s == hello* ]]; echo "st=$?" )
( [[ $s == *world ]]; echo "st=$?" )
( [[ $s != x* ]]; echo "st=$?" )
( [[ $s == "hello_world" ]]; echo "st=$?" )
( [[ $s == 'hello_world' ]]; echo "st=$?" )
( [[ abc < abd ]]; echo "st=$?" )
( [[ abd > abc ]]; echo "st=$?" )
( [[ 1 -eq 1 ]]; echo "st=$?" )
( [[ 2 -gt 1 ]]; echo "st=$?" )
( [[ ! -e /nonexistent_zz ]]; echo "st=$?" )
( [[ -v s ]]; echo "st=$?" )
( [[ -v nosuch_zz ]]; echo "st=$?" )

# logical operators and precedence
( [[ 1 -eq 1 && 2 -gt 1 ]]; echo "st=$?" )
( [[ 1 -eq 2 || 2 -gt 1 ]]; echo "st=$?" )
( [[ ! 1 -eq 2 ]]; echo "st=$?" )
( [[ ( 1 -eq 1 || 1 -eq 2 ) && 3 -gt 2 ]]; echo "st=$?" )
( [[ ! -n "" ]]; echo "st=$?" )

# regex
( [[ $s =~ ^hello ]]; echo "st=$?" )
( [[ $s =~ '^hello' ]]; echo "st=$?" )
( [[ "a b" =~ (a b) ]]; echo "st=$?" )
( [[ a =~ [()] ]]; echo "st=$?" )
( [[ abc =~ ^a(b|c)c$ ]]; echo "st=$?" )
( [[ aaa =~ ^(a+)$ ]]; echo "st=$?" )

# extglob patterns on the RHS of == (enabled implicitly there)
( [[ a == @(a|b) ]]; echo "st=$?" )
( [[ b == @(a|b) ]]; echo "st=$?" )
( [[ c == @(a|b) ]]; echo "st=$?" )
( [[ " " == @(+([[:space:]])|#*) ]]; echo "st=$?" )
( [[ a == @(a|#) ]]; echo "st=$?" )
( [[ '#x' == @(#*) ]]; echo "st=$?" )
( [[ x#y == x#y ]]; echo "st=$?" )
( [[ abc == +(a|b|c) ]]; echo "st=$?" )
( [[ ab == !(c) ]]; echo "st=$?" )
( [[ abc == ?(a)bc ]]; echo "st=$?" )
( [[ a1b2 == a[0-9]b[0-9] ]]; echo "st=$?" )
( [[ abc == a[b-d]c ]]; echo "st=$?" )

# comments and line continuation inside [[ ]]
( [[ -n x # comment
]]; echo "st=$?" )
( [[ -n \
x ]]; echo "st=$?" )

# errors are caught with eval so the matrix keeps running
( eval '[[ a =~ a) ]]'; echo "st=$?" )
( eval '[[ a =~ [)] ]]'; echo "st=$?" )
( eval '[[ # == # ]]'; echo "st=$?" )
( eval '[[ a == # ]]'; echo "st=$?" )
( eval '[[ -n @(a) ]]'; echo "st=$?" )

echo done

echo "Execution finish:t_cond.sh"
