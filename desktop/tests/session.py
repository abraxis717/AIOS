#!/usr/bin/env python3
"""The whole desktop on virtual displays: real window manager, mouse and keyboard.

    session.py OUTPUT [--helpers DIR] [--only NAME,...] [--jobs N]

Needs the installed desktop, fvwm3, Xvfb and xdotool. Every scenario has a display, a
home and a runtime directory of its own. Screenshots and measurements go to OUTPUT.
"""
import argparse, concurrent.futures, json, math, os, pathlib, re, shutil, signal, socket, subprocess, sys, tempfile, time, traceback

LIGHT, HIGHLIGHT, SHADOW, DARK, SURFACE, TEAL = (255,) * 3, (223,) * 3, (128,) * 3, (64,) * 3, (192,) * 3, (0, 128, 128)


class Picture:
    def __init__(self, file):
        data = open(file, 'rb').read()
        head = re.match(rb'P6\s+(\d+)\s+(\d+)\s+255\s', data)
        self.width, self.height, self.data = int(head[1]), int(head[2]), data[head.end():]

    def at(self, x, y):
        i = 3 * (y * self.width + x)
        return tuple(self.data[i:i + 3])

    def colours(self, r):
        return {self.at(x, y) for y in range(r[1], r[1] + r[3]) for x in range(r[0], r[0] + r[2])}

    def crop(self, r):
        return [self.at(x, y) for y in range(r[1], r[1] + r[3]) for x in range(r[0], r[0] + r[2])]

    def bordered(self, r, raised, lines=2, width=1):
        x, y, w, h = r
        for n in range(lines):
            tl, br = ((LIGHT, DARK), (HIGHLIGHT, SHADOW))[n] if lines == 2 else (LIGHT, SHADOW)
            if not raised:
                tl, br = br, tl
            o = n * width
            for k in range(width):
                if any(self.at(i, y + o + k) != tl or self.at(i, y + h - 1 - o - k) != br for i in range(x + o + width, x + w - o - width)):
                    return False
                if any(self.at(x + o + k, j) != tl or self.at(x + w - 1 - o - k, j) != br for j in range(y + o + width, y + h - o - width)):
                    return False
        return True


class Session:
    checks = 0

    def __init__(self, name, size=(1024, 768), scale=1, files=None, config=None, arguments=(), depth=24):
        self.name, self.size, self.scale, self.failures, self.metrics = name, size, scale, [], {}
        self.home = pathlib.Path(tempfile.mkdtemp(prefix='aios-session-'))
        self.run_directory = self.home / 'run'
        self.run_directory.mkdir(mode=0o700)
        self.env = {**{k: v for k, v in os.environ.items() if k in ('PATH', 'LANG')}, 'HOME': str(self.home), 'XDG_RUNTIME_DIR': str(self.run_directory), 'AIOS_SESSION_BUS': '1', 'LC_ALL': 'C.UTF-8'}
        self.conf = self.home / '.config/aios'
        # The clock is the only thing in the picture that would differ between two runs.
        desktop = {'clock': {'format': "'12:00'"}, **({'theme': {'scale': scale}} if scale != 1 else {})}
        for k, v in (config or {}).items():
            desktop.setdefault(k, {}).update(v)
        self.write('.config/aios/desktop.json', json.dumps(desktop))
        for f, t in (files or {}).items():
            self.write(f, t)
        read, write = os.pipe()
        self.x = subprocess.Popen(['Xvfb', '-displayfd', str(write), '-screen', '0', '%dx%dx%d' % (*size, depth), '-crtcs', '1@%dx%d' % size, '-nolisten', 'tcp'], pass_fds=[write], stderr=subprocess.DEVNULL)
        os.close(write)
        number = os.fdopen(read).readline().strip()
        if not number:
            raise RuntimeError('Xvfb does not start')
        self.env['DISPLAY'] = ':' + number
        self.extra = []
        began = time.monotonic()
        self.log = open(self.home / 'log', 'w')
        self.session = subprocess.Popen(['aios-session', *arguments], env=self.env, stdout=self.log, stderr=self.log)
        self.check(self.until(lambda: self.state(), 20), 'the desktop starts')
        self.metrics['start_ms'] = round(1000 * (time.monotonic() - began))
        self.move(size[0] // 2, size[1] // 3)
        time.sleep(0.4)

    def write(self, name, text):
        f = self.home / name
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_bytes(text if isinstance(text, bytes) else text.encode())

    def check(self, ok, what):
        self.checks += 1
        if verbose:
            print(f'{time.monotonic() - started:6.1f} {self.name}: {"ok" if ok else "FAILED"}: {what}', flush=True)
        if not ok:
            self.failures.append(what)
            print(f'{self.name}: FAILED: {what}', file=sys.stderr, flush=True)
        return ok

    def until(self, done, seconds=5.0):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if r := done():
                return r
            time.sleep(0.03)
        return None

    def run(self, *command, **k):
        return subprocess.run(command, env=self.env, capture_output=True, text=True, timeout=30, **k)

    def start(self, *command):
        p = subprocess.Popen(command, env=self.env, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        self.extra.append(p)
        return p

    def state(self):
        r = self.run('aios-shellctl', 'state')
        return json.loads(r.stdout) if r.returncode == 0 and r.stdout.strip() else None

    def surface(self, name):
        return next((s for s in (self.state() or {}).get('surfaces', []) if s['name'] == name), None)

    def window(self, title):
        return next((w for w in (self.state() or {}).get('windows', []) if w['title'] == title), None)

    def top(self, r):
        """A window of its own: its size is rounded, not its far edge."""
        near = lambda v: math.floor(v * self.scale + 0.5)
        return [near(v) for v in r]

    def device(self, r):
        near = lambda v: math.floor(v * self.scale + 0.5)       # as Qt does
        x, y = (near(v) for v in r[:2])
        return [x, y, near(r[0] + r[2]) - x, near(r[1] + r[3]) - y]

    def part(self, surface, name):
        s = self.surface(surface)
        return self.device(s['parts'][name]) if s and name in s['parts'] else None

    def move(self, x, y):
        self.run('xdotool', 'mousemove', str(x), str(y))

    def over(self, r):
        self.move(r[0] + r[2] // 2, r[1] + r[3] // 2)
        time.sleep(0.15)

    def click(self, r, button=1):
        self.over(r)
        self.run('xdotool', 'click', str(button))
        time.sleep(0.15)

    def button(self, down):
        self.run('xdotool', 'mousedown' if down else 'mouseup', '1')
        time.sleep(0.15)

    def key(self, *keys):
        self.run('xdotool', 'key', *keys)
        time.sleep(0.15)

    def look(self, name=None):
        f = self.home / 'look.ppm'
        subprocess.run([helpers / 'grab', f], env=self.env, check=True, timeout=30)
        if name:
            subprocess.run([helpers / 'grab', out / (name + '.png')], env=self.env, check=True, timeout=30)
        return Picture(f)

    def settled(self):
        """What is there once nothing changes any more, however busy the computer is."""
        now, before = self.look(), None
        for _ in range(40):
            time.sleep(0.4)
            now, before = self.look(), now
            if now.data == before.data:
                break
        return now

    def client(self, title):
        for w in self.run('xdotool', 'search', '--onlyvisible', '--name', '^' + title + '$').stdout.split():
            g = dict(l.split('=') for l in self.run('xdotool', 'getwindowgeometry', '--shell', w).stdout.split())
            return [int(g[k]) for k in ('X', 'Y', 'WIDTH', 'HEIGHT')]

    def usage(self, *names):
        """Resident bytes and processor seconds of this session's processes by name."""
        rss = cpu = 0
        for p in pathlib.Path('/proc').glob('[0-9]*'):
            try:
                if ('DISPLAY=' + self.env['DISPLAY']).encode() not in (p / 'environ').read_bytes().split(b'\0'):
                    continue
                if (p / 'comm').read_text().strip() not in names:
                    continue
                stat = (p / 'stat').read_text().rsplit(')', 1)[1].split()
                rss += int(re.search(r'VmRSS:\s+(\d+)', (p / 'status').read_text())[1]) * 1024
                cpu += (int(stat[11]) + int(stat[12])) / os.sysconf('SC_CLK_TCK')
            except (OSError, TypeError):
                pass
        return rss, cpu

    def end(self, ended=False):
        if not ended:
            self.run('aios-shellctl', 'logout')
        try:
            self.check(self.session.wait(10) == 0, 'the session ends cleanly')
        except subprocess.TimeoutExpired:
            self.check(False, 'the session ends')
            self.session.kill()
        for p in self.extra:
            p.kill()
            p.wait()
        self.x.terminate()
        self.x.wait()
        self.log.close()
        text = (self.home / 'log').read_text()
        self.check('Sanitizer' not in text and 'QObject::' not in text, 'no complaints: ' + text[:400])
        if self.failures:
            print(text[-2000:], (self.run_directory / 'aios-session/fvwm.log').read_text()[-1000:], file=sys.stderr)
        shutil.rmtree(self.home, ignore_errors=True)


def shell():
    s = Session('shell')
    w, h = s.size
    bar = s.surface('taskbar')
    s.check(bar['at'] == [0, h - 28, w, 28], 'the taskbar lies at the bottom, as wide as the screen')
    p = bar['parts']
    order = sorted((k for k in p if k in ('start', 'tasks', 'tray', 'clock', 'chat')), key=lambda k: (p[k][0], p[k][0] + p[k][2]))
    s.check(order == ['start', 'tasks', 'tray', 'clock', 'chat'], f'order from left to right: {order}')
    s.check(p['start'][0] == 2 and p['chat'][0] + p['chat'][2] == w - 2, 'Start is leftmost and Chat rightmost')
    s.check(p['clock'][0] + p['clock'][2] + 3 == p['chat'][0], 'the clock is immediately left of Chat')
    at_rest = s.look('default-desktop')
    s.check(at_rest.at(w // 2, h // 2) == TEAL, 'the background')
    s.check(at_rest.bordered([0, h - 28, w, 28], True, lines=1), 'the taskbar is raised')
    s.check(at_rest.bordered(s.part('taskbar', 'start'), True), 'Start is raised')

    # Windows: opening, choosing, minimizing, closing.
    latency = []
    for n in ('One', 'Two'):
        began = time.monotonic()
        c = s.start(helpers / 'window', n)
        s.check(c.stdout.readline() == 'shown\n', n + ' opens')
        latency.append(1000 * (time.monotonic() - began))
    s.metrics['application_launch_ms'] = round(min(latency))
    s.check(s.until(lambda: s.window('Two') and s.window('Two')['active']), 'the new window is active')
    s.check(len([k for k in s.surface('taskbar')['parts'] if k.startswith('task:')]) == 1 and len(s.state()['windows']) == 2, 'both are in the taskbar')
    bar_now = s.part('taskbar', 'tasks')
    one, two = ([bar_now[0] + i * 163, bar_now[1], 160, bar_now[3]] for i in (0, 1))
    s.click(one)
    s.check(s.until(lambda: s.window('One')['active']), 'its button activates a window')
    s.over([400, 300, 2, 2])
    v = s.look()
    s.check(v.bordered(one, False) and v.bordered(two, True), 'the active window\'s button is recessed, the other raised')
    s.click(one)
    s.check(s.until(lambda: s.window('One')['minimized']), 'and minimizes the active one')
    s.click(one)
    s.check(s.until(lambda: s.window('One')['active'] and not s.window('One')['minimized']), 'and brings it back')

    # The title bar: gray, raised, with surfaces of its own.
    c = s.client('One')
    title = [c[0], c[1] - 20, c[2], 18]
    s.over([400, 500, 2, 2])
    v = s.look('title-bar-controls')
    colours = v.colours(title)
    s.check(all(r == g == b for r, g, b in colours), 'no colour in the title bar')
    close = next(([x, y, 20, 18] for y in range(c[1] - 24, c[1] - 12) for x in range(c[0] + c[2] - 24, c[0] + c[2] - 12) for wd in (0,)
                  if v.at(x, y) == LIGHT and v.at(x + 1, y + 1) == HIGHLIGHT and v.at(x, y + 5) == LIGHT and v.at(x + 1, y + 5) == HIGHLIGHT), None)
    if s.check(close, 'the close control is a raised surface'):
        s.move(close[0] + 6, close[1] + 6)
        s.button(True)
        v2 = s.look()
        s.check(v2.at(close[0], close[1] + 5) == DARK and v2.at(close[0] + 1, close[1] + 5) == SHADOW, 'pressed it is recessed')
        s.check(v2.at(close[0] - 20, close[1] + 5) == v.at(close[0] - 20, close[1] + 5), 'its neighbour does not change')
        s.move(400, 500)
        s.button(False)
        s.check(s.window('One'), 'let go elsewhere, nothing happens')
        s.click([close[0], close[1], 12, 12])
        s.check(s.until(lambda: not s.window('One')), 'it closes the window')
    s.check(s.until(lambda: s.window('Two')['active']), 'the next window becomes active')
    s.key('alt+F4')
    s.check(s.until(lambda: not s.window('Two')), 'Alt+F4 closes it')
    s.check(s.until(lambda: not s.state()['windows']) is not None and not [k for k in s.surface('taskbar')['parts'] if k.startswith('task:')], 'the taskbar follows')

    # Nothing has the keyboard now: Alt+F4 has nothing to close, and waits for nothing.
    s.key('alt+F4')
    s.click([w // 2, h // 2, 2, 2])
    s.key('alt+F4')
    time.sleep(0.3)
    s.check({'desktop', 'taskbar'} <= {x['name'] for x in s.state()['surfaces']}, 'Alt+F4 does not close the desktop')

    # The Start menu, by mouse.
    began = time.monotonic()
    s.over(s.part('taskbar', 'start'))
    s.run('xdotool', 'click', '1')
    s.check(s.until(lambda: s.surface('start-menu')), 'Start opens the menu')
    time.sleep(0.2)
    m = s.surface('start-menu')
    s.check(m['at'][0] == 2 and m['at'][1] + m['at'][3] == h - 28, 'on top of the button')
    for e in ('Applications', 'System Utilities', 'Settings', 'Search...', 'Metro', 'Session'):
        s.check(e in m['parts'], f'the menu has {e}')
    s.move(700, 300)
    v = s.look('start-menu')
    s.check(v.bordered(s.part('taskbar', 'start'), False), 'Start is recessed meanwhile')
    s.check(v.bordered(s.top(m['at']), True), 'the menu is raised')
    entry, other = m['parts']['Settings'], m['parts']['Metro']
    s.over(entry)
    v1 = s.look('menu-entry-hovered')
    s.check(v1.bordered(entry, True) and not v.bordered(entry, True), 'an entry under the pointer is raised')
    s.check(v1.colours(entry) <= v1.colours(m['at']) and all(r == g == b for r, g, b in v1.colours(entry)), 'without colour')
    s.button(True)
    v2 = s.look('menu-entry-pressed')
    s.check(v2.bordered(entry, False), 'pressed it is recessed')
    s.check(all(v2.at(x, y) == v.at(x, y) for x in range(other[0], other[0] + other[2]) for y in range(other[1], other[1] + other[3])), 'other entries stay as they are')
    s.check(s.surface('start-menu')['parts'] == m['parts'], 'nothing moves')
    s.button(False)
    s.check(s.until(lambda: s.window('Settings'), 10), 'letting go starts the program')
    s.key('alt+F4')
    s.check(s.until(lambda: not s.window('Settings')), 'it closes')
    # Again Start: opens, and closes.
    s.click(s.part('taskbar', 'start'))
    s.check(s.until(lambda: s.surface('start-menu')), 'Start opens again')
    s.click(s.part('taskbar', 'start'))
    time.sleep(0.4)
    s.check(not s.surface('start-menu'), 'and a second click closes')
    # By keyboard.
    s.key('ctrl+Escape')
    s.check(s.until(lambda: s.surface('start-menu')), 'Ctrl+Escape opens the menu')
    s.key('Down')
    s.key('Right')
    s.check(s.until(lambda: len([x for x in s.state()['surfaces'] if x['name'] != 'start-menu' and 'taskbar' not in x['name'] and x['name'] != 'desktop']) >= 1), 'the arrow opens the submenu')
    s.look('start-submenu')
    s.key('Escape')
    s.key('Escape')
    s.check(s.until(lambda: not s.surface('start-menu')), 'Escape closes it')

    # Clock, tray, show desktop, icons.
    s.click(s.part('taskbar', 'clock'))
    s.check(s.until(lambda: s.surface('calendar')), 'the clock opens a calendar')
    s.look('calendar')
    s.key('Escape')
    s.check(s.until(lambda: not s.surface('calendar')), 'which closes')
    s.start(helpers / 'window', 'Tray', '--tray')
    s.check(s.until(lambda: s.window('Tray')) and s.until(lambda: s.part('taskbar', 'tray')[2] >= 16), 'a tray icon gets its place')
    s.check(s.until(lambda: (255, 0, 0) in s.look().colours(s.part('taskbar', 'tray'))), 'and is seen')
    s.run('aios-shellctl', 'show-desktop')
    s.check(s.until(lambda: not s.client('Tray') or s.window('Tray')['minimized']), 'the desktop can be shown')
    s.run('aios-shellctl', 'show-desktop')
    s.check(s.until(lambda: s.client('Tray')), 'and the windows come back')
    s.extra[-1].kill()
    s.check(s.until(lambda: s.part('taskbar', 'tray')[2] == 0), 'a dead tray icon leaves')
    icon, settings = s.part('desktop', 'icon:aios-properties.desktop'), s.part('desktop', 'icon:aios-settings.desktop')
    s.move(600, 400)
    s.run('xdotool', 'click', '3')
    s.check(s.until(lambda: s.surface('desktop-menu')), 'the background has a menu')
    s.key('Escape')
    s.check(s.until(lambda: not s.surface('desktop-menu')), 'which Escape closes')
    s.click(icon)
    s.move(600, 400)
    time.sleep(0.2)
    chosen = s.look()
    s.key('Down')
    time.sleep(0.2)
    moved = s.look()
    s.check(chosen.crop(icon) != moved.crop(icon) and chosen.crop(settings) != moved.crop(settings), 'the arrow keys move from icon to icon')
    s.key('Return')
    s.check(s.until(lambda: s.window('Settings'), 10), 'Return opens the chosen icon, wherever the pointer is')
    s.key('Escape')
    s.check(s.until(lambda: not s.window('Settings')), 'and Escape closes what it opened')
    s.run('xdotool', 'click', '1')
    time.sleep(0.2)
    s.check(s.look().crop(settings) == chosen.crop(settings), 'a click on the background lets go of it')
    s.over(icon)
    s.run('xdotool', 'click', '--repeat', '2', '--delay', '60', '1')
    s.check(s.until(lambda: s.window('System Properties'), 10), 'a double click on an icon opens it')
    time.sleep(0.4)
    s.move(700, 700)
    s.look('system-properties')
    s.key('Escape')
    s.check(s.until(lambda: not s.window('System Properties')), 'Escape closes the dialog')
    s.check(s.run('aios-shellctl', 'nonsense').returncode != 0, 'unknown requests are refused')
    # Leaving through the menu, with a question.
    s.key('ctrl+Escape')
    s.key('Up')
    s.key('Right')
    s.key('Return')
    s.check(s.until(lambda: s.surface('session-question')), 'logging out asks first')
    s.look('log-out')
    s.key('alt+l')
    s.end(ended=True)
    return s


def metro():
    s = Session('metro')
    s.click(s.part('taskbar', 'start'))
    s.until(lambda: s.surface('start-menu'))
    s.click(s.part('start-menu', 'Metro'))
    m = s.until(lambda: s.surface('metro'))
    s.check(m, 'Metro opens from the Start menu')
    time.sleep(0.3)
    s.move(900, 100)
    v = s.look('metro')
    s.check(v.bordered(s.part('taskbar', 'start'), False), 'Start is recessed while it is open')
    tile = s.part('metro', 'tile:aios-settings.desktop')
    s.check(v.bordered(tile, True), 'tiles are raised')
    before = s.surface('metro')
    s.over(tile)
    v1 = s.look()
    s.check(v1.at(tile[0] + 4, tile[1] + 4) == HIGHLIGHT and v.at(tile[0] + 4, tile[1] + 4) == SURFACE, 'a tile under the pointer is lighter')
    s.button(True)
    s.check(s.look().bordered(tile, False), 'pressed it is recessed')
    s.move(900, 100)
    s.button(False)
    s.check(s.surface('metro')['parts'] == before['parts'], 'nothing moved')
    # Rearranging by mouse is saved.
    order = lambda: [t.get('app') or t.get('widget') for t in json.loads(s.run('aios-config', 'show', 'metro', 'pages').stdout)[0]['tiles']]
    first = order()
    target = s.part('metro', 'tile:clock')
    s.over(tile)
    s.button(True)
    for i in range(1, 9):
        s.move(tile[0] + (target[0] - tile[0]) * i // 8 + 20, tile[1] + (target[1] - tile[1]) * i // 8 + 20)
        time.sleep(0.03)
    s.button(False)
    s.check(s.until(lambda: order() != first) and order()[0] == 'aios-settings.desktop' and sorted(order()) == sorted(first), f'dragging a tile moves it: {order()}')
    s.check(not s.window('Settings'), 'without starting it')
    # Unpinning, by the tile's menu.
    s.click(s.part('metro', 'tile:aios-settings.desktop'), 3)
    menu = s.until(lambda: next((x for x in s.state()['surfaces'] if 'Unpin' in x['parts']), None))
    if s.check(menu, 'a tile has a menu'):
        s.click(menu['parts']['Unpin'])
        s.check(s.until(lambda: 'aios-settings.desktop' not in order()), 'unpinning')
    # Searching by typing, and pinning what is found.
    s.run('xdotool', 'type', 'settings')
    s.check(s.until(lambda: s.part('metro', 'result:aios-settings.desktop')), 'typing searches')
    s.look('metro-search')
    s.click(s.part('metro', 'result:aios-settings.desktop'), 3)
    menu = s.until(lambda: next((x for x in s.state()['surfaces'] if 'Pin to page' in x['parts']), None))
    if s.check(menu, 'an application has a menu'):
        s.click(menu['parts']['Pin to page'])
        pages = s.until(lambda: next((x for x in s.state()['surfaces'] if 'System' in x['parts'] and 'page:System' not in x['parts']), None))
        s.check(pages, 'with the pages')
        s.click(pages['parts']['Main'])
        s.check(s.until(lambda: order()[-1:] == ['aios-settings.desktop']), 'pinning')
    s.key('Escape')
    s.check(s.until(lambda: s.surface('metro') and s.part('metro', 'tile:clock')), 'Escape ends the search first')
    # All applications, and a category.
    s.click(s.part('metro', 'page:All applications'))
    s.check(s.until(lambda: s.part('metro', 'result:aios-chat.desktop')), 'all applications')
    s.click(s.part('metro', 'category:System Utilities'))
    s.check(s.until(lambda: s.part('metro', 'result:aios-properties.desktop') and not s.part('metro', 'result:aios-chat.desktop')), 'one category')
    # Factory layout, after a question; the former one is kept.
    s.click(s.part('metro', 'metro-restore'))
    time.sleep(0.4)
    s.key('alt+y')
    s.check(s.until(lambda: order() == first), 'the factory layout comes back')
    s.check(list((s.home / '.local/state/aios/backups').glob('*/metro.json')), 'and a backup was kept')
    # Widgets are measured only while they can be seen.
    s.click(s.part('metro', 'page:System'))
    s.check(s.until(lambda: s.state()['measuring']), 'the widgets measure')
    n = s.state()['measurements']
    s.check(s.until(lambda: s.state()['measurements'] >= n + 2, 8), 'again and again')
    s.look('metro-widgets')
    s.click(s.part('metro', 'metro-close'))
    s.check(s.until(lambda: not s.surface('metro')), 'back to the desktop')
    n = s.state()
    time.sleep(2.5)
    s.check(not n['measuring'] and s.state()['measurements'] == n['measurements'], 'closed, nothing is measured')
    # Starting something closes it.
    s.key('ctrl+alt+m')
    s.check(s.until(lambda: s.surface('metro')), 'Ctrl+Alt+M opens it')
    s.run('xdotool', 'type', 'properties')
    time.sleep(0.2)
    s.key('Return')
    s.check(s.until(lambda: s.window('System Properties'), 10) and not s.surface('metro'), 'Return starts the first hit')
    s.key('alt+F4')
    # Changed from outside: only valid changes take effect.
    s.check(s.run('aios-config', 'set', 'metro', 'mode', 'fullscreen').returncode == 0, 'mode can be set')
    s.run('aios-shellctl', 'reload')
    s.run('aios-shellctl', 'metro', 'Main')
    s.check(s.until(lambda: s.surface('metro') and s.surface('metro')['at'] == [0, 0, 1024, 768]), 'full screen')
    s.look('metro-fullscreen')
    s.run('aios-shellctl', 'metro')
    s.write('.config/aios/metro.json', '{"tile": {"width": 9999}}')
    r = s.run('aios-shellctl', 'reload')
    s.check(r.returncode != 0 and 'tile.width' in r.stdout + r.stderr, 'a mistake is named')
    s.check(s.state()['recovered'], 'and the last working version stays in force')
    s.run('aios-shellctl', 'metro')
    s.check(s.until(lambda: s.surface('metro') and s.surface('metro')['at'] == [0, 0, 1024, 768]), f'which is seen: {s.surface("metro")}')
    s.key('Escape')
    s.check(s.run('aios-config', 'reset', 'metro').returncode == 0 and s.run('aios-shellctl', 'reload').returncode == 0, 'resetting from the command line')
    s.start('aios-settings', '--page', 'metro')
    s.check(s.until(lambda: s.window('Settings'), 10), 'the tiles can be configured')
    time.sleep(0.5)
    s.look('metro-configuration')
    s.end()
    return s


def recovery():
    good = json.dumps({'taskbar': {'height': 36}, 'clock': {'format': "'12:00'"}})
    s = Session('recovery', files={'.config/aios/desktop.json': '{"taskbar": {"height": 36,}', '.local/state/aios/last-known-good/desktop.json': good, '.config/aios/metro.json': '[]', '.config/aios/chat.json': '\0'})
    s.check(s.surface('taskbar')['at'][3] == 36 and s.state()['recovered'], 'the last working version is used')
    s.check(s.until(lambda: s.surface('problems')), 'and the mistake is told')
    time.sleep(0.4)
    s.look('configuration-recovery')
    s.check((s.conf / 'desktop.json').read_text() == '{"taskbar": {"height": 36,}', 'the faulty file is left alone')
    s.run('aios-shellctl', 'metro')
    s.check(s.until(lambda: s.surface('metro')), 'Metro opens with a faulty file')
    s.key('Escape')
    s.start('aios-chat')
    s.check(s.until(lambda: s.window('Chat'), 10), 'so does the chat')
    s.key('alt+F4')
    s.check(s.run('aios-config', 'restore', 'last-known-good', 'desktop').returncode == 0, 'restoring from the command line')
    for d in ('metro', 'chat'):
        s.check(s.run('aios-config', 'reset', d).returncode == 0, 'resetting ' + d)
    s.check(s.run('aios-shellctl', 'reload').returncode == 0 and not s.state()['recovered'], 'everything is in order again')
    # Another logo, without building anything.
    s.write('.local/share/aios/mine.ppm', b'P6 2 2 255 ' + b'\xff\x00\x00' * 4)
    began = time.monotonic()
    s.check(s.run('aios-config', 'set', 'desktop', 'start.logo', 'mine.ppm').returncode == 0 and s.run('aios-shellctl', 'reload').returncode == 0, 'a logo of one\'s own')
    s.metrics['config_set_and_reload_ms'] = round(1000 * (time.monotonic() - began))
    time.sleep(0.3)
    v = s.look()
    red = sum(v.at(x, y) == (255, 0, 0) for r in [s.part('taskbar', 'start')] for x in range(r[0], r[0] + r[2]) for y in range(r[1], r[1] + r[3]))
    s.check(red == 24 * 24, f'is enlarged without blur: {red} pixels')
    s.run('aios-config', 'set', 'desktop', 'start.logo', '/nonexistent.png')
    s.run('aios-shellctl', 'reload')
    time.sleep(0.3)
    s.check((0, 0, 0) in s.look().colours(s.part('taskbar', 'start')), 'a missing one is replaced by the shipped one')
    # Order, height and colours are configuration too.
    s.run('aios-config', 'set', 'desktop', 'taskbar.order', '["chat","tasks","start"]')
    s.run('aios-config', 'set', 'desktop', 'theme.palette.desktop_background', '#336699')
    s.run('aios-shellctl', 'reload')
    p = s.surface('taskbar')['parts']
    s.check(p['chat'][0] < p['tasks'][0] < p['start'][0] and 'clock' not in p, 'another order')
    time.sleep(0.2)
    s.check(s.look().at(700, 300) == (0x33, 0x66, 0x99), 'another background')
    # A shell that crashes comes back; one that keeps crashing with factory settings.
    for n in ('One', 'Two'):
        s.start(helpers / 'window', n).stdout.readline()
    pid = lambda: next((int(q.name) for q in pathlib.Path('/proc').glob('[0-9]*') if comm(q) == 'aios-shell' and mine(q, s)), 0)
    for i in range(3):
        old = pid()
        os.kill(old, signal.SIGKILL)
        s.check(s.until(lambda: pid() not in (0, old) and s.state(), 10), f'the shell returns ({i + 1})')
    st = s.state()
    s.check(st['factory'] and s.surface('taskbar')['at'][3] == 28, 'at last with factory settings')
    s.check([w['title'] for w in st['windows']] == ['One', 'Two'], 'open windows stay, in their order')
    s.check(s.run('aios-config', 'show', 'desktop', 'taskbar.order').stdout.count('"') == 6, 'the person\'s settings are still there')
    s.end()
    # A session with factory settings from the beginning, and a notice for whoever uses it.
    s2 = Session('safe-session', files={'.config/aios/desktop.json': '{"taskbar": {"height": 50}}', 'run/aios-session/notice': 'Nothing is kept.\nReasons.'}, arguments=['--factory'])
    s2.check(s2.until(lambda: s2.window('Notice')), 'a notice for the session is shown')
    s2.check(s2.until(lambda: s2.window('Notice')['active']), 'and has the keyboard')
    time.sleep(0.2)
    s2.look('notice')
    s2.check(not (s2.run_directory / 'aios-session/notice').exists(), 'once')
    s2.check(s2.state()['factory'] and s2.surface('taskbar')['at'][3] == 28, 'a safe session ignores the person\'s files')
    s2.check(not (s2.home / '.local/state/aios').exists(), 'and writes none')
    s2.end()
    s.checks += s2.checks
    s.failures += s2.failures
    return s


def keyboard():
    """Who has the keyboard: the same as in 0.7, whatever draws the background."""
    s = Session('keyboard')
    good = lambda height: json.dumps({'clock': {'format': "'12:00'"}, 'taskbar': {'height': height}})

    def has(title, when):
        now = lambda: s.run('xdotool', 'getwindowfocus', 'getwindowname').stdout.strip()
        s.until(lambda: now() == title)
        time.sleep(0.3)                 # and keeps it
        s.check(now() == title, f'{when}: {title} has the keyboard, not {now()}')

    has('Desktop', 'after the start')
    one = s.start(helpers / 'window', 'One')
    has('One', 'a window opens')
    s.write('.config/aios/desktop.json', good(40))
    s.run('aios-shellctl', 'reload')
    has('Desktop', 'the desktop is built anew')
    s.click(s.part('taskbar', 'start'))
    s.check(s.until(lambda: s.surface('start-menu')), 'the menu opens')
    s.key('Escape')
    has('Desktop', 'the menu is closed again')
    s.run('aios-shellctl', 'show-desktop')
    has('Desktop', 'all windows are hidden')
    s.run('aios-shellctl', 'show-desktop')
    has('One', 'and shown')
    s.run('aios-shellctl', 'metro')
    has('Metro', 'Metro opens')
    s.run('aios-shellctl', 'metro')
    has('One', 'and closes')
    one.kill()
    one.wait()
    s.extra.remove(one)
    s.until(lambda: not s.window('One'))
    s.move(600, 300)
    s.run('xdotool', 'click', '1')
    has('Desktop', 'the background is clicked')
    s.run('aios-shellctl', 'launch', 'aios-settings.desktop')
    has('Settings', 'a program is started')
    s.end()
    return s


def comm(p):
    try:
        return (p / 'comm').read_text().strip()
    except OSError:
        return ''


def mine(p, s):
    try:
        return ('DISPLAY=' + s.env['DISPLAY']).encode() in (p / 'environ').read_bytes().split(b'\0')
    except OSError:
        return False


def chat():
    s = Session('chat')
    mock = s.start('aios-chat-mock', '--port', '0', '--delay', '20')
    s.run('aios-chatctl', 'set', 'service.endpoint', mock.stdout.readline().strip())
    s.check('listens' in s.run('aios-chatctl', 'test').stdout, 'the connection can be tested from a terminal')
    s.check(s.run('aios-chatctl', 'send', '-', input='from a script').stdout.endswith('from a script\n'), 'and used')
    runtime = s.start('aiosctl', 'demo', '--seconds', '60') if shutil.which('aiosctl') else None
    s.click(s.part('taskbar', 'chat'))
    s.check(s.until(lambda: s.window('Chat'), 10), 'the rightmost button opens the chat')
    time.sleep(0.4)
    rss, cpu = s.usage('aios-chat')
    time.sleep(3)
    s.metrics['chat_idle_rss_bytes'], s.metrics['chat_idle_cpu_permille'] = rss, round((s.usage('aios-chat')[1] - cpu) / 3 * 1000, 1)
    s.run('xdotool', 'type', '--delay', '5', 'Good day')
    s.key('Return')
    time.sleep(0.8)
    s.run('xdotool', 'type', '--delay', '5', '/slow')
    s.key('Return')
    time.sleep(1)
    s.look('chat')
    s.key('Escape')
    time.sleep(0.3)
    s.look('chat-stopped')
    s.key('alt+F4')
    s.check(s.until(lambda: not s.window('Chat')), 'it closes')
    if runtime:
        s.check(runtime.poll() is None and s.run('aiosctl', 'status').returncode == 0, 'runtimes of other programs go on')
    s.check(mock.poll() is None, 'and so does the service')
    s.end()
    return s


def scales():
    all = []
    for size, scale in (((800, 600), 1), ((1280, 720), 1.25), ((1366, 768), 1.5), ((1920, 1080), 2), ((2560, 1440), 3)):
        s = Session(f'scale-{scale}', size, scale)
        line = int(scale)
        bar = s.surface('taskbar')
        d = s.device(bar['at'])
        s.check(d[0] == 0 and d[2] >= size[0] - 1 and abs(d[1] + d[3] - size[1]) <= 1, f'the taskbar fits {size}: {d}')
        parts = sorted(s.device(p) for k, p in bar['parts'].items() if k not in ('desktop',))
        s.check(all_inside(parts, d) and not any(a[0] + a[2] > b[0] for a, b in zip(parts, parts[1:])), 'nothing is clipped or overlaps in it')
        s.click(s.part('taskbar', 'start'))
        s.check(s.until(lambda: s.surface('start-menu')), 'the menu opens')
        time.sleep(0.2)
        s.move(size[0] - 200, 20)
        m = s.surface('start-menu')
        s.check(all_inside([s.top(m['at'])], [0, 0, *size]) and all_inside([s.device(p) for p in m['parts'].values()], s.top(m['at'])), 'on the screen as a whole')
        v = s.look()
        s.check(v.bordered(s.top(m['at']), True, width=line) and v.bordered(s.part('taskbar', 'start'), False, width=line), 'its borders are whole and even')
        s.key('Escape')
        s.start('aios-properties')
        s.check(s.until(lambda: s.window('System Properties'), 10), 'a window opens')
        time.sleep(0.5)
        s.move(size[0] // 2, 20)        # away from Start, or the picture depends on the moment
        time.sleep(0.2)
        s.look(f'scale-{scale}')
        c = s.client('System Properties')
        s.check(c and all_inside([c], [0, 0, *size]), f'inside the screen: {c}')
        s.end()
        all.append(s)
    # Displays with 16 bits per pixel, as firmware may set up: letters are whole, and only
    # where they belong.
    marks = {}
    for depth in (24, 16):
        s = Session(f'depth-{depth}', depth=depth)
        s.click(s.part('taskbar', 'start'))
        s.check(s.until(lambda: s.surface('start-menu')), 'the menu opens')
        s.move(700, 20)
        v = s.look(f'depth-{depth}')
        bar = s.device(s.surface('taskbar')['at'])
        s.check(len(v.colours([220, 40, s.size[0] - 220, bar[1] - 40])) == 1, 'nothing is drawn beside the icons')
        entry = s.part('start-menu', 'Settings')
        dark = [(x, y) for y in range(entry[1] + 2, entry[1] + entry[3] - 2) for x in range(entry[0] + 28, entry[0] + entry[2] - 2) if sum(v.at(x, y)) < 200]
        marks[depth] = [max(a) - min(a) + 1 for a in zip(*dark)] if dark else [0, 0]
        s.end()
        all.append(s)
    all[0].check(all_close(marks[16], marks[24], 4), f'an entry has the same extent with 24 and 16 bits: {marks}')
    # The same twice gives the same picture. After a start the keyboard belongs to the icons
    # or to the taskbar, by chance, and a click on Start opens the menu while the window
    # manager is still moving it. So give it to the desktop, and open the menu without a click.
    pictures = []
    for i in range(2):
        s = Session('repeat')
        s.settled()
        s.move(700, 300)
        s.run('xdotool', 'click', '1')
        s.settled()
        s.run('aios-shellctl', 'start')
        s.until(lambda: s.surface('start-menu'))
        s.over(s.part('start-menu', 'Settings'))
        s.check(s.until(lambda: s.surface('qtooltip_label'), 15), 'the hint of the entry appears')
        pictures.append(s.settled().data)
        s.end()
        all.append(s)
    all[0].check(pictures[0] == pictures[1], 'two runs give the same picture')
    all[0].checks = sum(s.checks for s in all)
    all[0].failures = [f'{s.name}: {f}' for s in all for f in s.failures]
    return all[0]


def all_close(a, b, by):
    return min(a) > 0 and all(abs(x - y) <= by for x, y in zip(a, b))


def all_inside(rs, o):
    return all(r[0] >= o[0] and r[1] >= o[1] and r[0] + r[2] <= o[0] + o[2] + 1 and r[1] + r[3] <= o[1] + o[3] + 1 for r in rs)


def ask(s, line):
    """As aios-shellctl, without starting a program, so that only the desktop is timed."""
    with socket.socket(socket.AF_UNIX) as c:
        c.connect(str(s.run_directory / 'aios-shell.sock'))
        c.sendall(line.encode() + b'\n')
        data = b''
        while more := c.recv(65536):
            data += more
    return data.rsplit(b'\n.\n', 1)[0].decode()


def idle():
    """What the desktop costs while nothing happens, and while Metro measures."""
    s = Session('idle', config={'clock': {'format': ''}})
    ours = ('aios-shell', 'fvwm3', 'aios-session')
    time.sleep(2)
    rss, before = s.usage(*ours)
    time.sleep(10)
    s.metrics['desktop_idle_rss_bytes'], s.metrics['desktop_idle_cpu_permille'] = rss, round((s.usage(*ours)[1] - before) / 10 * 1000, 2)
    s.metrics['shell_rss_bytes'] = s.usage('aios-shell')[0]
    s.run('aios-shellctl', 'metro', 'System')
    time.sleep(1.5)
    n, (_, before) = s.state()['measurements'], s.usage(*ours)
    time.sleep(10)
    s.metrics['widgets_cpu_permille'], s.metrics['widgets_measurements_in_10_s'] = round((s.usage(*ours)[1] - before) / 10 * 1000, 2), s.state()['measurements'] - n
    s.check(s.metrics['desktop_idle_cpu_permille'] < 20, 'idle means idle')
    began = time.monotonic()
    for _ in range(5):
        s.run('aios-shellctl', 'reload')
    s.metrics['config_reload_ms'] = round(1000 * (time.monotonic() - began) / 5, 1)
    for _ in range(200):
        ask(s, 'state')
    rss, _ = s.usage('aios-shell')
    for _ in range(3000):
        ask(s, 'state')
    kept = s.usage('aios-shell')[0] - rss
    s.check(kept < 256 << 10, f'3000 requests leave nothing behind: {kept} bytes')
    s.end()
    return s


def service():
    """The chat with a service that runs on an AIOS runtime of its own, through everything that can happen to one."""
    s = Session('service', files={'.config/aios/chat.json': json.dumps({'service': {'endpoint': 'service:made-up', 'connect_timeout_ms': 2000, 'idle_timeout_ms': 2000}, 'transcript': {'save': True}})})
    program = str(pathlib.Path(__file__).with_name('chat.py'))
    ctl = lambda *a, **k: s.run('aios-chatctl', *a, **k)

    def begin():
        p = s.start('python3', '-B', program, 'made-up')
        s.check(p.stdout.readline() == 'service:made-up\n', 'the service is offered')
        return p

    def answers():
        return ''.join(f.read_text() for f in sorted((s.home / 'Documents/Chat').glob('*.txt')))

    def write(text):
        s.run('xdotool', 'type', '--delay', '5', text)
        s.key('Return')

    def alive(what):
        """The desktop goes on: it answers at once, and Start opens."""
        longest = 0
        for _ in range(20):
            began = time.monotonic()
            ok = s.state()
            longest = max(longest, time.monotonic() - began)
            if not ok:
                break
        s.metrics['longest_answer_of_the_shell_ms'] = max(s.metrics.get('longest_answer_of_the_shell_ms', 0), round(1000 * longest))
        s.check(ok and longest < 1, f'{what}: the desktop answers within {1000 * longest:.0f} ms')

    r = ctl('status')
    s.check(r.returncode == 1 and 'not reached: no service answers' in r.stdout and 'service:made-up' in r.stdout, 'without the service, that is what the terminal says')
    s.click(s.part('taskbar', 'chat'))
    s.check(s.until(lambda: s.window('Chat'), 10), 'and the window opens as always')
    write('nobody there')
    alive('no service')
    p = begin()
    s.check('made-up' in s.run('aiosctl', 'services').stdout, 'it is found by its name')
    r = ctl('status')
    s.check(r.returncode == 0 and re.search('Made-up conversation, (ready|waiting for capacity); protocol 1', r.stdout), 'the terminal tells what it is and how it is')
    r = ctl('send', '/progress')
    s.check(r.returncode == 0 and r.stdout.endswith(': /progress\n') and r.stderr.count('[Part') == 3, 'progress and answer in a terminal')
    for text, why in (('/error', 'the service refused: refused as asked'), ('/garbage', 'not JSON'), ('/empty', 'was empty'), ('/silent', 'in time')):
        r = ctl('send', text)
        s.check(r.returncode == 1 and why in r.stderr, f'{text} is told as what it is')
    write('hello')
    s.check(s.until(lambda: 'with 5 characters: hello' in answers(), 10), 'the window has the answer')
    write('/progress')
    time.sleep(0.05)
    s.check(s.until(lambda: ': /progress' in answers(), 10), 'and one that takes its time')
    s.look('chat-service')
    # It crashes within an answer, is away, and comes back.
    write('/slow')
    time.sleep(0.5)
    p.kill()
    p.wait()
    alive('after a crash')
    s.look('chat-service-gone')
    write('are you there')
    time.sleep(0.3)
    s.check(s.window('Chat') and 'are you there' not in answers().split('Service:')[-1], 'without it there is no answer')
    p = begin()
    write('back again')
    s.check(s.until(lambda: answers().endswith('back again\n\n'), 10), 'the restarted one is used without anything else')
    write('/crash')
    s.check(s.until(lambda: p.poll() is not None, 10), 'a message that kills the service')
    alive('and after that')
    s.check(s.window('Chat'), 'does not kill the window')
    # It hangs. Nobody else does.
    p = begin()
    p.send_signal(signal.SIGSTOP)
    write('is anybody')
    alive('while the service hangs')
    r = ctl('test')
    s.check(r.returncode == 1 and 'did not answer in time' in r.stderr, 'a service that hangs is no service')
    p.send_signal(signal.SIGCONT)
    write('awake')
    s.check(s.until(lambda: answers().endswith('awake\n\n'), 10), 'it goes on when the service does')
    # What the window held is given back when it closes in the middle of an answer.
    write('/slow')
    s.check(s.until(lambda: 'made-up' in (t := s.run('aiosctl', 'services').stdout) and '1 of 4' in t, 5), 'one connection within an answer')
    s.key('alt+F4')
    s.check(s.until(lambda: not s.window('Chat')), 'the window closes')
    s.check(s.until(lambda: '0 of 4' in s.run('aiosctl', 'services').stdout, 5), 'and gives its connection back')
    s.check(p.poll() is None and ctl('send', 'still there').returncode == 0, 'the service goes on without it')
    # Other ways to configure it, checks included.
    s.check(ctl('set', 'service.endpoint', 'service:../else').returncode == 1, 'a name that is none is refused')
    s.check(ctl('set', 'service.idle_timeout_ms', '300').returncode == 0 and 'in time' in ctl('send', '/silent').stderr, 'timeouts are taken from the configuration')
    s.check(ctl('reset').returncode == 0 and 'No service is configured' in ctl('status').stdout and ctl('validate').returncode == 0, 'and the factory setting is no service')
    p.terminate()
    s.check(p.wait(10) == 0, 'the service ends in order')
    s.end()
    return s


scenarios = {f.__name__: f for f in (shell, metro, recovery, keyboard, chat, service, scales, idle)}
if __name__ == '__main__':
    a = argparse.ArgumentParser()
    a.add_argument('output')
    a.add_argument('--helpers', default='.')
    a.add_argument('--only', default=','.join(scenarios))
    a.add_argument('--jobs', type=int, default=3)
    a.add_argument('--verbose', action='store_true')
    a = a.parse_args()
    out, helpers = pathlib.Path(a.output).resolve(), pathlib.Path(a.helpers).resolve()
    out.mkdir(parents=True, exist_ok=True)
    verbose, started = a.verbose, time.monotonic()

    def one(name):
        try:
            s = scenarios[name]()
            return name, s.checks, s.failures, s.metrics
        except Exception:
            traceback.print_exc()
            return name, 1, ['did not finish'], {}

    checks = failures = 0
    metrics = {}
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
        for name, n, bad, m in pool.map(one, a.only.split(',')):
            print(f'SCENARIO={name} ASSERTIONS={n} RESULT={"FAIL" if bad else "PASS"}', flush=True)
            checks, failures = checks + n, failures + len(bad)
            metrics[name] = m
    (out / 'measurements.json').write_text(json.dumps(metrics, indent=1) + '\n')
    print(f'SUITE=desktop_session ASSERTIONS={checks} RESULT={"FAIL" if failures else "PASS"}')
    sys.exit(bool(failures))
