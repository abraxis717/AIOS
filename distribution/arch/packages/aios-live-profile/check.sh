#!/usr/bin/env bash
# Checks the live profile without starting anything: check.sh FILES-DIRECTORY
set -euo pipefail
files=$(realpath "$1"); generator=$files/usr/lib/systemd/system-generators/aios-live-generator
t=$(mktemp -d); trap 'rm -rf -- "${t:?}"' EXIT; n=0
ok() { n=$((n + 1)); echo "ok $n - $*"; }
no() { echo "FAIL: $*" >&2; exit 1; }
run() {   # kernel command line -> what the generator made, in $t/run
    rm -rf -- "${t:?}/run"; mkdir -p "$t/run/normal" "$t/run/early" "$t/live"
    echo "$1" >"$t/cmdline"
    AIOS_LIVE_MARK=${2-$t/live} AIOS_LIVE_DESKTOP=${3-$files/usr/lib/systemd/system/aios-desktop@.service} AIOS_CMDLINE=$t/cmdline sh "$generator" "$t/run/normal" "$t/run/early" "$t/run/late"
}
bash -n "$files/usr/lib/aios/live-session"; sh -n "$generator"; ok "scripts parse"
python3 -c 'import json, sys; p = json.load(open(sys.argv[1]))["policies"]["Preferences"]; assert p["browser.cache.disk.enable"]["Value"] is False' "$files/etc/firefox/policies/policies.json"; ok "the browser writes no cache to a disk unless it is told to"
run "quiet" "$t/absent"; [ -z "$(find "$t/run" -type l -o -type f)" ] || no "active outside a live system"; ok "inactive on an installed system"
run "quiet"
[ "$(readlink "$t/run/early/default.target")" = /usr/lib/systemd/system/graphical.target ] || no target
[ -L "$t/run/normal/graphical.target.wants/aios-desktop@tty1.service" ] || no desktop
[ -L "$t/run/normal/sysinit.target.wants/aios-efivars-readonly.service" ] || no "EFI variables"
[ "$(ls "$t/run/normal/multi-user.target.wants")" = aios-inventory.service ] || no "persistence without being asked"; ok "default: desktop, protected variables, no persistence"
run "aios.mode=console"
[ "$(readlink "$t/run/early/default.target")" = /usr/lib/systemd/system/multi-user.target ] || no target
[ ! -e "$t/run/normal/graphical.target.wants" ] || no "desktop in console mode"
[ ! -e "$t/run/normal/getty@tty1.service.d" ] || no "no login on tty1"; ok "console: no desktop, login on tty1"
for mode in quiet aios.mode=desktop aios.mode=safe; do
    run "$mode" "$t/live" "$t/absent"
    [ "$(readlink "$t/run/early/default.target")" = /usr/lib/systemd/system/multi-user.target ] || no target
    [ -z "$(find "$t/run" -name '*desktop*' -o -name '*getty*')" ] || no "a desktop that is not there"
    [ -L "$t/run/normal/sysinit.target.wants/aios-efivars-readonly.service" ] || no "EFI variables"
done; ok "without a desktop in the image: text consoles, variables protected"
run "aios.mode=safe aios.persist=on"
[ -L "$t/run/normal/multi-user.target.wants/aios-persist.service" ] || no persistence; ok "persistence only when asked for"
run "aios.mode=/etc/passwd aios.persist=yes aios.mode"
[ "$(readlink "$t/run/early/default.target")" = /usr/lib/systemd/system/graphical.target ] || no "unknown mode"
[ ! -e "$t/run/normal/multi-user.target.wants/aios-persist.service" ] || no "unknown persistence word"; ok "unknown words are ignored"
for u in "$files"/usr/lib/systemd/system/*.service; do
    grep -q '^ExecStart=' "$u" || no "$u"
    ! grep -E '^WantedBy=|^Alias=' "$u" || no "$u could be enabled by a preset"
done; ok "no unit enables itself"
u=$files/usr/lib/systemd/system/aios-inventory.service
grep -qx 'DefaultDependencies=no' "$u" && ! grep -E '^(Before|RequiredBy)=.*(multi-user|graphical|sysinit|basic)\.target' "$u" || no "starting waits for the inventory"
grep -qx 'StandardOutput=truncate:/run/[^/]*' "$u" && ! grep -E '^(StateDirectory|CacheDirectory|LogsDirectory|ReadWritePaths)=' "$u" || no "the inventory is stored, or its file is in a directory that is not there yet"
grep -qx 'CapabilityBoundingSet=' "$u" && ! grep -q '^ProtectKernelModules=' "$u" || no "the inventory may load modules, or can not read which there are"
grep -q '^RuntimeMaxSec=' "$u" || no "the inventory has no end"; ok "the comparison with the target delays nothing, ends, and stays in memory"
echo "SUITE=live_profile ASSERTIONS=$n RESULT=PASS"
