#!/usr/bin/env bash
# Everything, from the last commit: packages, desktop, both images, virtual machines.
#
#   qualify.sh [--no-image]
#
# Logs go to $AIOS_OUT_DIR/results, and receipt.json there says what came out
# (environment_receipt.py). Every stage runs even if an earlier one failed, as far as
# it can. The runtime's own matrix is separate: qualification/qualify.cmake.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/../../.." && pwd)
export AIOS_BUILD_DIR=${AIOS_BUILD_DIR:-$repo/build-arch}; out=${AIOS_OUT_DIR:-$AIOS_BUILD_DIR/out}
image=1; case "${1:-}" in "") ;; --no-image) image=0;; *) sed -n '2,10p' "$0"; exit 2;; esac
source_is() { [ "$(git -C "$repo" rev-parse HEAD)" = "$1" ] && [ -z "$(git -C "$repo" status --porcelain)" ]; }
head=$(git -C "$repo" rev-parse HEAD)
source_is "$head" || { echo "qualify: commit first; the source must be a commit" >&2; exit 1; }
results=$out/results
# Nothing of an earlier run may pass for this one.
for d in "$results" "$out"/desktop{,-soak} "$out"/{qemu,image}{,-core}; do mkdir -p "$d"; find "$d" -maxdepth 1 -type f -delete; done
bad=0
stage() {   # NAME COMMAND...
    local name=$1 status; shift
    "$@" >"$results/$name.log" 2>&1; status=$?
    echo "EXIT=$status" >>"$results/$name.log"
    grep -E '^(SUITE|SCENARIO)=|^built: |tests passed' "$results/$name.log"; echo "$name: exit $status"
    return $status
}
inside() { "$here/builder.sh" run "$@"; }
stage packages "$here/packages.sh" || bad=1
stage package_check inside bash /aios/distribution/arch/scripts/package_check.sh & one=$!
stage desktop "$here/desktop_check.sh" & two=$!
wait $one || bad=1; wait $two || bad=1
stage desktop_soak "$here/desktop_check.sh" --soak 120 || bad=1
if [ $image = 1 ]; then
    for profile in desktop core; do
        s=; [ $profile = desktop ] || s=-$profile
        stage "image$s" "$here/live_image.sh" --profile $profile || bad=1
        stage "image$s-check" inside python3 /aios/distribution/arch/scripts/image_check.py "/out/image$s" || bad=1
        stage "qemu$s" inside python3 /aios/distribution/arch/scripts/qemu_test.py --image "/out/image$s" || bad=1
    done
fi
# The tests are read from this directory while it all runs.
source_is "$head" || { echo "qualify: the source has changed in the meantime; no receipt" >&2; exit 1; }
python3 "$here/environment_receipt.py" "$out" "$results/receipt.json" || bad=1
exit $bad
