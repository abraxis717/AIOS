#!/usr/bin/env python3
"""Inside the builder: writes what the image is made of next to it.

    image_manifest.py ROOT OUT ISO SOURCE SECONDS KIND

packages.txt      name, version, size, licenses, repository of every package
dependencies.txt  what each package needs
build.json        source revision, tools, options and sizes
"""
import hashlib, json, os, pathlib, subprocess, sys

root, out, iso, profile = map(pathlib.Path, sys.argv[1:5])
seconds = int(sys.argv[5])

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
assert len(own) == {'core': 3, 'desktop': 6, 'extended': 8}[sys.argv[6]], own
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
    build_seconds=seconds,
    persistence='off unless chosen at boot', PRODUCTION_QUALIFIED=False)
(out / 'build.json').write_text(json.dumps(build, indent=2) + '\n')
