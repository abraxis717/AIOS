#!/usr/bin/env bash
# Builds the Arch packages from this repository into $AIOS_OUT_DIR/packages.
#
#   packages.sh [--worktree] [--check] [PACKAGE...]
#
# The source is the committed HEAD, or with --worktree what is in the directory
# now. Each package is built by an unprivileged user in a fresh root that holds
# only base-devel and what the PKGBUILD declares, inside the isolated builder.
# --check then installs, uses and removes them in another root (package_check.sh).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/../../.." && pwd)
builder=$here/builder.sh
build_dir=${AIOS_BUILD_DIR:-$repo/build-arch}; out=${AIOS_OUT_DIR:-$build_dir/out}
worktree=0 check=0 names=()
for a in "$@"; do case "$a" in --worktree) worktree=1;; --check) check=1;; -*) sed -n '2,11p' "$0"; exit 2;; *) names+=("$a");; esac; done
[ ${#names[@]} -gt 0 ] || names=(aios-runtime aios-desktop aios-live-profile aios-fvwm3)
mkdir -p "$out/packages" "$out/source"
rm -f -- "$out/packages/SHA256SUMS"      # there again only when all are of this source
version=$(sed -n 's/^pkgver=//p' "$repo/distribution/arch/packages/aios-runtime/PKGBUILD")
commit=$(git -C "$repo" rev-parse HEAD); tree=$commit; state=committed
if [ $worktree = 1 ]; then
    index=$(mktemp); trap 'rm -f -- "$index"' EXIT
    cp "$(git -C "$repo" rev-parse --absolute-git-dir)/index" "$index"
    GIT_INDEX_FILE=$index git -C "$repo" add -A
    tree=$(GIT_INDEX_FILE=$index git -C "$repo" write-tree)
    [ "$tree" = "$(git -C "$repo" rev-parse 'HEAD^{tree}')" ] || state="worktree on top of"
fi
epoch=$(git -C "$repo" log -1 --format=%ct "$commit")
archive=$out/source/aios-$version.tar.gz
git -C "$repo" archive --format=tar --mtime="@$epoch" --prefix="aios-$version/" "$tree" | gzip -n >"$archive"
printf 'commit %s\nstate %s\ntree %s\nepoch %s\narchive_sha256 %s\n' "$commit" "$state" \
    "$(git -C "$repo" rev-parse "$tree^{tree}")" "$epoch" "$(sha256sum "$archive" | cut -d' ' -f1)" >"$out/source/revision"
# None needs another to be built, and each has a root of its own. The runtime comes
# first and alone, because its live suites measure this computer and need it quiet.
logs=$out/packages/logs; mkdir -p "$logs"; failed=0
make_one() { "$builder" run bash /aios/distribution/arch/scripts/package_build.sh "$1" "$version" "$epoch" >"$logs/$1.log" 2>&1; }
report() {   # NAME STATUS
    if [ "$2" = 0 ]; then echo "built: $1"; grep -E '^SUITE=|tests passed' "$logs/$1.log" || true
    else
        echo "FAILED: $1, see $logs/$1.log" >&2; failed=1
        # What a failed test said stands where it ran, not at the end.
        awk '/^ *[0-9]+\/[0-9]+ Test/{said=/\*\*\*/} /^ +Start +[0-9]+:/{next} said' "$logs/$1.log" | tail -60 >&2
        tail -30 "$logs/$1.log" >&2
    fi
}
jobs=() others=()
for name in "${names[@]}"; do
    if [ "$name" = aios-runtime ]; then make_one "$name" && report "$name" 0 || report "$name" 1; else others+=("$name"); fi
done
for name in "${others[@]}"; do make_one "$name" & jobs+=($!); done
for i in "${!others[@]}"; do wait "${jobs[$i]}" && report "${others[$i]}" 0 || report "${others[$i]}" 1; done
[ $failed = 0 ] || exit 1
(cd "$out/packages" && sha256sum -- *.pkg.tar.zst >SHA256SUMS)
if [ $check = 1 ]; then "$builder" run bash /aios/distribution/arch/scripts/package_check.sh "${names[@]}"; fi
