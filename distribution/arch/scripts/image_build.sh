#!/usr/bin/env bash
# Inside the builder, as root: image_build.sh VERSION. See live_image.sh.
set -euo pipefail
version=$1 work=/build/image out=/out/image scripts=/aios/distribution/arch/scripts
declare -A source; while read -r k v; do source[$k]=$v; done </out/source/revision
export SOURCE_DATE_EPOCH=${source[epoch]} AIOS_VERSION=$version
! mount | grep -q " on $work/" || { echo "something is still mounted below $work" >&2; exit 1; }
rm -rf --one-file-system -- "${work:?}"
mkdir -p "$work/repo" "$out"
for name in aios-runtime aios-tools aios-desktop aios-live-profile; do
    file=$(find /out/packages -maxdepth 1 -name "$name-$version-*.pkg.tar.zst"); [ -f "$file" ] || { echo "no package $name" >&2; exit 1; }
    cp "$file" "$work/repo/"
done
(cd /out/packages && sha256sum --quiet --ignore-missing -c SHA256SUMS)
repo-add -q "$work/repo/aios.db.tar.zst" "$work"/repo/*.pkg.tar.zst
# The local packages must not come from an earlier build in the shared cache.
find /var/cache/pacman/pkg -maxdepth 1 -name 'aios-*' -delete
# The profile of the same source as the packages, whatever the directory holds now.
tar -xzf "/out/source/aios-$version.tar.gz" -C "$work"
mv "$work/aios-$version/distribution/arch/archiso" "$work/profile"
cp -r "$work/profile" "$work/profile.source"
grep -vE '^\s*(#|$)' "$work/profile/packages.x86_64" >"$work/packages" && mv "$work/packages" "$work/profile/packages.x86_64"
iso=$out/aios-$version-x86_64.iso
find "$out" -mindepth 1 -maxdepth 1 -type f -delete
began=$SECONDS
if ! mkarchiso -v -w "$work/work" -o "$out" "$work/profile" >"$out/build.log" 2>&1; then
    tail -30 "$out/build.log" >&2; exit 1
fi
[ -f "$iso" ] || { echo "no image: $iso" >&2; exit 1; }
root=$work/work/x86_64/airootfs
python3 "$scripts/image_manifest.py" "$root" "$out" "$iso" "$work/profile.source" "$((SECONDS - began))"
(cd "$out" && sha256sum -- * >SHA256SUMS)
rm -rf --one-file-system -- "${work:?}"
ls -l "$out"
