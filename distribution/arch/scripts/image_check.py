#!/usr/bin/env python3
"""Looks into the live image without starting it: image_check.py [IMAGE-DIRECTORY]

Inside the builder (make live-image-check). Checksums, both ways to boot, what is in the
boot entries and in the root filesystem, and that nothing of the builder is in there.
"""
import hashlib, json, pathlib, re, subprocess, sys, tempfile

directory = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else '/out/image')
build = json.loads((directory / 'build.json').read_text())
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
    check(len(entries) == 4 and len(options) == 8, 'four entries with either firmware')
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

check(not [l for l in text['/etc/fstab'].splitlines() if l.strip() and not l.startswith('#')], 'fstab is empty')
check('AUTO -all' in text['/etc/mdadm.conf'], 'no RAID array is assembled by itself')
check(all(l.split(':')[1] in ('*', '!', '!*', '!!', '') and (l.split(':')[1] or l.startswith('root')) for l in text['/etc/shadow'].splitlines()), 'no account has a password')
check('uninitialized' in text['/etc/machine-id'], 'every start gets an identity of its own')
check(re.search(r'^Server = https://', text['/etc/pacman.d/mirrorlist'], re.M), 'pacman has a mirror')
masked = 'systemd-repart systemd-boot-update systemd-boot-random-seed systemd-boot-clear-sysfail systemd-bless-boot systemd-efivars-clear systemd-hibernate-clear systemd-pstore systemd-tpm2-setup systemd-tpm2-setup-early systemd-tpm2-clear'.split()
check(all(files.get(f'/etc/systemd/system/{u}.service', [''] * 4)[3] == '/dev/null' for u in masked), 'services that change this computer are masked')
check(files['/etc/sudoers.d/aios-live'][:3] == ('-r--r-----', 0, 0), 'sudo rule belongs to root')
for f in ('/usr/lib/libaios.so.1', '/usr/bin/aiosctl', '/usr/bin/aios-session', '/usr/bin/aios-shell', '/usr/lib/qt6/plugins/styles/libaiosstyle.so', '/usr/lib/systemd/system-generators/aios-live-generator', '/usr/share/aios/desktop/start-logo.png',
          '/usr/bin/fvwm3', '/usr/bin/Xorg', '/usr/bin/xterm', '/usr/lib/xorg/modules/drivers/modesetting_drv.so'):
    check(f in files, f)
enabled = sorted(f.split('/')[-1] for f in files if re.match(r'/etc/systemd/system/[^/]+\.wants/.', f))
check(enabled == ['NetworkManager.service', 'getty@tty1.service', 'remote-fs.target', 'systemd-userdbd.socket'], f'enabled: {" ".join(enabled)}')
strange = [f for f in files if re.match(r'/(aios|build|out)(/|$)', f) or 'aios-builder' in f or f.startswith('/etc/ssh/ssh_host') or f.startswith('/var/cache/pacman/pkg/') or f.endswith('10-aios-mirrors.hook')]
check(not strange, f'nothing of the builder: {strange[:3]}')
packages = [l.split('\t')[0] for l in (directory / 'packages.txt').read_text().splitlines()[1:]]
check(not [p for p in packages if re.match(r'nvidia', p)], f'no proprietary graphics driver among {len(packages)} packages')
check('aios-runtime' in packages and len(packages) == build['packages'], 'the package list is complete')
print(f'SUITE=image ASSERTIONS={count} RESULT=PASS')
