#!/usr/bin/env bash
# Inside the builder, as root: package_build.sh NAME VERSION EPOCH. See packages.sh.
set -euo pipefail
name=$1 version=$2 epoch=$3
from=/aios/distribution/arch/packages/$name
[ -f "$from/PKGBUILD" ] || { echo "no package $name" >&2; exit 1; }
root=/build/clean/$name
. /aios/distribution/arch/scripts/root.sh
# What the PKGBUILD declares, except our own packages: building needs none of them.
mapfile -t declared < <(bash -c '. "$1"; printf "%s\n" "${depends[@]}" "${makedepends[@]}" "${checkdepends[@]}"' _ "$from/PKGBUILD" | grep -v '^aios-\|^$')
new_root "$root" base-devel "${declared[@]}"
trap 'leave_root "$root"' EXIT
useradd --root "$root" -m -u 1000 builder 2>/dev/null || true
work=$root/home/builder/$name
mkdir -p "$work" "$root/packages"
cp -r "$from/." "$work/"; cp "/out/source/aios-$version.tar.gz" "$work/"
# Sources of others are kept with the downloaded packages; makepkg checks their digests.
sources=/var/cache/pacman/pkg/sources; mkdir -p "$sources"
case "${AIOS_SNAPSHOT:-}" in local:*) cp -n "/var/cache/pacman/pkg/snapshots/${AIOS_SNAPSHOT#local:}"/sources/* "$sources/" || true;; esac
fetch() {
    local file=$1/${2##*/}
    [ -f "$file" ] || { curl -fsSL --retry 3 -o "$file.part$$" "$2" && mv "$file.part$$" "$file"; }
    cp "$file" "$3/"
}
export -f fetch
bash -c '. "$1"; printf "%s\n" "${source[@]}"' _ "$from/PKGBUILD" | { grep '^https://' || true; } |
    xargs -r -P 8 -I '{}' bash -euc 'fetch "$1" "$2" "$3"' _ "$sources" '{}' "$work"
chown -R 1000:1000 "$work" "$root/packages"
enter_root "$root"
in_root "$root" runuser -u builder -- env HOME=/home/builder PKGDEST=/packages SOURCE_DATE_EPOCH="$epoch" \
    PACKAGER="AIOS local build <none>" MAKEFLAGS="-j$(nproc)" bash -c "cd ~/$name && makepkg --nodeps --noconfirm --noprogressbar"
mkdir -p /out/packages
for p in "$root"/packages/*.pkg.tar.zst; do
    base=$(basename "$p"); stem=${base%-*-*-*}
    find /out/packages -maxdepth 1 -name "$stem-[0-9]*" -delete
    cp "$p" /out/packages/
done
in_root "$root" pacman -Q >"/out/packages/$name.build-environment"
