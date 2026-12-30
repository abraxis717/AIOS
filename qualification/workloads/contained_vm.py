#!/usr/bin/env python3
"""Runs the tests that need a delegated control group (cgroup v2) under a real kernel in a small
virtual machine, for hosts that have none to give.

    contained_vm.py --kernel VMLINUZ --build DIRECTORY [--qemu PROGRAM] [--log FILE] [--memory MIB] [--with FILE=PATH]... [PROGRAM[:ARG...]...]

DIRECTORY holds vm_init, the programs and what they start, *_guest, all statically linked (make
workload-vm-programs). Without PROGRAM: the tests of managed workloads that need real control
groups, and those of the Elpis profile, for which nothing of Elpis is there or run. The machine has 2 processors, 1.5 GB or as told, the files of this list in memory, and nothing else: no disk, no
network. With KVM if there is one and software emulation otherwise, where the kernel is as real
and all times are longer: do not read them as measurements of a computer.

Exit status 0 only if every program ended with 0 and left nothing behind.
"""
import argparse, os, pathlib, re, struct, subprocess, sys, tempfile, time


def cpio(entries):
    """An initramfs, format newc: (name, mode, contents)."""
    out = bytearray()
    for i, (name, mode, data) in enumerate(entries + [('TRAILER!!!', 0, b'')]):
        raw = name.encode() + b'\0'
        out += b'070701' + b''.join(b'%08X' % n for n in (i + 1, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(raw), 0)) + raw
        out += b'\0' * (-len(out) % 4) + data
        out += b'\0' * (-len(out) % 4)
    return bytes(out)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--kernel', required=True, type=pathlib.Path)
    p.add_argument('--build', required=True, type=pathlib.Path)
    p.add_argument('--qemu', default='qemu-system-x86_64')
    p.add_argument('--log', type=pathlib.Path)
    p.add_argument('--limit', type=int, default=600, help='seconds until the machine is stopped')
    p.add_argument('--memory', type=int, default=1536, help='of the machine, in MiB')
    p.add_argument('--with', dest='extra', action='append', default=[], metavar='FILE=PATH', help='one more program or library, and where it is in the machine')
    p.add_argument('programs', nargs='*', default=['test_process_contained', 'test_process_cycles',
                                                            'aios-elpis-check', 'test_elpis_transport', 'test_web_pages'])
    a = p.parse_args()
    runs = [x.split(':') for x in a.programs]
    names = sorted({r[0] for r in runs} | {g.name for g in a.build.glob('*_guest')})
    entries = [(d, 0o040755, b'') for d in ('bin', 'dev', 'proc', 'sys', 'tmp')]
    entries += [('init', 0o100755, (a.build / 'vm_init').read_bytes())]
    entries += [('bin/' + n, 0o100755, (a.build / n).read_bytes()) for n in names]
    entries += [('run.list', 0o100644, ''.join('/bin/' + ' '.join(r) + '\n' for r in runs).encode())]
    for one in a.extra:
        source, target = one.split('=', 1)
        parts = target.strip('/').split('/')
        entries += [(d, 0o040755, b'') for d in ('/'.join(parts[:i]) for i in range(1, len(parts))) if d not in {e[0] for e in entries}]
        entries += [('/'.join(parts), 0o100755, pathlib.Path(source).read_bytes())]
    kvm = os.access('/dev/kvm', os.R_OK | os.W_OK)
    with tempfile.TemporaryDirectory() as d:
        ram = pathlib.Path(d, 'initramfs')
        ram.write_bytes(cpio(entries))
        command = [a.qemu, '-machine', 'q35', '-accel', 'kvm' if kvm else 'tcg,thread=multi', '-cpu', 'host' if kvm else 'max', '-smp', '2', '-m', str(a.memory),
                   '-nodefaults', '-display', 'none', '-no-reboot', '-serial', 'stdio', '-kernel', str(a.kernel), '-initrd', str(ram),
                   '-append', 'console=ttyS0 quiet panic=-1 cgroup_no_v1=all']
        began = time.monotonic()
        try:
            text = subprocess.run(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=a.limit).stdout
        except subprocess.TimeoutExpired as e:
            text = (e.stdout or b'') + b'\nMACHINE STOPPED after its time\n'
    text = re.sub(r'\x1b\[[0-9;?]*[A-Za-z]|\x1bc', '', text.decode(errors='replace')).replace('\r', '')
    text = f'ACCELERATION {"kvm" if kvm else "none (software emulation)"}\n' + text + f'SECONDS {time.monotonic() - began:.0f}\n'
    if a.log:
        a.log.write_text(text)
    print(text, end='')
    results = re.findall(r'^RESULT /bin/(\S+) (\d+)$', text, re.M)
    good = [n for n, code in results if code == '0'] == [r[0] for r in runs] and '\nMACHINE DONE\n' in text
    print('RESULT=' + ('PASS' if good else 'FAIL'))
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
