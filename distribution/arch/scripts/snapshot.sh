#!/usr/bin/env bash
# Keeps everything that packages, images and tests are built from, so that they can be
# built again with exactly the same versions, without a network.
#
#   snapshot.sh save NAME      take the versions that the mirror has now
#   snapshot.sh verify NAME    compare every file with the manifest
#   snapshot.sh list
#
# Afterwards AIOS_SNAPSHOT=local:NAME makes the builder and all scripts use it, and
# nothing else. It is one directory, $AIOS_CACHE_DIR/snapshots/NAME, about 3 GB, laid out
# like a mirror; its MANIFEST has the SHA-256 of each file. Packages also keep the
# signatures of Arch, which pacman checks as usual. It is for you, not for publishing.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/../../.." && pwd)
build=${AIOS_BUILD_DIR:-$repo/build-arch}; cache=${AIOS_CACHE_DIR:-$build/cache}
name=${2:-}
if [ "${AIOS_INSIDE:-}" != 1 ]; then
    case "${1:-}/$name" in
        list/) for d in "$cache"/snapshots/*/MANIFEST; do [ ! -f "$d" ] || echo "$(basename "$(dirname "$d")"): $(grep -c . "$d") files"; done; exit 0;;
        save/*|verify/*) [[ "$name" =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ ]] || { echo "snapshot: a name of letters, digits, points and dashes" >&2; exit 2; };;
        *) sed -n '2,14s/^# \{0,1\}//p' "$0"; exit 2;;
    esac
    target=$cache/snapshots/$name
    if [ "$1" = verify ]; then
        [ -f "$target/MANIFEST" ] || { echo "snapshot: there is no $name" >&2; exit 1; }
        (cd "$target" && sha256sum --quiet -c MANIFEST) || { echo "snapshot: $name is damaged" >&2; exit 1; }
        echo "snapshot $name: $(grep -c . "$target/MANIFEST") files as saved"; exit 0
    fi
    [ -z "${AIOS_SNAPSHOT:-}" ] || { echo "snapshot: AIOS_SNAPSHOT is set; a snapshot is taken from a mirror" >&2; exit 1; }
    [ ! -e "$target" ] || { echo "snapshot: $name exists" >&2; exit 1; }
    mkdir -p "$target.part/iso/latest"
    # The root that the builder was made of comes first.
    file=archlinux-bootstrap-x86_64.tar.zst
    ln -f "$build/$file" "$build/$file.sig" "$target.part/iso/latest/" 2>/dev/null || cp "$build/$file" "$build/$file.sig" "$target.part/iso/latest/"
    (cd "$target.part/iso/latest" && sha256sum "$file" >sha256sums.txt)
    "$here/builder.sh" run env AIOS_INSIDE=1 bash /aios/distribution/arch/scripts/snapshot.sh save "$name"
    mv "$target.part" "$target"
    exec "$0" verify "$name"
fi
target=/var/cache/pacman/pkg/snapshots/$name.part
cd /aios/distribution/arch
# What the scripts install: the builder's tools, what packages declare, all images, and
# the roots of the tests.
{
    sed -n 's/^tools=(\(.*\))$/\1/p; s/.*|| tools+=(\(.*\))$/\1/p' scripts/builder.sh | tr ' ' '\n'
    for f in packages/*/PKGBUILD; do bash -c '. "$1"; printf "%s\n" "${depends[@]}" "${makedepends[@]}" "${checkdepends[@]}"; for f in $(compgen -A function package_); do
        declare -f $f | sed -n "s/^ *depends=(\(.*\));*$/\1/p" | tr " " "\n" | tr -d "\"'"'"'"; done' _ "$f"; done
    grep -hvE '^\s*(#|$)' archiso/packages/*
    sed -n 's/^new_root "$root" //p' scripts/package_check.sh scripts/desktop_check.sh | tr ' ' '\n'
    echo base
} | sed 's/[<>=].*//' | grep -vE '^$|^aios-|^fvwm3$|[$]' | sort -u >/tmp/wanted
wc -l </tmp/wanted | sed 's/$/ packages named/'
mkdir -p /tmp/db "$target"
got() { pacman --dbpath /tmp/db --cachedir /var/cache/pacman/pkg --noconfirm "$@"; }
got -Sy >/dev/null
xargs -a /tmp/wanted pacman --dbpath /tmp/db --cachedir /var/cache/pacman/pkg --noconfirm --noprogressbar -Sw >/tmp/get.log 2>&1 || { tail -20 /tmp/get.log >&2; exit 1; }
xargs -a /tmp/wanted pacman --dbpath /tmp/db -Sp --print-format '%r %f' >/tmp/files
while read -r from file; do
    d=$target/$from/os/x86_64; mkdir -p "$d"
    for f in "$file" "$file.sig"; do ln "/var/cache/pacman/pkg/$f" "$d/$f"; done
done </tmp/files
for from in core extra; do cp /tmp/db/sync/$from.db "$target/$from/os/x86_64/"; done
[ ! -d /var/cache/pacman/pkg/sources ] || cp -rl /var/cache/pacman/pkg/sources "$target/sources"
cp /tmp/wanted "$target/NAMED"
# The digests that the databases of Arch give, for those files.
python3 - "$target" <<'P'
import hashlib, pathlib, sys, tarfile
top, bad, n = pathlib.Path(sys.argv[1]), 0, 0
for repo in ('core', 'extra'):
    known = {}
    with tarfile.open(top / repo / 'os/x86_64' / (repo + '.db')) as t:
        for m in t:
            if m.name.endswith('/desc'):
                f = t.extractfile(m).read().decode().split('\n')
                known[f[f.index('%FILENAME%') + 1]] = f[f.index('%SHA256SUM%') + 1]
    for p in (top / repo / 'os/x86_64').glob('*.pkg.tar.zst'):
        n += 1
        if hashlib.sha256(p.read_bytes()).hexdigest() != known.get(p.name): bad += 1; print('not what the database says:', p.name)
print(f'{n} packages, {bad} that differ from the databases')
sys.exit(bool(bad or not n))
P
(cd "$target" && find . -type f ! -name MANIFEST -printf '%P\n' | LC_ALL=C sort | xargs -d '\n' sha256sum >MANIFEST)
