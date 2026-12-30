#!/usr/bin/env python3
"""What Firefox needs for the pages of aios-web-check, and what its own unloading of tabs gives back.

    firefox.py WEB-CHECK [--firefox PROGRAM] [--json FILE]

Starts Firefox on the display that is there (or headless) with a new profile in memory, and
steers it through Marionette on the loopback address. Memory is the sum of the proportional
shares of all its processes: pages that several of them map are counted once. No page leaves
this computer. This compares two programs that do different things: Firefox shows pages as they
are meant to be seen, the terminal browser reads their text.
"""
import argparse, json, os, pathlib, re, socket, subprocess, sys, tempfile, time

a = argparse.ArgumentParser()
a.add_argument('web_check')
a.add_argument('--firefox', default='firefox')
a.add_argument('--json')
a = a.parse_args()
result = {}


def note(name, value):
    result[name] = value
    print(f'{name:34} {value}', flush=True)


class Marionette:
    def __init__(self, port):
        self.s, self.n = socket.create_connection(('127.0.0.1', port), 5), 0
        self.s.settimeout(60)
        self.read()

    def read(self):
        head = b''
        while not head.endswith(b':'):
            head += self.s.recv(1) or sys.exit('Firefox has closed the connection')
        size, body = int(head[:-1]), b''
        while len(body) < size:
            body += self.s.recv(size - len(body))
        return json.loads(body)

    def __call__(self, command, **arguments):
        self.n += 1
        text = json.dumps([0, self.n, command, arguments]).encode()
        self.s.sendall(b'%d:%s' % (len(text), text))
        _, _, error, value = self.read()
        if error:
            raise RuntimeError(f"{command}: {error.get('message')}")
        return value

    def chrome(self, script):
        return self('WebDriver:ExecuteAsyncScript', script=script, args=[])['value']


def tree(pid):
    found, look = [], [pid]
    children = {}
    for p in pathlib.Path('/proc').glob('[0-9]*'):
        try:
            children.setdefault(int((p / 'stat').read_text().rsplit(')', 1)[1].split()[1]), []).append(int(p.name))
        except OSError:
            pass
    while look:
        found.append(look.pop())
        look += children.get(found[-1], [])
    return found


def memory(pid):
    pss, names = 0, []
    for p in tree(pid):
        try:
            pss += 1024 * int(re.search(r'^Pss:\s+(\d+)', pathlib.Path(f'/proc/{p}/smaps_rollup').read_text(), re.M)[1])
            names.append(pathlib.Path(f'/proc/{p}/comm').read_text().strip())
        except (OSError, TypeError):
            pass
    return pss, names


def settled(pid, longest=12):
    """After garbage collection, and once it does not fall any more."""
    m.chrome("const done=arguments[arguments.length-1];Services.obs.notifyObservers(null,'memory-pressure','heap-minimize');setTimeout(done,500)")
    best = memory(pid)
    for _ in range(longest // 2):
        time.sleep(2)
        now = memory(pid)
        if now[0] > best[0] * 0.98:
            return min(now, best)
        best = now
    return best


site = subprocess.Popen([a.web_check, '--serve'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
at = site.stdout.readline().strip()
with tempfile.TemporaryDirectory(prefix='firefox-', dir='/dev/shm') as profile, socket.socket() as probe:
    probe.bind(('127.0.0.1', 0))
    port = probe.getsockname()[1]
    probe.close()
    (pathlib.Path(profile) / 'user.js').write_text(''.join(f'user_pref({json.dumps(k)}, {json.dumps(v)});\n' for k, v in {
        'marionette.port': port, 'network.proxy.type': 0, 'browser.cache.disk.enable': False, 'browser.shell.checkDefaultBrowser': False, 'browser.startup.page': 0, 'browser.newtabpage.enabled': False,
        'datareporting.policy.dataSubmissionEnabled': False, 'toolkit.telemetry.enabled': False, 'app.normandy.enabled': False, 'browser.aboutwelcome.enabled': False,
        'browser.sessionstore.resume_from_crash': False, 'network.captive-portal-service.enabled': False, 'network.connectivity-service.enabled': False}.items()))
    command = [a.firefox, '--profile', profile, '--no-remote', '--marionette', 'about:blank']
    if 'DISPLAY' not in os.environ:
        command.insert(1, '--headless')
    note('version', subprocess.run([a.firefox, '--version'], capture_output=True, text=True).stdout.strip())
    began = time.monotonic()
    p = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env={**os.environ, 'HOME': profile, 'MOZ_REMOTE_ALLOW_SYSTEM_ACCESS': '1'})
    try:
        while True:
            try:
                m = Marionette(port)
                break
            except OSError:
                if p.poll() is not None or time.monotonic() - began > 60:
                    sys.exit('Firefox does not start')
                time.sleep(0.05)
        m('WebDriver:NewSession', capabilities={})
        note('cold_start_ms', round(1000 * (time.monotonic() - began)))
        m('Marionette:SetContext', value='chrome')
        time.sleep(8)
        size, names = settled(p.pid)
        note('no_page_bytes', size)
        note('no_page_processes', len(names))

        def load(path):
            """A page in a tab of its own; milliseconds until it is there."""
            return m.chrome(f"""const done=arguments[arguments.length-1],t=gBrowser.addTrustedTab({json.dumps(at + path)}),from=performance.now();gBrowser.selectedTab=t;
                const l={{onStateChange(b,p,r,f){{if(b===t.linkedBrowser&&p.isTopLevel&&(f&Ci.nsIWebProgressListener.STATE_STOP)&&(f&Ci.nsIWebProgressListener.STATE_IS_WINDOW)&&b.currentURI.spec!=='about:blank'){{gBrowser.removeTabsProgressListener(l);done(performance.now()-from)}}}}}};gBrowser.addTabsProgressListener(l)""")

        note('static_load_ms', round(load('/static'), 1))
        one, names = settled(p.pid)
        note('static_bytes', one)
        note('static_more_bytes', one - size)
        note('heavy_load_ms', round(load('/heavy'), 1))
        two, names = settled(p.pid)
        note('heavy_more_bytes', two - one)
        for _ in range(4):
            load('/other')
        six, names = settled(p.pid)
        contents = [n for n in names if n.startswith('Isolated') or n == 'Web Content']
        note('tabs_of_one_site', 6)
        note('content_processes', sorted(contents))
        # Its own unloading, of all tabs but the one in front.
        note('discarded', m.chrome("const done=arguments[arguments.length-1];(async()=>{let n=0;for(const t of gBrowser.tabs)if(!t.selected&&t.linkedPanel){await gBrowser.prepareDiscardBrowser?.(t);if(gBrowser.discardBrowser(t,true))n++}return n})().then(done,e=>done(String(e)))"))
        left, names = settled(p.pid)
        note('given_back_bytes', six - left)
        note('after_unloading_bytes', left)
        note('restored_ms', round(m.chrome("""const done=arguments[arguments.length-1],t=[...gBrowser.tabs].find(t=>t.label==='Heavy'),from=performance.now();if(!t)done(-1);else{
            t.addEventListener('SSTabRestored',()=>done(performance.now()-from),{once:true});gBrowser.selectedTab=t}"""), 1))
        written = sum(int(re.search(r'^write_bytes: (\d+)', pathlib.Path(f'/proc/{q}/io').read_text(), re.M)[1]) for q in tree(p.pid))
        note('written_to_storage_bytes', written)
    finally:
        p.terminate()
        try:
            p.wait(20)
        except subprocess.TimeoutExpired:
            for q in tree(p.pid):
                os.kill(q, 9)
site.stdin.close()
site.wait(10)
if a.json:
    pathlib.Path(a.json).write_text(json.dumps(result, indent=1) + '\n')
print('SUITE=firefox RESULT=MEASURED')
