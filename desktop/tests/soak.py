#!/usr/bin/env python3
"""The desktop in use for a long time: does it still answer, and does it keep anything?

    soak.py OUTPUT.json [--helpers DIR] [--seconds N] [--cycles N] [--seed N]
            [--runtime PROGRAM]

One session on a virtual display. Every cycle opens and closes the Start menu, Metro, a
program, a foreign window and sometimes the chat, changes the configuration, breaks it
now and then, and hides and shows all windows. After every tenth cycle, with everything
closed again, exactly the processes, windows, connections and surfaces of the beginning
must be there, and memory is measured.

--runtime: benchmarks/soak.c runs at the same time, with an observed instance besides,
so that desktop and runtime share the processors while capacity is taken and returned.
"""
import argparse, json, os, pathlib, random, signal, subprocess, sys, time

import session
from footprint import ask, processes, spread

PROGRAMS = (('aios-properties.desktop', 'System Properties', 'aios-properties'), ('aios-settings.desktop', 'Settings', 'aios-settings'), ('aios-chat.desktop', 'Chat', 'aios-chat'))
MIB = 1 << 20
# What a process may have gained between the first and the last third of the time.
GROWTH = {'aios-shell': 2 * MIB, 'fvwm3': MIB, 'Xvfb': 4 * MIB, 'bash': MIB // 4}      # bash: aios-session


class Soak:
    def __init__(self, a):
        self.a, self.random = a, random.Random(a.seed)
        self.took = {k: [] for k in ('state', 'menu', 'metro', 'launch', 'reload')}
        self.done = dict.fromkeys(('cycles', 'menus', 'metro', 'programs', 'windows', 'messages', 'reloads', 'broken', 'desktops_shown'), 0)
        self.memory = []

    def state(self):
        began = time.monotonic()
        v = json.loads(ask(self.s, 'state'))
        self.took['state'].append(1000 * (time.monotonic() - began))
        return v

    def surfaces(self):
        return {x['name'] for x in self.state()['surfaces']}

    def shown(self, title):
        return any(title in w['title'] for w in self.state()['windows'])

    def wait(self, done, what):
        """Waits, and measures how long it took."""
        began = time.monotonic()
        while not done():
            if time.monotonic() - began > 20:
                self.s.check(False, f'cycle {self.done["cycles"]}: {what}')
                raise RuntimeError(what)
            time.sleep(0.004)
        self.s.checks += 1
        return 1000 * (time.monotonic() - began)

    def menu(self):
        s = self.s
        began = time.monotonic()
        ask(s, 'start')
        self.wait(lambda: 'start-menu' in self.surfaces(), 'the menu opens')
        self.took['menu'].append(1000 * (time.monotonic() - began))
        parts = s.surface('start-menu')['parts']
        for name in self.random.sample([n for n in parts if n != 'Session'], 3):
            s.move(parts[name][0] + 20, parts[name][1] + parts[name][3] // 2)
            time.sleep(0.05)
        s.move(s.size[0] - 200, 200)
        ask(s, 'start')
        self.wait(lambda: self.surfaces() == self.at_rest, 'the menu closes with its submenus')
        self.done['menus'] += 1

    def metro(self):
        began = time.monotonic()
        ask(self.s, 'metro System')
        self.wait(lambda: 'metro' in self.surfaces(), 'Metro opens')
        self.took['metro'].append(1000 * (time.monotonic() - began))
        time.sleep(self.random.choice((0.1, 0.6)))
        ask(self.s, 'metro')
        self.wait(lambda: 'metro' not in self.surfaces(), 'Metro closes')
        self.done['metro'] += 1

    def program(self):
        s = self.s
        entry, title, name = PROGRAMS[self.done['programs'] % len(PROGRAMS)]
        began = time.monotonic()
        ask(s, 'launch ' + entry)
        self.wait(lambda: self.shown(title), entry + ' opens')
        self.took['launch'].append(1000 * (time.monotonic() - began))
        if name == 'aios-chat':
            self.wait(lambda: any(title in w['title'] and w['active'] for w in self.state()['windows']), 'the chat has the keyboard')
            s.run('xdotool', 'type', '--delay', '1', 'Good day')
            s.key('Return')
            self.done['messages'] += 1
            time.sleep(0.2)
        if self.random.random() < 0.7:
            self.wait(lambda: any(title in w['title'] and w['active'] for w in self.state()['windows']), 'it has the keyboard')
            s.key('alt+F4')
        else:                           # a program that dies
            for p in pathlib.Path('/proc').glob('[0-9]*'):
                if session.comm(p) == name and session.mine(p, s):
                    os.kill(int(p.name), signal.SIGKILL)
        self.wait(lambda: not self.shown(title), entry + ' closes')
        self.done['programs'] += 1

    def foreign(self):
        s = self.s
        c = s.start(session.helpers / 'window', 'Foreign', *(('--tray',) if self.random.random() < 0.5 else ()))
        self.wait(lambda: self.shown('Foreign'), 'a foreign window opens')
        for _ in range(2):              # hide everything, and back
            ask(s, 'show-desktop')
            time.sleep(0.05)
        self.done['desktops_shown'] += 1
        c.kill()
        c.wait()
        s.extra.remove(c)
        c.stdout.close()
        self.wait(lambda: not self.shown('Foreign'), 'and is gone')
        self.done['windows'] += 1

    def configuration(self):
        s = self.s
        good = {'clock': {'format': "'12:00'"}, 'taskbar': {'height': self.random.choice((28, 32, 40))}, 'theme': {'palette': {'desktop_background': self.random.choice(('#008080', '#336699'))}}}
        broken = self.done['reloads'] % 5 == 4
        height = self.state()['surfaces'][[x['name'] for x in self.state()['surfaces']].index('taskbar')]['at'][3]
        s.write('.config/aios/desktop.json', '{"taskbar": {"height": 60,}' if broken else json.dumps(good))
        began = time.monotonic()
        answer = ask(s, 'reload')
        self.took['reload'].append(1000 * (time.monotonic() - began))
        now = s.surface('taskbar')['at'][3]
        s.check(answer.startswith('error') and now == height if broken else answer.startswith('ok') and now == good['taskbar']['height'], f'the configuration: {answer} {now}')
        if broken:
            self.done['broken'] += 1
            s.write('.config/aios/desktop.json', json.dumps({**good, 'taskbar': {'height': height}}))
            s.check(ask(s, 'reload').startswith('ok'), 'corrected, it is used again')
            s.key('Escape')
        self.done['reloads'] += 1
        for w in self.state()['windows']:   # the notice about the mistake
            s.key('alt+F4')
        self.wait(lambda: self.surfaces() == self.at_rest, 'only desktop and taskbar are left')

    def count(self):
        p = processes(self.s)
        for name in p:
            p[name]['files'] = 0
        for q in pathlib.Path('/proc').glob('[0-9]*'):
            name = session.comm(q)
            if name in p and (int(q.name) == self.s.x.pid or session.mine(q, self.s)):
                try:
                    p[name]['files'] += len(os.listdir(q / 'fd'))
                except OSError:
                    pass
        return p

    def measure(self):
        """Everything is closed: what is left?"""
        s = self.s
        inventory = lambda p: {n: (v['processes'], v['files']) for n, v in p.items()}
        if not s.until(lambda: inventory(self.count()) == self.inventory, 20):
            s.check(False, f'cycle {self.done["cycles"]}: processes and open files {inventory(self.count())}, not {self.inventory}')
        s.checks += 1
        s.check(not self.state()['windows'] and self.surfaces() == self.at_rest and not self.state()['measuring'], 'nothing is open, nothing is measured')
        time.sleep(0.5)
        p = self.count()
        self.memory.append({n: {k: p[n][k] for k in ('private', 'pss', 'rss', 'threads')} for n in p})

    def growth(self):
        v = self.memory[len(self.memory) // 10:]
        third = len(v) // 3
        middle = lambda w, n: sorted(m[n]['private'] for m in w)[len(w) // 2]
        return {n: middle(v[-third:], n) - middle(v[:third], n) for n in v[0]} if third else {}

    def go(self):
        a = self.a
        self.s = s = session.Session('soak', files={'.config/aios/chat.json': json.dumps({'format': 1})})
        mock = s.start('aios-chat-mock', '--port', '0', '--delay', '1')
        s.run('aios-chatctl', 'set', 'service.endpoint', mock.stdout.readline().strip())
        self.at_rest = {x['name'] for x in s.state()['surfaces']}
        r, others = {}, []
        steps = (self.menu, self.metro, self.program, self.foreign, self.configuration)
        for step in steps:              # what is loaded on first use is there from now on
            step()
        time.sleep(1)
        self.inventory = {n: (v['processes'], v['files']) for n, v in self.count().items()}
        for _ in range(200):
            self.state()
            time.sleep(0.01)
        r['state_alone_ms'] = spread(self.took['state'][-200:])
        self.took = {k: [] for k in self.took}
        if a.runtime:
            report = s.home / 'runtime.json'
            others = [subprocess.Popen([a.runtime, 'seconds', str(a.seconds), 'contexts', '256', 'report', str(report)], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)]
            if session.shutil.which('aiosctl'):
                others.append(subprocess.Popen(['aiosctl', 'demo', '--seconds', str(a.seconds + 5)], env={k: v for k, v in s.env.items() if k != 'DISPLAY'}, stdout=subprocess.DEVNULL))
        began = time.monotonic()
        while time.monotonic() - began < a.seconds and self.done['cycles'] < a.cycles:
            for step in self.random.sample(steps, len(steps)):
                step()
            self.done['cycles'] += 1
            if self.done['cycles'] % 10 == 0:
                self.measure()
        r['seconds'] = round(time.monotonic() - began, 1)
        self.measure()
        if others:
            _, said = others[0].communicate(timeout=120)
            s.check(others[0].returncode == 0, 'the runtime balances: ' + said[-300:])
            r['runtime'] = json.loads(report.read_text()) if report.exists() else None
            for p in others[1:]:
                p.send_signal(signal.SIGINT)
                s.check(p.wait(30) == 0, 'the observed instance ends in order')
        grown = self.growth()
        if len(self.memory) >= 9:
            for n, limit in GROWTH.items():
                s.check(n in grown and grown[n] <= limit, f'{n} keeps {grown.get(n)} bytes')
        r.update(self.done, seed=a.seed, latency_ms={k: spread(v) for k, v in self.took.items() if v}, private_growth_bytes=grown, measurements=len(self.memory), first=self.memory[0], last=self.memory[-1],
                 private_over_time={n: [m[n]['private'] for m in self.memory] for n in self.memory[0]})      # does it level off?
        s.end()
        r['checks'], r['failures'] = s.checks, s.failures
        return r


def main():
    a = argparse.ArgumentParser()
    a.add_argument('output')
    a.add_argument('--helpers', default='.')
    a.add_argument('--seconds', type=int, default=120)
    a.add_argument('--cycles', type=int, default=1000000)
    a.add_argument('--seed', type=int, default=1)
    a.add_argument('--runtime')
    a = a.parse_args()
    session.out, session.helpers, session.verbose, session.started = pathlib.Path('.'), pathlib.Path(a.helpers).resolve(), False, time.monotonic()
    r = Soak(a).go()
    pathlib.Path(a.output).write_text(json.dumps(r, indent=1) + '\n')
    print(f'SUITE=desktop_soak ASSERTIONS={r["checks"]} RESULT={"FAIL" if r["failures"] else "PASS"}')
    sys.exit(bool(r['failures']))


if __name__ == '__main__':
    main()
