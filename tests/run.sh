#!/bin/sh
# Simple regression tests: ./tests/run.sh [path-to-tinyshell]
TSH="${1:-./tinyshell}"
pass=0; fail=0

check() {
    expected="$1"; shift
    actual="$("$TSH" -c "$1" 2>&1)"
    if [ "$actual" = "$expected" ]; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        printf 'FAIL: %s\n  expected: %s\n  actual:   %s\n' "$1" "$expected" "$actual"
    fi
}

check "a b"                 '(echo a && echo b) | tr "\\n" " " | sed "s/ $//"'
check "fallback"            'false && echo no || echo fallback'
check "11 9"                'echo $((3 + 4 * 2)) $(( (1+2)*3 ))'
check "nested deep"         'echo "$(echo nested $(echo deep))"'
check "*.c \$HOME \$HOME"   "echo \"*.c\" '\$HOME' \\\$HOME"
check "bar []"              'FOO=bar sh -c "echo \$FOO" | tr -d "\n"; echo " [$FOO]"' 
check "default set"         'echo ${UNSET:-default} ${HOME:+set}'
check "archive.tar archive tar.gz gz" 'F=archive.tar.gz; echo ${F%.gz} ${F%%.*} ${F#*.} ${F##*.}'
check "hidden"              'ls /nonexistent 2>/dev/null || echo hidden'
check "here string"         'cat <<< "here string"'
check "a"                   'echo a # echo b'
check "hello world"         'alias hi="echo hello"; hi world'
check "hi bob 3"            'function greet "echo hi \$1 \$#"; greet bob x y'
check "42"                  'function add "echo \$(( \$1 + \$2 ))"; add 2 40'
check "ENO"                 'echo one | tr a-z A-Z | rev'
check "negated"             '! false && echo negated'
check "x=a y=b c"           'printf "a b c\n" | (read x y; echo "x=$x y=$y")'
check "3 two three"         'set -- one "two three" four; echo $# "$2"'
check "ONE"                 'echo one |
tr a-z A-Z'
check "1 2 3"               'set -- 1 2 3; echo "$@"'
check "early"               'function f "echo early; return 3; echo late"; f'
check "3"                   'function f "return 3"; f; echo $?'
check "done"                'sleep 0.1 & wait; echo done'
check "127"                 'nosuchcommand_xyz 2>/dev/null; echo $?'
check "yes"                 'X=1; [ "$X" = 1 ] && echo yes'
check "a b"                 'A="a b"; set -- $A; echo $1 $2'
check "1"                   'A="a b"; set -- "$A"; echo $#'

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
