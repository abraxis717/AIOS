"""The session keeper from outside: its socket, aiosctl, a desktop's shell that is only made up,
programs that are put away and come back. Arguments: aios-sessions, aiosctl, the engine for tests."""
import atexit, json, os, pathlib, shutil, signal, socket, subprocess, sys, tempfile, threading, time

KEEPER, CTL, ENGINE = sys.argv[1:4]
checks = 0


def check(good, what, more=""):
    global checks
    checks += 1
    if not good:
        print("FAIL", what, more, file=sys.stderr)
        raise SystemExit(1)


def until(what, test, seconds=15):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = test()
        if value:
            return value
        time.sleep(0.05)
    check(False, what)


run = tempfile.mkdtemp(prefix="aios-keeper-")
env = {"PATH": os.environ["PATH"], "XDG_RUNTIME_DIR": run, "AIOS_WEB_ENGINE": ENGINE, "AIOS_WEB_UNCONTAINED": "1"}
for name in ("LD_LIBRARY_PATH", "ASAN_OPTIONS", "UBSAN_OPTIONS", "TSAN_OPTIONS"):
    if name in os.environ:
        env[name] = os.environ[name]
PATH = run + "/aios-sessions.sock"


def raw(data, wait=20):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(wait)
    s.connect(PATH)
    s.sendall(data)
    out = b""
    try:
        while not out.endswith(b"\n.\n"):
            piece = s.recv(65536)
            if not piece:
                break
            out += piece
    except ConnectionResetError:
        pass
    s.close()
    return out


def ask(*words):
    out = raw("\t".join(str(w) for w in words).encode() + b"\n")
    check(out.endswith(b"\n.\n"), "an answer", words)
    out = out[:-3].decode()
    return json.loads(out) if out.startswith("{") else out


def ctl(*words, code=0):
    p = subprocess.run([CTL, *map(str, words)], env=env, capture_output=True, text=True, timeout=60)
    check(p.returncode == code, "aiosctl " + " ".join(map(str, words)), (p.returncode, p.stdout, p.stderr))
    return p.stdout + p.stderr


def every():
    at, found = 0, {}
    while True:
        answer = ask("list", at)
        for one in answer["sessions"]:
            found[one["id"]] = one
        at = answer["next"]
        if not at:
            return found


def kind(which, name=None):
    return [s for s in every().values() if s["kind"] == which and (name is None or s["name"] == name)]


def said(file):
    try:
        return file.read_bytes().split(b"\0")[0]
    except OSError:
        return b""


started = []


@atexit.register
def nothing_stays():
    for p in started:
        if p.poll() is None:
            p.kill()
            p.wait()


class Shell:
    """What the desktop's shell does with "close" and "launch"."""

    def __init__(self):
        self.window, self.programs, self.deaf, self.asked = 100, {}, False, []
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.bind(run + "/aios-shell.sock")
        self.s.listen(4)
        threading.Thread(target=self.serve, daemon=True).start()

    def launch(self, entry, title="A document"):
        p = subprocess.Popen(["sleep", "600"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        started.append(p)
        self.window += 1
        self.programs[self.window] = p
        ask("window", self.window, p.pid, "Viewer", entry, "1" if entry else "0", title)
        return self.window

    def serve(self):
        while True:
            c, _ = self.s.accept()
            line = c.recv(400).decode().strip()
            self.asked.append(line)
            c.sendall(b"ok\n.\n")
            c.close()
            word, what = line.split(" ", 1)
            if word == "close" and not self.deaf:
                window = int(what)
                p = self.programs.pop(window)
                p.terminate()
                p.wait()
                ask("gone", window)
            if word == "launch":
                self.launch(what)


check("nobody keeps them" in ctl("sessions", code=3), "without a keeper")
keeper = subprocess.Popen([KEEPER], env=env, stderr=subprocess.PIPE, text=True)
try:
    until("the socket", lambda: os.path.exists(PATH) and raw(b"status\n"))
    check(os.stat(PATH).st_mode & 0o777 == 0o600, "only for its user")
    check(subprocess.run([KEEPER], env=env, capture_output=True).returncode == 1, "a second one does not start")
    status = ask("status")
    check(status["engine"]["program"] == ENGINE and not status["engine"]["contained"], "the engine", status)
    check(status["temporary"]["path"] == "/tmp" and status["home"] == {"path": "", "kind": "unknown", "volatile": False}, "where files go", status)
    check(status["policy"]["emergency_bytes"] > 0 and status["sessions"] == 0, "status", status)
    check("not contained" in ctl("sessions", "status"), "aiosctl sessions status")
    check("No sessions" in ctl("sessions"), "nothing yet")

    # Nonsense from peers
    check(b"unknown window" in raw(b"front\t77\n"), "a window nobody knows")
    check(raw(b"window\t5\n").startswith(b"error"), "a window without a class")
    check(b"no such session" in raw(b"pin\t99999\n"), "a session nobody knows")
    check(raw(b"x" * 5000) == b"", "too long a line")
    check(raw(b"li\0st\n") == b"", "a zero byte")
    check(raw(b"\xff\xfe\t\x1b\n").startswith(b"error"), "bytes that are no text")
    idle = [socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) for _ in range(20)]
    for s in idle:
        s.settimeout(1)
        try:
            s.connect(PATH)
        except (BlockingIOError, TimeoutError):
            pass

    def served():
        try:
            return raw(b"status\n")
        except BlockingIOError:
            return b""

    until("peers that say nothing are let go", served, 25)
    for s in idle:
        s.close()

    # Pages
    page = ctl("web", "open", "http://test/big/100000")
    number = kind("website")[0]["id"]
    check("Page big/100000" in page and "active" in page, "opened", page)
    text = ctl("web", "read", number)
    check(text.count("quick brown") > 2900 and "http://test/big/100000" in text, "read", len(text))
    check(len(ctl("web", "read", number, 99000)) == 1000, "read the end")
    check("compressed" in ctl("web", "compact", number), "compact")
    check(not kind("process"), "no engine is left")
    check(ctl("web", "read", number).count("quick brown") > 2900 and not kind("process"), "read without an engine")
    check("reconstructible" in ctl("web", "dormant", number), "dormant")
    one = ask("pages", 0)["sessions"][0]
    check(one["resident_bytes"] == 0 and one["compressed_bytes"] == 0 and one["position"] > 0, "nothing in memory", one)
    until("restored", lambda: "active" in subprocess.run([CTL, "web", "restore", str(number)], env=env, capture_output=True, text=True).stdout)
    check("http://test/plain" in ctl("web", "go", number, "http://test/moved"), "another address, and where it led")
    ctl("web", "pin", number)
    check("pinned" in ctl("web", "dormant", number, code=1), "pinned stays")
    ctl("web", "unpin", number)
    for bad in ("hang-not", "file"):
        subprocess.run([CTL, "web", "open", "http://test/" + bad], env=env, capture_output=True)
    check("makes no sense" in ctl("web", "open", "http://test/file", code=1), "an address of the wrong kind")
    check("not an address" in ctl("web", "open", "file:///etc/passwd", code=1), "a file")
    check("crash" in ctl("web", "open", "http://test/crash", code=1), "a crash")
    ctl("web", "open", code=2)
    ctl("web", "read", "x", code=2)
    ctl("session", "pin", code=2)
    # While one waits for the network the others are answered.
    slow = threading.Thread(target=lambda: raw(b"open\thttp://test/hang\n", 100))
    slow.start()
    time.sleep(0.5)
    began = time.monotonic()
    ask("status")
    every()
    check(time.monotonic() - began < 1, "answers while an engine is waited for")

    # Programs. The hands are busy with the page that hangs: reports go on.
    shell = Shell()
    window = shell.launch("viewer.desktop")
    other = shell.launch("", "Notes")
    check(len(kind("application", "Viewer")) == 1 and len(kind("window")) == 2, "windows", every())
    ask("front", other)
    ask("input", other)
    check([s["name"] for s in every().values() if "foreground" in s["protection"]] == ["Viewer"], "in front")
    (keeper_memory,) = [s for s in every().values() if s.get("pid") == shell.programs[window].pid]
    until("memory is measured", lambda: any(s["resident_bytes"] for s in kind("instance")), 25)
    ids = {s.get("owner"): s for s in kind("window")}
    both = {s["id"]: s for s in kind("instance")}
    mine = [i for i, s in both.items() if "reconstruct" in s["can"]][0]
    plain = [i for i in both if i != mine][0]
finally:
    if sys.exc_info()[0]:
        keeper.kill()
        print(keeper.stderr.read(), file=sys.stderr)
# The page that hangs is given up after 45 s; that is not waited for here: a new keeper.
keeper.send_signal(signal.SIGTERM)
check(keeper.wait(20) == 0, "it ends at once, also while it waits", keeper.stderr.read())
slow.join(5)
check(not os.path.exists(PATH), "its socket is gone")
left = [c for c in pathlib.Path("/proc").glob("[0-9]*/cmdline") if said(c) == ENGINE.encode()]
check(not left, "no engine is left", left)
keeper = subprocess.Popen([KEEPER], env=env, stderr=subprocess.PIPE, text=True)
try:
    until("the socket", lambda: os.path.exists(PATH) and raw(b"status\n"))
    for w, p in shell.programs.items():
        ask("window", w, p.pid, "Viewer", "viewer.desktop" if w == window else "", "1" if w == window else "0", "again")
    both = {s["id"]: s for s in kind("instance")}
    mine = [i for i, s in both.items() if "reconstruct" in s["can"]][0]
    plain = [i for i in both if i != mine][0]
    check("cannot be put away" in ctl("session", "dormant", plain, code=1), "one that cannot")
    check(shell.programs[other].poll() is None, "and goes on")
    ask("front", window)
    check("in front" in ctl("session", "dormant", mine, code=1), "the one in front stays")
    ask("front", 0)
    # It is asked and does not go: nothing has happened.
    shell.deaf = True
    ctl("session", "dormant", mine, code=1)
    check(shell.programs[window].poll() is None and every()[mine]["state"] != "reconstructible", "asked, and stayed")
    shell.deaf = False
    out = ctl("session", "dormant", mine)
    check("reconstructible" in out and window not in shell.programs, "put away", out)
    check(len(kind("process")) == 1 and every()[mine]["resident_bytes"] == 0, "without a process")
    out = until("restored", lambda: subprocess.run([CTL, "session", "restore", str(mine)], env=env, capture_output=True, text=True).stdout)
    check("active" in out and shell.asked[-1] == "launch viewer.desktop", "restored", out)
    check(len(kind("process")) == 2 and mine in every(), "the same session, another process")
    # The user starts it again himself.
    ctl("session", "dormant", mine)
    shell.launch("viewer.desktop")
    until("woken", lambda: every()[mine]["state"] == "active")
    # A process number that belongs to somebody else by now is not taken for it.
    (last,) = [w for w in shell.programs if w != other]
    shell.programs[last].kill()
    shell.programs[last].wait()
    ask("gone", last)
    check(mine not in every(), "gone with its process")
    check(ctl("session", "close", plain).strip() == "done", "closed by its window")
    until("nothing is left", lambda: not every())
    # Pages without number, but bounded.
    refused = 0
    for n in range(4):
        ctl("web", "open", "http://test/page%d" % n)
        ctl("web", "dormant", max(s["id"] for s in kind("website")))
    check(len(kind("website")) == 4 and ask("status")["dormant"] == 4, "dormant pages")
    services = ctl("services") if "services" in ctl("--help") else ""
finally:
    if sys.exc_info()[0]:
        keeper.kill()
        print(keeper.stderr.read(), file=sys.stderr)
    for p in shell.programs.values():
        p.kill()
keeper.send_signal(signal.SIGTERM)
check(keeper.wait(20) == 0, "it ends", keeper.stderr.read())
left = [f for _, _, files in os.walk(run) for f in files if f not in ("aios-shell.sock", "sessions.lock")]
check(not left, "it has left nothing", left)
shutil.rmtree(run)
print("SUITE=keeper ASSERTIONS=%d RESULT=PASS" % checks)
