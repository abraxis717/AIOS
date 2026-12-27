#!/usr/bin/env python3
"""tools/aios-run --delegate with a real systemd: an AIOS core image that exists already is
started in a virtual machine, and the logged-in user runs the tests of managed workloads in a
group that systemd has given them.

    systemd_vm.py --image DIRECTORY --build DIRECTORY --tools DIRECTORY [--harness FILE]

--image: as made by make live-image PROFILE=core; only read. --build: from make
workload-vm-programs. --tools: with aios-run. Nothing is built into the image: the programs are
on a second, virtual stick. So this says something of the script and of systemd, and nothing
new of the image, which may be of an older version.
"""
import argparse, importlib.util, json, os, pathlib, shutil, sys, tarfile, tempfile

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('--image', required=True, type=pathlib.Path)
p.add_argument('--build', required=True, type=pathlib.Path)
p.add_argument('--tools', required=True, type=pathlib.Path)
p.add_argument('--harness', type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[2] / 'distribution/arch/scripts/qemu_test.py')
a = p.parse_args()
spec = importlib.util.spec_from_file_location('qemu_test', a.harness)
q = importlib.util.module_from_spec(spec)
spec.loader.exec_module(q)
build = json.loads((a.image / 'build.json').read_text())
q.build, q.iso, q.version = build, a.image / build['image'], ''
q.kvm = os.access('/dev/kvm', os.W_OK)
q.out = q.work = pathlib.Path(tempfile.mkdtemp(prefix='systemd-', dir='/build' if os.path.isdir('/build') else None))
print('acceleration:', 'KVM' if q.kvm else 'none, software emulation', ' image:', build['image'], q.digest(q.iso), flush=True)
m = None
try:
    stick = q.work / 'programs.tar'
    with tarfile.open(stick, 'w') as t:
        for f in sorted(a.build.iterdir()):
            if f.name.startswith(('test_', 'aios')) or f.name.endswith('_guest'):
                t.add(f, f.name)
        t.add(a.tools / 'aios-run', 'aios-run')
    with open(stick, 'ab') as f:
        f.truncate(-(-stick.stat().st_size // 1048576) * 1048576)
    m = q.Machine('systemd', persist=stick, limit=420)
    m.menu('AIOS core with persistence')
    m.up()
    m.check(bool(m.until(lambda: m.sh('ps -o user= -C bash').find('aios') >= 0, 120)), 'somebody is logged in on the console')
    print(m.sh('uname -sr; systemctl --version | head -1; cat /proc/swaps; mkdir /run/w && for d in /dev/sd?; do tar -tf $d aios-run >/dev/null 2>&1 && tar -xf $d --no-same-owner -C /run/w; done; mount -o remount,exec /run; ls /run/w'))
    # Every fifth program of test_process_cycles aborts. Nothing of the system may be told to look at it.
    crashes = 'journalctl -b -q --no-pager SYSLOG_IDENTIFIER=systemd-coredump | wc -l'
    before = m.sh(crashes)
    print('core_pattern:', m.sh('cat /proc/sys/kernel/core_pattern'), ' reports:', before)
    env = 'AIOS_GUEST=/run/w/workload_guest AIOS_ELPIS_GUEST=/run/w/elpis_contract_guest '
    print(m.sh('/run/w/aios-run --show --memory 1G --delegate /run/w/test_process_contained', user=True))
    for name in ('test_process_contained', 'test_process_cycles', 'test_elpis_transport', 'aios-elpis-check'):
        said = m.sh(f'{env}/run/w/aios-run --memory 1G --cpus 2 --delegate -- /run/w/{name}', 200, user=True)
        print(said, flush=True)
        if name == 'aios-elpis-check':
            m.check('STATIC_CONTRACT=PASS' in said and 'LIVE_EXTERNAL_RUNTIME=NOT_RUN' in said, name + ' reports')
        else:
            m.check(m.code == 0 and 'RESULT=PASS' in said, name)
    said = m.sh("""/run/w/aios-run --memory 64M --delegate -- sh -c 'cat "${AIOS_GROUP%/*}/memory.max"; cat /proc/self/cgroup; echo "$1"' sh '${HOME} $HOME "a  b" *'""", user=True).split('\n')
    print(said)
    m.check(said[0] == '67108864' and said[1].endswith('/supervisor'), 'the limit is for all of it together')
    m.check(said[2:] == ['${HOME} $HOME "a  b" *'], 'arguments arrive as they were given')
    after = m.sh(crashes)
    print('lines of the kernel about cores that were not written:', m.sh('journalctl -b -k --no-pager | grep -c RLIMIT_CORE'))
    m.check(before == after and m.sh('ls /var/lib/systemd/coredump') == '', f'no crash was reported to the system ({before}, {after})')
    left = m.sh('find /sys/fs/cgroup -name "aios-*" -path "*workloads*"; find /sys/fs/cgroup -type d -name workloads; pgrep -u aios -l guest')
    m.check(left == '', 'nothing is left of it: ' + (left or 'nothing'))
    m.leave('poweroff')
    m.until(lambda: m.do('query-status')['status'] == 'shutdown', 60)
finally:
    if m:
        m.q.kill()
        m.q.wait()
    shutil.rmtree(q.work, ignore_errors=True)
print(f'SUITE=workloads_with_systemd ASSERTIONS={m.checks} RESULT={"FAIL" if m.failures else "PASS"}')
sys.exit(bool(m.failures))
