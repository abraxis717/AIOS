#!/usr/bin/env bash
# Builds a bootable live image into $AIOS_OUT_DIR/image (or image-core, image-extended).
#
#   live_image.sh [--worktree] [--profile core|desktop|extended] [--target-plan FILE] [--with-browser]
#
# core has text consoles and the runtime, desktop (the default) adds the desktop,
# extended adds less common hardware and more tools (archiso/packages).
# A target plan (distribution/deployment/target_plan.py) adds what one machine can use on
# top of its profile, and takes nothing away; the result is in image-target-DIGEST.
# --with-browser adds the optional engine for "aiosctl web" (aios-obscura) to a desktop image;
# the result is then in a directory with -browser at its end.
# Builds the packages first if they are missing or of another state of the source.
# With --worktree the source is what is in the directory now, not the last commit.
# Everything happens in the isolated builder (builder.sh); the result is a file.
# Nothing here writes to a device; for that see tools/aios-usb-write.
# Needs about 12 GB in AIOS_BUILD_DIR while it runs, and 2 GB for the results.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/../../.." && pwd)
build_dir=${AIOS_BUILD_DIR:-$repo/build-arch}; out=${AIOS_OUT_DIR:-$build_dir/out}
option=() profile= plan= browser=
while [ $# -gt 0 ]; do
    case "$1" in
        --worktree) option=(--worktree);;
        --profile) profile=${2:-none}; shift;;
        --with-browser) browser=aios-obscura;;
        --target-plan) plan=${2:-none}; shift;;
        *) profile=none;;
    esac
    [[ "$profile" =~ ^(|core|desktop|extended)$ ]] || { sed -n '2,18p' "$0"; exit 2; }
    shift
done
name=
if [ -n "$plan" ]; then
    # Before anything is built or written: whether it is one, and what it is for.
    python3 -B "$repo/distribution/deployment/target_plan.py" verify "$plan"
    read -r mode wanted digest < <(python3 -c 'import json, sys; p = json.load(open(sys.argv[1])); print(p["mode"], p["profile"], p["digest"])' "$plan")
    [ -z "$profile" ] || [ "$profile" = "$wanted" ] || { echo "live_image: the plan is for the $wanted image, not for $profile" >&2; exit 1; }
    profile=$wanted
    if [ "$mode" = target ]; then
        name=plan-${digest:0:12}.json
        mkdir -p "$out/target"; cp -- "$plan" "$out/target/$name"
    fi
fi
profile=${profile:-desktop}
[ -z "$browser" ] || [ "$profile" != core ] || { echo "live_image: the core image has no session keeper to use a browser engine" >&2; exit 1; }
version=$(sed -n 's/^pkgver=//p' "$repo/distribution/arch/packages/aios-runtime/PKGBUILD")
if [ ${#option[@]} -gt 0 ] || ! grep -qx "commit $(git -C "$repo" rev-parse HEAD)" "$out/source/revision" 2>/dev/null ||
    ! grep -qx "state committed" "$out/source/revision" || ! (cd "$out/packages" && sha256sum --quiet -c SHA256SUMS) >/dev/null 2>&1; then
    "$here/packages.sh" "${option[@]}"
fi
[ -z "$browser" ] || [ -n "$(find "$out/packages" -maxdepth 1 -name "$browser-[0-9]*.pkg.tar.zst")" ] || "$here/packages.sh" "${option[@]}" "$browser"
free=$(df -Pk "$build_dir" | awk 'NR==2 {print int($4 / 1048576)}')
[ "$free" -ge 12 ] || { echo "live_image: $free GB are free in $build_dir; 12 are needed" >&2; exit 1; }
exec "$here/builder.sh" run bash /aios/distribution/arch/scripts/image_build.sh "$version" "$profile" "$name" "$browser"
