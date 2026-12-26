#!/usr/bin/env bash
# Checks the packaged desktop on virtual displays: windows, menus, launcher, chat
# with a made-up service, recovery, scale factors. Needs the packages (packages.sh).
#
#   desktop_check.sh [--only NAME,...] [--jobs N]     see desktop/tests/session.py
#   desktop_check.sh --soak SECONDS                   see desktop/tests/soak.py
#
# The soak uses one session and the runtime together, over and over. Pictures and
# measurements are in $AIOS_OUT_DIR/desktop, or desktop-soak, afterwards.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
if [ "${AIOS_INSIDE:-}" != 1 ]; then exec "$here/builder.sh" run env AIOS_INSIDE=1 bash /aios/distribution/arch/scripts/desktop_check.sh "$@"; fi
. /aios/distribution/arch/scripts/root.sh
soak=; [ "${1:-}" != --soak ] || { soak=${2:-}; [[ "$soak" =~ ^[1-9][0-9]{0,5}$ ]] || { echo "--soak needs a number of seconds" >&2; exit 2; }; }
root=/build/stage/desktop${soak:+-soak}
# Two small programs that only the test needs: one takes pictures, one is a window.
cmake -S /aios/desktop -B "/build/desktop-helpers${soak:+-soak}" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON >/dev/null
cmake --build "/build/desktop-helpers${soak:+-soak}" --target grab window >/dev/null
new_root "$root" base python xorg-server-xvfb xorg-server xf86-video-dummy xorg-xrandr xorg-xprop xorg-xwininfo xdotool xterm qt6-base
trap 'leave_root "$root"' EXIT
enter_root "$root"
packages=(); for name in aios-runtime aios-tools aios-python aios-fvwm3 aios-desktop; do
    mapfile -t -O ${#packages[@]} packages < <(find /out/packages -maxdepth 1 -name "$name-[0-9]*.pkg.tar.zst"); done
[ ${#packages[@]} = 5 ] || { echo "build the packages first" >&2; exit 1; }
alone pacman --root "$root" --cachedir /var/cache/pacman/pkg -U --noconfirm --noprogressbar "${packages[@]}" >/tmp/install.log 2>&1 || { tail -20 /tmp/install.log >&2; exit 1; }
useradd --root "$root" -m -u 1000 tester
install -d -o 1000 -g 1000 "$root/work" "$root/work/shots" "$root/work/helpers"
cp "/build/desktop-helpers${soak:+-soak}"/{grab,window} "$root/work/helpers/"
# A runtime with simulated devices, of the library that is installed.
cc -std=c11 -O2 -Wall -Wextra -Werror -I/aios/include /aios/tests/support/devices_served.c -o "$root/work/helpers/devices" "$root/usr/lib/libaios.so.1"
cp /aios/desktop/tests/{session,footprint,soak}.py /aios/examples/python_consumer/chat.py "$root/work/"; mount -t tmpfs -o mode=1777 tmpfs "$root/tmp"
status=0
as_tester() { in_root "$root" runuser -u tester -- env HOME=/home/tester LANG=C.UTF-8 PYTHONUNBUFFERED=1 python3 -B "$@"; }
if [ -n "$soak" ]; then
    as_tester /work/soak.py /work/shots/soak.json --helpers /work/helpers --seconds "$soak" --runtime /usr/lib/aios/aios-soak || status=$?
else
    as_tester /work/session.py /work/shots --helpers /work/helpers "$@" || status=$?
fi
umount "$root/tmp"
results=/out/desktop${soak:+-soak}; mkdir -p "$results"; cp "$root"/work/shots/* "$results/"
exit $status
