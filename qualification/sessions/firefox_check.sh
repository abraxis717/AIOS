#!/usr/bin/env bash
# Runs firefox.py in a fresh Arch root of the isolated builder, with the Firefox of the live image.
# The result is $AIOS_OUT_DIR/firefox.json. Nothing is installed on this computer.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
if [ "${AIOS_INSIDE:-}" != 1 ]; then exec "$here/../../distribution/arch/scripts/builder.sh" run env AIOS_INSIDE=1 bash /aios/qualification/sessions/firefox_check.sh; fi
. /aios/distribution/arch/scripts/root.sh
root=/build/stage/firefox
cmake -S /aios -B /build/firefox-helpers -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build /build/firefox-helpers --target aios-web-check >/dev/null
new_root "$root" base python firefox ttf-liberation
trap 'leave_root "$root"' EXIT
enter_root "$root"
for d in tmp dev/shm; do mkdir -p "$root/$d"; mount -t tmpfs -o mode=1777 tmpfs "$root/$d"; done
useradd --root "$root" -m -u 1000 tester
install -d -o 1000 -g 1000 "$root/work"
cp /build/firefox-helpers/aios-web-check /aios/qualification/sessions/firefox.py "$root/work/"
in_root "$root" runuser -u tester -- env -u HTTPS_PROXY -u HTTP_PROXY -u https_proxy -u http_proxy HOME=/home/tester LANG=C.UTF-8 PYTHONUNBUFFERED=1 python3 -B /work/firefox.py /work/aios-web-check --json /tmp/firefox.json
cp "$root/tmp/firefox.json" /out/firefox.json
umount "$root/dev/shm" "$root/tmp"
