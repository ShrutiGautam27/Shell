#!/usr/bin/env bash
# Integration tests for MiniShell.
# Usage: bash tests/run_tests.sh ./minishell
set -u

BIN_ARG="${1:-./minishell}"
BIN="$(cd "$(dirname "$BIN_ARG")" && pwd)/$(basename "$BIN_ARG")"
if [[ ! -x "$BIN" ]]; then
    echo "minishell binary not found: $BIN (run make first)"
    exit 1
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
cd "$WORK" || exit 1
WORK="$(pwd -P)"
export HOME="$WORK/home"
mkdir -p "$HOME"

pass=0
fail=0

green() { printf '\033[32m%s\033[0m\n' "$1"; }
red()   { printf '\033[31m%s\033[0m\n' "$1"; }

# run INPUT -> sets OUT, ERR, CODE (commands fed through stdin)
run() {
    OUT="$(printf '%s\n' "$1" | "$BIN" 2>"$WORK/.stderr")"
    CODE=$?
    ERR="$(cat "$WORK/.stderr")"
}

report() { # name ok detail
    if [[ "$2" == 1 ]]; then
        pass=$((pass + 1)); green "PASS  $1"
    else
        fail=$((fail + 1)); red "FAIL  $1"; printf '%s\n' "$3" | sed 's/^/      /'
    fi
}

# expect_out NAME INPUT EXPECTED_STDOUT
expect_out() {
    run "$2"
    [[ "$OUT" == "$3" ]] && ok=1 || ok=0
    report "$1" "$ok" "expected: $(printf '%q' "$3")
got:      $(printf '%q' "$OUT")
stderr:   $ERR"
}

# expect_code NAME INPUT EXPECTED_EXIT_CODE
expect_code() {
    run "$2"
    [[ "$CODE" == "$3" ]] && ok=1 || ok=0
    report "$1" "$ok" "expected exit $3, got $CODE"
}

# expect_err NAME INPUT SUBSTRING_OF_STDERR
expect_err() {
    run "$2"
    [[ "$ERR" == *"$3"* ]] && ok=1 || ok=0
    report "$1" "$ok" "stderr should contain: $3
got: $ERR"
}

# expect_contains NAME INPUT SUBSTRING_OF_STDOUT
expect_contains() {
    run "$2"
    [[ "$OUT" == *"$3"* ]] && ok=1 || ok=0
    report "$1" "$ok" "stdout should contain: $3
got: $OUT"
}

echo "== basics"
expect_out "echo builtin"            'echo hello world'                 'hello world'
expect_out "external command"        '/bin/echo external'               'external'
expect_out "arguments"               "printf '%s-%s\n' a b"             'a-b'
expect_out "comments"                'echo hi # not printed'            'hi'
expect_out "empty lines ignored"     $'\n\n   \necho ok'                'ok'

echo "== quoting"
expect_out "double quotes keep spaces" 'echo "a   b"'                   'a   b'
expect_out "single quotes literal"     "echo '\$HOME *'"                '$HOME *'
expect_out "backslash escape"          'echo a\ b \$x'                  'a b $x'
expect_out "empty quoted argument"     "printf '[%s]' ''; echo"         '[]'

echo "== variables"
expect_out "export and expand"   'export G=hi; echo $G ${G}there "$G"'  'hi hithere hi'
expect_out "unset"               'export X=1; unset X; echo "[$X]"'     '[]'
expect_out "unset var vanishes"  'echo $NOPE_NOT_SET x'                 'x'
expect_out "exit status \$?"     $'false\necho $?'                      '1'
expect_out "\$? on same line"    'false; echo $?'                       '1'
expect_out "tilde"               'echo ~ ~/x'                           "$HOME $HOME/x"
expect_out "child sees export"   'export MSH_T=42; sh -c "echo \$MSH_T"' '42'

echo "== built-ins"
expect_out "cd and pwd"          'cd /; pwd'                            '/'
expect_out "cd with no args"     'cd /; cd; pwd'                        "$HOME"
expect_out "cd -"                'cd /; cd /tmp; cd - >/dev/null; pwd'  '/'
expect_err "cd bad dir"          'cd /no/such/dir'                      'No such file or directory'
expect_code "exit code"          'exit 42'                              42
expect_code "exit uses \$?"      $'false\nexit'                          1
expect_contains "history"        $'echo first\nhistory'                 '1  echo first'
expect_out "history !!"          $'echo again\n!!'                      $'again\necho again\nagain'
expect_out "history !n"          $'echo one\necho two\n!1'              $'one\ntwo\necho one\none'
expect_err "bad history event"   '!999'                                 'event not found'

echo "== redirection"
expect_out "output >"            'echo data > out.txt; cat out.txt'     'data'
expect_out "append >>"           'echo one > f; echo two >> f; cat f'   $'one\ntwo'
expect_out "input <"             "printf 'z\na\n' > in.txt; sort < in.txt" $'a\nz'
expect_out "stderr 2>"           'ls /no_such_x 2> e.txt; test -s e.txt && echo yes' 'yes'
expect_out "2>&1"                'ls /no_such_x > b.txt 2>&1; test -s b.txt && echo yes' 'yes'
expect_out "builtin redirected"  'pwd > p.txt; cat p.txt'               "$WORK"
expect_out "redirect only"       '> created.txt; test -f created.txt && echo yes' 'yes'
expect_err "missing input file"  'cat < /no/such/file'                  'No such file or directory'

echo "== pipes"
expect_out "two commands"        "printf 'b\na\n' | sort"               $'a\nb'
expect_out "three commands"      "printf 'a.c\nb.h\nc.c\n' | grep '\.c\$' | wc -l | tr -d ' '" '2'
expect_out "pipe + redirect"     "printf 'x\ny\n' | sort -r > s.txt; cat s.txt" $'y\nx'
expect_out "builtin in pipe"     'echo piped | tr a-z A-Z'              'PIPED'

echo "== operators"
expect_out "&& and ||"           'true && echo yes || echo no; false && echo yes || echo no' $'yes\nno'
expect_out "cd then glob"        'mkdir g; touch g/a.c; cd g && echo *.c' 'a.c'

echo "== wildcards"
expect_out "glob *.c"            'mkdir w; cd w; touch a.c b.c c.h; echo *.c'   'a.c b.c'
expect_out "quoted glob"         'echo "*.c"'                           '*.c'
expect_out "no match kept"       'echo *.nomatch'                       '*.nomatch'

echo "== errors"
expect_code "command not found"  'no_such_command_xyz'                  127
expect_err  "not found message"  'no_such_command_xyz'                  'command not found'
expect_out  "syntax error \$?"   $'ls |\necho $?'                       '2'
expect_err  "syntax error msg"   '| ls'                                 'syntax error'
expect_err  "unterminated quote" 'echo "abc'                            'unterminated'

echo "== jobs"
expect_contains "background job" $'sleep 1 &\njobs'                     'Running'
expect_out "wait for jobs"       $'sleep 0.2 &\nwait\njobs\necho done'  'done'
expect_out "bg output"           $'echo bg-out > bg.txt &\nwait\ncat bg.txt' 'bg-out'

echo "== modes"
OUT="$("$BIN" -c 'echo from-c | tr a-z A-Z')"
report "-c mode" "$([[ "$OUT" == FROM-C ]] && echo 1 || echo 0)" "got: $OUT"
printf 'echo line1\necho line2\n' > script.msh
OUT="$("$BIN" script.msh)"
report "script file" "$([[ "$OUT" == $'line1\nline2' ]] && echo 1 || echo 0)" "got: $OUT"

echo
echo "Passed: $pass   Failed: $fail"
[[ $fail -eq 0 ]]
