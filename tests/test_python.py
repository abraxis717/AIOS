"""The Python binding against a real runtime: python3 test_python.py LIBAIOS NATIVE"""
import ctypes
import gc
import mmap
import os
import subprocess
import sys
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


def layout(native):
    class Entry(ctypes.Structure):
        _fields_ = [("name", ctypes.c_char_p), ("value", ctypes.c_size_t)]
    names = {"aios_drone": aios._Drone, "aios_request": aios._RequestId, "aios_lane_view": aios._Lane,
             "aios_request_spec": aios._Spec, "aios_completion": aios._Completion, "aios_instance_parts": aios._Parts,
             "aios_async_stats": aios._AsyncStats, "aios_context_config": aios._ContextConfig,
             "aios_resource": aios._Resource, "aios_reference": aios._Reference,
             "aios_resource_spec": aios._ResourceSpec, "aios_external": aios._External}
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
        else:                   # opaque buffers: large enough is all it takes
            mine = table[i].value if table[i].value <= {"aios_profile": 1024, "aios_tuning": 256}[kind] else -1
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
    # Forgotten altogether: collected with its threads.
    before = len(os.listdir("/proc/self/task")) if os.path.isdir("/proc/self/task") else 0
    r = runtime()
    del r
    gc.collect()
    if before:
        check(len(os.listdir("/proc/self/task")) == before)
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


def opening():
    raises(aios.Invalid, runtime, lanes=0)
    check("lanes" in str(raises(aios.Invalid, runtime, lanes="two")))
    raises(aios.Refused, aios.Runtime, "/nonexistent/profile.json", library=LIBRARY)
    raises(OSError, aios.Runtime, library="/nonexistent/libaios.so.1")
    raises(TimeoutError, aios.Runtime, dict(PROFILE, memory=dict(PROFILE["memory"], host_reserve_mib=1 << 20)),
           library=LIBRARY, timeout=0.3)


def main():
    native = ctypes.CDLL(NATIVE)
    layout(native)
    opening()
    requests(native)
    lanes()
    shared()
    endings()
    print("SUITE=python ASSERTIONS=%d RESULT=PASS" % checks)


main()
