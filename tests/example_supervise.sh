#!/usr/bin/env bash
# examples/supervise.c, and what "aiosctl workloads" says of it. EXAMPLE GUEST AIOSCTL
set -euo pipefail
work=$(mktemp -d /tmp/aios-supervise-XXXXXX); export XDG_RUNTIME_DIR=$work
pid=0
end() { [ "$pid" = 0 ] || kill -9 "$pid" 2>/dev/null || true; rm -rf "${work:?}"; }
trap end EXIT
no() { echo "FAIL: $*" >&2; head -50 "$work"/* >&2 2>/dev/null || true; exit 1; }
"$1" 16 "$2" report >"$work/out" 2>"$work/err" || no 'a program that ends well'
grep -qx "arg 1=\[report\]" "$work/out" || no 'its output'
grep -q 'it has ended (0).*16.0 MiB given back' "$work/err" || no 'how it ended'
! "$1" 16 "$2" exit 7 >"$work/out" 2>"$work/err" || no 'another exit status'
grep -q 'its exit status (7)' "$work/err" || no 'the exit status'
! "$1" 16 /nowhere >"$work/out" 2>"$work/err" || no 'no program'
grep -q 'could not be started (2)' "$work/err" || no 'why it was not started'
"$1" 16 "$2" stubborn >"$work/out" 2>"$work/err" & pid=$!
for _ in $(seq 400); do "$3" workloads supervise >"$work/state" 2>/dev/null && grep -q 'State  *running' "$work/state" && break; sleep 0.02; done
grep -q 'State  *running, for .* process [0-9]' "$work/state" || no 'the state'
grep -q 'Reserved  *16.0 MiB' "$work/state" || no 'the reservation'
if [ -z "${AIOS_GROUP:-}" ]; then
    grep -q 'Limit enforced  *none' "$work/state" || no 'a limit that nobody enforces'
    grep -q 'In use  *unknown' "$work/state" || no 'a number that nobody has measured'
fi
"$3" snapshot supervise | grep -q '"workloads":{"count":1,.*"state":"running"' || no 'the snapshot'
child=$(sed -n 's/^ *State  *running.* process \([0-9]*\)$/\1/p' "$work/state")
kill -9 "$child"; ! wait "$pid" || no 'killed, and reported as good'; pid=0
grep -q 'a signal (9)' "$work/err" || no 'that it was killed'
"$3" workloads >"$work/state" 2>&1 && no 'nobody should answer'
[ -z "$(find "$work/aios" -name '*.sock' 2>/dev/null)" ] || no 'a socket is left'
echo 'SUITE=example_supervise ASSERTIONS=14 RESULT=PASS'
