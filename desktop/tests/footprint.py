#!/usr/bin/env python3
"""What a graphical session costs: memory of every process, work while idle, launches.

    footprint.py OUTPUT.json [--helpers DIR] [--idle SECONDS] [--launches N]

Runs one session on a virtual display, with the installed desktop, and measures it
from outside. Memory is proportional (PSS): pages that several processes share are
divided among them, so the figures of one session can be added up. Resident memory
(RSS) counts them in every process and cannot. "dirty" is what a process itself wrote.

The kernel maps pages of a program's files ahead of their use if the page cache holds
them, in blocks as large as they were once read. So the figures depend on what happened
to these files before, by up to a fifth. Therefore the installed files are dropped from
the page cache first, as if the computer had just started, and "start_ms" is a cold
start. "start_again_ms" is that of a second session.
"""
import argparse, json, os, pathlib, re, socket, subprocess, sys, time

import session


def processes(s):
    """Every process of this session, the X server included, by name."""
    found = {}
    for p in pathlib.Path('/proc').glob('[0-9]*'):
        try:
            name = (p / 'comm').read_text().strip()
            if int(p.name) != s.x.pid and ('DISPLAY=' + s.env['DISPLAY']).encode() not in (p / 'environ').read_bytes().split(b'\0'):
                continue
            sums = dict(re.findall(r'(\w+):\s+(\d+) kB', (p / 'smaps_rollup').read_text()))
            stat = (p / 'stat').read_text().rsplit(')', 1)[1].split()
            status = (p / 'status').read_text()
            switches = sum(int(v) for t in (p / 'task').glob('*') for v in re.findall(r'ctxt_switches:\s+(\d+)', (t / 'status').read_text()))
        except (OSError, PermissionError):
            continue
        v = {'processes': 1, 'threads': int(re.search(r'Threads:\s+(\d+)', status)[1]), 'cpu': (int(stat[11]) + int(stat[12])) / os.sysconf('SC_CLK_TCK'), 'switches': switches,
             'rss': int(sums['Rss']) * 1024, 'pss': int(sums['Pss']) * 1024, 'private': (int(sums['Private_Dirty']) + int(sums['Private_Clean'])) * 1024, 'dirty': int(sums['Private_Dirty']) * 1024}
        f = found.setdefault(name, dict.fromkeys(v, 0))
        for k in v:
            f[k] += v[k]
    return found


def quiet(s, seconds):
    """What each process does in that time, if nobody touches anything."""
    before = processes(s)
    time.sleep(seconds)
    after = processes(s)
    return {n: {'cpu_permille': round((v['cpu'] - before[n]['cpu']) / seconds * 1000, 2), 'switches_per_second': round((v['switches'] - before[n]['switches']) / seconds, 2)}
            for n, v in after.items() if n in before}


def spread(v):
    v = sorted(v)
    return {'n': len(v), 'p50': round(v[len(v) // 2], 1), 'p95': round(v[len(v) * 95 // 100], 1), 'p99': round(v[len(v) * 99 // 100], 1), 'max': round(v[-1], 1)}


def ask(s, line):
    """As aios-shellctl, without starting a program, so that only the desktop is timed."""
    with socket.socket(socket.AF_UNIX) as c:
        c.connect(str(s.run_directory / 'aios-shell.sock'))
        c.sendall(line.encode() + b'\n')
        data = b''
        while more := c.recv(65536):
            data += more
    return data.rsplit(b'\n.\n', 1)[0].decode()


def windows(s):
    return [w['title'] for w in json.loads(ask(s, 'state'))['windows']]


def launches(s, entry, title, n):
    """From the request until the window manager shows the window."""
    took = []
    for _ in range(n):
        began = time.monotonic()
        ask(s, 'launch ' + entry)
        if not s.until(lambda: any(title in w for w in windows(s)), 20):
            raise RuntimeError(entry + ' does not open')
        took.append(1000 * (time.monotonic() - began))
        for p in pathlib.Path('/proc').glob('[0-9]*'):
            try:
                if s.env['DISPLAY'].encode() in (p / 'environ').read_bytes() and (p / 'comm').read_text().strip() == entry[:15].removesuffix('.desktop'):
                    os.kill(int(p.name), 15)
            except OSError:
                pass
        s.until(lambda: not any(title in w for w in windows(s)), 20)
    return took


def forget_files():
    os.sync()                       # only what is written can be dropped
    for directory, _, names in os.walk('/usr'):
        for name in names:
            try:
                with open(os.path.join(directory, name), 'rb', buffering=0) as f:
                    os.posix_fadvise(f.fileno(), 0, 0, os.POSIX_FADV_DONTNEED)
            except OSError:
                pass


def settle():
    time.sleep(1.5)


def main():
    a = argparse.ArgumentParser()
    a.add_argument('output')
    a.add_argument('--helpers', default='.')
    a.add_argument('--idle', type=int, default=8)
    a.add_argument('--launches', type=int, default=12)
    a.add_argument('--reloads', type=int, default=100)
    a = a.parse_args()
    session.out, session.helpers, session.verbose, session.started = pathlib.Path('.'), pathlib.Path(a.helpers).resolve(), False, time.monotonic()
    forget_files()
    s = session.Session('footprint', files={'.config/aios/chat.json': json.dumps({'format': 1})})
    r = {'start_ms': s.metrics['start_ms']}
    settle()
    r['fresh'] = processes(s)
    r['idle'] = quiet(s, a.idle)
    took = []
    for _ in range(a.reloads):
        began = time.monotonic()
        if not ask(s, 'reload').startswith('ok'):
            raise RuntimeError('reload')
        took.append(1000 * (time.monotonic() - began))
    r['reload_ms'] = spread(took)
    # Everything the shell can show, once; then it is closed again.
    ask(s, 'metro System')
    settle()
    n = json.loads(ask(s, 'state'))['measurements']
    r['metro_open'] = processes(s)
    r['metro_work'] = quiet(s, a.idle)
    r['metro_measurements_per_second'] = round((json.loads(ask(s, 'state'))['measurements'] - n) / a.idle, 2)
    ask(s, 'metro')
    settle()
    hidden = json.loads(ask(s, 'state'))
    r['measuring_when_hidden'] = hidden['measuring']
    ask(s, 'start')
    settle()
    ask(s, 'start')
    settle()
    r['used'] = processes(s)
    # Chat with nobody there; and what its end gives back.
    before = processes(s)
    ask(s, 'launch aios-chat.desktop')
    if not s.until(lambda: any('hat' in w for w in windows(s)), 20):
        raise RuntimeError('chat does not open')
    settle()
    during = processes(s)
    r['chat'] = during.get('aios-chat')
    r['chat_idle'] = quiet(s, a.idle).get('aios-chat')
    for p in pathlib.Path('/proc').glob('[0-9]*'):
        try:
            if (p / 'comm').read_text().strip() == 'aios-chat' and s.env['DISPLAY'].encode() in (p / 'environ').read_bytes():
                os.kill(int(p.name), 15)
        except OSError:
            pass
    s.until(lambda: 'aios-chat' not in processes(s), 10)
    settle()
    after = processes(s)
    total = lambda v: sum(p['pss'] for p in v.values())
    r['chat_closed'] = {'processes_left': int('aios-chat' in after), 'pss_with': total(during), 'pss_before': total(before), 'pss_after': total(after)}
    r['launch_ms'] = spread(launches(s, 'aios-properties.desktop', 'System Properties', a.launches))
    s.end()
    again = session.Session('again')
    r['start_again_ms'] = again.metrics['start_ms']
    again.end()
    pathlib.Path(a.output).write_text(json.dumps(r, indent=1) + '\n')
    if s.failures or again.failures:
        sys.exit(1)


if __name__ == '__main__':
    main()
