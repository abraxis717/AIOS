# Sourced inside the builder: throw-away Arch roots below /build.
new_root() {   # DIRECTORY PACKAGE...
    local root=${1:?}; shift
    case "$root" in /build/*/*) ;; *) echo "refusing root $root" >&2; return 1;; esac
    leave_root "$root"
    if [ -d "$root" ]; then
        ! grep -q " $root" /proc/self/mounts || { echo "$root is still mounted" >&2; return 1; }
        rm -rf --one-file-system -- "${root:?}"
    fi
    mkdir -p "$root/var/lib/pacman" "$root/etc/pacman.d"
    cp /etc/pacman.d/mirrorlist "$root/etc/pacman.d/"
    pacman --root "$root" --cachedir /var/cache/pacman/pkg -Sy --noconfirm --noprogressbar --needed "$@" >"/tmp/$(basename "$root").log" 2>&1 ||
        { tail -20 "/tmp/$(basename "$root").log" >&2; return 1; }
    cp /etc/pacman.conf "$root/etc/pacman.conf"; cp /etc/pacman.d/mirrorlist "$root/etc/pacman.d/mirrorlist"
}
# pacman wants / to be a mount point.
enter_root() { mountpoint -q "$1" || mount --bind "$1" "$1"; mountpoint -q "$1/proc" || mount -t proc proc "$1/proc"; mount --bind /dev "$1/dev"; mount -t tmpfs tmpfs "$1/run"; }
leave_root() { local m; for m in /run /dev /proc ""; do ! mountpoint -q "$1$m" 2>/dev/null || umount "$1$m"; done; }
in_root() { local root=$1; shift; chroot "$root" "$@"; }
