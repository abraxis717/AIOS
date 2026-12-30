#!/usr/bin/env python3
"""Boots the live image in QEMU and uses it: menus of both kinds of firmware, console,
desktop by mouse and keyboard, the runtime, network, persistence, shutdown.

    qemu_test.py [--image DIRECTORY] [--only NAME,...] [--jobs N] [--out DIRECTORY] [--memory MIB]

DIRECTORY is where live_image.sh left the image: /out/image, /out/image-core or
/out/image-extended. Which scenarios there are depends on what is in it.

Runs inside the builder (make qemu-test). Uses KVM if the builder has it and software
emulation otherwise, where a scenario takes some minutes. Every machine has 2 processors
and 3 GB (--memory), is stopped after its time limit, and has a disk of its own that stands for the
computer's: it must be the same, byte by byte, when the machine is off. This says nothing
about real computers or USB sticks.
"""
import argparse, base64, concurrent.futures, hashlib, json, os, pathlib, re, shutil, signal, socket, subprocess, sys, tempfile, threading, time, traceback

FIRMWARE = pathlib.Path('/usr/share/edk2/x64')
started = time.monotonic()


def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


class Lines:
    """A socket with one JSON object per line."""
    def __init__(self, path, seconds=30):
        end = time.monotonic() + seconds
        while True:
            self.s = socket.socket(socket.AF_UNIX)
            try:
                self.s.connect(str(path))
                break
            except OSError:
                self.s.close()
                if time.monotonic() > end:
                    raise
                time.sleep(0.1)
        self.rest = b''

    def send(self, o):
        self.s.sendall(json.dumps(o).encode() + b'\n')

    def read(self, seconds):
        end = time.monotonic() + seconds
        while b'\n' not in self.rest:
            left = end - time.monotonic()
            if left <= 0:
                raise TimeoutError
            self.s.settimeout(left)
            got = self.s.recv(65536)
            if not got:
                raise ConnectionError
            self.rest += got
        line, self.rest = self.rest.split(b'\n', 1)
        return json.loads(line.lstrip(b'\xff'))


class Machine:
    def __init__(self, name, uefi=True, usb=True, card='VGA', persist=None, limit=900):
        self.name, self.uefi, self.checks, self.failures, self.numbers = name, uefi, 0, [], {}
        self.dir = work / name
        shutil.rmtree(self.dir, ignore_errors=True)
        self.dir.mkdir(parents=True)
        self.disk = self.dir / 'computer.img'
        make_computer_disk(self.disk)
        self.before = digest(self.disk)
        d = self.dir
        c = ['qemu-system-x86_64', '-name', name, '-machine', 'q35', '-smp', '2', '-m', str(memory), '-display', 'none', '-no-reboot' if not persist else '-no-shutdown',
             '-accel', 'kvm' if kvm else 'tcg,thread=multi', '-cpu', 'host' if kvm else 'max',
             '-qmp', f'unix:{d}/qmp,server=on,wait=off', '-serial', f'unix:{d}/serial,server=on,wait=off',
             '-device', 'virtio-serial-pci', '-chardev', f'socket,path={d}/agent,server=on,wait=off,id=agent', '-device', 'virtserialport,chardev=agent,name=org.qemu.guest_agent.0',
             '-device', 'qemu-xhci', '-device', 'usb-kbd', '-device', 'usb-tablet', '-device', card,
             # A network without a way out: what the machine needs to get an address.
             '-netdev', 'user,id=net,restrict=on', '-device', 'e1000e,netdev=net',
             '-drive', f'file={self.disk},format=raw,if=none,id=computer', '-device', 'ide-hd,drive=computer,bus=ide.0',
             '-drive', f'file={iso},format=raw,if=none,id=medium,readonly=on' + (',media=cdrom' if not usb else '')]
        c += ['-device', 'usb-storage,drive=medium,bootindex=1,removable=on'] if usb else ['-device', 'ide-cd,drive=medium,bus=ide.1,bootindex=1']
        if uefi:
            shutil.copy(FIRMWARE / 'OVMF_VARS.4m.fd', d / 'vars')
            c += ['-drive', f'if=pflash,format=raw,readonly=on,file={FIRMWARE}/OVMF_CODE.4m.fd', '-drive', f'if=pflash,format=raw,file={d}/vars']
        if persist:
            c += ['-drive', f'file={persist},format=raw,if=none,id=persist', '-device', 'usb-storage,drive=persist,removable=on']
        self.power = time.monotonic()
        self.q = subprocess.Popen(c, stdout=open(d / 'qemu.log', 'w'), stderr=subprocess.STDOUT)
        self.timer = threading.Timer(limit, self.q.kill)
        self.timer.daemon = True               # after an error nobody waits for it
        self.timer.start()
        try:
            self.qmp = Lines(d / 'qmp')
        except OSError:
            raise RuntimeError(f'QEMU does not answer; exit status {self.q.poll()}')
        self.qmp.read(30)
        self.do('qmp_capabilities')
        self.text = b''
        self.serial = socket.socket(socket.AF_UNIX)
        self.serial.connect(str(d / 'serial'))
        threading.Thread(target=self.listen, daemon=True).start()
        self.agent = None

    def listen(self):
        try:
            while got := self.serial.recv(4096):
                self.text += got
        except OSError:
            pass

    def say(self, what):
        print(f'{time.monotonic() - started:6.0f} {self.name}: {what}', flush=True)

    def check(self, ok, what):
        self.checks += 1
        self.say(('ok: ' if ok else 'FAILED: ') + what)
        if not ok:
            self.failures.append(what)
        return ok

    def do(self, command, **arguments):
        self.qmp.send({'execute': command, 'arguments': arguments})
        while True:
            r = self.qmp.read(30)
            if 'return' in r:
                return r['return']
            if 'error' in r:
                raise RuntimeError(r['error'])

    def until(self, done, seconds, pause=0.5):
        end = time.monotonic() + seconds
        while time.monotonic() < end and self.q.poll() is None:
            if r := done():
                return r
            time.sleep(pause)
        return None

    # --- outside: screen, keyboard, mouse
    def picture(self, name):
        if getattr(self, 'size', None):        # the pointer out of the way
            self.do('input-send-event', events=[{'type': 'abs', 'data': {'axis': a, 'value': v}} for a, v in (('x', 22000), ('y', 3000))])
            time.sleep(0.5)
        f = out / f'{self.name}-{name}.png'
        self.do('screendump', filename=str(f), format='png')
        return f

    def key(self, *keys):
        self.do('send-key', keys=[{'type': 'qcode', 'data': k} for k in keys])
        time.sleep(0.3)

    def type(self, text):
        names = {' ': 'spc', '\n': 'ret', '-': 'minus', '.': 'dot', '/': 'slash'}
        for c in text:
            self.key(names.get(c, c))

    def click(self, x, y):
        at = [{'type': 'abs', 'data': {'axis': a, 'value': round((v + 0.5) * 32767 / n)}} for a, v, n in (('x', x, self.size[0]), ('y', y, self.size[1]))]
        self.do('input-send-event', events=at)
        time.sleep(0.4)
        for down in (True, False):
            self.do('input-send-event', events=[{'type': 'btn', 'data': {'down': down, 'button': 'left'}}])
            time.sleep(0.3)

    def menu(self, words, *keys):
        """Waits for the boot menu, which both loaders also show on the serial line."""
        if self.check(bool(self.until(lambda: words.encode() in re.sub(rb'\x1b\[[0-9;]*[A-Za-z]', b'', self.text), 120, 0.1)), 'the boot menu appears'):
            self.numbers.setdefault('firmware_to_menu_ms', round(1000 * (time.monotonic() - self.power)))       # of the first start
            time.sleep(0.5)
            self.picture('boot-menu')
            for k in keys:
                self.key(k)

    # --- inside, through the guest agent
    def up(self, seconds=600):
        asked = 0

        def ping():
            # A number for each attempt: the answers to earlier ones may still come.
            nonlocal asked
            asked += 1
            try:
                self.agent = Lines(self.dir / 'agent', 1)
                self.agent.send({'execute': 'guest-sync', 'arguments': {'id': 4711 + asked}})
                while self.agent.read(3).get('return') != 4711 + asked:
                    pass
                return True
            except (OSError, ValueError, TimeoutError):
                if self.agent:
                    self.agent.s.close()
                return False
        self.check(bool(self.until(ping, seconds, 1)), 'the system answers')
        self.numbers.setdefault('power_on_to_answer_ms', round(1000 * (time.monotonic() - self.power)))

    def ask(self, command, **arguments):
        self.agent.send({'execute': command, 'arguments': arguments})
        r = self.agent.read(60)
        if 'error' in r:
            raise RuntimeError(r['error'])
        return r['return']

    def sh(self, command, seconds=90, user=False):
        """The output of a shell command in the machine; self.code is its status."""
        command = 'exec 2>&1\n' + command
        if user:
            path, arg = '/usr/bin/runuser', ['-u', 'aios', '--', 'env', 'XDG_RUNTIME_DIR=/run/user/1000', 'HOME=/home/aios', 'DISPLAY=:0', 'DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus', 'bash', '-c', command]
        else:
            path, arg = '/usr/bin/bash', ['-c', command]
        pid = self.ask('guest-exec', **{'path': path, 'arg': arg, 'capture-output': True})['pid']
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            r = self.ask('guest-exec-status', pid=pid)
            if r['exited']:
                self.code = r.get('exitcode', -1)
                return base64.b64decode(r.get('out-data', '')).decode(errors='replace').strip()
            time.sleep(0.3)
        raise TimeoutError(command)

    def leave(self, how, first=':'):
        """Reboot or poweroff. The agent goes as well, so it is not asked how that ended: whoever
        calls this sees from outside whether it did. It has a second to say that it has begun."""
        self.ask('guest-exec', path='/usr/bin/bash', arg=['-c', f'{first}; sleep 1; systemctl --no-block {how}'])
        return 1

    def state(self):
        r = self.sh('aios-shellctl state', user=True)
        try:
            return json.loads(r)
        except ValueError:
            return None

    def part(self, surface, name):
        s = next((s for s in (self.state() or {}).get('surfaces', []) if s['name'] == surface), None)
        r = (s or {}).get('parts', {}).get(name)
        return r and (r[0] + r[2] // 2, r[1] + r[3] // 2)

    def press(self, surface, name):
        at = self.until(lambda: self.part(surface, name), 30)
        if self.check(bool(at), f'{name} is there'):
            self.click(*at)

    def window(self, title):
        return next((w for w in (self.state() or {}).get('windows', []) if re.search(title, w['title'])), None)

    # --- what is true for every start
    def common(self, mode):
        s = self.sh
        self.check((s('[ -d /sys/firmware/efi ] && echo uefi || echo bios')) == ('uefi' if self.uefi else 'bios'), 'started by ' + ('UEFI' if self.uefi else 'BIOS'))
        self.check(s('systemctl is-system-running --wait', 240) in ('running', 'degraded'), 'the start is complete')
        failed = s('systemctl --failed --plain --no-legend')
        self.check(failed == '', 'no service failed: ' + failed)
        times = s('systemd-analyze time')
        self.say(times.splitlines()[0] if times else 'no times')
        self.numbers['systemd_analyze'] = times.splitlines()[0] if times else ''
        disk = s('basename $(realpath /dev/disk/by-label/COMPUTER)').rstrip('0123456789')
        self.check(disk.startswith('sd') and s(f'grep "^/dev/{disk}" /proc/mounts; true') == '', f"the computer's disk ({disk}) is seen and not attached")
        self.check(s('tail -n +2 /proc/swaps') == '', "the computer's swap is not used")
        self.check(' ro,' in s('grep " /run/archiso/bootmnt " /proc/mounts'), 'the medium is attached read-only')
        self.check(s('findmnt -no FSTYPE /') == 'overlay' and s('findmnt -no FSTYPE /run/archiso/cowspace') == 'tmpfs', 'changes are kept in memory')
        if self.uefi:
            self.check('ro' in s('findmnt -no OPTIONS /sys/firmware/efi/efivars').split(','), 'EFI variables are read-only')
        self.check(s('ss -tlnH') == '', 'nothing listens on the network: ' + s('ss -tlnH'))
        self.check(bool(self.until(lambda: s('nmcli -t -f STATE general').startswith('connected'), 60)) and s('ip -4 -br addr show scope global').find('10.0.2.') > 0, 'wired network has an address')
        self.check(s('id aios').startswith('uid=1000(aios)') and s('runuser -u aios -- sudo -n id -u') == '0' and s('getent shadow aios').split(':')[1].startswith('!'), 'user aios, without a password, may use sudo')
        # A portable image has processors only; one with a plan has the adapters of the plan.
        planned = sorted(p.removeprefix('aios-') for p in (build.get('target') or {}).get('own_packages', []))
        there = sorted(set(re.findall(r'libaios-(\w+)\.so', s('ls /usr/lib/libaios-*.so* 2>/dev/null; true'))))
        self.check(there == planned and s('lsmod | grep -E "^nvidia(_uvm|_drm|_modeset|_peermem)? "; true') == '', f'no proprietary driver, and no adapter but those of a plan: {there}')
        doctor = s('aiosctl doctor', user=True)
        self.check(self.code == 0 and 'works here' in doctor, 'aiosctl doctor')
        self.check(s('aiosctl version') == 'aiosctl %s\nlibaios %s, ABI 1' % (version, version), 'aiosctl version')
        seen = s('aiosctl demo --seconds 12 >/tmp/demo 2>&1 & sleep 5; aiosctl status; aiosctl lanes; wait', user=True)
        self.check(self.code == 0 and 'demo' in seen, 'a runtime instance runs and is seen by aiosctl')
        if mode == 'full':
            group = s('timeout 60 aios-run --memory 256M --cpus 1 -- aiosctl resources', user=True)
            self.check(self.code == 0 and '256' in group, 'aios-run: the kernel limits a command, and the runtime sees it')
            too_much = s('timeout 60 aios-run --memory 64M -- bash -c \'x=$(head -c 200M /dev/zero | tr "\\0" a); echo ${#x}\'', user=True)
            self.check(self.code != 0 and '209715200' not in too_much, 'aios-run: a command that takes more is stopped')
            self.memory('memory_used_bytes')
        (out / f'{self.name}-journal.txt').write_text(s('journalctl -b --no-pager -o short-monotonic | tail -n 1500'))

    def memory(self, name):
        self.numbers[name] = int(self.sh("free -b | awk '/^Mem/{print $3}'"))

    def shares(self):
        """Proportional, private and resident memory of each program of the session, by name."""
        self.sh('sync; echo 3 >/proc/sys/vm/drop_caches; sleep 2')
        said = self.sh("""for p in $(pgrep -x 'aios-shell|Xorg|fvwm3|FvwmMFL|aios-session|aios-session-start|xinit|pipewire|pipewire-pulse|wireplumber|dbus-broker|dbus-daemon'); do
            echo $(cat /proc/$p/comm) $(awk '/^(Pss|Rss|Private_Clean|Private_Dirty):/{v[$1]=$2} END{print v["Pss:"], v["Private_Clean:"]+v["Private_Dirty:"], v["Rss:"]}' /proc/$p/smaps_rollup); done""")
        r = {}
        for l in said.splitlines():
            n, *v = l.split()
            old = r.setdefault(n, [0, 0, 0])
            r[n] = [a + 1024 * int(b) for a, b in zip(old, v)]
        self.numbers['pss_private_rss_bytes'] = r
        self.numbers['session_pss_bytes'] = sum(v[0] for v in r.values())

    def desktop(self):
        got = self.until(lambda: self.state(), 300, 1)
        if not self.check(bool(got), 'the desktop answers'):
            self.picture('no-desktop')
            print(self.sh('journalctl -b --no-pager -u aios-desktop@tty1 | tail -40; tail -40 /home/aios/.local/share/xorg/Xorg.0.log'))
            return False
        began = float(self.sh("awk '{print $1}' /proc/uptime"))
        self.numbers['kernel_to_desktop_ms_at_most'] = round(1000 * began)
        self.numbers['kernel_to_desktop_ms'] = int(self.sh('''p=$(pgrep -o -x aios-shell); awk -v t=$(getconf CLK_TCK) '{print int($22 * 1000 / t)}' /proc/$p/stat''') or 0)
        at = next(s for s in got['surfaces'] if s['name'] == 'desktop')['at']
        self.size = at[2:]
        names = {s['name'] for s in got['surfaces']}
        self.check({'desktop', 'taskbar'} <= names, 'desktop and taskbar')
        self.check(self.sh('ps -o user= -C Xorg') == 'aios', 'the display server runs without privileges')
        time.sleep(3)
        self.picture('desktop')
        return True

    def off(self, how=None):
        """Waits for the machine to turn itself off, then compares the computer's disk."""
        began = time.monotonic()
        if how:
            began += how() or 0                # what it waited before it began
        try:
            self.q.wait(180)
        except subprocess.TimeoutExpired:
            self.picture('not-off')
        self.numbers['shutdown_ms'] = round(1000 * (time.monotonic() - began))
        self.check(self.q.poll() == 0, 'the system turns the machine off')
        self.end()

    def end(self):
        self.timer.cancel()
        if self.q.poll() is None:
            self.q.kill()
            self.q.wait()
        self.check(digest(self.disk) == self.before, "the computer's disk is the same, byte by byte")
        (out / f'{self.name}-serial.txt').write_bytes(self.text)
        shutil.rmtree(self.dir, ignore_errors=True)


def make_computer_disk(f):
    """What an installed computer has: EFI partition, a root filesystem of the type that
    systemd would find by itself, and swap."""
    subprocess.run(['truncate', '-s', '256M', f], check=True)
    table = 'label: gpt\nstart=2048, size=98304, type=U\nstart=100352, size=204800, type=4F68BCE3-E8CD-4DB1-96E7-FBCAF984B709\nstart=305152, size=204800, type=S\n'
    subprocess.run(['sfdisk', '--quiet', f], input=table, text=True, check=True)
    quiet = dict(check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(['mkfs.fat', '-n', 'EFI', '--offset', '2048', f, '49152'], **quiet)
    subprocess.run(['mke2fs', '-q', '-t', 'ext4', '-L', 'COMPUTER', '-E', f'offset={100352 * 512}', f, '100M'], **quiet)
    subprocess.run(['mkswap', '-L', 'SWAP', '--offset', str(305152 * 512), f, str(100 * 1024)], **quiet)


def core_uefi():
    """The image without a desktop, UEFI, from a USB stick: the default entry by itself."""
    m = Machine('core-uefi')
    m.menu('AIOS core with persistence')
    m.up()
    m.check(bool(m.until(lambda: m.sh('ps -o user= -C bash').find('aios') >= 0, 120)), 'somebody is logged in on the console')
    m.numbers['kernel_to_console_ms'] = round(int(m.sh('systemctl show -P ExecMainStartTimestampMonotonic getty@tty1')) / 1000)
    time.sleep(3)
    m.memory('memory_used_after_start_bytes')
    m.common('full')
    m.check(m.sh('systemctl get-default; ls /usr/bin/Xorg /usr/lib/libX11.so.6 /usr/lib/libQt6Core.so.6 2>/dev/null; systemctl is-active graphical.target').split()[1:] == ['inactive'], 'nothing graphical is there or wanted')
    m.type('aiosctl doctor\n')
    m.type('touch typed\n')
    m.check(bool(m.until(lambda: m.sh('ls /home/aios/typed; true') == '/home/aios/typed', 30)), 'what is typed arrives')
    m.picture('console')
    m.off(lambda: m.type('sudo poweroff\n'))
    return m


def core_bios():
    """The same with BIOS, from a CD, in safe mode."""
    m = Machine('core-bios', uefi=False, usb=False)
    m.menu('AIOS core, safe mode', 's', 'ret')
    m.up()
    m.check(bool(m.until(lambda: m.sh('ps -o user= -C bash').find('aios') >= 0, 120)), 'somebody is logged in on the console')
    m.common('short')
    m.picture('console')
    m.off(lambda: m.leave('poweroff'))
    return m


def watched_shortage(m):
    """Real memory stalls, made by the kernel of this machine and nowhere else: a program in a
    control group is held at memory.high and waits there for memory that it does not get. What
    the kernel says of it (/proc/pressure/memory) and what an instance of the runtime makes of
    it are written down four times a second."""
    m.sh('''cat >/tmp/watch <<'W'
while [ ! -e /tmp/enough ]; do
    echo "$(cut -d' ' -f1 /proc/uptime)|$(cat /tmp/phase)|$(tr '\\n' ' ' </proc/pressure/memory)|$(aiosctl snapshot demo)"
    sleep 0.25
done >/tmp/watched
W
        cat >/tmp/shortage <<'W'
hold() { systemd-run --quiet --scope -p MemoryHigh=32M -p MemoryMax=256M -p MemorySwapMax=0 timeout $1 taskset -c 0 bash -c 'x=$(head -c 100M /dev/zero | tr "\\0" a)'; }
phase() { echo $1 >/tmp/phase; cut -d' ' -f1 /proc/uptime >/tmp/began-$1; }
sleep 12
# While something else works on the same processor nobody loses everything: "some", not "full".
phase some; taskset -c 0 timeout 25 bash -c 'while :; do :; done' & hold 25; wait
phase full; hold 30
phase after; sleep 75
touch /tmp/enough
W
        rm -f /tmp/enough; echo before >/tmp/phase; chmod 666 /tmp/phase''')
    m.sh('(bash /tmp/shortage >/tmp/shortage.log 2>&1 &) </dev/null >/dev/null 2>&1; true')
    said = m.sh('aiosctl demo --seconds 160 >/tmp/demo 2>&1 & sleep 1; bash /tmp/watch; kill -INT %1; wait %1; echo "status $?"; cat /tmp/demo', 400, user=True)
    m.check('status 0' in said and 'closed cleanly' in said, 'the instance outlives the shortage and closes cleanly')
    seen = []
    for l in m.sh('cat /tmp/watched').splitlines():
        try:
            at, phase, kernel, state = l.split('|', 3)
            some, full = (float(x) for x in re.findall(r'avg10=([0-9.]+)', kernel))
            seen.append((float(at), phase, some, full, json.loads(state)))
        except ValueError:
            continue                           # a moment without an instance
    (out / f'{m.name}-pressure.csv').write_text('uptime_s,phase,kernel_some_avg10,kernel_full_avg10,runtime_pressure,lanes,reason,failed\n' + ''.join(
        f"{t},{p},{s},{f},{d['entitlement']['pressure']},{d['entitlement']['lanes']},{d['entitlement']['reason']},{d['pool']['failed']}\n" for t, p, s, f, d in seen))
    of = lambda phase: [x for x in seen if x[1] == phase]
    level = lambda x: x[4]['entitlement']['pressure']
    lanes = lambda x: x[4]['entitlement']['lanes']
    m.check(len(seen) > 100 and any(lanes(x) > 0 for x in of('before')) and all(level(x) == 'normal' for x in of('before')), f'before: no pressure, {max(map(lanes, of("before")), default=0)} lanes')
    m.check(max((x[2] for x in of('some')), default=0) >= 10, 'the kernel reports stalls of some programs: %.1f %%' % max((x[2] for x in of('some')), default=0))
    m.check(any(level(x) == 'warning' for x in of('some')), 'the runtime sees a warning')
    m.check(max((x[3] for x in of('full')), default=0) >= 10, 'the kernel reports stalls of all programs: %.1f %%' % max((x[3] for x in of('full')), default=0))
    critical = [x for x in of('full') if level(x) == 'critical']
    m.check(bool(critical) and lanes(critical[-1]) == 0, 'the runtime sees it is critical and lets no lane run')
    m.check(bool(of('after')) and level(of('after')[-1]) == 'normal' and any(lanes(x) > 0 for x in of('after')[-20:]), 'afterwards lanes run again')
    m.check(all(x[4]['pool']['failed'] == 0 for x in seen), 'no task failed')
    began = {p: float(m.sh(f'cat /tmp/began-{p}')) for p in ('some', 'full', 'after')}
    first = lambda phase, ok: next((round(1000 * (x[0] - began[phase])) for x in of(phase) if ok(x)), None)
    m.numbers['pressure'] = {
        'kernel_some_avg10_peak_percent': max((x[2] for x in seen), default=0), 'kernel_full_avg10_peak_percent': max((x[3] for x in seen), default=0),
        'warning_seen_after_ms': first('some', lambda x: level(x) == 'warning'), 'critical_seen_after_ms': first('full', lambda x: level(x) == 'critical'),
        'normal_again_after_ms': first('after', lambda x: level(x) == 'normal'), 'lanes_again_after_ms': first('after', lambda x: lanes(x) > 0),
        'snapshots': len(seen), 'snapshots_with_warning': sum(level(x) == 'warning' for x in seen), 'snapshots_with_critical': sum(level(x) == 'critical' for x in seen)}


def core_pressure():
    """Memory pressure that the kernel itself measures, inside this machine of 3 GB."""
    m = Machine('core-pressure')
    m.menu('AIOS core with persistence')
    m.up()
    m.check(m.sh('systemctl is-system-running --wait', 240) in ('running', 'degraded'), 'the start is complete')
    watched_shortage(m)
    m.off(lambda: m.leave('poweroff'))
    return m


def machine_as_planned(m, card):
    """What the start said about this machine, against what was put into it."""
    said = m.until(lambda: (lambda a: a if 'CHANGES=NONE' in a else None)(m.sh('cat /run/aios-reconcile 2>/dev/null; true')), 60) or ''
    verdict = (re.findall('^RECONCILE=(.*)$', said, re.M) or ['none'])[0]
    plan = build.get('target')
    seen = json.loads(m.sh('aiosctl inventory --json'))
    gpus = [n for n in seen['nodes'] if n['kind'] == 'gpu' and n['facts'].get('gpu.nature', {}).get('value') not in ('software', 'firmware-framebuffer')]
    value = lambda n, f: n['facts'].get(f, {}).get('value')
    ids = ['0x%04x:0x%04x' % (value(seen['nodes'][n['in']], 'pci.vendor'), value(seen['nodes'][n['in']], 'pci.device')) for n in gpus]
    m.check(ids == [{'VGA': '0x1234:0x1111', 'virtio-vga': '0x1af4:0x1050'}[card]] and seen['nodes'][0]['facts']['machine.virtual']['value'] == 1, f'the inventory has the one graphics device of this virtual machine: {ids}')
    active = [n['key'] for n in seen['nodes'] if n['kind'] == 'connector' and value(n, 'connector.active') == 1]
    m.check(len(active) == 1, f'and the connector that shows the desktop: {active}')
    if plan:
        planned = sorted(set(re.findall('gpu ([0-9a-fx]{6}:[0-9a-fx]{6})', m.sh("sed -n 's/.*\"gpu-\\(0x....\\)-\\(0x....\\)\".*/gpu \\1:\\2/p' /usr/share/aios/target/plan.json"))))
        wanted = 'MATCH' if planned == ids and 'source-virtual' in plan['unknown'] else 'DIFFERS'
    else:
        wanted = 'PORTABLE'
    m.check(verdict == wanted, f'compared with the plan at the start: {verdict}, as it should')
    inside = plan['plan_digest'] if plan else 'none'
    m.check(all(f'{k}={v}\n' in said for k, v in (('PLAN_DIGEST', inside), ('IMAGE_PLAN_DIGEST', inside), ('PLAN_INTEGRITY', 'image-note'))), f'of the plan that the image was built with: {inside[:16]}')
    m.check('UNKNOWN' not in said, 'and it could read all that it was to compare')
    m.check(m.sh('systemctl show -P Result aios-inventory.service') == 'success', 'which is no failed unit, whatever it said')
    (out / f'{m.name}-reconcile.txt').write_text(said)
    (out / f'{m.name}-inventory.json').write_text(json.dumps(seen, indent=1))
    (out / f'{m.name}-inventory.txt').write_text(m.sh('aiosctl inventory'))


def desktop_uefi():
    """UEFI, from a USB stick: the desktop, used by mouse and keyboard, and turned off from its menu."""
    m = Machine('desktop-uefi')
    m.menu('AIOS with persistence', 'ret')
    m.up()
    if m.desktop():
        time.sleep(15)
        m.memory('memory_used_after_start_bytes')
        m.shares()
        machine_as_planned(m, 'VGA')
        m.press('taskbar', 'start')
        m.check(bool(m.until(lambda: m.part('start-menu', 'Settings'), 20)), 'a click on Start opens the menu')
        m.picture('start-menu')
        m.key('esc')
        m.sh('aios-shellctl launch aios-properties.desktop', user=True)
        m.check(bool(m.until(lambda: m.window('System Properties'), 60)), 'System Properties opens')
        time.sleep(4)
        m.picture('system-properties')
        m.key('alt', 'f4')
        m.check(bool(m.until(lambda: not m.window('System Properties'), 20)), 'and closes')
        m.sh('aios-shellctl launch pcmanfm-qt.desktop', user=True)
        m.check(bool(m.until(lambda: any(w['class'].startswith('pcmanfm') for w in (m.state() or {}).get('windows', [])), 90)), 'the file manager opens')
        m.sh('aios-shellctl launch qterminal.desktop', user=True)
        if m.check(bool(m.until(lambda: any(w['class'] == 'qterminal' and w['active'] for w in (m.state() or {}).get('windows', [])), 90)), 'the terminal opens'):
            time.sleep(5)
            m.type('aiosctl doctor\n')
            m.type('touch typed\n')
            m.check(bool(m.until(lambda: m.sh('ls /home/aios/typed; true') == '/home/aios/typed', 30)), 'what is typed arrives in the terminal')
            m.picture('files-and-terminal')
            m.sh('echo "udisksctl mount --no-user-interaction -b /dev/disk/by-label/COMPUTER >~/mount 2>&1; echo done >>~/mount" >/tmp/m')
            m.type('sh /tmp/m\n')
            answer = m.until(lambda: (lambda a: a if a.endswith('done') else None)(m.sh('cat /home/aios/mount')), 40) or ''
            m.check('NotAuthorized' in answer, "the person at the desktop cannot attach the computer's disk by a click: " + answer.splitlines()[0][:160])
        m.common('full')
        m.sh('pkill -x qterminal; pkill -x pcmanfm-qt; true')
        time.sleep(3)
        names = 'aios-shell|fvwm3|aios-session'
        usage = f"ps -eo comm=,rss= | awk '/^({names})/{{s+=$2}} END{{print s*1024}}'"
        m.numbers['desktop_rss_bytes'] = int(m.sh(usage))
        m.numbers['display_server_rss_bytes'] = int(m.sh("ps -C Xorg -o rss= | awk '{print $1*1024}'"))
        ticks = f"cat /proc/[0-9]*/stat 2>/dev/null | awk '/\\(({names})/{{s+=$14+$15}} END{{print s}}'"
        first = int(m.sh(ticks)); time.sleep(20); m.numbers['desktop_cpu_ticks_in_20_s'] = int(m.sh(ticks)) - first
        m.press('taskbar', 'start')
        m.press('start-menu', 'Session')
        time.sleep(1.5)
        m.key('up')                       # the last entry: Shut down
        m.key('ret')
        if m.check(bool(m.until(lambda: any(s['name'] == 'session-question' for s in (m.state() or {}).get('surfaces', [])), 30)), 'shutting down asks first'):
            m.picture('shut-down')
            m.off(lambda: m.key('alt', 's'))
            return m
    m.end()
    return m


def desktop_pressure():
    """The desktop while the runtime may not run anything: memory stalls as in core_pressure."""
    m = Machine('desktop-pressure')
    m.menu('AIOS with persistence', 'ret')
    m.up()
    m.check(m.sh('systemctl is-system-running --wait', 240) in ('running', 'degraded'), 'the start is complete')
    if m.desktop():
        def use():
            """How long the shell takes to answer and to open and close the Start menu, from inside."""
            took = m.sh('''for i in 1 2 3 4 5 6 7 8 9 10; do a=$(date +%s%N); aios-shellctl state >/dev/null; b=$(date +%s%N); aios-shellctl start >/dev/null; c=$(date +%s%N)
                aios-shellctl start >/dev/null; echo $((b-a)) $((c-b)); sleep 0.3; done''', user=True)
            rows = [[int(n) / 1e6 for n in l.split()] for l in took.splitlines()]
            return [round(sorted(r[i] for r in rows)[len(rows) // 2]) for i in (0, 1)]
        m.sh('aiosctl demo --seconds 600 >/tmp/demo 2>&1 &', user=True)
        told = lambda: (lambda s: json.loads(s)['entitlement'] if s.startswith('{') else {})(m.sh('aiosctl snapshot demo', user=True))
        m.check(bool(m.until(lambda: told().get('lanes'), 60)), 'the runtime runs')
        before = use()
        m.sh('''(systemd-run --quiet --scope -p MemoryHigh=32M -p MemoryMax=256M -p MemorySwapMax=0 timeout 60 bash -c 'x=$(head -c 100M /dev/zero | tr "\\0" a)' &) </dev/null >/dev/null 2>&1; true''')
        m.check(bool(m.until(lambda: (lambda e: e.get('pressure') == 'critical' and e.get('lanes') == 0)(told()), 50)), 'memory is critical and no lane may run')
        during = use()
        m.check(told().get('lanes') == 0, 'that was so all the time')
        m.press('taskbar', 'start')
        m.check(bool(m.until(lambda: m.part('start-menu', 'Settings'), 30)), 'the Start menu opens by mouse')
        m.picture('start-menu-without-lanes')
        m.key('esc')
        m.numbers['shell_ms_before_and_without_lanes'] = {'state': [before[0], during[0]], 'start_menu': [before[1], during[1]]}
        m.check(during[0] < 10 * before[0] + 500 and during[1] < 10 * before[1] + 500, f'the shell answers: {before} ms before, {during} ms now')
        # First the kernel: the program ends slowly while it is held, and the average of ten seconds falls
        # slowly after it. Then the runtime, which has to follow at once. Its limits are those of linux_parse.c.
        kernel = lambda: [float(x) for x in re.findall(r'avg10=([0-9.]+)', m.sh('cat /proc/pressure/memory'))]
        began = time.monotonic()
        m.check(bool(m.until(lambda: (lambda k: k[0] < 10 and k[1] < 1)(kernel()), 240)), f'the shortage is over for the kernel: {kernel()} %')
        calm = time.monotonic()
        m.check(bool(m.until(lambda: told().get('lanes'), 15)), 'lanes run again at once: %s' % {k: v for k, v in told().items() if k in ('lanes', 'pressure', 'reason')})
        m.numbers['shortage_over_ms'] = {'kernel': round(1000 * (calm - began)), 'then_lanes': round(1000 * (time.monotonic() - calm))}
    m.off(lambda: m.leave('poweroff'))
    return m


def desktop_memory():
    """The session as shipped, and again with the preset for little memory, in one machine."""
    m = Machine('desktop-memory')
    m.menu('AIOS with persistence', 'ret')
    m.up()
    m.check(m.sh('systemctl is-system-running --wait', 240) in ('running', 'degraded'), 'the start is complete')
    if m.desktop():
        time.sleep(20)
        m.memory('memory_used_bytes')
        m.shares()
        shipped = {k: m.numbers.pop(k) for k in ('memory_used_bytes', 'session_pss_bytes', 'pss_private_rss_bytes')}
        libraries = "p=$(pgrep -x Xorg); grep -oE '/lib(LLVM|gallium|GLX_mesa|EGL_mesa|glamoregl|glx)[^/ ]*' /proc/$p/maps | sort -u | xargs"
        m.check('LLVM' in m.sh(libraries), 'the X server as shipped has OpenGL: ' + m.sh(libraries))
        m.check('low-memory' in m.sh('aios-config preset low-memory && aios-config preset', user=True), 'the preset low-memory is in use')
        old = m.sh('pgrep -x aios-shell')
        m.sh('systemctl restart aios-desktop@tty1')
        m.check(bool(m.until(lambda: m.sh('pgrep -x aios-shell; true') not in ('', old) and m.state(), 180)), 'a new session is there')
        time.sleep(20)
        m.check('LLVM' not in m.sh(libraries), 'its X server does without: ' + m.sh(libraries))
        m.picture('low-memory')
        m.memory('memory_used_bytes')
        m.shares()
        m.numbers = {'shipped': shipped, 'low_memory': {k: m.numbers.pop(k) for k in ('memory_used_bytes', 'session_pss_bytes', 'pss_private_rss_bytes')}} | m.numbers
        m.press('taskbar', 'start')
        m.check(bool(m.until(lambda: m.part('start-menu', 'Settings'), 20)), 'a click on Start opens the menu')
        m.key('esc')
        m.sh('aios-shellctl launch qterminal.desktop', user=True)
        m.check(bool(m.until(lambda: any(w['class'] == 'qterminal' for w in (m.state() or {}).get('windows', [])), 90)), 'the terminal opens')
        m.sh('aios-config preset low-memory off', user=True)
        m.check(m.sh('ls /home/aios/.config/aios/*.json 2>/dev/null; true') == '', 'the preset is gone without a trace')
        m.sh('systemctl restart aios-desktop@tty1')
        m.check(bool(m.until(lambda: 'LLVM' in m.sh(libraries), 120)), 'and OpenGL is back')
    m.off(lambda: m.leave('poweroff'))
    return m


def desktop_bios():
    """BIOS, from a CD: the default entry by itself, with another graphics card."""
    m = Machine('desktop-bios', uefi=False, usb=False, card='virtio-vga')
    m.menu('text console')
    m.up()
    if m.desktop():
        machine_as_planned(m, 'virtio-vga')
        # Metro by the setting, a click on Start, and the keyboard; and the menu, which stays.
        surface = lambda name: next((s['at'] for s in (m.state() or {}).get('surfaces', []) if s['name'] == name), None)
        m.sh('aios-config set desktop start.mode metro && aios-config reload', user=True)
        m.press('taskbar', 'start')
        m.check(bool(m.until(lambda: surface('metro'), 30)) and surface('metro') == [0, 0, *m.size], f"Start opens Metro over the whole display: {surface('metro')} of {m.size}")
        time.sleep(3)
        m.picture('metro')
        m.key('esc')
        m.check(bool(m.until(lambda: not surface('metro'), 20)), 'Escape closes it')
        m.key('ctrl', 'alt', 's')
        m.check(bool(m.until(lambda: surface('start-menu'), 20)), 'the Start menu is there by its keys')
        m.picture('start-menu')
        m.key('esc')
        m.sh('aios-config set desktop start.mode menu', user=True)
        m.common('short')
        m.off(lambda: m.leave('poweroff'))
        return m
    m.end()
    return m


PAGES = r"""
import http.server
HEAVY = '<title>Heavy</title><p id=p>no script<script>const a=[];for(let i=0;i<2e5;i++)a.push({i,s:"row "+i});document.getElementById("p").textContent="made "+a.length+" rows"</script>'
class Page(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        b = (HEAVY if self.path == '/heavy' else f'<title>Page {self.path}</title><h1>Page {self.path}</h1><p>' + 'some words of a page ' * 400 + '<a href=/heavy>next</a>').encode()
        self.send_response(200); self.send_header('Content-Type', 'text/html'); self.send_header('Content-Length', str(len(b))); self.end_headers(); self.wfile.write(b)
http.server.ThreadingHTTPServer(('127.0.0.1', 8931), Page).serve_forever()
"""


def shortage(m, u, engine):
    """Another program takes nearly all memory of the machine, down to between the hard limit and the
    emergency reserve; the desktop has to stay usable, and nothing may be ended for it."""
    said = u('aiosctl sessions status')
    value, unit = re.search(r'^Never given to anybody +([\d.]+) (\w+)', said, re.M).groups()
    reserve = float(value) * {'MiB': 1, 'GiB': 1024}[unit]
    free = lambda: int(m.sh("awk '/^MemAvailable/{print int($2/1024)}' /proc/meminfo"))
    desktop = "pgrep -x 'aios-shell|fvwm3|Xorg|aios-inspector|aios-sessions' | sort | xargs"
    answers = lambda: sorted(int(x) for x in u('for i in $(seq 20); do a=$(date +%s%N); aios-shellctl state >/dev/null; b=$(date +%s%N); echo $(((b-a)/1000000)); sleep 0.1; done').split())
    before, there, quiet = free(), m.sh(desktop), answers()
    take = int(before - 1.25 * reserve)
    u(f'(setsid sh -c "(head -c {take}M /dev/zero; sleep 600) | tail -c {take + 64}M" >/dev/null 2>&1 &); true')
    opened = m.until(lambda: re.search('^  hard +open$', u('aiosctl sessions status'), re.M), 300)
    left, busy = free(), answers()
    (out / f'{m.name}-shortage.txt').write_text(u('aiosctl sessions status; aiosctl sessions') + m.sh('grep -E "^(Mem|Swap|Anon|Shmem)" /proc/meminfo; cat /proc/pressure/memory'))
    m.check(bool(opened) and left > reserve, f'{take} MiB are taken by somebody else, {left} of {before} MiB are left, and the hard breaker is open')
    m.numbers['shortage'] = {'available_before_mib': before, 'available_mib': left, 'shell_ms': quiet, 'shell_short_of_memory_ms': busy}
    m.check(busy[-1] < 2000, f'the desktop answers in {busy[10]} ms, {busy[-1]} at most; {quiet[10]} and {quiet[-1]} before')
    m.picture('shortage')
    if engine:
        # Used a moment ago, so it keeps its text; what runs it goes.
        m.check(bool(m.until(lambda: m.sh('pgrep -x obscura-worker; true') == '', 30)), 'the page in use has given its engine back: ' + u('aiosctl web list'))
        said = u('aiosctl web open http://127.0.0.1:8931/more 2>&1; true', 120)
        m.check('memory' in said and 'active' not in said, 'no new page now: ' + said)
    m.check(m.sh(desktop) == there and bool(m.window('System Properties')), 'nothing of the desktop has been ended, and no program')
    m.check(m.sh('grep -c . /proc/swaps') == '1' and m.sh("awk '/^oom_kill /{print $2}' /proc/vmstat") == '0', 'no swap, and the kernel had to end nothing')
    m.sh('pkill -x tail; true')
    m.check(bool(m.until(lambda: not re.search('^  .*(open|recovering)$', u('aiosctl sessions status'), re.M), 60)), 'when it is over all breakers close')
    if engine:
        said = u('aiosctl web open http://127.0.0.1:8931/more 2>&1; true', 120)
        m.check('active' in said, 'and pages are opened again: ' + said)


def desktop_sessions():
    """Applications and pages as sessions: what the policy makes of this machine, where state is
    kept, a program that is put away and comes back, and with the optional engine web pages."""
    m = Machine('desktop-sessions')
    m.menu('AIOS with persistence', 'ret')
    m.up()
    m.check(m.sh('systemctl is-system-running --wait', 240) in ('running', 'degraded'), 'the start is complete')
    if not m.desktop():
        m.end()
        return m
    u = lambda c, seconds=90: m.sh(c, seconds, user=True)
    said = m.until(lambda: (lambda t: t if 'Usable memory' in t else None)(u('aiosctl sessions status; true')), 60) or ''
    (out / f'{m.name}-status.txt').write_text(said)
    engine = 'aios-obscura' in build.get('optional_packages', [])
    m.check('Usable memory' in said, 'the desktop has started the session keeper')
    m.check(len(re.findall('memory only', said)) == 3, 'its state, temporary files and browser profiles are in memory only:\n' + '\n'.join(l for l in said.splitlines() if 'memory only' in l or 'disk' in l))
    m.check(('contained by a control group' in said) == engine, 'browser engines: ' + (re.findall('Browser engines +(.*)', said) or ['?'])[0])
    m.check(not re.search('^  .*(open|recovering)$', said, re.M), 'no breaker is open')
    m.numbers['policy'] = {k.strip(): v.strip() for k, v in re.findall(r'^(Usable memory|Never given to anybody|At once, at most) +(.*)$', said, re.M)}
    m.sh('aios-shellctl launch aios-properties.desktop; sleep 1; aios-shellctl launch aios-inspector.desktop', user=True)
    m.check(bool(m.until(lambda: m.window('Session Inspector') and m.window('System Properties'), 90)), 'two programs')
    number = lambda kind, name: next((l.split()[0] for l in u('aiosctl sessions').splitlines() if f' {kind} ' in l and name in l), None)
    one = m.until(lambda: number('instance', 'System Properties') or number('instance', 'aios-properties'), 30)
    m.check(bool(one), 'known to the keeper: ' + u('aiosctl sessions'))
    time.sleep(8)
    m.picture('inspector')
    said = u(f'aiosctl session dormant {one}')
    # One that is over and not yet collected by its parent has nothing any more, but pgrep names it.
    left = m.sh('pgrep -r R,S,D,T -x aios-properties; true')
    m.check('reconstructible' in said and left == '', f'one is put away, without a process: {said} {left} ' + m.sh('ps -o pid,ppid,stat,comm -C aios-properties --no-headers; true'))
    m.check(bool(m.until(lambda: not m.window('System Properties'), 10)), 'nor a window')
    began = time.monotonic()
    said = u(f'aiosctl session restore {one}')
    m.check('active' in said and bool(m.window('System Properties')), f'and comes back: {said}')
    m.numbers['program_restored_ms'] = round(1000 * (time.monotonic() - began))
    if engine:
        m.sh(f"cat >/tmp/page <<'P'\n{PAGES}\nP\nchmod 755 /tmp/page")
        u('systemd-run --user --quiet --unit pages python3 -I /tmp/page')
        m.check(bool(m.until(lambda: ':8931' in m.sh('ss -tlnH'), 30)), 'pages of its own')
        said = u('aiosctl web open http://127.0.0.1:8931/a; true')
        m.check('active' not in said, 'a page of this computer itself is not opened: ' + said)
        u('pkill -x aios-sessions; sleep 2; (setsid aios-run --delegate -- env AIOS_WEB_LOCAL=1 aios-sessions >/tmp/keeper 2>&1 &); true')
        m.check(bool(m.until(lambda: 'contained by' in u('aiosctl sessions status; true'), 30)), 'a keeper that may: ' + m.sh('cat /tmp/keeper'))
        began = time.monotonic()
        said = u('aiosctl web open http://127.0.0.1:8931/a')
        m.numbers['page_opened_ms'] = round(1000 * (time.monotonic() - began))
        m.check('active' in said and 'Page /a' in said, 'a page: ' + said)
        said = u('aiosctl web open http://127.0.0.1:8931/heavy', 120)
        page = next((l.split()[0] for l in said.splitlines() if 'Heavy' in l), '0')
        m.check('made 200000 rows' in u(f'aiosctl web read {page}'), 'one that its script writes: ' + said)
        # What the kernel charges the engines with, not what they say of themselves.
        charged = lambda: sum(int(x) for x in m.sh("for p in $(pgrep -x obscura-worker); do cat /sys/fs/cgroup$(sed -n 's/^0:://p' /proc/$p/cgroup)/memory.current; done").split())
        m.numbers['engines_charged_bytes'] = charged()
        limits = m.sh("for p in $(pgrep -x obscura-worker | head -1); do cd /sys/fs/cgroup$(sed -n 's/^0:://p' /proc/$p/cgroup); cat memory.max memory.swap.max; done").split()
        m.check(len(limits) == 2 and limits[0].isdigit() and limits[1] == '0', f'each engine has a limit and no swap: {limits}')
        m.check(m.sh("ss -tlnpH | grep -v 8931; true") == '', 'no engine listens')
        for _ in range(2):
            u('for i in $(aiosctl web list | awk \'$1 ~ /^[0-9]+$/{print $1}\'); do aiosctl web dormant $i; done')
        m.check(m.sh('pgrep -x obscura-worker; pgrep -x aios-obscura; true') == '' and u('aiosctl web list').count('reconstructible') == 2, 'dormant pages have no process: ' + u('aiosctl web list'))
        began = time.monotonic()
        said = u(f'aiosctl web restore {page}', 120)
        m.numbers['page_restored_ms'] = round(1000 * (time.monotonic() - began))
        m.check('active' in said and 'made 200000 rows' in u(f'aiosctl web read {page}'), 'restored: ' + said)
        m.picture('inspector-with-pages')
    shortage(m, u, engine)
    if engine:
        u('pkill -x aios-sessions; sleep 3')
        m.check(m.sh('pgrep -x obscura-worker; pgrep -x aios-obscura; true') == '', 'without the keeper no engine is left')
    m.off(lambda: m.leave('poweroff'))
    return m


def console_bios():
    """BIOS, from a USB stick: the entry without a desktop."""
    m = Machine('console-bios', uefi=False)
    m.menu('text console', 'c', 'ret')
    m.up()
    m.check(bool(m.until(lambda: m.sh('ps -o user= -C bash').find('aios') >= 0, 120)), 'somebody is logged in on the console')
    m.numbers['kernel_to_console_ms'] = round(int(m.sh('systemctl show -P ExecMainStartTimestampMonotonic getty@tty1')) / 1000)
    m.common('short')
    m.check(m.sh('pgrep -x Xorg; true') == '', 'no display server')
    m.type('aiosctl version\n')
    m.type('touch typed\n')
    m.check(bool(m.until(lambda: m.sh('ls /home/aios/typed; true') == '/home/aios/typed', 30)), 'what is typed arrives')
    m.picture('console')
    m.off(lambda: m.type('sudo poweroff\n'))
    return m


def safe_uefi():
    """UEFI, safe mode: no driver for the graphics card, factory settings."""
    m = Machine('safe-uefi')
    m.menu('AIOS, safe mode', 'down', 'down', 'ret')
    m.up()
    if m.desktop():
        m.check((m.state() or {}).get('factory') is True, 'factory settings')
        m.check('simpledrm' in m.sh('readlink /sys/class/drm/card0/device/driver; ls -l /sys/class/drm/card0/device/; dmesg | grep -i simpledrm'), 'the picture comes from the firmware')
    m.off(lambda: m.leave('poweroff'))
    return m


def safe_bios():
    m = Machine('safe-bios', uefi=False)
    m.menu('text console', 's', 'ret')
    m.up()
    if m.desktop():
        m.check((m.state() or {}).get('factory') is True, 'factory settings')
    m.off(lambda: m.leave('poweroff'))
    return m


def persist_missing():
    """Persistence chosen, and no such filesystem: the desktop comes all the same, and says so."""
    m = Machine('persist-missing', uefi=False)
    m.menu('text console', 'p', 'ret')
    m.up()
    if m.desktop():
        m.check(bool(m.until(lambda: any(w['title'] == 'Notice' for w in (m.state() or {}).get('windows', [])), 20)), 'the desktop says that nothing is kept')
        m.check('is not attached' in m.sh('aios-persist status'), 'and the command says why')
    m.off(lambda: m.leave('poweroff'))
    return m


def persist_uefi():
    """Persistence: set up by hand, and there again after a restart. Only what was chosen."""
    f = work / 'persist.img'
    f.unlink(missing_ok=True)
    subprocess.run(['truncate', '-s', '200M', f], check=True)
    subprocess.run(['mkfs.ext4', '-q', '-L', 'AIOS_PERSIST', f], check=True)
    m = Machine('persist-uefi', persist=f, limit=1500)
    m.menu('AIOS, text console', 'down', 'down', 'down', 'ret')           # not asked for in this entry
    m.up()
    m.check('was not asked for' in m.sh('aios-persist status'), 'a filesystem that is there is not used unasked')
    m.check('Nothing is persistent yet' in m.sh('aios-persist init') and m.sh('aios-persist enable settings documents') and m.code == 0, 'set up by hand')
    m.text = b''
    m.leave('reboot', 'umount /run/aios/persist')
    m.menu('AIOS with persistence', 'down', 'ret')
    m.up()
    if m.desktop():
        m.check(m.sh('systemctl is-active aios-persist.service') == 'active', 'attached at the start')
        m.sh('aios-config set desktop clock.seconds true; echo letter >~/Documents/letter; echo gone >~/gone; sync', user=True)
        m.check(m.code == 0, 'settings and a document written')
        m.text = b''
        m.leave('reboot')
        m.menu('AIOS with persistence', 'down', 'ret')
        m.up()
        if m.desktop():
            m.check(m.sh('aios-config show desktop clock.seconds', user=True) == 'true', 'the setting is back')
            m.check(m.sh('cat /home/aios/Documents/letter') == 'letter', 'the document is back')
            m.check(m.sh('ls /home/aios/gone 2>/dev/null; true') == '', 'the rest is gone')
            m.check(m.sh('cat /run/aios-persist/active') == 'settings documents', 'and System Properties can tell')
            m.check(not any(w['title'] == 'Notice' for w in m.state()['windows']), 'no warning, as it works')
    m.leave('poweroff')
    m.until(lambda: m.do('query-status')['status'] == 'shutdown', 120)
    m.check(m.do('query-status')['status'] == 'shutdown', 'the system turns the machine off')
    m.do('quit')
    m.q.wait(30)
    check = subprocess.run(['e2fsck', '-fn', f], capture_output=True, text=True)
    m.check(check.returncode == 0, 'the filesystem was closed properly')
    m.end()
    f.unlink()
    return m


of_desktop, of_core = (desktop_uefi, desktop_bios, console_bios, persist_uefi, persist_missing, safe_uefi, safe_bios, desktop_memory, desktop_pressure, desktop_sessions), (core_uefi, core_bios, core_pressure)


def run(name):
    try:
        return name, scenarios[name](), None
    except Exception:
        said = ''.join(f.read_text(errors='replace')[-2000:] for f in work.glob(name.replace('_', '-') + '/qemu.log'))
        return name, None, traceback.format_exc() + ('QEMU said: ' + said if said else '')


if __name__ == '__main__':
    a = argparse.ArgumentParser()
    a.add_argument('--image', type=pathlib.Path, default='/out/image')
    a.add_argument('--only', default='')
    a.add_argument('--jobs', type=int, default=2)
    a.add_argument('--out', type=pathlib.Path)
    a.add_argument('--memory', type=int, default=3072)
    a = a.parse_args()
    memory = a.memory
    if not (a.image / 'build.json').exists():
        sys.exit(f'no image in {a.image}; build it first (make live-image)')
    build = json.loads((a.image / 'build.json').read_text())
    iso, version = a.image / build['image'], build['own_packages']['aios-runtime']['version'].split('-')[0]
    scenarios = {f.__name__: f for f in (of_core if build.get('profile') == 'core' else of_desktop)}
    names = a.only.split(',') if a.only else list(scenarios)
    if set(names) - set(scenarios):
        sys.exit(f'this image has the scenarios {", ".join(scenarios)}')
    out = a.out or pathlib.Path('/out') / a.image.name.replace('image', 'qemu', 1)
    out.mkdir(parents=True, exist_ok=True)
    work = pathlib.Path(tempfile.mkdtemp(prefix='qemu-', dir='/build'))

    def stop(*_):
        """Told to end. As the first process of the builder this one must say so itself."""
        subprocess.run(['pkill', '-P', str(os.getpid()), 'qemu-system'], check=False)
        shutil.rmtree(work, ignore_errors=True)
        os._exit(143)

    signal.signal(signal.SIGTERM, stop)
    kvm = os.access('/dev/kvm', os.W_OK)
    print('acceleration:', 'KVM' if kvm else 'none, software emulation', flush=True)
    total, bad, numbers = 0, False, {'acceleration': 'kvm' if kvm else 'tcg', 'processors': 2, 'memory_mb': memory, 'iso_sha256': digest(iso)}
    try:
        with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
            for name, m, error in pool.map(run, names):
                if error:
                    print(error, file=sys.stderr)
                ok = not error and not m.failures
                bad |= not ok
                total += m.checks if m else 0
                numbers[name] = m.numbers if m else {}
                print(f'SCENARIO={name} ASSERTIONS={m.checks if m else 0} RESULT={"PASS" if ok else "FAIL"}', flush=True)
    finally:
        subprocess.run(['pkill', '-P', str(os.getpid()), 'qemu-system'], check=False)
        shutil.rmtree(work, ignore_errors=True)
    (out / 'measurements.json').write_text(json.dumps(numbers, indent=1) + '\n')
    print(f'SUITE={out.name.replace("-", "_")} ASSERTIONS={total} RESULT={"FAIL" if bad else "PASS"}')
    sys.exit(bad)
