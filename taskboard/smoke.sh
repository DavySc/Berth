#!/bin/sh
# Smoke test of the generic host: the real lb, a real process runner, a log in a temp folder.
set -u
[ $# = 1 ] || { echo "usage: smoke.sh PATH_TO_LB"; exit 2; }
LB=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
export LB_DB="$T/logbook.db"
unset BERTH_HOST BERTH_PANE BERTH_SESSION LB_AGENTS LB_CHECKS LB_HOOKS
fail=0
ok() { if [ "$1" = 0 ]; then echo "  ok   $2"; else echo "  FAIL $2"; fail=1; fi; }
has() { printf '%s' "$1" | grep -q "$2"; }

out=$("$LB" add "first task" --ready 2>&1); ok $? "add"
out=$("$LB" ls 2>&1); has "$out" "first task"; ok $? "ls shows it"
printf 'pass = true\nfail = false\n' > "$T/checks.txt"
"$LB" add "checked" --ready --check fail >/dev/null 2>&1
"$LB" add "bg" --ready --check pass >/dev/null 2>&1
export BERTH_HOST=0123456789abcdef BERTH_PANE=1 BERTH_SESSION=smoke
out=$("$LB" start 1 2>&1); has "$out" "is yours"; ok $? "start claims it"
out=$("$LB" done 1 "finished" 2>&1); ok $? "done with no checks"
"$LB" start 2 >/dev/null 2>&1
out=$("$LB" done 2 "nope" 2>&1); rc=$?
[ "$rc" != 0 ]; ok $? "a failing check refuses done (exit $rc)"
"$LB" start 3 >/dev/null 2>&1
s=$(date +%s)
out=$("$LB" done 3 "fine" 2>&1); ok $? "a passing check lets done through"
out=$("$LB" changes --since 0 2>&1); has "$out" "#1 started"; ok $? "change feed"
unset BERTH_HOST BERTH_PANE BERTH_SESSION
out=$("$LB" ls --all 2>&1); has "$out" "#1 done"; ok $? "ls --all shows #1 done"
[ "$fail" = 0 ] && echo "smoke: ok" || { echo "smoke: FAILED"; exit 1; }
