#!/usr/bin/env bash
# Builds the bootable live image into $AIOS_OUT_DIR/image.
#
#   live_image.sh [--worktree]
#
# Builds the packages first if they are missing or of another state of the source.
# With --worktree the source is what is in the directory now, not the last commit.
# Everything happens in the isolated builder (builder.sh); the result is a file.
# Nothing here writes to a device; for that see tools/aios-usb-write.
# Needs about 12 GB in AIOS_BUILD_DIR while it runs, and 2 GB for the results.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/../../.." && pwd)
build_dir=${AIOS_BUILD_DIR:-$repo/build-arch}; out=${AIOS_OUT_DIR:-$build_dir/out}
option=(); case "${1:-}" in "") ;; --worktree) option=(--worktree);; *) sed -n '2,12p' "$0"; exit 2;; esac
version=$(sed -n 's/^pkgver=//p' "$repo/distribution/arch/packages/aios-runtime/PKGBUILD")
if [ ${#option[@]} -gt 0 ] || ! grep -qx "commit $(git -C "$repo" rev-parse HEAD)" "$out/source/revision" 2>/dev/null ||
    ! grep -qx "state committed" "$out/source/revision" || ! ls "$out"/packages/aios-live-profile-"$version"-*.zst >/dev/null 2>&1; then
    "$here/packages.sh" "${option[@]}"
fi
free=$(df -Pk "$build_dir" | awk 'NR==2 {print int($4 / 1048576)}')
[ "$free" -ge 12 ] || { echo "live_image: $free GB are free in $build_dir; 12 are needed" >&2; exit 1; }
exec "$here/builder.sh" run bash /aios/distribution/arch/scripts/image_build.sh "$version"
