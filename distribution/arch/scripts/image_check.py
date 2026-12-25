#!/usr/bin/env python3
"""Looks into the live image without starting it: image_check.py [IMAGE-DIRECTORY]

Inside the builder (make live-image-check). Checksums, both ways to boot, what is in the
boot entries and in the root filesystem, that nothing of the builder is in there, and
that no file was left out which the image could use.
"""
import fnmatch, hashlib, json, pathlib, posixpath, re, subprocess, sys, tempfile

directory = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else '/out/image')
build = json.loads((directory / 'build.json').read_text())
kind = build['profile']
graphical = kind != 'core'
iso = directory / build['image']
count = 0


def check(ok, what):
    global count
    count += 1
    print('ok' if ok else 'FAILED', count, '-', what)
    if not ok:
        print('SUITE=image RESULT=FAIL')
        sys.exit(1)


def run(*c):
    return subprocess.run([str(x) for x in c], capture_output=True, text=True, check=True).stdout


def digest(path, kind='sha256'):
    h = hashlib.new(kind)
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


sums = dict(reversed(l.split()) for l in (directory / 'SHA256SUMS').read_text().splitlines())
check(all(digest(directory / f) == s for f, s in sums.items()) and iso.name in sums, f'SHA256SUMS: {len(sums)} files')
check(sums[iso.name] == build['image_sha256'] and iso.stat().st_size == build['image_bytes'], 'build.json describes this image')

boot = subprocess.run(['xorriso', '-indev', iso, '-report_el_torito', 'plain', '-report_system_area', 'plain'], capture_output=True, text=True).stdout
check(re.search(r'El Torito boot img .*BIOS\s+y', boot), 'starts from a CD with BIOS')
check(re.search(r'El Torito boot img .*UEFI\s+y', boot), 'starts from a CD with UEFI')
check('isohybrid' in boot and 'MBR' in boot, 'starts from a USB stick with BIOS')
check(re.search(r'MBR partition .*0xef|GPT partition', boot), 'has an EFI partition for a USB stick with UEFI')

with tempfile.TemporaryDirectory(dir='/build') as t:
    t = pathlib.Path(t)
    subprocess.run(['xorriso', '-osirrox', 'on', '-indev', iso, '-extract', '/aios/x86_64', t / 'root', '-extract', '/loader', t / 'loader', '-extract', '/boot', t / 'boot'], check=True, capture_output=True)
    image = t / 'root/airootfs.sfs'
    check(digest(image, 'sha512') == (t / 'root/airootfs.sha512').read_text().split()[0], 'the root filesystem matches its checksum')
    entries = {f.name: f.read_text() for f in (t / 'loader/entries').glob('*.conf')}
    menu = '\n'.join(f.read_text() for f in t.glob('boot/syslinux/*.cfg'))
    options = [l for e in entries.values() for l in e.splitlines() if l.startswith('options')] + re.findall(r'^APPEND archiso.*$', menu, re.M)
    n = 4 if graphical else 3
    check(len(entries) == n and len(options) == 2 * n, f'{n} entries with either firmware')
    check(graphical or all('nomodeset' in o.split() for o in options), 'graphics drivers only where their firmware is')
    for word in ('systemd.gpt_auto=no', 'systemd.swap=no', 'noresume', 'efi_pstore.pstore_disable=1', 'copytoram=n', 'systemd.ssh_auto=no'):
        check(all(word in o.split() for o in options), f'every entry has {word}')
    check(sum('aios.persist=on' in o for o in options) == 2 and not any('cow_label' in o or 'cow_device' in o for o in options), 'persistence only in its own entry')
    listing = run('unsquashfs', '-lln', image)
    files = {}
    for l in listing.splitlines():
        m = re.match(r'(\S{10}) (\d+)/(\d+)\s+\S+(?:, *\d+)? \S+ \S+ squashfs-root(/.*?)(?: -> (.*))?$', l)
        if m:
            files[m[4]] = (m[1], int(m[2]), int(m[3]), m[5])
    check(len(files) > 10000, f'{len(files)} files in the root filesystem')
    wanted = ['/etc/fstab', '/etc/shadow', '/etc/passwd', '/etc/mdadm.conf', '/etc/machine-id', '/etc/pacman.d/mirrorlist', '/etc/sudoers.d/aios-live']
    subprocess.run(['unsquashfs', '-q', '-n', '-d', t / 'some', image, *(w[1:] for w in wanted)], check=True, capture_output=True)
    text = {w: (t / 'some' / w[1:]).read_text() for w in wanted}
    # What the kernel's modules ask for, and which of it a package had but the image has not.
    subprocess.run(['unsquashfs', '-q', '-n', '-d', t / 'modules', image, 'usr/lib/modules'], check=True, capture_output=True)
    modules = sorted((t / 'modules').rglob('*.ko.zst'))
    asked = set(subprocess.run(['xargs', '-d', '\n', 'modinfo', '-F', 'firmware'], input='\n'.join(map(str, modules)), capture_output=True, text=True).stdout.split('\n')) - {''}
    # The first archive in there, which the processor's microcode has to be in.
    subprocess.run(['xorriso', '-osirrox', 'on', '-indev', iso, '-extract', '/aios/boot/x86_64', t / 'kernel'], check=True, capture_output=True)
    early = run('bsdtar', '-tf', t / 'kernel/initramfs-linux.img').split()
    check({'kernel/x86/microcode/GenuineIntel.bin', 'kernel/x86/microcode/AuthenticAMD.bin'} <= set(early), 'microcode for Intel and AMD is loaded first')
    start = (t / 'kernel/initramfs-linux.img').stat().st_size
    check(start < 90 << 20, f'what is loaded before the system: {start >> 20} MiB')

check(not [l for l in text['/etc/fstab'].splitlines() if l.strip() and not l.startswith('#')], 'fstab is empty')
check('AUTO -all' in text['/etc/mdadm.conf'], 'no RAID array is assembled by itself')
check(all(l.split(':')[1] in ('*', '!', '!*', '!!', '') and (l.split(':')[1] or l.startswith('root')) for l in text['/etc/shadow'].splitlines()), 'no account has a password')
check('uninitialized' in text['/etc/machine-id'], 'every start gets an identity of its own')
check(re.search(r'^Server = https://', text['/etc/pacman.d/mirrorlist'], re.M), 'pacman has a mirror')
masked = 'systemd-repart systemd-boot-update systemd-boot-random-seed systemd-boot-clear-sysfail systemd-bless-boot systemd-efivars-clear systemd-hibernate-clear systemd-pstore systemd-tpm2-setup systemd-tpm2-setup-early systemd-tpm2-clear'.split()
check(all(files.get(f'/etc/systemd/system/{u}.service', [''] * 4)[3] == '/dev/null' for u in masked), 'services that change this computer are masked')
check(files['/etc/sudoers.d/aios-live'][:3] == ('-r--r-----', 0, 0), 'sudo rule belongs to root')
for f in ('/usr/lib/libaios.so.1', '/usr/bin/aiosctl', '/usr/bin/aios-run', '/usr/bin/aios-persist', '/usr/lib/systemd/system-generators/aios-live-generator'):
    check(f in files, f)
for f in ('/usr/bin/aios-session', '/usr/bin/aios-shell', '/usr/lib/qt6/plugins/styles/aiosstyle.so', '/usr/lib/qt6/plugins/aios/aioshttp.so', '/usr/share/aios/desktop/start-logo.png',
          '/usr/lib/systemd/system/aios-desktop@.service', '/usr/bin/fvwm3', '/usr/bin/Xorg', '/usr/bin/xterm', '/usr/lib/xorg/modules/drivers/modesetting_drv.so'):
    check((f in files) == graphical, f if graphical else 'not in this image: ' + f)
found = [f for f in files if re.search(r'/lib(X11|Qt6\w+|GL|wayland-client|cairo)\.so', f)]
check(bool(found) == graphical, f'{len(found)} graphical libraries')
# Firmware: exclude/unreachable names files; some of them, by older names, were asked for once.
firmware = {re.sub(r'\.(zst|xz)$', '', f.removeprefix('/usr/lib/firmware/')) for f in files if f.startswith('/usr/lib/firmware/')}
source = pathlib.Path('/aios/distribution/arch/archiso/exclude')
left_out = [l.strip() for f in ('unreachable', 'optional') for l in (source / f).read_text().splitlines() if l.startswith('usr/lib/firmware/')]
missed = [a for a in asked if any(fnmatch.fnmatch('usr/lib/firmware/' + a, p) for p in left_out) and 'prestera' not in a]
newer = [a for a in missed if re.search(r'-535\.113\.01\.bin$', a) and a.replace('535.113.01', '570.144') in firmware]
check(len(asked) > 2000 and (sorted(missed) == sorted(newer) or not graphical and all('nvidia/' in a for a in missed)), f'of {len(asked)} firmware files that {len(modules)} modules ask for, none was left out without a newer one: {sorted(set(missed) - set(newer))[:3]}')
dangling = [f for f, v in files.items() if f.startswith('/usr/lib/firmware/') and v[3] and posixpath.normpath(posixpath.join(posixpath.dirname(f), v[3])) not in files]
check(not dangling, f'no firmware link leads nowhere: {dangling[:3]}')
licenses = [f for f in files if f.startswith('/usr/share/licenses/')]
check(len(licenses) > 300, f'{len(licenses)} license files and directories are in the image')
enabled = sorted(f.split('/')[-1] for f in files if re.match(r'/etc/systemd/system/[^/]+\.wants/.', f))
check(enabled == ['NetworkManager.service', 'getty@tty1.service', 'remote-fs.target', 'systemd-userdbd.socket'], f'enabled: {" ".join(enabled)}')
strange = [f for f in files if re.match(r'/(aios|build|out)(/|$)', f) or 'aios-builder' in f or f.startswith('/etc/ssh/ssh_host') or f.startswith('/var/cache/pacman/pkg/') or f.endswith('10-aios-mirrors.hook')]
check(not strange, f'nothing of the builder: {strange[:3]}')
packages = [l.split('\t')[0] for l in (directory / 'packages.txt').read_text().splitlines()[1:]]
check(not [p for p in packages if re.match(r'nvidia', p)], f'no proprietary graphics driver among {len(packages)} packages')
check('aios-runtime' in packages and len(packages) == build['packages'], 'the package list is complete')
print(f'SUITE={directory.name.replace("-", "_")} ASSERTIONS={count} RESULT=PASS')
