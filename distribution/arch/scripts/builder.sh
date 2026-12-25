#!/usr/bin/env bash
# An isolated Arch Linux root in which packages and images are built and tested.
#
#   builder.sh create              download, verify and unpack the Arch bootstrap,
#                                  then install the build tools into it
#   builder.sh run COMMAND...      run a command inside, as root of that root
#   builder.sh as-builder CMD...   the same as an ordinary user (makepkg wants that)
#   builder.sh shell               look around
#   builder.sh path                print where it is
#
# Works on any Linux with root rights, tar, curl and zstd. Nothing is installed or
# changed on the host: everything happens under AIOS_BUILD_DIR, in private mount,
# process and IPC name spaces that disappear with the command. Inside,
#   /aios   the repository, read-only
#   /out    AIOS_OUT_DIR, for results
#   /dev    a minimal device directory without any disk of the host
#   /tmp    empty, and gone afterwards
#
# AIOS_BUILD_DIR   default <repository>/build-arch    (needs about 10 GB)
# AIOS_CACHE_DIR   default $AIOS_BUILD_DIR/cache      downloaded packages
# AIOS_OUT_DIR     default $AIOS_BUILD_DIR/out        (an image needs about 8 GB more)
# AIOS_MIRROR      default https://geo.mirror.pkgbuild.com
# AIOS_SNAPSHOT    use fixed package versions, so that a later build sees the same:
#                  local:NAME, saved before by snapshot.sh, which needs no network, or
#                  YYYY/MM/DD, that day of archive.archlinux.org
# AIOS_BUILDER_TOOLS  "packages": without what images and virtual machines need
# AIOS_EXTRA_CA    a PEM file to trust inside the builder, for networks that
#                  inspect TLS. It never reaches a package or an image
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); repo=$(cd "$here/../../.." && pwd)
build=$(realpath -m "${AIOS_BUILD_DIR:-$repo/build-arch}")
cache=$(realpath -m "${AIOS_CACHE_DIR:-$build/cache}"); out=$(realpath -m "${AIOS_OUT_DIR:-$build/out}")
mirror=${AIOS_MIRROR:-https://geo.mirror.pkgbuild.com}
root=$build/root.x86_64
tools=(base-devel cmake ninja git python qt6-base)
[ "${AIOS_BUILDER_TOOLS:-all}" = packages ] || tools+=(archiso qemu-system-x86 qemu-hw-display-virtio-gpu qemu-hw-display-virtio-vga qemu-img edk2-ovmf dosfstools)
die() { echo "builder: $*" >&2; exit 1; }

case "${AIOS_SNAPSHOT:-}" in
    "") ;;
    local:*) saved=$cache/snapshots/${AIOS_SNAPSHOT#local:}
        [[ "${AIOS_SNAPSHOT#local:}" =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ ]] && [ -f "$saved/MANIFEST" ] || die "there is no snapshot ${AIOS_SNAPSHOT#local:} in $cache/snapshots"
        mirror=file://$saved;;
    [0-9][0-9][0-9][0-9]/[0-9][0-9]/[0-9][0-9]) ;;
    *) die "AIOS_SNAPSHOT is local:NAME or YYYY/MM/DD";;
esac
servers() {
    case "${AIOS_SNAPSHOT:-}" in
        "") printf 'Server = %s/$repo/os/$arch\n' "$mirror";;
        local:*) printf 'Server = file:///var/cache/pacman/pkg/snapshots/%s/$repo/os/$arch\n' "${AIOS_SNAPSHOT#local:}";;
        *) printf 'Server = https://archive.archlinux.org/repos/%s/$repo/os/$arch\n' "$AIOS_SNAPSHOT";;
    esac
}
enter() {   # uid:gid command...
    local who=$1; shift
    [ -x "$root/usr/bin/bash" ] || die "no builder in $build; run: $0 create"
    mkdir -p "$cache" "$out"
    # What was asked for now, not when the builder was made.
    servers >"$root/etc/pacman.d/mirrorlist.$$" && mv "$root/etc/pacman.d/mirrorlist.$$" "$root/etc/pacman.d/mirrorlist"
    export AIOS_ENTER_ROOT=$root AIOS_ENTER_REPO=$repo AIOS_ENTER_OUT=$out AIOS_ENTER_CACHE=$cache AIOS_ENTER_WHO=$who
    unshare --mount --pid --ipc --uts --fork --kill-child -- bash -euc '
        r=$AIOS_ENTER_ROOT
        mount --make-rprivate /
        mount --bind "$r" "$r"
        mount -t proc proc "$r/proc"
        mount -t sysfs -o ro sysfs "$r/sys"
        mount -t tmpfs -o mode=755,nosuid tmpfs "$r/dev"
        for d in null:1:3 zero:1:5 full:1:7 random:1:8 urandom:1:9 tty:5:0; do
            IFS=: read -r n a b <<<"$d"; mknod -m 666 "$r/dev/$n" c "$a" "$b"
        done
        [ ! -c /dev/kvm ] || { touch "$r/dev/kvm"; mount --bind /dev/kvm "$r/dev/kvm"; }
        ln -s /proc/self/fd "$r/dev/fd"; ln -s fd/0 "$r/dev/stdin"
        ln -s fd/1 "$r/dev/stdout"; ln -s fd/2 "$r/dev/stderr"
        mkdir -p "$r/dev/shm" "$r/dev/pts" "$r/aios" "$r/out" "$r/var/cache/pacman/pkg"
        mount -t tmpfs -o mode=1777 tmpfs "$r/dev/shm"
        mount -t devpts -o newinstance,ptmxmode=666,mode=620 devpts "$r/dev/pts"; ln -s pts/ptmx "$r/dev/ptmx"
        mount -t tmpfs -o mode=755 tmpfs "$r/run"
        mount -t tmpfs -o mode=1777 tmpfs "$r/tmp"
        mount --bind "$AIOS_ENTER_REPO" "$r/aios"; mount -o remount,bind,ro "$r/aios"
        mount --bind "$AIOS_ENTER_OUT" "$r/out"
        mount --bind "$AIOS_ENTER_CACHE" "$r/var/cache/pacman/pkg"
        cat /etc/resolv.conf > "$r/etc/resolv.conf" 2>/dev/null || true
        hostname aios-builder
        keep=()
        for v in http_proxy https_proxy no_proxy HTTPS_PROXY HTTP_PROXY NO_PROXY SOURCE_DATE_EPOCH TERM \
                 $(compgen -e AIOS_ | grep -v ^AIOS_ENTER_ || true); do
            [ -z "${!v+x}" ] || keep+=("$v=${!v}")
        done
        cd /
        exec chroot --userspec="$AIOS_ENTER_WHO" "$r" /usr/bin/env -i "${keep[@]}" LANG=C.UTF-8 \
            PATH=/usr/local/bin:/usr/bin:/usr/bin/core_perl \
            HOME="$([ "$AIOS_ENTER_WHO" = 0:0 ] && echo /root || echo /home/builder)" "$@"
    ' bash "$@"
}
create() {
    [ "$(id -u)" = 0 ] || die "needs root, for its private mounts"
    for t in curl tar unshare sha256sum; do command -v "$t" >/dev/null || die "$t is missing"; done
    mkdir -p "$build" "$cache" "$out"
    [ -z "${saved:-}" ] || "$here/snapshot.sh" verify "${AIOS_SNAPSHOT#local:}"
    if [ ! -x "$root/usr/bin/bash" ]; then
        command -v zstd >/dev/null || die "zstd is missing"
        local file=archlinux-bootstrap-x86_64.tar.zst
        curl -fL --retry 3 -o "$build/$file" "$mirror/iso/latest/$file"
        curl -fsSL --retry 3 -o "$build/$file.sig" "$mirror/iso/latest/$file.sig"
        curl -fsSL --retry 3 "$mirror/iso/latest/sha256sums.txt" | grep " $file\$" |
            (cd "$build" && sha256sum -c -) || die "the bootstrap does not match its checksum"
        tar --zstd -xf "$build/$file" -C "$build" --numeric-owner --warning=no-unknown-keyword
    fi
    # pacman's own sandbox needs kernel features that are often missing in containers.
    grep -q ^DisableSandbox "$root/etc/pacman.conf" || sed -i 's/^\[options\]/[options]\nDisableSandbox/' "$root/etc/pacman.conf"
    sed -i 's/^#\?ParallelDownloads.*/ParallelDownloads = 8/' "$root/etc/pacman.conf"
    if [ -n "${AIOS_EXTRA_CA:-}" ]; then
        cp "$AIOS_EXTRA_CA" "$root/etc/ca-certificates/trust-source/anchors/aios-builder-extra.pem"
        enter 0:0 update-ca-trust
    fi
    enter 0:0 bash -euc 'pacman-key --init; pacman-key --populate archlinux' >/dev/null 2>&1
    if [ -f "$build/archlinux-bootstrap-x86_64.tar.zst.sig" ]; then
        # Signed with a key that the unpacked keyring knows.
        cp "$build"/archlinux-bootstrap-x86_64.tar.zst{,.sig} "$out/"
        enter 0:0 pacman-key --verify /out/archlinux-bootstrap-x86_64.tar.zst.sig || die "bad signature on the bootstrap"
        rm -f "$out"/archlinux-bootstrap-x86_64.tar.zst{,.sig}
    fi
    enter 0:0 pacman -Syu --noconfirm --needed "${tools[@]}"
    enter 0:0 bash -euc 'id builder >/dev/null 2>&1 || useradd -m -u 1000 builder; git config --system --replace-all safe.directory "*"'
    echo "builder ready: $root"
}
case "${1:-}" in
    create) create;;
    run) shift; enter 0:0 "$@";;
    as-builder) shift; enter 1000:1000 "$@";;
    shell) enter 0:0 bash -l;;
    path) echo "$root";;
    *) sed -n '2,29s/^# \{0,1\}//p' "$0"; exit 2;;
esac
