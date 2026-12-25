#!/usr/bin/env bash
# The service of examples/external with its client: used, killed in the middle of a call,
# started again, stopped. SERVICE CLIENT AIOSCTL
set -euo pipefail
work=$(mktemp -d /tmp/aios-example-XXXXXX); export XDG_RUNTIME_DIR=$work
service=0
end() { [ "$service" = 0 ] || kill -9 "$service" 2>/dev/null || true; rm -rf "${work:?}"; }
trap end EXIT
no() { echo "FAIL: $*" >&2; cat "$work"/*.log >&2 || true; exit 1; }
until_says() { for _ in $(seq 600); do ! grep -q "$2" "$1" 2>/dev/null || return 0; sleep 0.05; done; no "$1 never said $2"; }
start() { "$1" primes >"$work/$2.log" 2>&1 & service=$!; until_says "$work/$2.log" 'is offered'; }
# Until it has the capacity for a connection.
start "$1" one
for _ in $(seq 600); do "$3" service primes >"$work/state" 2>/dev/null && break; sleep 0.05; done
grep -q 'Counts primes' "$work/state" || no 'the service cannot be used'
[ "$("$2" primes 1000 2>/dev/null)" = '168 primes below 1000' ] || no 'a wrong answer'
! "$1" primes >"$work/second.log" 2>&1 || no 'two services with one name'
grep -q 'another program offers primes' "$work/second.log" || no 'the second one does not say why'
"$2" primes 2000000 >"$work/client.log" 2>"$work/progress.log" & client=$!
until_says "$work/progress.log" '\.\.\. 50000'
kill -9 "$service"; wait "$service" 2>/dev/null || true
until_says "$work/progress.log" 'the service has gone'
start "$1" two
wait "$client" || no 'the client gave up'
[ "$(cat "$work/client.log")" = '148933 primes below 2000000' ] || no "$(cat "$work/client.log")"
"$2" primes 90000000 >/dev/null 2>"$work/progress2.log" & client=$!
until_says "$work/progress2.log" '\.\.\. 50000'
kill -TERM "$service"; wait "$service" || no 'the service did not end cleanly'; service=0
grep -q 'closed cleanly' "$work/two.log" || no 'the service did not end cleanly'
! wait "$client" || no 'a cancelled call was reported as done'
[ -z "$(find "$work/aios/services" -name '*.sock')" ] || no 'a socket is left'
echo 'SUITE=example_local_service ASSERTIONS=8 RESULT=PASS'
