#!/usr/bin/env python3
"""The whole desktop on virtual displays: real window manager, mouse and keyboard.

    session.py OUTPUT [--helpers DIR] [--only NAME,...] [--jobs N]

Needs the installed desktop, fvwm3, Xvfb and xdotool. Every scenario has a display, a
home and a runtime directory of its own. Screenshots and measurements go to OUTPUT.
"""
import argparse, builtins, concurrent.futures, json, math, os, pathlib, re, shutil, signal, socket, subprocess, sys, tempfile, time, traceback

LIGHT, HIGHLIGHT, SHADOW, DARK, SURFACE, TEAL = (255,) * 3, (223,) * 3, (128,) * 3, (64,) * 3, (192,) * 3, (0, 128, 128)
BAR, CHOSEN = 36, (0, 0, 128)            # height of the taskbar as shipped; behind the words of a chosen icon
SOLID = {'desktop': {'wallpaper': {'mode': 'solid'}}}          # a colour in place of the picture


XORG = '/usr/lib/Xorg'
DUMMY = '/usr/lib/xorg/modules/drivers/dummy_drv.so'
TWO = """Section "Device"
 Identifier "d"
 Driver "dummy"
 VideoRam 262144
EndSection
Section "Monitor"
 Identifier "m"
 HorizSync 5-1000
 VertRefresh 5-200
EndSection
Section "Screen"
 Identifier "s"
 Device "d"
 Monitor "m"
 DefaultDepth 24
 SubSection "Display"
  Depth 24
  Virtual %d %d
  Modes "%dx%d"
 EndSubSection
EndSection
Section "ServerFlags"
 Option "AutoAddDevices" "false"
EndSection
"""


def around(points):
    points = list(points)
    if not points:
        return None
    (x, y), (right, below) = ([f(p[k] for p in points) for k in (0, 1)] for f in (min, max))
    return [x, y, right - x + 1, below - y + 1]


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

    def differs(self, other, r):
        """The least rectangle within r where the two are not the same; None: nowhere."""
        x, y, w, h = r
        rows = [j for j in range(y, y + h) if self.row(x, j, w) != other.row(x, j, w)]
        return around((i, j) for j in rows for i in range(x, x + w) if self.at(i, j) != other.at(i, j))

    def where(self, colour, r):
        """The least rectangle within r that has all of this colour."""
        x, y, w, h = r
        return around((i, j) for j in range(y, y + h) for i in range(x, x + w) if self.at(i, j) == colour)

    def row(self, x, y, w):
        i = 3 * (y * self.width + x)
        return self.data[i:i + 3 * w]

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

    def __init__(self, name, size=(1024, 768), scale=1, files=None, config=None, arguments=(), depth=24, second=None):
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
        server = ['Xvfb', '-screen', '0', '%dx%dx%d' % (*size, depth), '-crtcs', '1@%dx%d' % size]
        if second:                      # Xvfb has one display only
            self.write('x.conf', TWO % (size[0] + second[0], max(size[1], second[1]), *size))
            server = [XORG, '-config', str(self.home / 'x.conf'), '-logfile', str(self.home / 'x.log'), '-noreset', '-novtswitch', '-sharevts', '+iglx']
        self.x = subprocess.Popen([*server, '-displayfd', str(write), '-nolisten', 'tcp'], pass_fds=[write], stderr=subprocess.DEVNULL)
        os.close(write)
        number = os.fdopen(read).readline().strip()
        if not number:
            raise RuntimeError('the X server does not start')
        self.env['DISPLAY'] = ':' + number
        if second:
            mode = '%dx%d' % second
            self.run('xrandr', '--addmode', 'DUMMY1', mode)
            self.run('xrandr', '--output', 'DUMMY1', '--mode', mode, '--pos', '%dx0' % size[0])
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

    def start(self, *command, stdin=False):
        p = subprocess.Popen(command, env=self.env, stdin=subprocess.PIPE if stdin else None, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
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
    s.check(bar['at'] == [0, h - BAR, w, BAR], 'the taskbar lies at the bottom, as wide as the screen')
    p = bar['parts']
    order = sorted((k for k in p if k in ('start', 'tasks', 'tray', 'network', 'settings', 'clock', 'chat')), key=lambda k: (p[k][0], p[k][0] + p[k][2]))
    s.check(order == ['start', 'tasks', 'tray', 'network', 'settings', 'clock', 'chat'], f'order from left to right: {order}')
    s.check(p['start'][0] == 2 and p['chat'][0] + p['chat'][2] == w - 2, 'Start is leftmost and Chat rightmost')
    s.check(p['clock'][0] + p['clock'][2] + 3 == p['chat'][0], 'the clock is immediately left of Chat')
    at_rest = s.look('default-desktop')
    behind = [0, 0, w, h - BAR]
    s.check(TEAL not in at_rest.colours([180, 0, w - 180, h - BAR]) and len(at_rest.colours(behind)) > 10000, 'a picture is the background, up to every edge')
    s.check(at_rest.bordered([0, h - BAR, w, BAR], True, lines=1), 'the taskbar is raised')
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
    s.check(m['at'][0] == 2 and m['at'][1] + m['at'][3] == h - BAR, 'on top of the button')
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
    # What lies between depends on what is installed.
    column = sorted(r[1] for k, r in s.surface('desktop')['parts'].items() if k.startswith('icon:') and r[0] == icon[0])
    s.key(*['Down'] * (column.index(settings[1]) - column.index(icon[1])))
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


LIME, BRUNSWICK = (0xBF, 0xFF, 0), (0x1B, 0x4D, 0x3E)      # in the cube
SQUARES = (112, 8, 8)                       # the factory layout: side, gutter, columns


def cells(s, r, grid):
    """Column, row, columns, rows of a rectangle of the desktop's own units on Metro's grid."""
    side, gap, x, y = grid
    return [(r[0] - x) / (side + gap), (r[1] - y) / (side + gap), (r[2] + gap) / (side + gap), (r[3] + gap) / (side + gap)]


def squares(s, tiles):
    """Side, gutter and origin of the grid that these tiles are on; None if they are on none."""
    side = min(min(r[2], r[3]) for r in tiles)
    for gap in range(1, 40):
        x, y = min(r[0] for r in tiles), min(r[1] for r in tiles)
        if all(v == int(v) and v >= 0 for r in tiles for v in cells(s, r, (side, gap, x, y))):
            return side, gap, x, y


def tiles_of(s, prefix='tile:'):
    return {k[len(prefix):]: r for k, r in (s.surface('metro') or {'parts': {}})['parts'].items() if k.startswith(prefix)}


def raised_squares(s, v, what):
    """All tiles are on one grid of squares, do not touch, and stand out in whole pixels."""
    t = tiles_of(s)
    grid = squares(s, list(t.values()))
    if not s.check(t and grid, f'{what}: all tiles are whole squares and gutters: {t}'):
        return None
    s.check(any(r[2] == r[3] == grid[0] for r in t.values()), f'{what}: an application is a square of {grid[0]}')
    s.check(all(v.bordered(s.device(r), True, width=int(s.scale)) for r in t.values()), f'{what}: every tile is raised')
    if s.scale == int(s.scale) or grid[0] * s.scale == int(grid[0] * s.scale):
        s.check(len({s.device(r)[2] for r in t.values() if r[2] == grid[0]}) == 1, f'{what}: all of one span are equal in pixels')
    rs = list(t.values())
    s.check(not any(a[0] < b[0] + b[2] and b[0] < a[0] + a[2] and a[1] < b[1] + b[3] and b[1] < a[1] + a[3] for i, a in enumerate(rs) for b in rs[:i]), f'{what}: none lies on another')
    return grid


def metro():
    s = Session('metro')
    w, h = s.size
    s.settled()
    before = s.look('desktop-before-metro')
    s.click(s.part('taskbar', 'start'))
    s.until(lambda: s.surface('start-menu'))
    began = time.monotonic()
    s.click(s.part('start-menu', 'Metro'))
    m = s.until(lambda: s.surface('metro'))
    s.metrics['metro_open_by_mouse_ms'] = round(1000 * (time.monotonic() - began))
    s.check(m and m['at'] == [0, 0, w, h], f'Metro opens from the Start menu, over the whole display: {m and m["at"]}')
    time.sleep(0.4)
    s.move(w - 20, h // 2 + 200)
    v = s.look('metro')
    s.check(v.bordered([0, m['parts']['metro-close'][1] - 6, w, h - m['parts']['metro-close'][1] + 6], True), 'nothing is seen of the taskbar')
    s.check(s.surface('taskbar')['at'] == [0, h - BAR, w, BAR], 'which is as it was')
    grid = raised_squares(s, v, 'at rest')
    s.check(grid[:2] == SQUARES[:2], f'of the configured size: {grid}')
    tiles = tiles_of(s)
    span = {k: tuple(cells(s, r, grid)[2:]) for k, r in tiles.items()}
    s.check(span['clock'] == (2, 1) and span['calendar'] == (2, 2) and span['devices'] == (2, 2) and span['aios-settings.desktop'] == (1, 1), f'spans: {span}')
    s.check(v.at(tiles['clock'][0] + tiles['clock'][2] + 3, tiles['clock'][1] + 20) == TEAL, 'between them is the desktop\'s colour')
    tile, neighbour = s.part('metro', 'tile:aios-settings.desktop'), s.part('metro', 'tile:aios-properties.desktop')
    parts = lambda: {k: r for k, r in s.surface('metro')['parts'].items()}
    before_parts = parts()
    s.over(tile)
    v1 = s.look('metro-tile-hovered')
    s.check(v1.at(tile[0] + 4, tile[1] + 4) == HIGHLIGHT and v.at(tile[0] + 4, tile[1] + 4) == SURFACE and v1.bordered(tile, True), 'a tile under the pointer is lighter, and raised')
    s.check(all(r == g == b for r, g, b in v1.colours(tile)), 'without colour')
    s.button(True)
    v2 = s.look('metro-tile-pressed')
    s.check(v2.bordered(tile, False), 'pressed it is recessed')
    s.check(v2.crop(neighbour) == v.crop(neighbour) and parts() == before_parts, 'and nothing else moves or changes')
    s.move(w - 20, h // 2 + 200)
    s.key('Escape')
    s.button(False)
    s.check(s.surface('metro') and parts() == before_parts, 'Escape takes back what was begun')
    # A widget has controls of its own, in a title bar of its own.
    on, calendar = s.part('metro', 'on:calendar'), s.part('metro', 'tile:calendar')
    s.over(on)
    s.button(True)
    v3 = s.look('metro-nested-control')
    s.check(v3.bordered(on, False, lines=1) and v3.bordered(calendar, True), 'a control in a widget is pressed, the widget is not')
    s.button(False)
    s.move(w - 20, h // 2 + 200)
    time.sleep(0.2)
    v4 = s.look()
    s.check(v4.crop(calendar) != v.crop(calendar) and parts() == before_parts, 'the next month, on the same place')
    s.check(s.surface('metro'), 'and nothing was started')
    s.click(s.part('metro', 'back:calendar'))
    # Rearranging by mouse is saved. Dropped on a tile, it takes its turn.
    pages = lambda: json.loads(s.run('aios-config', 'show', 'metro', 'pages').stdout)
    order = lambda: [t.get('app') or t.get('widget') for t in pages()[0]['tiles']]

    def drag(name, x, y):
        r = s.part('metro', name)
        s.over(r)
        s.button(True)
        for i in range(1, 9):
            s.move(r[0] + r[2] // 2 + (x - r[0] - r[2] // 2) * i // 8, r[1] + r[3] // 2 + (y - r[1] - r[3] // 2) * i // 8)
            time.sleep(0.03)
        v = s.look()
        s.button(False)
        return v

    first = order()
    target = s.part('metro', 'tile:clock')
    drag('tile:aios-settings.desktop', target[0] + 60, target[1] + 60)
    s.check(s.until(lambda: order() != first) and order()[0] == 'aios-settings.desktop' and sorted(order()) == sorted(first), f'dragging a tile moves it: {order()}')
    s.check(not s.window('Settings'), 'without starting it')
    # Dropped where nothing is, it stays there, and so does everything else.
    t = tiles_of(s)
    x, y = grid[2] + 7 * 120 + 56, grid[3] + 3 * 120 + 56
    v = drag('tile:aios-settings.desktop', x, y)
    s.check(v.bordered([grid[2] + 7 * 120, grid[3] + 3 * 120, 112, 112], False) or v.at(grid[2] + 7 * 120 + 1, grid[3] + 3 * 120 + 1) != TEAL, 'its place is shown')
    s.check(s.until(lambda: any(q.get('at') == [7, 3] for q in pages()[0]['tiles'])), 'a free place is kept')
    now = tiles_of(s)
    s.check({k: r for k, r in now.items() if k != 'aios-settings.desktop'} == {k: r for k, r in t.items() if k != 'aios-settings.desktop'}, 'and nothing else moves')
    raised_squares(s, s.look('metro-arranged'), 'arranged')
    # By keyboard: the arrows choose, with Ctrl they move, Return starts.
    s.click([w - 6, h // 2, 2, 2], 3)
    menu = s.until(lambda: s.surface('metro-page-menu'))
    if s.check(menu, 'the background of a page has a menu'):
        s.click(menu['parts']['Line up all tiles'])
        s.check(s.until(lambda: not any('at' in q for q in pages()[0]['tiles'])), 'which lines up everything again')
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
        choice = s.until(lambda: next((x for x in s.state()['surfaces'] if 'System' in x['parts'] and 'page:System' not in x['parts']), None))
        s.check(choice, 'with the pages')
        s.click(choice['parts']['Main'])
        s.check(s.until(lambda: order()[-1:] == ['aios-settings.desktop']), 'pinning')
    s.key('Escape')
    s.check(s.until(lambda: s.surface('metro') and s.part('metro', 'tile:clock')), 'Escape ends the search first')
    # All applications, and a category: squares again.
    s.click(s.part('metro', 'page:All applications'))
    s.check(s.until(lambda: s.part('metro', 'result:aios-chat.desktop')), 'all applications')
    s.move(w - 20, h // 2 + 200)
    time.sleep(0.2)
    v = s.look('metro-applications')
    results = tiles_of(s, 'result:')
    s.check(all(r[2] == r[3] == 112 for r in results.values()) and all(v.bordered(s.device(r), True) for r in results.values() if r[1] + r[3] < h - 40), f'are squares: {results}')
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
    # Opened and closed again, everything is as it was, to the last pixel.
    s.move(w // 2, h // 3)
    s.click([w // 2, h // 3, 2, 2])
    before = s.settled()
    s.key('ctrl+alt+m')
    s.check(s.until(lambda: s.surface('metro')), 'Ctrl+Alt+M opens it')
    s.key('Escape')
    s.check(s.until(lambda: not s.surface('metro')), 'Escape goes back to the desktop')
    s.check(s.settled().data == before.data, 'which is as it was, the taskbar with it')
    # By keyboard alone. It opens on the page that was seen last, unless one is named.
    s.key('ctrl+alt+m')
    s.check(s.until(lambda: s.part('metro', 'tile:lanes')), 'Metro remembers its page')
    s.key('Escape')
    s.until(lambda: not s.surface('metro'))
    s.run('aios-shellctl', 'metro', 'Main')
    s.until(lambda: s.surface('metro'))
    time.sleep(0.3)
    s.look('metro-focus')
    s.key('ctrl+Down')
    s.check(s.until(lambda: order() != first or any('at' in q for q in pages()[0]['tiles'])), 'Ctrl and an arrow move the tile that has the keyboard')
    s.key('Page_Down')
    s.check(s.until(lambda: s.part('metro', 'tile:lanes')), 'Page Down goes to the next page')
    s.key('Page_Up')
    s.check(s.until(lambda: s.part('metro', 'tile:clock')), 'and Page Up back')
    # Starting something closes it.
    s.run('xdotool', 'type', 'properties')
    time.sleep(0.2)
    s.key('Return')
    s.check(s.until(lambda: s.window('System Properties'), 10) and not s.surface('metro'), 'Return starts the first hit')
    s.key('alt+F4')
    s.until(lambda: not s.window('System Properties'))
    # Changed from outside: only valid changes take effect, while it is open too.
    s.run('aios-config', 'reset', 'metro')
    s.run('aios-shellctl', 'reload')
    s.run('aios-shellctl', 'metro', 'Main')
    s.check(s.until(lambda: s.part('metro', 'tile:clock')), 'opened from a terminal')
    s.check(s.run('aios-config', 'set', 'metro', 'tile', '{"size": 80, "gap": 16, "adapt": false}').returncode == 0, 'another size, from a terminal')
    began = time.monotonic()
    s.run('aios-shellctl', 'reload')
    s.metrics['metro_reload_ms'] = round(1000 * (time.monotonic() - began))
    s.check(s.until(lambda: s.part('metro', 'tile:aios-chat.desktop')[2:] == [80, 80]), 'is seen at once')
    s.move(w - 20, h // 2 + 200)
    time.sleep(0.3)
    grid = raised_squares(s, s.look('metro-small-tiles'), 'of another size')
    s.check(grid and grid[:2] == (80, 16), f'as configured: {grid}')
    overlapping = '[{"name":"x","tiles":[{"app":"a.desktop","size":[2,2],"at":[0,0]},{"app":"b.desktop","size":[1,1],"at":[1,1]}]}]'
    r = s.run('aios-config', 'set', 'metro', 'pages', overlapping)
    s.check(r.returncode != 0 and 'lies on' in r.stdout + r.stderr, 'tiles on each other are refused')
    s.run('aios-shellctl', 'metro')
    s.write('.config/aios/metro.json', '{"format": 2, "pages": %s}' % overlapping)
    r = s.run('aios-shellctl', 'reload')
    s.check(r.returncode != 0 and 'lies on tiles[0]' in r.stdout + r.stderr, 'and named if a file has them')
    s.check(s.state()['recovered'], 'the last working version stays in force')
    s.run('aios-shellctl', 'metro')
    s.check(s.until(lambda: s.part('metro', 'tile:aios-chat.desktop')) == [*s.part('metro', 'tile:aios-chat.desktop')[:2], 80, 80], 'which is seen')
    s.key('Escape')
    s.check(s.run('aios-config', 'reset', 'metro').returncode == 0 and s.run('aios-shellctl', 'reload').returncode == 0, 'resetting from the command line')
    s.start('aios-settings', '--page', 'metro')
    s.check(s.until(lambda: s.window('Settings'), 10), 'the tiles can be configured')
    time.sleep(0.5)
    s.look('metro-configuration')
    s.end()
    return s


def start():
    """What Start opens is a setting; the other way is never far, and nothing is started anew."""
    s = Session('start')
    w, h = s.size
    pid = lambda: next((int(q.name) for q in pathlib.Path('/proc').glob('[0-9]*') if comm(q) == 'aios-shell' and mine(q, s)), 0)
    shell_pid = pid()

    def opens(what, how):
        how()
        s.check(s.until(lambda: s.surface(what)), f'{what} opens')
        other = 'metro' if what == 'start-menu' else 'start-menu'
        s.check(not s.surface(other), f'and not {other}')

    def closed():
        s.key('Escape')
        s.check(s.until(lambda: not s.surface('metro') and not s.surface('start-menu')), 'Escape closes it')
        time.sleep(0.2)

    button = s.part('taskbar', 'start')
    s.check(s.state()['start'] == 'menu', 'the menu is the factory setting')
    opens('start-menu', lambda: s.click(button))
    closed()
    # Right click on Start: both, and which of them Start opens.
    s.click(button, 3)
    m = s.until(lambda: s.surface('start-choice'))
    if s.check(m, 'Start has a menu of its own'):
        s.look('start-choice')
        s.click(m['parts']['Start opens Metro'])
    s.check(s.until(lambda: s.state()['start'] == 'metro'), 'Metro is chosen')
    s.check(json.loads(s.run('aios-config', 'show', 'desktop', 'start.mode').stdout or '0') == 'metro', 'in the file too')
    time.sleep(0.3)
    opens('metro', lambda: s.click(button))
    s.check(s.surface('metro')['at'] == [0, 0, w, h], 'on the whole display')
    s.check(s.until(lambda: s.surface('metro')) and (time.sleep(0.4) or s.surface('metro')), 'and stays after the button is let go')
    closed()
    for key in ('ctrl+Escape', 'Super_L'):
        opens('metro', lambda: s.key(key))
        s.key(key)
        s.check(s.until(lambda: not s.surface('metro')), f'{key} closes it again')
        time.sleep(0.2)
    # The menu, while Start opens Metro.
    opens('start-menu', lambda: s.run('aios-shellctl', 'menu'))
    s.check('Metro' in s.surface('start-menu')['parts'], 'it has Metro')
    closed()
    opens('start-menu', lambda: s.key('ctrl+alt+s'))
    closed()
    opens('metro', lambda: s.click(button))
    opens('start-menu', lambda: s.click(s.part('metro', 'metro-menu')))
    at = s.surface('start-menu')['at']
    s.check(at[2] < w // 3 and at[1] + at[3] == h - BAR, f'small, on the taskbar: {at}')
    closed()
    s.click([w // 2, h // 2, 2, 2], 3)
    m = s.until(lambda: s.surface('desktop-menu'))
    s.check(m and {'Start menu', 'Metro'} <= set(m['parts']), 'the desktop has both')
    s.key('Escape')
    s.until(lambda: not s.surface('desktop-menu'))
    # From a terminal, and back.
    s.run('aios-config', 'set', 'desktop', 'start.mode', 'menu')
    s.run('aios-shellctl', 'reload')
    s.check(s.state()['start'] == 'menu', 'set from a terminal')
    opens('start-menu', lambda: s.click(button))
    closed()
    s.check(s.run('aios-config', 'set', 'desktop', 'start.mode', 'panel').returncode != 0, 'anything else is refused')
    s.check(pid() == shell_pid, 'and it was the same shell all the time')
    s.end()
    return s


def displays():
    """Metro and the icons at every size and scale: squares, and the whole display."""
    all = []

    def one(size, scale):
        s = Session(f'metro-{size[0]}x{size[1]}-{scale}', size, scale)
        s.run('aios-shellctl', 'metro', 'Main')
        m = s.until(lambda: s.surface('metro'))
        d = s.top(m['at'])
        s.check(d[:2] == [0, 0] and all_close(d[2:], size, 1), f'the whole display: {d}')
        time.sleep(0.5)
        s.move(size[0] - 3, size[1] // 2)
        v = s.settled()
        s.look(f'metro-{size[0]}x{size[1]}' + (f'-at-{scale}' if scale != 1 else ''))
        grid = raised_squares(s, v, f'{size} at {scale}')
        parts = m['parts']
        inside = [s.device(parts[k]) for k in ('metro-search', 'metro-close', 'metro-menu', 'page:All applications')]
        s.check(all_inside(inside, [0, 0, *size]) and not any(a[0] < b[0] + b[2] and b[0] < a[0] + a[2] and a[1] < b[1] + b[3] and b[1] < a[1] + a[3] for i, a in enumerate(inside) for b in inside[:i]), 'every control is on it')
        if grid:
            by = min(m['at'][2] / 1024, m['at'][3] / 768)
            s.check(abs(grid[0] - max(48, 112 * by)) <= 4, f'squares grow with the display: {grid[0]}')
            s.metrics['side'] = grid[0]
        s.key('Escape')
        s.check(s.until(lambda: not s.surface('metro')), 'and back')
        # The icons: squares too, without a surface of their own. The words of the chosen one are marked.
        time.sleep(0.3)
        icons = [r for k, r in s.surface('desktop')['parts'].items() if k.startswith('icon:')]
        s.check(squares(s, icons) and builtins.all(r[2] == r[3] for r in icons), f'the icons are squares: {icons}')
        icon = s.part('desktop', 'icon:aios-properties.desktop')
        s.over([size[0] // 2, size[1] // 3, 2, 2])
        before = s.settled()
        s.click(icon)
        v = s.settled()
        s.look('desktop-icon-chosen' if size == (1024, 768) else None)
        mark = before.differs(v, [0, 0, *size])
        s.check(icon[2] == icon[3] and mark and all_inside([mark], icon), f'only the chosen icon is marked: {mark} in {icon}')
        # Exactly behind the words. Their shadow, one pixel of the scale further down, is not needed then.
        blue, shadow = v.where(CHOSEN, icon), math.ceil(scale)
        s.check(mark and blue and blue[:3] == mark[:3] and 0 < mark[3] - blue[3] <= shadow and not before.where(CHOSEN, icon), f'behind its words: {blue}')
        s.end()
        return s

    cases = [((800, 600), 1), ((1024, 768), 1), ((1280, 720), 1), ((1920, 1080), 1), ((2560, 1440), 1), ((768, 1366), 1), ((3440, 1440), 1),
             ((1280, 720), 1.25), ((1366, 768), 1.5), ((1920, 1080), 2), ((2560, 1440), 2), ((2560, 1440), 3)]
    with concurrent.futures.ThreadPoolExecutor(3) as pool:
        all = list(pool.map(lambda c: one(*c), cases))
    all[0].checks = sum(s.checks for s in all)
    all[0].failures = [f'{s.name}: {f}' for s in all for f in s.failures]
    return all[0]


def devices():
    """What programs have registered is seen in System Properties and in Metro, and what is not known is said to be."""
    program = helpers / 'devices'           # simulated ones, of a real runtime
    if not program.exists():
        return None
    s = Session('devices', files={'.config/aios/metro.json': json.dumps({'format': 2, 'pages': [{'name': 'x', 'tiles': [
        {'widget': 'devices', 'size': [2, 2], 'interval_ms': 1000}, {'widget': 'devices', 'size': [4, 2], 'interval_ms': 1000}, {'widget': 'devices', 'size': [1, 1], 'interval_ms': 1000}]}]})})
    w, h = s.size
    s.start('aios-properties', '--tab', 'devices')
    s.check(s.until(lambda: s.window('System Properties'), 10), 'System Properties opens')
    time.sleep(2.5)
    s.look('devices-none')
    s.key('alt+F4')
    s.until(lambda: not s.window('System Properties'))
    # Nothing of this makes a runtime or loads an adapter in the shell.
    shell = next(q for q in pathlib.Path('/proc').glob('[0-9]*') if comm(q) == 'aios-shell' and mine(q, s))
    p = s.start(program, stdin=True)
    s.check(p.stdout.readline() == 'ready\n', 'a runtime with two devices')

    def tell(what):
        p.stdin.write(what + '\n')
        p.stdin.flush()
        return p.stdout.readline() == 'done\n'

    s.run('aios-shellctl', 'metro')
    s.until(lambda: s.surface('metro'))
    on = s.until(lambda: s.part('metro', 'on:devices'))
    time.sleep(1.5)
    s.move(w - 20, h - 100)
    before = {k: r for k, r in s.surface('metro')['parts'].items()}
    first = s.look('devices-widget-computer')
    s.click(on)
    s.move(w - 20, h - 100)
    time.sleep(0.3)
    second = s.look('devices-widget')
    tile = s.part('metro', 'tile:devices')
    s.check(first.crop(tile) != second.crop(tile), 'the widget goes on to the next device')
    s.click(s.part('metro', 'on:devices'))
    s.move(w - 20, h - 100)
    time.sleep(0.3)
    s.check(s.look('devices-widget-shared').crop(tile) != second.crop(tile), 'and to the one after that')
    s.check(before == {k: r for k, r in s.surface('metro')['parts'].items()}, 'without moving anything')
    raised_squares(s, s.look(), 'whatever they show')
    s.key('Escape')
    s.until(lambda: not s.surface('metro'))
    maps = (shell / 'maps').read_text()
    s.check('libaios.so' not in maps and 'libaios-cuda' not in maps and 'libaios-vulkan' not in maps and 'nvidia' not in maps, 'the shell has loaded no runtime and no driver for it')
    n = s.state()['measurements']
    time.sleep(2.5)
    s.check(s.state()['measurements'] == n and not s.state()['measuring'], 'nothing is measured while nobody looks')
    s.start('aios-properties', '--tab', 'devices')
    s.check(s.until(lambda: s.window('System Properties'), 10), 'System Properties opens')
    time.sleep(2.5)
    s.look('devices-computer')
    computer = s.look()
    s.key('Tab')                            # to the first control of the page
    s.key('Down')
    time.sleep(0.4)
    accelerator = s.look('devices-accelerator')
    s.key('Down')
    time.sleep(0.4)
    s.check(len({v.data for v in (computer, accelerator, s.look('devices-shared'))}) == 3, 'one after the other')
    s.key('Up')
    time.sleep(0.4)
    s.check(tell('lose'), 'the first device is lost')
    time.sleep(3)
    s.look('devices-lost')
    s.check(p.poll() is None and s.window('System Properties'), 'and everything goes on')
    p.stdin.write('quit\n')
    p.stdin.flush()
    s.check(s.until(lambda: p.poll() == 0, 5), 'the runtime ends in order')
    time.sleep(2.5)
    s.look('devices-left')
    s.key('alt+F4')
    s.end()
    return s


def two_displays():
    """Metro is on the display where it is asked for, and on no other."""
    if not (os.path.exists(XORG) and os.path.exists(DUMMY)):
        return None
    s = Session('two-displays', (1024, 768), second=(800, 600))
    left, right = [0, 0, 1024, 768], [1024, 0, 800, 600]
    s.check(sorted(d['at'] for d in s.state()['screens']) == [left, right], f'there are two: {s.state()["screens"]}')
    s.check(s.surface('taskbar')['at'] == [0, 768 - BAR, 1024, BAR], 'the taskbar is on the primary one')
    s.move(1400, 300)
    before = s.settled()

    def opened(x, y, how):
        s.move(x, y)
        time.sleep(0.2)
        how()
        m = s.until(lambda: s.surface('metro'))
        time.sleep(0.4)
        return m and m['at']

    key = lambda: s.key('ctrl+alt+m')
    s.check(opened(1400, 300, key) == right, 'the one with the pointer')
    v = s.look('metro-second-display')
    raised_squares(s, v, 'on the second display')
    s.check(v.bordered([0, 768 - BAR, 1024, BAR], True, lines=1) and v.differs(before, [0, 0, 1024, 768 - BAR]) is None, 'the other one stays as it is')
    s.key('Escape')
    s.until(lambda: not s.surface('metro'))
    s.check(opened(300, 300, key) == left, 'and now the first')
    s.check(s.look().differs(before, right) is None, 'the second is left alone')
    s.key('Escape')
    s.until(lambda: not s.surface('metro'))
    for name, at in (('primary', left), ('DUMMY1', right), ('none-such', right)):
        s.run('aios-config', 'set', 'metro', 'display', name)
        s.run('aios-shellctl', 'reload')
        s.check(opened(1400, 300, lambda: s.run('aios-shellctl', 'metro')) == at, f'display "{name}"')
        if name != 'DUMMY1':
            s.key('Escape')
            s.until(lambda: not s.surface('metro'))
        else:                           # it is switched off while Metro is on it, and comes back
            s.run('xrandr', '--output', 'DUMMY1', '--off')
            s.check(s.until(lambda: s.surface('metro') and s.surface('metro')['at'] == left), 'Metro moves to the one that is left')
            s.check(s.until(lambda: len(s.state()['screens']) == 1), 'which is the only one')
            s.key('Escape')
            s.check(s.until(lambda: not s.surface('metro')), 'and closes there')
            s.run('xrandr', '--output', 'DUMMY1', '--mode', '800x600', '--pos', '1024x0')
            s.check(s.until(lambda: len(s.state()['screens']) == 2), 'the second one is back')
    s.end()
    return s


def recovery():
    good = json.dumps({'taskbar': {'height': 44}, 'clock': {'format': "'12:00'"}})
    s = Session('recovery', files={'.config/aios/desktop.json': '{"taskbar": {"height": 48,}', '.local/state/aios/last-known-good/desktop.json': good, '.config/aios/metro.json': '[]', '.config/aios/chat.json': '\0'})
    s.check(s.surface('taskbar')['at'][3] == 44 and s.state()['recovered'], 'the last working version is used')
    s.check(s.until(lambda: s.surface('problems')), 'and the mistake is told')
    time.sleep(0.4)
    s.look('configuration-recovery')
    s.check((s.conf / 'desktop.json').read_text() == '{"taskbar": {"height": 48,}', 'the faulty file is left alone')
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
    side = round(0.95 * (44 - 12))      # of what the height of the taskbar leaves
    s.check(red == side * side, f'is enlarged without blur: {red} pixels, not {side} by {side}')
    s.run('aios-config', 'set', 'desktop', 'start.logo', '/nonexistent.png')
    s.run('aios-shellctl', 'reload')
    time.sleep(0.3)
    v = s.look('start-logo')
    start = s.part('taskbar', 'start')
    s.check({LIME, BRUNSWICK, (255, 255, 255), (0, 0, 0)} <= set(v.colours(start)) and (255, 0, 0) not in v.colours(start), 'a missing one is replaced by the shipped one')
    green = [(x, y) for x in range(start[0], start[0] + start[2]) for y in range(start[1], start[1] + start[3]) if v.at(x, y) == LIME]
    left, top = min(x for x, _ in green) - 4, start[1] + 6
    s.check(v.bordered(start, True) and all(v.at(x, y) == SURFACE for x, y in ((left, top), (left + 19, top), (left, top + 19))), 'around it is the button')
    # Order, height and colours are configuration too.
    s.run('aios-config', 'set', 'desktop', 'taskbar.order', '["chat","tasks","start"]')
    s.run('aios-config', 'set', 'desktop', 'theme.palette.desktop_background', '#336699')
    s.run('aios-config', 'set', 'desktop', 'desktop.wallpaper.mode', 'solid')
    s.run('aios-shellctl', 'reload')
    p = s.surface('taskbar')['parts']
    s.check(p['chat'][0] < p['tasks'][0] < p['start'][0] and 'clock' not in p, 'another order')
    time.sleep(0.2)
    s.check(s.look().colours([180, 0, s.size[0] - 180, 600]) == {(0x33, 0x66, 0x99)}, 'another background, and no picture')
    # A shell that crashes comes back; one that keeps crashing with factory settings.
    for n in ('One', 'Two'):
        s.start(helpers / 'window', n).stdout.readline()
    pid = lambda: next((int(q.name) for q in pathlib.Path('/proc').glob('[0-9]*') if comm(q) == 'aios-shell' and mine(q, s)), 0)
    for i in range(3):
        old = pid()
        os.kill(old, signal.SIGKILL)
        s.check(s.until(lambda: pid() not in (0, old) and s.state(), 10), f'the shell returns ({i + 1})')
    st = s.state()
    s.check(st['factory'] and s.surface('taskbar')['at'][3] == BAR, 'at last with factory settings')
    s.check([w['title'] for w in st['windows']] == ['One', 'Two'], 'open windows stay, in their order')
    s.check(s.run('aios-config', 'show', 'desktop', 'taskbar.order').stdout.count('"') == 6, 'the person\'s settings are still there')
    s.end()
    # A session with factory settings from the beginning, and a notice for whoever uses it.
    s2 = Session('safe-session', files={'.config/aios/desktop.json': '{"taskbar": {"height": 50}}', '.config/aios/metro.json': '{"format": 2, "pages": [{"name": "Mine", "tiles": [{"app": "aios-chat.desktop", "size": [3, 3]}]}]}', 'run/aios-session/notice': 'Nothing is kept.\nReasons.'}, arguments=['--factory'])
    s2.check(s2.until(lambda: s2.window('Notice')), 'a notice for the session is shown')
    s2.check(s2.until(lambda: s2.window('Notice')['active']), 'and has the keyboard')
    time.sleep(0.2)
    s2.look('notice')
    s2.check(not (s2.run_directory / 'aios-session/notice').exists(), 'once')
    s2.check(s2.state()['factory'] and s2.surface('taskbar')['at'][3] == BAR, 'a safe session ignores the person\'s files')
    s2.window('Notice') and s2.key('alt+F4')
    s2.run('aios-shellctl', 'metro')
    s2.check(s2.until(lambda: s2.surface('metro')) and s2.surface('metro')['at'] == [0, 0, *s2.size], 'Metro covers the display')
    time.sleep(0.4)
    grid = raised_squares(s2, s2.look('metro-factory-layout'), 'as shipped')
    tiles = tiles_of(s2)
    s2.check(grid and {'aios-chat.desktop', 'aios-properties.desktop', 'aios-settings.desktop'} < set(tiles) and tiles['aios-chat.desktop'][2:] == [grid[0]] * 2, 'with the shipped layout, not the person\'s')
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
        s = Session(f'depth-{depth}', depth=depth, config=SOLID)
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
    # While the window still waits for the one before it sends nothing, and the words stay: Return again.
    # When it gives up is its own affair, and not when the terminal did.
    write('awake')
    s.check(s.until(lambda: answers().endswith('awake\n\n') or s.key('Return'), 10), 'it goes on when the service does')
    s.check(answers().count('You: awake') == 1, 'and has what was written once')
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


def sessions():
    """Windows and what is done with them, as the session keeper sees it; and the inspector."""
    if not shutil.which('aios-sessions'):
        return None
    entry = '[Desktop Entry]\nType=Application\nName=Made up\nExec=%s "Made up"\nStartupWMClass=window\nX-AIOS-Restorable=true\n' % (helpers / 'window')
    s = Session('sessions', files={'.local/share/applications/made-up.desktop': entry})
    path = str(s.run_directory / 'aios-sessions.sock')

    def tell(*words):
        with socket.socket(socket.AF_UNIX) as c:
            c.settimeout(20)
            c.connect(path)
            c.sendall('\t'.join(map(str, words)).encode() + b'\n')
            answer = b''
            while not answer.endswith(b'\n.\n') and (more := c.recv(65536)):
                answer += more
        return answer[:-3].decode()

    def all(kind):
        return [o for o in json.loads(tell('list', 0))['sessions'] if o['kind'] == kind]

    def one(kind, title):
        return next((o for o in all(kind) if title in (o.get('title'), o['name'])), None)

    s.check(s.until(lambda: os.path.exists(path) and json.loads(tell('status')), 10), 'the desktop has started the keeper')
    # Which programs there are, and whose window has the keyboard.
    s.check('Made up' in s.run('aios-shellctl', 'launch', 'made-up.desktop').stdout or s.until(lambda: s.window('Made up'), 10), 'a program starts')
    # Another program, of which nobody says that it can be started again. It has a name of its own.
    shutil.copy(helpers / 'window', s.home / 'unknown')
    other = s.start(str(s.home / 'unknown'), 'Other')
    s.check(s.until(lambda: s.window('Other') and s.window('Other')['active'], 10), 'and another, which is in front')
    s.check(s.until(lambda: len(all('window')) == 2 and len(all('instance')) == 2, 20), 'the keeper knows both')
    pid = s.window('Made up')['pid']
    s.check(pid and any(o.get('pid') == pid for o in all('process')), 'and the process of one that says which it is')
    front = lambda: [o['name'] for o in all('instance') if 'foreground' in o['protection']]
    s.check(s.until(lambda: len(front()) == 1 and front() != ['window'], 5), f'one is in front: {front()}')
    behind = next(o for o in all('instance') if 'foreground' not in o['protection'])
    s.check('reconstruct' in behind['can'], 'the one behind can be started again')
    # Use counts, and only use: keys do, being there does not.
    used = lambda: next(o for o in all('instance') if 'foreground' in o['protection'])['touched_s']
    time.sleep(21)                       # the last use is known to ten seconds
    s.check(used() >= 10, f'without a key nothing is used: {used()}')
    s.key('a')
    s.check(s.until(lambda: used() < 5, 14), f'a key is use: {used()}')
    s.check(s.window('Made up') and os.path.exists(f'/proc/{pid}'), 'losing the keyboard ends nothing')

    # The inspector, by hand.
    s.run('aios-shellctl', 'launch', 'aios-inspector.desktop')
    s.check(s.until(lambda: s.window('Session Inspector'), 10), 'the inspector')
    time.sleep(3)
    s.look('inspector')
    for n in range(4):
        time.sleep(0.7)
        s.look(f'inspector-{n}')
    x, y, w, h = s.client('Session Inspector')
    choose = lambda word: (s.click([x + 60, y + h // 2, 4, 4]), time.sleep(1.2), s.run('xdotool', 'type', '--delay', '5', word))
    state = lambda: next((o for o in all('instance') if o['id'] == behind['id']), {'state': 'gone'})
    choose('Made')
    s.key('alt+k')
    s.check(s.until(lambda: 'pinned' in state()['protection'], 5), 'kept: ' + ', '.join(f"{o['name']} {o['protection']}" for o in all('instance')))
    s.check('error' in tell('dormant', behind['id']) and s.window('Made up'), 'what is kept is not put away')
    time.sleep(0.6)
    s.key('alt+k')
    s.check(s.until(lambda: 'pinned' not in state()['protection'], 5), 'and not kept')
    time.sleep(0.6)
    longest = 0
    s.key('alt+a')
    for _ in range(30):
        began = time.monotonic()
        s.state()
        longest = max(longest, time.monotonic() - began)
    s.metrics['longest_answer_of_the_shell_ms'] = round(1000 * longest)
    s.check(longest < 1, f'the desktop answers within {1000 * longest:.0f} ms meanwhile')
    s.check(s.until(lambda: state()['state'] == 'reconstructible', 10) and not s.window('Made up'), f'put away: {state()}')
    s.check(s.until(lambda: not os.path.exists(f'/proc/{pid}'), 5) and state()['resident_bytes'] == 0, 'its process is gone')
    time.sleep(2.2)
    s.look('inspector-put-away')
    s.check('error' in tell('dormant', next(o['id'] for o in all('instance') if 'reconstruct' not in o['can'])) and other.poll() is None, 'a program that does not offer it is not')
    began = time.monotonic()
    s.key('alt+r')
    s.check(s.until(lambda: s.window('Made up'), 15), 'it is back')
    s.metrics['restored_ms'] = round(1000 * (time.monotonic() - began))
    s.check(s.until(lambda: state()['state'] == 'active', 5) and s.window('Made up')['pid'] != pid, 'the same session with another process')

    # Without the keeper the desktop goes on, and a new one learns everything again.
    kept = [int(p.name) for p in pathlib.Path('/proc').glob('[0-9]*') if comm(p) == 'aios-sessions' and mine(p, s)]
    s.check(len(kept) == 1, 'one keeper')
    os.kill(kept[0], signal.SIGKILL)
    time.sleep(2.5)
    s.look('inspector-alone')
    s.check(s.state() and s.window('Made up') and s.window('Other'), 'the desktop goes on without it')
    s.start('aios-sessions')

    def learned():
        try:
            return len(all('window')) == 3
        except ConnectionRefusedError:       # the socket of the one that was killed
            return False
    s.check(s.until(learned, 25), 'a new one knows all windows')
    s.metrics['keeper_rss_bytes'] = s.usage('aios-sessions')[0]
    s.metrics['inspector_rss_bytes'] = s.usage('aios-inspector')[0]
    s.end()
    return s


scenarios = {f.__name__: f for f in (shell, metro, start, displays, two_displays, devices, recovery, keyboard, chat, service, sessions, scales, idle)}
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
            if not s:
                return name, 0, [], {'result': 'NOT_TESTED'}
            return name, s.checks, s.failures, s.metrics
        except Exception:
            traceback.print_exc()
            return name, 1, ['did not finish'], {}

    checks = failures = 0
    metrics = {}
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
        for name, n, bad, m in pool.map(one, a.only.split(',')):
            print(f'SCENARIO={name} ASSERTIONS={n} RESULT={"FAIL" if bad else m.get("result", "PASS")}', flush=True)
            checks, failures = checks + n, failures + len(bad)
            metrics[name] = m
    (out / 'measurements.json').write_text(json.dumps(metrics, indent=1) + '\n')
    print(f'SUITE=desktop_session ASSERTIONS={checks} RESULT={"FAIL" if failures else "PASS"}')
    sys.exit(bool(failures))
