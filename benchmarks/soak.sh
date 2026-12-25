#!/usr/bin/env bash
# Sustained use of the runtime (benchmarks/soak.c), plain and under both sanitizers, and
# then of the external fixture (qualification/external), which uses it as an application
# does; one after the other. Needs CMake and a C compiler; no privileges, no network.
#
#   benchmarks/soak.sh short|extended|8h|24h|SECONDS [OUTPUT DIRECTORY]
#
#   short      1 minute   what CI does
#   extended  30 minutes  during development
#   8h, 24h               on the machine that is to be qualified
#
# Two fifths of the time run the optimized build, one fifth each the sanitizers and the
# fixture. The time is a limit as well as an aim, and so is a number of operations. Ctrl+C ends it;
# nothing stays behind but the output directory (default: build-soak/results), with every
# log, a report per arm and summary.json: what really ran, for how long, on what.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
case "${1:-}" in
short) total=60 ;; extended) total=1800 ;; 8h) total=28800 ;; 24h) total=86400 ;;
''|*[!0-9]*) sed -n '2,19s/^# \{0,1\}//p' "$0" >&2; exit 2 ;;
*) total=$1 ;;
esac
[ "$total" -ge 15 ] && [ "$total" -le 604800 ] || { echo "between 15 seconds and 7 days" >&2; exit 2; }
build=${AIOS_SOAK_BUILD:-$root/build-soak}; out=${2:-$build/results}
mkdir -p "$out"; rm -f "$out"/{release,asan,tsan,outside}.{json,log} "$out/summary.json"
child=; stopped=0
trap 'stopped=1; [ -z "$child" ] || kill "$child" 2>/dev/null || true' INT TERM      # it ends in order
common=(-S "$root" -DBUILD_TESTING=ON)
cmake "${common[@]}" -B "$build/release" -DCMAKE_BUILD_TYPE=Release >"$out/build.log"
cmake "${common[@]}" -B "$build/asan" -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all" >>"$out/build.log"
cmake "${common[@]}" -B "$build/tsan" -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="-O1 -g -fsanitize=thread" >>"$out/build.log"
for arm in release asan tsan; do
    [ $stopped = 0 ] || exit 130
    targets=aios_soak; [ $arm != release ] || targets="aios_soak external_fixture"
    # shellcheck disable=SC2086
    cmake --build "$build/$arm" --target $targets --parallel >>"$out/build.log" 2>&1 || { tail -20 "$out/build.log" >&2; exit 1; }
done
status=0; began=$(date -u +%FT%TZ)
for arm in release asan tsan outside; do
    seconds=$((total / 5)); [ $arm != release ] || seconds=$((total * 2 / 5))
    command=("$build/$arm/aios_soak" seconds $seconds operations 100000000000 contexts 256 seed "${AIOS_SOAK_SEED:-1}" report "$out/$arm.json")
    [ $arm != outside ] || command=("$build/release/external_fixture" --seconds $seconds --report "$out/$arm.json" soak)
    timeout --kill-after=30 $((seconds + 600)) "${command[@]}" >"$out/$arm.log" 2>&1 & child=$!
    wait $child && result=PASS || result=FAIL
    if [ $stopped = 1 ]; then wait $child && result=INTERRUPTED || result=FAIL; fi     # the first wait ended with the signal
    [ $result = PASS ] || status=1
    child=; echo "$arm $result $(tail -1 "$out/$arm.log")" | tee -a "$out/arms"
    [ $stopped = 0 ] || break
done
{
    printf '{"began": "%s", "ended": "%s", "planned_seconds": %s,\n' "$began" "$(date -u +%FT%TZ)" "$total"
    printf ' "commit": "%s", "modified": %s,\n' "$(git -C "$root" rev-parse HEAD 2>/dev/null || echo unknown)" "$([ -z "$(git -C "$root" status --porcelain 2>/dev/null)" ] && echo false || echo true)"
    printf ' "system": "%s", "processors": %s, "compiler": "%s",\n "arms": {' "$(uname -srm)" "$(getconf _NPROCESSORS_ONLN)" "$(cc --version | head -1 | tr -d '"')"
    comma=; while read -r arm result _; do printf '%s\n  "%s": {"result": "%s", "report": ' "$comma" "$arm" "$result"; if [ -s "$out/$arm.json" ]; then cat "$out/$arm.json"; else echo null; fi; printf '}'; comma=,; done <"$out/arms"
    printf '}}\n'
} >"$out/summary.json"
rm -f "$out/arms"
echo "$out/summary.json"
exit $status
