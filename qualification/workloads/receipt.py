#!/usr/bin/env python3
"""Puts the logs of one qualification of managed workloads together as a receipt. Runs nothing and
decides nothing: a log that is missing is NOT_RUN, one that does not say PASS is FAIL.

    receipt.py --logs DIRECTORY --out FILE

  core.log         test_link, test_workload, test_workload_stress, test_workload_faults, test_process,
                   test_process_cycles, test_elpis_profile, test_elpis_transport on this host
  measured.log     aios_workloads on this host
  vm.log           contained_vm.py
  vm-measured.log  contained_vm.py ... aios_workloads:/bin/workload_guest:100
  systemd.log      systemd_vm.py
  reference.log    qualification/elpis/reference_check.py
  host.log         aios-elpis-check on this host
  writes.log       writes.sh
"""
import argparse, hashlib, json, pathlib, platform, re, subprocess, sys

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('--logs', required=True, type=pathlib.Path)
p.add_argument('--out', required=True, type=pathlib.Path)
a = p.parse_args()
root = pathlib.Path(__file__).resolve().parents[2]
texts, digests = {}, {}
for name in ('core', 'measured', 'vm', 'vm-measured', 'systemd', 'reference', 'host', 'writes'):
    f = a.logs / (name + '.log')
    texts[name] = f.read_text(errors='replace') if f.exists() else None
    if f.exists():
        digests[f.name] = hashlib.sha256(f.read_bytes()).hexdigest()


def git(*words):
    return subprocess.run(['git', '-C', root, *words], capture_output=True, text=True, check=True).stdout.strip()


def suites(name):
    t = texts[name]
    if t is None:
        return 'NOT_RUN'
    return {s: {'assertions': int(n or 0), 'result': r} for s, n, r in re.findall(r'^SUITE=(\w+)(?: ASSERTIONS=(\d+))? RESULT=(\w+)', t, re.M)}


def result(name, *wanted):
    """PASS: all the suites that belong there have passed, and nothing else happened."""
    t = texts[name]
    if t is None:
        return 'NOT_RUN'
    s = suites(name)
    good = all(s.get(w, {}).get('result') == 'PASS' for w in wanted) and not any(x['result'] == 'FAIL' for x in s.values())
    return 'PASS' if good and not re.search(r'^FAIL |RESULT=FAIL|FAILED:|Traceback', t, re.M) else 'FAIL'


def number(name, pattern):
    m = re.search(pattern, texts[name] or '', re.M)
    return None if not m else int(m.group(1)) if len(m.groups()) == 1 else [int(x) for x in m.groups()]


def measured(name):
    if texts[name] is None:
        return 'NOT_RUN'
    v = {k: float(x) for k, x in re.findall(r'^M (\S+) (\S+)$', texts[name], re.M)}
    out = {}
    for k, x in v.items():
        group, _, field = k.rpartition('.')
        out.setdefault(group, {})[field.replace('_ns', '_us') if field.endswith('_ns') else field] = round(x / 1000, 2) if field.endswith('_ns') else int(x)
    return out


walk = number('core', r'^walk: transitions=(\d+) starts=(\d+) ended=(\d+) failed=(\d+)')
cycles = {n: number(n, r'^processes=(\d+) contained=(\d) descriptors_before=(\d+) after=(\d+) peak_of_adapter=(\d+) children_after=(\d+)')
          for n in ('core', 'vm', 'systemd')}
names = ('processes', 'contained', 'descriptors_before', 'descriptors_after', 'peak_descriptors_of_adapter', 'children_after')
status = {
    'portable_and_native_processes': result('core', 'link', 'workload', 'workload_stress', 'workload_faults', 'process', 'process_cycles',
                                            'elpis_profile', 'elpis_transport'),
    'containment_in_a_minimal_machine': result('vm', 'process_contained', 'process_cycles', 'elpis_transport'),
    'containment_with_systemd': result('systemd', 'process_contained', 'process_cycles', 'elpis_transport', 'workloads_with_systemd'),
    'containment_on_this_host': 'BLOCKED: no delegated group of cgroup v2 here' if not (pathlib.Path('/sys/fs/cgroup/cgroup.controllers').exists()) else 'NOT_RUN',
    'persistent_writes': 'NOT_RUN' if texts['writes'] is None else 'PASS' if 'RESULT=PASS' in texts['writes'] else 'FAIL',
}
elpis = {
    'STATIC_CONTRACT_COMPATIBILITY': 'PASS' if 'RESULT=PASS' in (texts['reference'] or '') and 'STATIC_CONTRACT=PASS' in (texts['host'] or '') else 'FAIL',
    'SYNTHETIC_TRANSPORT_COMPATIBILITY': result('vm', 'elpis_transport'),
    'HOST_PREREQUISITES': {'this_host': (re.findall(r'^HOST_PREREQUISITES=(\w+)', texts['host'] or '', re.M) or ['NOT_RUN'])[0],
                           'minimal_machine': (re.findall(r'^HOST_PREREQUISITES=(\w+)', texts['vm'] or '', re.M) or ['NOT_RUN'])[0],
                           'machine_with_systemd': (re.findall(r'^HOST_PREREQUISITES=(\w+)', texts['systemd'] or '', re.M) or ['NOT_RUN'])[0]},
    'LIVE_ELPIS_INTEGRATION': 'NOT_RUN',
    'reference': re.findall(r'^\w+ +(.*)$', texts['reference'] or '', re.M),
}
bad = [k for k, v in status.items() if v == 'FAIL'] + [k for k, v in elpis.items() if v == 'FAIL']
undone = [k for k, v in status.items() if v == 'NOT_RUN']
receipt = {
    'format': 1, 'phase': 'AIOS_R9_MANAGED_NATIVE_WORKLOADS', 'status': 'FAIL' if bad else 'PARTIAL',
    'why_partial': 'containment was shown in virtual machines under software emulation and not on a computer; Elpis was not run',
    'source_head': git('rev-parse', 'HEAD'),
    'source_tree_clean': not git('status', '--porcelain', '--', '.', ':(exclude)qualification/*_receipt.json'),
    'platform': f'{platform.platform()}; {platform.machine()}',
    'results': status, 'not_run': undone, 'elpis': elpis,
    'suites': {n: suites(n) for n in ('core', 'vm', 'systemd')},
    'counts': {'lifecycle_transitions': walk and walk[0], 'starts': walk and walk[1],
               'framed_operations': number('core', r'^operations=(\d+)'),
               'process_cycles': {n: c and dict(zip(names, c)) for n, c in cycles.items()}},
    'measurements': {'native_without_groups': measured('measured'),
                     'emulated_with_groups': measured('vm-measured'),
                     'note': 'the second comes from a machine without hardware virtualization: its times say nothing of a computer'},
    'logs_sha256': digests, 'production_qualified': False,
}
a.out.write_text(json.dumps(receipt, indent=1) + '\n')
print(json.dumps(status, indent=1), json.dumps({k: v for k, v in elpis.items() if k != 'reference'}))
sys.exit(bool(bad or undone))
