#!/usr/bin/env bash
# Removes a build directory made by builder.sh, after showing what it holds.
# Results are kept if they are elsewhere (AIOS_OUT_DIR); the repository always.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/../../.." && pwd)
build=$(realpath -m "${AIOS_BUILD_DIR:-$repo/build-arch}")
[ -d "$build" ] || { echo "$build does not exist"; exit 0; }
[ -d "$build/root.x86_64" ] || { echo "$build was not made by builder.sh; not touched" >&2; exit 1; }
case "$repo/" in "$build"/*) echo "$build contains the repository; not touched" >&2; exit 1;; esac
if grep -qF " $build/" /proc/self/mountinfo; then echo "something is still mounted below $build" >&2; exit 1; fi
du -sh "$build"/* 2>/dev/null
read -r -p "Delete all of $build? Type yes: " answer; [ "$answer" = yes ] || { echo "Kept."; exit 1; }
rm -rf --one-file-system -- "${build:?}"
