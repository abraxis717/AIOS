#!/usr/bin/env bash
# Builds a bootable live image into $AIOS_OUT_DIR/image (or image-core, image-extended).
#
#   live_image.sh [--worktree] [--profile core|desktop|extended]
#
# core has text consoles and the runtime, desktop (the default) adds the desktop,
# extended adds less common hardware and more tools (archiso/packages).
# Builds the packages first if they are missing or of another state of the source.
# With --worktree the source is what is in the directory now, not the last commit.
# Everything happens in the isolated builder (builder.sh); the result is a file.
# Nothing here writes to a device; for that see tools/aios-usb-write.
# Needs about 12 GB in AIOS_BUILD_DIR while it runs, and 2 GB for the results.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/../../.." && pwd)
build_dir=${AIOS_BUILD_DIR:-$repo/build-arch}; out=${AIOS_OUT_DIR:-$build_dir/out}
option=() profile=desktop
while [ $# -gt 0 ]; do
    case "$1" in
        --worktree) option=(--worktree);;
        --profile) profile=${2:-}; shift;;
        *) profile=;;
    esac
    [[ "$profile" =~ ^(core|desktop|extended)$ ]] || { sed -n '2,14p' "$0"; exit 2; }
    shift
done
version=$(sed -n 's/^pkgver=//p' "$repo/distribution/arch/packages/aios-runtime/PKGBUILD")
if [ ${#option[@]} -gt 0 ] || ! grep -qx "commit $(git -C "$repo" rev-parse HEAD)" "$out/source/revision" 2>/dev/null ||
    ! grep -qx "state committed" "$out/source/revision" || ! ls "$out"/packages/aios-{live-profile-"$version",live-desktop-"$version",python-"$version",fvwm3}-*.zst >/dev/null 2>&1; then
    "$here/packages.sh" "${option[@]}"
fi
free=$(df -Pk "$build_dir" | awk 'NR==2 {print int($4 / 1048576)}')
[ "$free" -ge 12 ] || { echo "live_image: $free GB are free in $build_dir; 12 are needed" >&2; exit 1; }
exec "$here/builder.sh" run bash /aios/distribution/arch/scripts/image_build.sh "$version" "$profile"
