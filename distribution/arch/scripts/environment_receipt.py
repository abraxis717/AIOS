#!/usr/bin/env python3
"""Writes what the logs of qualify.sh say as a receipt: environment_receipt.py OUT RECEIPT

Nothing is entered by hand. A stage without a log is NOT_RUN and makes the whole PARTIAL.
"""
import hashlib, json, pathlib, platform, re, subprocess, sys

out, receipt = map(pathlib.Path, sys.argv[1:3])
stages = 'packages package_check desktop desktop_soak image image-check qemu image-core image-core-check qemu-core'.split()


def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def load(path):
    try:
        return json.loads((out / path).read_text())
    except OSError:
        return {}


revision = dict(l.split(' ', 1) for l in (out / 'source/revision').read_text().splitlines())
arms, total = [], 0
for name in stages:
    log = out / 'results' / (name + '.log')
    if not log.exists():
        arms.append({'name': name, 'result': 'NOT_RUN'})
        continue
    text = log.read_text(errors='replace')
    status = re.search(r'^EXIT=(\d+)$', text, re.M)
    suites = [{'name': m[1], 'assertions': int(m[2]), 'result': m[3]} for m in re.finditer(r'^SUITE=(\S+) ASSERTIONS=(\d+) RESULT=(\S+)$', text, re.M)]
    scenarios = {m[1]: {'assertions': int(m[2]), 'result': m[3]} for m in re.finditer(r'^SCENARIO=(\S+) ASSERTIONS=(\d+) RESULT=(\S+)$', text, re.M)}
    good = status and status[1] == '0' and all(s['result'] == 'PASS' for s in suites)
    arms.append({'name': name, 'result': 'PASS' if good else 'FAIL', 'exit': int(status[1]) if status else None,
                 'assertions': sum(s['assertions'] for s in suites), 'suites': suites, 'scenarios': scenarios, 'log_sha256': digest(log)})
    # The runtime's tests, then those of the desktop. CMake 4.5 names failures only if there are any.
    if ctest := re.findall(r'(\d+)% tests passed(?:, (\d+) tests failed)? out of (\d+)', text):
        arms[-1]['ctest'] = [{'failed': int(failed or 0), 'total': int(of)} for _, failed, of in ctest]
    total += arms[-1]['assertions']
results = {a['result'] for a in arms}
status = 'FAIL' if 'FAIL' in results else 'PARTIAL' if 'NOT_RUN' in results else 'PASS'
images = {}
for name in ('image', 'image-core'):
    if build := load(name + '/build.json'):
        images[build['profile']] = {k: build.get(k) for k in ('image', 'image_bytes', 'image_sha256', 'packages', 'installed_bytes', 'files_bytes', 'builder', 'package_source', 'snapshot', 'build_seconds')} | {
            'manifests_sha256': {f: digest(out / name / f) for f in ('build.json', 'packages.txt', 'dependencies.txt', 'SHA256SUMS') if (out / name / f).exists()}}
measured = {'desktop_on_virtual_display': load('desktop/measurements.json'), 'virtual_machines': load('qemu/measurements.json'), 'virtual_machines_core': load('qemu-core/measurements.json'), 'desktop_soak': load('desktop-soak/soak.json'), 'runtime_idle': load('packages/runtime-idle.json')}
distribution = 'unknown'
for l in open('/etc/os-release'):
    if l.startswith('PRETTY_NAME='):
        distribution = l.split('=', 1)[1].strip().strip('"')
receipt.write_text(json.dumps({
    'phase': 'AIOS_S10_ENVIRONMENT', 'status': status,
    'source_head': revision['commit'], 'source_state': revision['state'], 'source_archive_sha256': revision['archive_sha256'],
    'platform': f'{platform.system()} {platform.machine()}; Arch Linux root on {distribution}; kernel {platform.release()}',
    'assertions_total': total, 'arms': arms,
    'packages_sha256': {p.name: digest(p) for p in sorted((out / 'packages').glob('*.pkg.tar.zst'))},
    'images': images,
    'pictures_sha256': {str(p.relative_to(out)): digest(p) for d in ('desktop', 'qemu', 'qemu-core') for p in sorted((out / d).glob('*.png'))},
    'measurements': measured,
    'physical_usb_boot': 'NOT_TESTED', 'default_live_persistence': 'DISABLED', 'darwin_qualification': 'DEFERRED_LOCAL_HOST',
    'historical_source_parity': 'BLOCKED', 'external_application_integrated': False, 'canonical_promoted': False, 'production_qualified': False,
}, indent=1) + '\n')
print(f'STATUS={status} ASSERTIONS={total} RECEIPT_SHA256={digest(receipt)}')
sys.exit(status == 'FAIL')
