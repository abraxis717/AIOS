#!/usr/bin/env python3
"""Inside the builder: writes what the image is made of next to it.

    image_manifest.py ROOT OUT ISO SOURCE SECONDS KIND [PLAN PACKAGES]

packages.txt      name, version, size, licenses, repository of every package
dependencies.txt  what each package needs
build.json        source revision, tools, options and sizes
"""
import hashlib, json, os, pathlib, subprocess, sys

root, out, iso, profile = map(pathlib.Path, sys.argv[1:5])
seconds = int(sys.argv[5])
plan = json.loads(pathlib.Path(sys.argv[7]).read_text()) if len(sys.argv) > 7 else None

def fields(text):
    result, name = {}, None
    for line in text.splitlines():
        if line.startswith('%') and line.endswith('%'): name = line.strip('%'); result[name] = []
        elif line and name: result[name].append(line)
    return result

packages = []
for desc in sorted((root / 'var/lib/pacman/local').glob('*/desc')):
    p = fields(desc.read_text()); get = lambda k: p.get(k, [''])
    packages.append(dict(name=get('NAME')[0], version=get('VERSION')[0], size=int(get('SIZE')[0] or 0),
                         licenses=get('LICENSE'), depends=p.get('DEPENDS', []), arch=get('ARCH')[0]))
packages.sort(key=lambda p: p['name'])
own = [p for p in packages if p['name'].startswith('aios-')]
optional = os.environ.get('AIOS_OPTIONAL', '').split()
assert set(optional) <= {p['name'] for p in own}, 'the optional package is missing'
assert len(own) == {'core': 3, 'desktop': 6, 'extended': 8}[sys.argv[6]] + (len(plan['own_packages']) if plan else 0) + len(optional), own
# What is on the medium, which is less than the packages say: some files are left out.
seen, files_bytes = set(), 0
for d, _, names in os.walk(root):
    for n in names:
        s = os.lstat(os.path.join(d, n))
        if s.st_ino not in seen: seen.add(s.st_ino); files_bytes += s.st_size
with open(out / 'packages.txt', 'w') as f:
    f.write('# name\tversion\tinstalled bytes\tlicenses\n')
    for p in packages: f.write('%s\t%s\t%d\t%s\n' % (p['name'], p['version'], p['size'], ' AND '.join(p['licenses'])))
with open(out / 'dependencies.txt', 'w') as f:
    for p in packages: f.write('%s: %s\n' % (p['name'], ' '.join(p['depends'])))

def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''): h.update(block)
    return h.hexdigest()
def version_of(name):
    return (subprocess.run(['pacman', '-Q', name], capture_output=True, text=True).stdout.split() or [''])[-1]
# Which drivers that a plan may ask for the kernel of this image has, asked or not.
policy = json.loads((profile / 'target/policy.json').read_text())
kernel = {p.name.split('.ko')[0].replace('-', '_') for p in (root / 'usr/lib/modules').rglob('*.ko*')}
for f in (root / 'usr/lib/modules').glob('*/modules.builtin'):
    kernel |= {pathlib.PurePath(l).name.split('.ko')[0].replace('-', '_') for l in f.read_text().split()}
modules = sorted(kernel & {m for g in policy['groups'].values() for m in g['modules']})
target = None
if plan:
    names, shipped = {p['name'] for p in packages}, root / 'usr/share/aios/target/plan.json'
    assert set(plan['packages'] + plan['own_packages']) <= names and set(plan['modules']) <= set(modules), 'the image lacks what the plan asks for'
    assert digest(shipped) == digest(sys.argv[7]), 'another plan is in the image'
    target = dict(schema=plan['schema'], version=plan['version'], plan_digest=plan['digest'], plan_file_sha256=digest(shipped), policy_sha256=plan['policy_sha256'],
                  groups=plan['groups'], packages=plan['packages'], own_packages=plan['own_packages'], modules=plan['modules'], added=sys.argv[8].split(), unknown=plan['unknown'])
note = json.loads((root / 'usr/share/aios/target/image.json').read_text())
assert (note['mode'], note['profile'], note['plan_digest'], note['plan_file_sha256']) == (
    ('target', sys.argv[6], target['plan_digest'], target['plan_file_sha256']) if target else ('portable', sys.argv[6], None, None)), 'the image says something else about its plan'
revision = dict(line.split(' ', 1) for line in open('/out/source/revision').read().splitlines())
build = dict(
    profile=sys.argv[6], image=iso.name, image_bytes=iso.stat().st_size, image_sha256=digest(iso),
    source=revision,
    profile_sha256={str(p.relative_to(profile)): digest(p) for p in sorted(profile.rglob('*')) if p.is_file() and not p.is_symlink()},
    builder={n: version_of(n) for n in ('archiso', 'pacman', 'squashfs-tools', 'libisoburn', 'mtools', 'gcc', 'cmake', 'qt6-base') if version_of(n)},
    package_source=open('/etc/pacman.d/mirrorlist').read().split()[-1],
    snapshot=os.environ.get('AIOS_SNAPSHOT', ''),
    source_date_epoch=int(os.environ['SOURCE_DATE_EPOCH']),
    packages=len(packages), installed_bytes=sum(p['size'] for p in packages), files_bytes=files_bytes,
    own_packages={p['name']: dict(version=p['version'], installed_bytes=p['size']) for p in own},
    optional_packages=optional, build_seconds=seconds, target_modules=modules, target_note_sha256=digest(root / 'usr/share/aios/target/image.json'), **({'target': target} if target else {}),
    persistence='off unless chosen at boot', PRODUCTION_QUALIFIED=False)
(out / 'build.json').write_text(json.dumps(build, indent=2) + '\n')
