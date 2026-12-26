"""The Python binding against a real runtime: python3 test_python.py LIBAIOS NATIVE [ADAPTER]"""
import ctypes
import gc
import io
import mmap
import os
import subprocess
import sys
import tempfile
import textwrap
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "bindings", "python"))
import aios  # noqa: E402

LIBRARY, NATIVE = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
PROFILE = {"name": "python-test", "lanes": 2, "contexts": 8, "diagnostics": False,
           "queue": {"ready": 32, "deferrable": 8, "completions": 32},
           "objects": {"resources": 8, "references": 16, "ports": 4},
           "memory": {"arena_mib": 4, "cap_mib": 32, "host_reserve_mib": 64, "scratch_kib": 64, "context_kib": 4,
                      "warning_available_mib": 128, "critical_available_mib": 64},
           "cpu": {"reserved_cores": 0, "cores_per_lane": 0.1},
           "sampling": {"interval_ms": 100, "validity_ms": 1000, "recovery_samples": 1}}
checks = 0


def check(condition, what=""):
    global checks
    checks += 1
    if not condition:
        raise AssertionError(what or "check %d" % checks)


def raises(kind, function, *arguments, **named):
    try:
        function(*arguments, **named)
    except kind as error:
        check(True)
        return error
    raise AssertionError("%s was not raised by %r" % (kind.__name__, function))


def runtime(**changes):
    return aios.Runtime(dict(PROFILE, **changes), library=LIBRARY)


def soon(condition, what):
    """What another thread does on its own time: waited for, and then required."""
    end = time.monotonic() + 30
    while not condition() and time.monotonic() < end:
        time.sleep(0.001)
    check(condition(), what)


def layout(native):
    class Entry(ctypes.Structure):
        _fields_ = [("name", ctypes.c_char_p), ("value", ctypes.c_size_t)]
    names = {"aios_drone": aios._Drone, "aios_request": aios._RequestId, "aios_lane_view": aios._Lane,
             "aios_request_spec": aios._Spec, "aios_completion": aios._Completion, "aios_instance_parts": aios._Parts,
             "aios_async_stats": aios._AsyncStats, "aios_context_config": aios._ContextConfig,
             "aios_resource": aios._Resource, "aios_reference": aios._Reference,
             "aios_resource_spec": aios._ResourceSpec, "aios_external": aios._External,
             "aios_entitlement": aios._Entitlement, "aios_reclaim_request": aios._Reclaim,
             "aios_control_listener_config": aios._ListenerConfig, "aios_async_config": aios._AsyncConfig,
             "aios_service_state": aios._ServiceState, "aios_service_info": aios._ServiceInfo,
             "aios_client_config": aios._ClientConfig, "aios_client_event": aios._ClientEvent, "aios_peer": aios._Peer,
             "aios_call_info": aios._CallInfo, "aios_service_config": aios._ServiceConfig,
             "aios_service_stats": aios._ServiceStats, "aios_device": aios._Slot, "aios_domain": aios._Slot,
             "aios_domain_info": aios._DomainInfo, "aios_engine_info": aios._EngineInfo,
             "aios_device_info": aios._DeviceInfo, "aios_device_limits": aios._DeviceLimits,
             "aios_device_entitlement": aios._DeviceEntitlement, "aios_device_sample": aios._DeviceSample,
             "aios_device_status": aios._DeviceStatus, "aios_domain_status": aios._DomainStatus}
    native.native_layout.restype = ctypes.POINTER(Entry)
    table, seen = native.native_layout(), set()
    for i in range(1000):
        if not table[i].name:
            break
        kind, _, field = table[i].name.decode().partition(".")
        if kind in names:
            seen.add(kind)
            mine = getattr(names[kind], {"async": "async_"}.get(field, field)).offset if field \
                else ctypes.sizeof(names[kind])
        else:                   # a buffer that only the library reads, but for one word
            mine = {"": aios._SETUP_BYTES, "shared": 4}[field]
        check(mine == table[i].value, "%s.%s: %d, not %d" % (kind, field, mine, table[i].value))
    check(seen == set(names))


def requests(native):
    with runtime() as r:
        check(r.version.count(".") == 2)
        with r.context(4096) as c:
            check(c.submit(lambda task: 6 * 7).result(30) == 42)
            # What the callback raises arrives where the result is asked for.
            error = raises(ZeroDivisionError, c.submit(lambda task: 1 // 0).result, 30)
            check(error.__traceback__ is not None)
            many = [c.submit(lambda task, i=i: i * i) for i in range(30)]
            check([m.result(30) for m in many] == [i * i for i in range(30)])
            # Order, dependencies, parking and yielding.
            seen = []
            first = c.submit(lambda task: seen.append(1), ordered=True)
            second = c.submit(lambda task: seen.append(2), ordered=True)
            c.submit(lambda task: seen.append(3), after=[first, second]).result(30)
            check(seen == [1, 2, 3])
            started = threading.Event()

            def twice(task):
                started.set()
                return aios.DEFER if task.attempt == 1 else task.attempt
            parked = c.submit(twice, deferrable=True)
            check(started.wait(30))
            raises(TimeoutError, parked.wait, 0.05)
            check(not parked.done())
            parked.resume()
            check(parked.result(30) == 2 and parked.done())
            check(c.submit(lambda task: aios.YIELD if task.attempt < 4 else task.attempt).result(30) == 4)
            check(isinstance(raises(aios.Overflow, c.submit(lambda task: aios.YIELD, max_attempts=3).result, 30),
                             aios.Error))
            raises(aios.Invalid, c.submit, lambda task: 0, after=[first] * 5)
            raises(aios.Invalid, c.submit, lambda task: 0, width=0)
            raises(TypeError, c.submit, 1.5)
            # Native code runs without the interpreter, on memory that Python owns.
            numbers = (ctypes.c_int64 * 101)(100, *range(1, 101))
            c.submit(native.native_sum, user=ctypes.addressof(numbers)).result(30)
            check(numbers[0] == 5050)
            failed = c.submit(ctypes.cast(native.native_fail, ctypes.c_void_p).value)
            check(raises(aios.Error, failed.result, 30).status == -77 and failed.code == -77)
            # A small user address is not mistaken for a Python callback.
            check(c.submit(native.native_fail, user=1).wait(30).code == -77)
        raises(aios.Refused, c.submit, lambda task: 0)
        check(first.done() and first.result() is None)
        raises(aios.Error, r.context, 1 << 40)
        s = r.statistics()
        check(s["accepted"] == s["completed"] + s["failed"] + s["cancelled"] == s["taken"] and not s["duplicates"])
    check(not aios._running)
    r.close()
    raises(aios.Refused, r.context)


def lanes():
    with runtime() as r, r.context() as c:
        def work(task):
            check(task.context is c and task.lane < 2 and task.width == 1 and not task.cancel_requested)
            memory = task.scratch
            memory[:4] = b"abcd"
            task.operations = 1
            return len(memory), bytes(task.scratch[:4])
        check(c.submit(work).result(30) == (65536, b"abcd"))
        # A view that outlives the callback would read what others write.
        raises(BufferError, c.submit(lambda task: task.scratch[8:16]).result, 30)
        # Cancelling: one that runs is asked, one that waits is over at once.
        release, running = threading.Event(), threading.Event()

        def patient(task):
            running.set()
            while not task.cancel_requested:
                time.sleep(0.001)
            release.wait(30)
            return "left"
        busy = c.submit(patient, ordered=True)
        check(running.wait(30))
        queued = c.submit(lambda task: 0, ordered=True)
        check(queued.cancel() and not busy.cancel())
        raises(aios.Cancelled, queued.result, 30)
        release.set()
        check(busy.result(30) == "left")
        # Backpressure is an exception and loses nothing.
        gate, accepted = threading.Event(), []
        while True:
            try:
                accepted.append(c.submit(lambda task: gate.wait(30)))
            except aios.Busy:
                break
            check(len(accepted) <= 32)
        gate.set()
        done = []
        while len(done) < len(accepted):
            done += r.completed(30)
        check(len(accepted) == 32 and set(map(id, done)) == set(map(id, accepted)) and r.completed() == [])
        # Several threads submit and wait at once.
        wrong = []

        def client(k):
            for i in range(200):
                while True:
                    try:
                        request = c.submit(lambda task, v=(k, i): v)
                        break
                    except aios.Busy:
                        time.sleep(0.0005)
                if request.result(30) != (k, i):
                    wrong.append((k, i))
        threads = [threading.Thread(target=client, args=(k,)) for k in range(4)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        check(not wrong)


def shared():
    with runtime() as r:
        with r.share(b"immutable") as s:
            check(bytes(s.view) == b"immutable" and s.view.readonly)
            part = s.view[2:5]
            raises(BufferError, s.close)
            check(bytes(part) == b"mut")
            del part
        raises(aios.Refused, lambda: s.view)
        s.close()
        # The same memory, not a copy; locked for as long as it is lent.
        data = bytearray(os.urandom(1 << 20))
        s = r.share(data, copy=False)
        address = ctypes.addressof(ctypes.c_ubyte.from_buffer(data))
        check(ctypes.addressof(s._memory) == address and bytes(s.view[:16]) == data[:16])
        raises(BufferError, data.append, 1)
        kept = s.view
        del s                   # a view keeps the resource, not only the object
        gc.collect()
        raises(BufferError, data.append, 1)
        check(kept[-1] == data[-1])
        del kept
        data.append(1)
        with mmap.mmap(-1, 8192) as region:
            region[:5] = b"pages"
            with r.share(region, copy=False) as s:
                check(bytes(s.view[:5]) == b"pages")
                raises(BufferError, region.close)
        raises(TypeError, r.share, "text")
        raises(aios.Invalid, r.share, b"", copy=False)
        raises(aios.Error, r.share, bytes(8 << 20))         # more than the arena has
        kept = [r.share(bytes([i]), copy=False) for i in range(8)]
        raises(aios.Busy, r.share, b"no place", copy=False)
        check(len(aios._buffers) == 8)
        # Leaving closes what is left open.
    check(not aios._buffers and all(k._memory is None for k in kept))


def endings():
    # An exception leaves the blocks and cancels what has not started.
    gate = threading.Event()
    try:
        with runtime() as r, r.context() as c:
            waiting = c.submit(lambda task: aios.DEFER, deferrable=True)
            raise KeyError("something else")
    except KeyError:
        check(waiting.done())
    raises(aios.Cancelled, waiting.result)
    # A view stands in the way of the end, and then no longer.
    r = runtime()
    view = r.share(b"still needed").view
    raises(aios.Busy, r.close)
    check(bytes(view) == b"still needed")
    del view
    r.close()
    # A context that nobody kept is retired by the runtime.
    r = runtime()
    r.context()
    r.close()
    # Forgotten altogether: collected with its threads. Linux may list one for a moment
    # after it has been joined.
    tasks = "/proc/self/task"
    time.sleep(0.05)
    before = len(os.listdir(tasks)) if os.path.isdir(tasks) else 0
    r = runtime()
    del r
    gc.collect()
    if before:
        soon(lambda: len(os.listdir(tasks)) == before, "threads are left")
    gate.set()
    # Never closed: the interpreter still ends, promptly and without a message.
    program = textwrap.dedent("""
        import sys, time
        sys.path.insert(0, %r)
        import aios
        r = aios.Runtime(%r, library=%r)
        c = r.context()
        s = r.share(b"x")
        for i in range(20): c.submit(lambda task: time.sleep(0.01))
        print("end")
    """) % (os.path.dirname(aios.__file__), PROFILE, LIBRARY)
    out = subprocess.run([sys.executable, "-c", program], capture_output=True, text=True, timeout=60)
    check((out.returncode, out.stdout, out.stderr) == (0, "end\n", ""), repr(out))


def governance():
    heard, asked = [], []
    with runtime() as r:
        listener = r.listen(changed=heard.append, reclaim=asked.append)
        raises(aios.Invalid, r.listen)
        with r.context(4096) as c:
            check(c.state is None)
            number = ctypes.c_int64(5)
            c.state = ctypes.addressof(number)
            check(ctypes.c_int64.from_address(c.state).value == 5)
            r.poke()
            check(c.submit(lambda task: 1).result(30) == 1)
            granted = {}

            def may_run():              # while the rest of the host is busy it may be nothing for a moment
                granted.update(r.entitlement())
                return granted["permitted"] == 1 and granted["lane_ceiling"] >= 1
            soon(may_run, "nothing granted")
            check(granted["executing"] <= 2)
            soon(lambda: any(h["lane_ceiling"] >= 1 for h in heard), "the listener was not told: %r" % heard)
            check(not asked, "asked to give back: %r" % asked)
        listener.close()
        count = len(heard)
        listener.close()
        # One that is not closed ends with the runtime; one that fails does no harm.
        failures = []
        hook, sys.unraisablehook = sys.unraisablehook, lambda failure: failures.append(failure.exc_type)
        r.listen(changed=lambda e: 1 // 0)
        r.poke()
        soon(lambda: failures, "the failure of a listener was not reported")
        sys.unraisablehook = hook
        check(failures[0] is ZeroDivisionError and len(heard) == count)
        said, sys.stderr = sys.stderr, io.StringIO()        # without a hook: in words
        try:
            1 // 0
        except ZeroDivisionError:
            aios._report(together)
        said, sys.stderr = sys.stderr.getvalue(), said
        check(said.startswith("Exception ignored in AIOS callback: <function together") and said.endswith("by zero\n"))


def together():
    """Two parts of a program, one instance."""
    a = aios.Runtime(PROFILE, library=LIBRARY, shared=True)
    b = aios.Runtime(dict(PROFILE, lanes=1), library=LIBRARY, shared=True)
    check(a.parts.authority == b.parts.authority and a._state.requests_of.value != b._state.requests_of.value)
    ca, cb = a.context(), b.context()
    mine, other = [ca.submit(lambda task, i=i: i) for i in range(5)], cb.submit(lambda task: "b")
    taken = []
    while len(taken) < 5:               # each gets its own completions and nobody else's
        taken += a.completed(30)
    check(set(taken) == set(mine) and [m.result(0) for m in mine] == list(range(5)))
    a.close()
    check(other.result(30) == "b" and cb.submit(lambda task: "still").result(30) == "still")
    b.close()


def services(native):
    with tempfile.TemporaryDirectory(prefix="aios-python-") as home, runtime() as r:
        place = os.path.join(home, "services")
        ends, peers, gone, parked = [], [], [], []

        def serve(call):
            if call.operation == 1:
                return call.data.upper()
            if call.operation == 2:
                raise aios.Error("no", -42)
            if call.operation == 3:
                return ((i % 3, b"%d;" % i) for i in range(int(call.data)))
            if call.operation == 4:
                call.state = (call.state or 0) + 1
                if call.state < 3:
                    parked.append(call)
                    return aios.DEFER
                return b"resumed"
            if call.operation == 5:
                return stream(call)
            if call.operation == 6:
                return call.missing
            return None

        def stream(call):
            try:
                while True:
                    yield b"x" * 1000
            finally:
                ends.append("closed")

        def options(**more):
            return dict(dict(directory=place, message_bytes=4096), **more)

        raises(aios.Refused, aios.Client, "text", directory=place, library=LIBRARY)
        raises(aios.Invalid, aios.Service, r, "No name", serve, directory=place)
        service = aios.Service(r, "text", serve, **options(
            title="Text \u2713", capabilities=5, connections=2, connected=peers.append, disconnected=gone.append,
            ended=lambda call, outcome: ends.append((call.operation, outcome))))
        raises(aios.Busy, aios.Service, r, "text", serve, directory=place)
        with aios.Client("text", directory=place, library=LIBRARY) as c:
            check((c.info["title"], c.info["capabilities"], c.info["message_bytes"]) == ("Text \u2713", 5, 4096))
            check(c.request(1, b"abc", 30) == b"ABC" and c.request(9, timeout=30) == b"")
            check(peers[0].pid == os.getpid() and peers[0].uid == os.getuid())
            error = raises(aios.CallError, c.request, 2, b"", 30)
            check((error.outcome, error.status) == (aios.Outcome.FAILED, -42))
            # Far more than fits anywhere, so it is deferred and resumed many times.
            pieces = list(c.stream(3, b"5000", 30))
            check(pieces == [(i % 3, b"%d;" % i) for i in range(5000)])
            slow = c.call(3, b"3000")
            time.sleep(0.2)
            count = 0
            while c.next(30).outcome is None:
                count += 1
            check(count == 3000 and slow > 0)
            # Parked until resumed; others overtake it.
            number = c.call(4)
            check(c.request(1, b"meanwhile", 30) == b"MEANWHILE")
            for _ in range(2):
                while not parked:
                    time.sleep(0.001)
                service.resume(parked.pop())
            piece, over = c.next(30), c.next(30)
            check((piece.id, piece.data, over.id, over.outcome) == (number, b"resumed", number, aios.Outcome.DONE))
            c.ask()
            check(c.next(30).state["condition"] == "ready" and c.next(0) is None)
            # Left early: cancelled, and the generator of the service is closed.
            for _, piece in c.stream(5, timeout=30):
                break
            check(piece == b"x" * 1000)
            failures = []
            hook, sys.unraisablehook = sys.unraisablehook, lambda failure: failures.append(failure.exc_type)
            check(raises(aios.CallError, c.request, 6, b"", 30).status == -6)
            sys.unraisablehook = hook
            check(failures == [AttributeError])
            check(os.get_inheritable(c.fileno()) is False)
        raises(aios.Refused, c.ask)
        stats = service.statistics()
        check(stats["calls"] == stats["done"] + stats["failed"] + stats["cancelled"] and stats["cancelled"] == 1)
        soon(lambda: gone, "the end of a connection was not reported")
        check(gone == peers and not aios._calls and ends.count("closed") == 1)
        check(sum(1 for e in ends if e != "closed") == stats["calls"])
        service.close()
        service.close()
        raises(aios.Refused, service.state)

        # Turned away; and a native function, which needs no interpreter lock.
        with aios.Service(r, "text", serve, connected=lambda peer: False, **options()):
            raises(aios.Refused, aios.Client, "text", directory=place, library=LIBRARY)

        class Served(ctypes.Structure):
            _fields_ = [("describe", ctypes.c_void_p), ("answer", ctypes.c_void_p), ("calls", ctypes.c_uint64)]
        lib = r.library
        served = Served(ctypes.cast(lib.aios_call_describe, ctypes.c_void_p),
                        ctypes.cast(lib.aios_call_answer, ctypes.c_void_p), 0)
        raises(TypeError, aios.Service, r, "native", native.native_serve, ended=print, directory=place)
        with aios.Service(r, "native", native.native_serve, user=ctypes.byref(served), **options()):
            with aios.Client(os.path.join(place, "native.sock"), library=LIBRARY) as c:
                check([list(c.stream(n, b"%d" % n, 30)) for n in range(20)] == [[(n, b"%d" % n)] for n in range(20)])
            check(served.calls == 20)
        # Not closed: ends with the runtime, and so does the connection to it.
        aios.Service(r, "left", serve, **options())
        left = aios.Client("left", directory=place, library=LIBRARY)
        number = left.call(4)
        while not parked:
            time.sleep(0.001)
        r.close(cancel=True)
        event = left.next(30)
        check(event.id == number and event.outcome in (aios.Outcome.CANCELLED, aios.Outcome.LOST))
        raises(aios.Refused, left.next, 30)
        left.close()
        check(not aios._offers and not aios._calls)


def opening():
    raises(aios.Invalid, runtime, lanes=0)
    check("lanes" in str(raises(aios.Invalid, runtime, lanes="two")))
    raises(aios.Refused, aios.Runtime, "/nonexistent/profile.json", library=LIBRARY)
    raises(OSError, aios.Runtime, library="/nonexistent/libaios.so.1")
    raises(TimeoutError, aios.Runtime, dict(PROFILE, memory=dict(PROFILE["memory"], host_reserve_mib=1 << 20)),
           library=LIBRARY, timeout=0.3)


def devices(adapter):
    """What is there, what is known about it, and what is granted; with the adapter of the examples."""
    with runtime() as r:
        check([d.kind for d in r.devices()] == ["processor"] and r.devices()[0].backend is None)
        error = raises(aios.Refused, r.load_backend, "none-such")
        check("not installed" in str(error) and error.status == 1)
        raises(aios.Invalid, r.load_backend, adapter, "speed=9")
        raises(TypeError, r.load_backend, adapter, memory_mib=5)
        check(r.load_backend(adapter, memory_bytes=1 << 20, recovery_samples=1) == 1)
        processor, spare = r.devices()
        check((spare.name, spare.backend, spare.kind) == ("A spare thread", "spare", "virtual") and "spare" in repr(spare))
        check(spare.unified is True and spare.identity is None and spare.cancellation is False)
        soon(lambda: spare.status()["live"], "it is measured with the host and then granted")
        s = spare.status()
        check(s["state"] == "available" and s["health"] == "good" and s["load"] is None and s["pressure"] == "unknown")
        check(s["operations"] == 64 and s["permitted"] and s["outstanding"] == 0)
        memory, = spare.memory()
        check(memory["kind"] == "unified" and memory["coupled"] and memory["total_bytes"] is None)
        check(memory["available_bytes"] > 0 and memory["budget_bytes"] == 1 << 20 and memory["committed_bytes"] == 0)
        with r.context() as c:                                  # the rest works as without
            check(c.submit(lambda task: 6 * 7).result(timeout=30) == 42)
        spare.set_limits(memory_bytes=1 << 20, operations=0)
        soon(lambda: spare.status()["operations"] == 0, "its limits are gone")
        check(processor.status()["live"] and processor.status()["state"] == "available")
    raises(aios.Refused, r.devices)
    raises(aios.Refused, r.load_backend, adapter)


def main():
    native = ctypes.CDLL(NATIVE)
    layout(native)
    opening()
    requests(native)
    lanes()
    shared()
    endings()
    governance()
    together()
    services(native)
    if len(sys.argv) > 3:
        devices(os.path.abspath(sys.argv[3]))
    print("SUITE=python ASSERTIONS=%d RESULT=PASS" % checks)


main()
