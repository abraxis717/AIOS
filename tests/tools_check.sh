#!/usr/bin/env bash
# aios-usb-write against a made-up machine, aios-persist on a directory, aios-run's
# command line. Nothing here touches a real device: the tools are told to look at
# directories and files below the given work directory.
set -euo pipefail
tools=$(cd "$(dirname "$0")/../tools" && pwd)
work=${1:?usage: tools_check.sh WORKDIR}
mkdir -p "$work"; work=$(mktemp -d "$work/run.XXXXXX")
n=0
expect() {   # code pattern command...   (stdin is passed on)
    local code=$1 pattern=$2 out rc=0; shift 2
    out=$("$@" 2>&1) || rc=$?
    if [ $rc != "$code" ] || ! grep -Eq -- "$pattern" <<<"$out"; then
        printf 'FAIL: %s\n exit %s, wanted %s and /%s/\n%s\n' "$*" $rc "$code" "$pattern" "$out" >&2; exit 1; fi
    n=$((n+1))
}
# --- a machine: sda internal with the system on LUKS, sdb the live USB stick, sdc a
# free USB stick, sdd one with a mounted partition, sde an empty card reader,
# sdf write-protected, sdg with swap, sdh held by another device.
m=$work/machine; mkdir -p "$m/sys/class/block" "$m/sys/dev/block" "$m/proc/self" "$m/dev"
disk() {   # name bus number sectors removable
    local d=$m/sys/devices/$2/block/$1
    mkdir -p "$d/device" "$d/holders" "$d/slaves"
    echo "$3" >"$d/dev"; echo "$4" >"$d/size"; echo "$5" >"$d/removable"; echo 0 >"$d/ro"
    echo "Maker   " >"$d/device/vendor"; echo "Stick $1" >"$d/device/model"
    ln -s "$d" "$m/sys/class/block/$1"; ln -s "$d" "$m/sys/dev/block/$3"; : >"$m/dev/$1"
}
part() {   # disk name number
    local d; d=$(realpath "$m/sys/class/block/$1")/$2; mkdir -p "$d/holders" "$d/slaves"
    echo 1 >"$d/partition"; echo "$3" >"$d/dev"; echo 2048 >"$d/size"
    ln -s "$d" "$m/sys/class/block/$2"; ln -s "$d" "$m/sys/dev/block/$3"
}
disk sda pci/ata1 8:0 1000000 0; part sda sda1 8:1; part sda sda2 8:2
disk sdb pci/usb1/1-1 8:16 100000 1; part sdb sdb1 8:17
disk sdc pci/usb1/1-2 8:32 4096 1; part sdc sdc1 8:33
disk sdd pci/usb1/1-3 8:48 4096 1; part sdd sdd1 8:49
disk sde pci/usb1/1-4 8:64 0 1
disk sdf pci/usb1/1-5 8:80 4096 1; echo 1 >"$m/sys/class/block/sdf/ro"
disk sdg pci/usb1/1-6 8:96 4096 0; part sdg sdg1 8:97
disk sdh pci/usb1/1-7 8:112 4096 1; part sdh sdh1 8:113
disk sdi pci/ata2 8:128 4096 0
mkdir -p "$m/sys/devices/virtual/block/dm-0/slaves" "$m/sys/class/block/sdh1/holders/dm-1"
echo 254:0 >"$m/sys/devices/virtual/block/dm-0/dev"
ln -s "$m/sys/devices/virtual/block/dm-0" "$m/sys/class/block/dm-0"; ln -s "$m/sys/devices/virtual/block/dm-0" "$m/sys/dev/block/254:0"
ln -s "$m/sys/class/block/sda2" "$m/sys/devices/virtual/block/dm-0/slaves/sda2"
cat >"$m/proc/self/mountinfo" <<'I'
21 1 254:0 / / rw,relatime shared:1 - ext4 /dev/mapper/root rw
22 21 8:17 / /run/archiso/bootmnt ro - iso9660 /dev/sdb1 ro
23 21 8:49 / /run/media/x/STICK rw - vfat /dev/sdd1 rw
24 21 0:5 / /proc rw - proc proc rw
I
printf 'Filename Type Size\n%s/dev/sdg1 partition 1 0 -2\n' "$m" >"$m/proc/swaps"
truncate -s 2M "$m/dev/sdc"; printf 'previous contents' | dd of="$m/dev/sdc" conv=notrunc status=none
export AIOS_USB_SYSFS=$m/sys AIOS_USB_PROC=$m/proc AIOS_USB_DEV=$m/dev
w=$tools/aios-usb-write
head -c 1000000 /dev/urandom >"$work/image"; head -c 3000000 /dev/zero >"$work/large"; : >"$work/empty"
expect 2 'usage' "$w"
expect 2 'usage' "$w" "$work/image"
for d in sda dm-0; do expect 1 "refused.*(carries the running system|not a physical disk)" "$w" --check "$m/dev/$d"; done
expect 1 'sda carries the running system' "$w" --check sda
expect 1 'sdb carries the running system' "$w" --check sdb
expect 1 'is a partition; name the whole disk, .*/sdc' "$w" --check sdc1
expect 1 'sdd1 is mounted on /run/media/x/STICK' "$w" --check sdd
expect 1 'no medium' "$w" --check sde
expect 1 'write-protected' "$w" --check sdf
expect 1 'sdg1 is in use as swap' "$w" --check sdg
expect 1 'in use by dm-1' "$w" --check sdh
expect 1 'neither USB nor removable' "$w" --check sdi
expect 1 'not a block device' "$w" --check sdz
expect 1 'not a block device' "$w" --check ""
expect 1 'not a name' "$w" --check ../x
expect 0 'sdc +2\.1 MB +Maker Stick sdc +USB, removable' "$w" --list
[ "$("$w" --list | wc -l)" = 1 ]; n=$((n+1))
expect 0 'would be accepted. Nothing was written' "$w" --check "$m/dev/sdc"
before=$(sha256sum <"$m/dev/sdc")
expect 1 'cannot read' "$w" "$work/none" sdc
expect 1 'is empty' "$w" "$work/empty" sdc
expect 1 'does not fit' "$w" "$work/large" sdc
expect 1 'Nothing was written' "$w" "$work/image" sdc <<<"yes"
expect 1 'Nothing was written' "$w" "$work/image" sdc </dev/null
echo "0000  image" >"$work/image.sha256"
expect 1 'does not match' "$w" "$work/image" sdc <<<"sdc"
[ "$before" = "$(sha256sum <"$m/dev/sdc")" ]; n=$((n+1))
(cd "$work" && sha256sum image >image.sha256)
expect 0 'Maker Stick sdc.*|ALL DATA' "$w" "$work/image" "$m/dev/sdc" <<<"sdc"
cmp -n 1000000 "$work/image" "$m/dev/sdc"; [ "$(stat -c %s "$m/dev/sdc")" = 2097152 ]; n=$((n+2))
# Without the made-up machine it insists on a person at a terminal, or refuses earlier.
expect 1 'refused' env -u AIOS_USB_SYSFS -u AIOS_USB_PROC -u AIOS_USB_DEV "$w" "$work/image" none </dev/null
# --- persistence, on a directory instead of a filesystem
p=$tools/aios-persist
expect 0 'does not persist' "$p" status
echo "quiet aios.persist=on" >"$work/cmdline"
export AIOS_CMDLINE=$work/cmdline; expect 0 'asked for at boot, but is not attached' "$p" status; unset AIOS_CMDLINE
expect 2 'unknown kind' "$p" enable everything
expect 1 'only for the boot service|no filesystem is labelled' "$p" boot
if [ "$(id -u)" = 0 ]; then
    export AIOS_PERSIST_ROOT=$work/persist AIOS_PERSIST_HOME=$work/home AIOS_PERSIST_USER=root; mkdir -p "$work/persist" "$work/home"
    expect 0 'not set up' "$p" status
    expect 1 'not set up' "$p" enable documents
    echo x >"$work/persist/theirs"; expect 1 'not empty' "$p" init; mv "$work/persist/theirs" "$work/theirs"
    expect 0 'Nothing is persistent yet' "$p" init
    expect 1 'already set up' "$p" init
    expect 0 'documents +off' "$p" status
    expect 0 'next start' "$p" enable documents settings
    expect 0 'documents +on' "$p" status
    echo letter >"$work/persist/documents/letter"
    expect 1 'switched on' "$p" forget documents
    expect 0 'next start' "$p" disable documents
    [ -e "$work/persist/documents/letter" ]; n=$((n+1))
    expect 1 'Kept' "$p" forget documents <<<"no"
    expect 0 'Deleted' "$p" forget documents <<<"documents"
    [ ! -e "$work/persist/documents/letter" ] && [ -d "$work/persist/documents" ] && [ -e "$work/persist/aios-persist/settings.on" ]; n=$((n+1))
fi
# --- a computer to qualify: the made-up machine, started from the stick
q=$tools/aios-qualify
mkdir -p "$m"/{etc,run/archiso,proc/bus/input} "$m"/sys/firmware/efi/efivars "$m"/sys/class/dmi/id "$m"/sys/class/net/{eth0,wlan0}/device "$m"/sys/class/net/wlan0/wireless "$m"/sys/class/drm/{card0/device,card0-HDMI-A-1,card0-DP-1}
echo none >"$m/virtual"; echo 'PRETTY_NAME="Made-up Linux"' >"$m/etc/os-release"
printf '\6\0\0\0\0' >"$m/sys/firmware/efi/efivars/SecureBoot-x"; echo Maker >"$m/sys/class/dmi/id/sys_vendor"; echo Secret-Serial >"$m/sys/class/dmi/id/product_serial"
printf 'processor\t: 0\nmodel name\t: Some Processor\nprocessor\t: 1\nmodel name\t: Some Processor\n' >"$m/proc/cpuinfo"; echo 'MemTotal: 1024 kB' >"$m/proc/meminfo"
echo 0x8086 >"$m/sys/class/drm/card0/device/vendor"; echo 0x1234 >"$m/sys/class/drm/card0/device/device"; mkdir -p "$m/drivers/i915" "$m/drivers/iwlwifi"
ln -s "$m/drivers/i915" "$m/sys/class/drm/card0/device/driver"; ln -s "$m/drivers/iwlwifi" "$m/sys/class/net/wlan0/device/driver"; echo up >"$m/sys/class/net/wlan0/operstate"; echo 00:11:22:33:44:55 >"$m/sys/class/net/wlan0/address"
echo connected >"$m/sys/class/drm/card0-HDMI-A-1/status"; echo 1920x1080 >"$m/sys/class/drm/card0-HDMI-A-1/modes"; echo disconnected >"$m/sys/class/drm/card0-DP-1/status"
for b in sda sdi; do echo '9 0 99 1 0 0 0 0 0 0 0' >"$m/sys/class/block/$b/stat"; done
echo '22 21 8:17 / /run/archiso/bootmnt ro - iso9660 /dev/sdb1 ro' >"$m/proc/self/mountinfo"
export AIOS_QUALIFY_ROOT=$m
printf '#!/bin/sh\ntrap "echo interrupted; exit 0" TERM\n[ "$2" != 99 ] || { sleep 20 & wait; }\nwhile [ $# -gt 1 ]; do [ "$1" != report ] || echo "{\\"operations\\": 5, \\"checks\\": 7}" >"$2"; shift; done\n' >"$work/soak"; chmod +x "$work/soak"; export AIOS_SOAK=$work/soak
expect 0 '^STATUS=NOTHING_FAILED' "$q" --soak 1 --answer SOUND=PASS --output "$work/q1"
receipt() { expect 0 "^$1\$" cat "$work/$2/receipt.txt"; }
for l in 'MACHINE=PHYSICAL' 'FIRMWARE=UEFI' 'SECURE_BOOT=DISABLED' 'LIVE_SYSTEM=true, started from USB' 'PHYSICAL_USB_BOOT=PASS' 'PROCESSOR=Some Processor, 2 logical' 'MEMORY_BYTES=1048576' \
    'GRAPHICS=0x8086:0x1234 i915' 'DISPLAYS=HDMI-A-1 1920x1080' 'WIRED=no driver not connected' 'WIRELESS=iwlwifi connected' 'INTERNAL_DISKS=2' 'INTERNAL_SECTORS_WRITTEN_SINCE_START=0' \
    'INTERNAL_DISK_CONSERVATION=PASS' 'RUNTIME_SOAK=PASS' 'RUNTIME_SOAK_OPERATIONS=5' 'SEEN_SOUND=PASS' 'SEEN_PICTURE=NOT_TESTED' 'PRODUCTION_QUALIFIED=false'; do receipt "$l" q1; done
! grep -E "Secret|00:11:22|$(hostname 2>/dev/null || uname -n)" "$work/q1/receipt.txt"; n=$((n+1))      # nothing that tells one computer from another
expect 2 'not empty' "$q" --soak none --output "$work/q1"
# Something was written to an internal disk; a person saw no picture; it was no real computer.
echo '9 0 99 1 0 0 8 0 0 0 0' >"$m/sys/class/block/sda/stat"; echo kvm >"$m/virtual"
printf 'y\nn\n' >"$work/answers"
expect 1 '^STATUS=FAILURES' "$q" --soak none --ask --output "$work/q2" <"$work/answers"
for l in 'MACHINE=VIRTUAL \(kvm\)' 'PHYSICAL_USB_BOOT=NOT_TESTED' 'INTERNAL_DISK_CONSERVATION=FAIL' 'RUNTIME_SOAK=NOT_TESTED' 'SEEN_BOOT_MENU=PASS' 'SEEN_PICTURE=FAIL' 'SEEN_SOUND=NOT_TESTED' 'NOTE=not a physical.*'; do receipt "$l" q2; done
expect 2 'unknown point' "$q" --answer LUCK=PASS
expect 2 'PASS or FAIL' "$q" --answer SOUND=MAYBE
expect 2 'at most 7 days' "$q" --soak 700000
cp "$m/sys/class/block/sdi/stat" "$m/sys/class/block/sda/stat"
"$q" --soak 99 --output "$work/q3" >/dev/null 2>&1 & job=$!
for _ in $(seq 100); do [ ! -e "$work/q3/soak.log" ] || break; sleep 0.1; done; sleep 0.5
kill "$job"; wait "$job"; receipt 'RUNTIME_SOAK=INTERRUPTED' q3
expect 0 'interrupted' cat "$work/q3/soak.log"
unset AIOS_QUALIFY_ROOT AIOS_SOAK
# --- limits
r=$tools/aios-run
expect 0 'MemoryMax=512M -p MemorySwapMax=0 -p CPUQuota=150% -p TasksMax=20 -- ls -l' "$r" --show --memory 512M --cpus 1.5 --processes 20 ls -l
expect 2 'size such as' "$r" --memory lots ls
expect 2 'number such as' "$r" --cpus 0 ls
expect 0 '^taskset -c 1-4 ls ' "$r" --show --processors 1-4 ls
expect 0 'CPUQuota=200% -- taskset -c 0 ls ' "$r" --show --processors 0 --cpus 2 ls
expect 2 'list such as' "$r" --processors 2- ls
if command -v taskset >/dev/null; then expect 0 'allowed_list:.0$' "$r" --processors 0 -- grep Cpus_allowed_list /proc/thread-self/status; fi
expect 2 'usage' "$r" --memory 1G
expect 0 'MemoryMax=1G -p MemorySwapMax=0 -p Delegate=yes -- /.*/aios-run --divide -- ls -l' "$r" --show --memory 1G --delegate ls -l
expect 1 'cannot be divided' "$r" --divide --
echo "SUITE=tools ASSERTIONS=$n RESULT=PASS"
