#!/usr/bin/env bash
# Inside the builder, as root: image_build.sh VERSION PROFILE. See live_image.sh.
set -euo pipefail
version=$1 kind=$2 work=/build/image scripts=/aios/distribution/arch/scripts
suffix=; [ "$kind" = desktop ] || suffix=-$kind
out=/out/image$suffix
declare -A source; while read -r k v; do source[$k]=$v; done </out/source/revision
export SOURCE_DATE_EPOCH=${source[epoch]} AIOS_VERSION=$version AIOS_IMAGE=aios$suffix
! grep -q " $work/" /proc/self/mounts || { echo "something is still mounted below $work" >&2; exit 1; }
rm -rf --one-file-system -- "${work:?}"
mkdir -p "$work/repo" "$out"
for name in aios-{runtime,runtime-devel,python,tools,desktop,live-profile,live-desktop,fvwm3}; do
    file=$(find /out/packages -maxdepth 1 -name "$name-[0-9]*.pkg.tar.zst"); [ -f "$file" ] || { echo "no package $name" >&2; exit 1; }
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
entries() { grep -hvE '^\s*(#|$)' "$@"; }
cd "$work/profile"
lists=(packages/core) leave=(exclude/unreachable exclude/optional)
case "$kind" in
    core) ;;
    desktop) lists+=(packages/desktop);;
    extended) lists+=(packages/desktop packages/extended); leave=(exclude/unreachable);;
    *) echo "no profile $kind" >&2; exit 1;;
esac
entries "${lists[@]}" >packages.x86_64
# pacman takes the last pattern that matches; a line may hold only so much.
{ echo; echo '[options]'; entries "${leave[@]}" | sed 's/^/NoExtract = /'; } >>pacman.conf
if [ "$kind" = core ]; then
    # Text consoles are all there is, so an entry for them says nothing new. The picture
    # stays the one of the firmware: there are no graphics firmware files in this image.
    rm efiboot/loader/entries/04-console.conf
    sed -i '/^LABEL console$/,/^APPEND/d; s/^Starts the desktop\./Starts text consoles; this image has no desktop./; s/^Factory settings, and a plain/A plain/; s/^MENU \(TITLE\|LABEL\) AIOS/& core/' syslinux/syslinux.cfg
    sed -i 's/^title    AIOS/& core/' efiboot/loader/entries/*.conf
    sed -i '/aios-session-start/d' airootfs/etc/motd
    export AIOS_KERNEL_WORDS=nomodeset
fi
rm -r packages exclude; cd /
iso=$out/$AIOS_IMAGE-$version-x86_64.iso
find "$out" -mindepth 1 -maxdepth 1 -type f -delete
began=$SECONDS
# mkarchiso gives the files of the ISO the time of the build, all else the time of the source.
# With one time for all, two builds of the same source and packages are the same, byte for byte.
mkdir "$work/bin"
printf '#!/bin/sh\nexec %s "$@" --set_all_file_dates "=%s"\n' "$(command -v xorriso)" "$SOURCE_DATE_EPOCH" >"$work/bin/xorriso"
chmod +x "$work/bin/xorriso"
if ! PATH=$work/bin:$PATH mkarchiso -v -w "$work/work" -o "$out" "$work/profile" >"$out/build.log" 2>&1; then
    tail -30 "$out/build.log" >&2; exit 1
fi
[ -f "$iso" ] || { echo "no image: $iso" >&2; exit 1; }
root=$work/work/x86_64/airootfs
python3 "$scripts/image_manifest.py" "$root" "$out" "$iso" "$work/profile.source" "$((SECONDS - began))" "$kind"
(cd "$out" && sha256sum -- * >SHA256SUMS)
rm -rf --one-file-system -- "${work:?}"
ls -l "$out"
