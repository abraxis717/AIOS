"""AIOS runtime from Python: a thin layer of ctypes over an installed libaios.

    import aios
    with aios.Runtime({"name": "demo"}) as runtime:
        with runtime.context(private_bytes=4096) as context:
            print(context.submit(lambda task: 6 * 7).result(timeout=30))

Needs CPython 3.9 or later and nothing else. What it adds to the C interface:

* Objects own their handles. Runtime, Context and Shared are context managers;
  close() is idempotent and says what still stands in the way.
* A status other than AIOS_OK becomes an exception, see Error.
* Memory is not copied. Shared.view, Task.scratch and share(copy=False) refer to
  the memory itself, and nothing is released while such a view exists.

A Python callback runs on a worker of the runtime but holds the interpreter lock,
so two of them never compute at the same time. For parallel work give submit() a
native function: a ctypes function pointer or an address. It never touches Python.
Calls into the library release the interpreter lock. No thread is started here.

Everything else of the C interface is reachable through Runtime.library and
Runtime.parts; docs/abi-contracts.md has the rules.
"""
import ctypes
import itertools
import json
import os
import threading
import time
import weakref
from ctypes import (CFUNCTYPE, POINTER, Structure, byref, c_char_p, c_int, c_int32, c_size_t,
                    c_ssize_t, c_ubyte, c_uint32, c_uint64, c_void_p, create_string_buffer)

__all__ = ["Runtime", "Context", "Request", "Task", "Shared", "Error", "Refused", "Busy", "Invalid",
           "Stale", "Foreign", "Overflow", "NoMemory", "Internal", "Cancelled", "DEFER", "YIELD"]
ABI_VERSION = 1


# --- structures of include/aios, checked by tests/python_binding.py --------------
class _Drone(Structure):
    _fields_ = [("slot", c_uint32), ("generation", c_uint32), ("registry_id", c_uint64)]


class _RequestId(Structure):
    _fields_ = [("async_id", c_uint64), ("serial", c_uint64), ("slot", c_uint32), ("reserved", c_uint32)]


class _Lane(Structure):
    _fields_ = [("context", _Drone), ("task", _RequestId), ("ticket_serial", c_uint64),
                ("lane_generation", c_uint64), ("lane", c_uint32), ("width", c_uint32),
                ("attempt", c_uint32), ("operations", c_uint32), ("scratch", c_void_p),
                ("scratch_bytes", c_size_t), ("control", c_void_p)]


class _Spec(Structure):
    _fields_ = [("context", _Drone), ("run", c_void_p), ("user", c_void_p), ("width", c_uint32),
                ("flags", c_uint32), ("max_attempts", c_uint32), ("after_count", c_uint32),
                ("after", _RequestId * 4)]


class _Completion(Structure):
    _fields_ = [("request", _RequestId), ("context", _Drone), ("user", c_void_p),
                ("outcome", c_uint32), ("code", c_int32)]


class _Parts(Structure):
    _fields_ = [(name, c_void_p) for name in
                ("platform", "threads", "authority", "registry", "ledger", "memory", "resources",
                 "exchange", "fms", "pool", "async_", "control", "diagnostics")]


class _AsyncStats(Structure):
    _fields_ = ([(name, c_uint64) for name in ("submitted", "accepted", "refused", "completed", "failed",
                                               "cancelled", "taken", "notifications", "duplicates")] +
                [(name, c_uint32) for name in ("pending", "waiting", "ready", "capacity",
                                               "peak_pending", "peak_ready")])


class _ContextConfig(Structure):
    _fields_ = [("private_bytes", c_uint64)]


class _Resource(Structure):
    _fields_ = [("directory_id", c_uint64), ("slot", c_uint32), ("generation", c_uint32)]


class _Reference(Structure):
    _fields_ = [("directory_id", c_uint64), ("serial", c_uint64), ("slot", c_uint32), ("rights", c_uint32)]


class _ResourceSpec(Structure):
    _fields_ = [("type", c_uint64), ("bytes", c_size_t), ("alignment", c_size_t), ("owner", _Drone),
                ("flags", c_uint32), ("public_rights", c_uint32)]


class _External(Structure):
    _fields_ = [("address", c_void_p), ("release", c_void_p), ("user", c_void_p)]


class _Buffer(Structure):          # Py_buffer
    _fields_ = [("buf", c_void_p), ("obj", c_void_p), ("len", c_ssize_t), ("itemsize", c_ssize_t),
                ("readonly", c_int), ("ndim", c_int), ("format", c_char_p), ("shape", c_void_p),
                ("strides", c_void_p), ("suboffsets", c_void_p), ("internal", c_void_p)]


# --- errors ----------------------------------------------------------------------
class Error(Exception):
    """A call that did not succeed. status is the value of the C interface."""
    status = -6

    def __init__(self, message, status=None):
        super().__init__(message)
        if status is not None:
            self.status = status


class Invalid(Error, ValueError):
    status = -1


class NoMemory(Error, MemoryError):
    status = -5


class Refused(Error):
    """Not allowed now: no capacity, over a limit, or closed."""
    status = 1


class Busy(Error):
    """Full or in use; try again later."""
    status = 2


class Stale(Error):
    """What the handle meant is gone."""
    status = -2


class Overflow(Error):
    status = -4


class Internal(Error):
    """A platform operation failed: shut down."""
    status = -6


class Foreign(Error):
    """The handle belongs to another object."""
    status = -3


class Cancelled(Error):
    """The request was cancelled before it ran."""


_OK, _REFUSED, _BUSY, _STALE = 0, 1, 2, -2
_ERRORS = {c.status: c for c in (Invalid, NoMemory, Refused, Busy, Stale, Overflow, Internal, Foreign)}


def _need(status, what):
    if status != _OK:
        raise _ERRORS.get(status, Error)("%s: status %d" % (what, status), status)


# --- the library -----------------------------------------------------------------
_RUN = CFUNCTYPE(c_int, c_void_p, POINTER(_Lane))
_RELEASE = CFUNCTYPE(None, c_void_p, c_void_p, c_size_t)
_SIGNATURES = {
    "aios_version": (c_char_p,),
    "aios_abi_version": (c_uint32,),
    "aios_profile_defaults": (None, c_void_p),
    "aios_tuning_defaults": (None, c_void_p),
    "aios_profile_parse_tuned": (c_int, c_char_p, c_size_t, c_void_p, c_void_p, c_char_p, c_size_t),
    "aios_profile_load_tuned": (c_int, c_char_p, c_void_p, c_void_p, c_char_p, c_size_t),
    "aios_instance_open_tuned": (c_int, c_void_p, c_void_p, POINTER(c_void_p)),
    "aios_instance_wait": (c_int, c_void_p, c_uint64),
    "aios_instance_get": (c_int, c_void_p, POINTER(_Parts)),
    "aios_instance_close": (c_int, c_void_p, c_int),
    "aios_context_admit": (c_int, c_void_p, POINTER(_ContextConfig), POINTER(_Drone)),
    "aios_context_retire": (c_int, c_void_p, _Drone),
    "aios_async_submit": (c_int, c_void_p, POINTER(_Spec), POINTER(_RequestId)),
    "aios_async_wait": (c_int, c_void_p, _RequestId, c_uint64, POINTER(_Completion)),
    "aios_async_take": (c_int, c_void_p, POINTER(_Completion), c_uint32, c_uint64, POINTER(c_uint32)),
    "aios_async_resume": (c_int, c_void_p, _RequestId),
    "aios_async_cancel": (c_int, c_void_p, _RequestId),
    "aios_async_get_stats": (c_int, c_void_p, POINTER(_AsyncStats)),
    "aios_lane_cancel_requested": (c_int, POINTER(_Lane)),
    "aios_resource_create": (c_int, c_void_p, POINTER(_ResourceSpec), POINTER(_Resource), POINTER(c_void_p)),
    "aios_resource_seal": (c_int, c_void_p, POINTER(_Drone), _Resource, POINTER(_Reference)),
    "aios_resource_adopt": (c_int, c_void_p, POINTER(_ResourceSpec), POINTER(_External), POINTER(_Resource),
                            POINTER(_Reference)),
    "aios_resource_retire": (c_int, c_void_p, POINTER(_Drone), _Resource),
    "aios_reference_data": (c_int, c_void_p, _Reference, POINTER(c_void_p), POINTER(c_size_t)),
    "aios_reference_release": (c_int, c_void_p, POINTER(_Drone), _Reference),
}
_libraries = {}


def _load(path=None):
    """path, else $AIOS_LIBRARY, else what the dynamic linker finds. Checks the ABI."""
    path = os.fspath(path) if path else os.environ.get("AIOS_LIBRARY") or "libaios.so.1"
    if path not in _libraries:
        lib = ctypes.CDLL(path)
        for name, (result, *arguments) in _SIGNATURES.items():
            try:
                function = getattr(lib, name)
            except AttributeError:
                raise ImportError("%s is too old: it has no %s" % (path, name)) from None
            function.restype, function.argtypes = result, arguments
        if lib.aios_abi_version() != ABI_VERSION:
            raise ImportError("%s has ABI %d, this module needs %d" % (path, lib.aios_abi_version(), ABI_VERSION))
        _libraries[path] = lib
    return _libraries[path]


def _nanoseconds(seconds):
    if seconds < 0:
        raise ValueError("a time cannot be negative")
    return int(min(seconds, 1e9) * 1e9)


def _until(timeout):
    """Deadline for a wait in slices, so that Ctrl-C is noticed; None is forever."""
    return None if timeout is None else time.monotonic() + max(timeout, 0)


def _slice(deadline):
    return 0.2 if deadline is None else min(0.2, max(deadline - time.monotonic(), 0))


# --- callbacks -------------------------------------------------------------------
class _Special:
    def __init__(self, name, code):
        self.name, self.code = name, code

    def __repr__(self):
        return "aios." + self.name


DEFER = _Special("DEFER", 1)       # return it to park until Request.resume()
YIELD = _Special("YIELD", 2)       # return it to run again after the work already queued
_numbers = itertools.count(1)
_running = {}                      # number -> Request, from submission to completion
_buffers = {}                      # number -> Py_buffer lent to the runtime


class Task:
    """What a Python callback gets. Valid only until it returns."""

    def __init__(self, library, lane, request):
        self._library, self._lane, self._scratch = library, lane, None
        self.context = request.context
        self.request = request

    @property
    def lane(self):
        return self._lane.contents.lane

    @property
    def width(self):
        """Granted batch width; report what was done in operations."""
        return self._lane.contents.width

    @property
    def attempt(self):
        return self._lane.contents.attempt

    @property
    def operations(self):
        return self._lane.contents.operations

    @operations.setter
    def operations(self, n):
        self._lane.contents.operations = n

    @property
    def cancel_requested(self):
        return bool(self._library.aios_lane_cancel_requested(self._lane))

    @property
    def scratch(self):
        """Writable memory of the lane; its contents are lost when the callback returns."""
        if self._scratch is None:
            lane = self._lane.contents
            self._scratch = (c_ubyte * lane.scratch_bytes).from_address(lane.scratch or 0) if lane.scratch \
                else bytearray()
        return memoryview(self._scratch).cast("B")

    def _finish(self):
        """Whether somebody still holds a view of the scratch."""
        left = None
        if self._scratch is not None and not isinstance(self._scratch, bytearray):
            left = weakref.ref(self._scratch)
        self._lane = self._scratch = None
        return left is not None and left() is not None


@_RUN
def _run(number, lane):
    request = _running.get(number)
    if request is None:
        return -1
    try:
        lane.contents.operations = 1
        task = Task(request._state.library, lane, request)
        value = request._function(task)
        if task._finish():
            raise BufferError("the callback kept a view of its scratch")
        if isinstance(value, _Special):
            return value.code
        request._value = value
        return 0
    except BaseException as error:      # it must not reach the C caller
        request._error = error
        return -1


@_RELEASE
def _give_back(number, address, size):
    view = _buffers.pop(number, None)
    if view is not None:
        ctypes.pythonapi.PyBuffer_Release(byref(view))


class Request:
    """One submitted callback and, later, its outcome."""

    def __init__(self, context, function):
        self.context = context
        self._state, self._function = context._state, function
        self._id = _RequestId()
        self._value = self._error = self._outcome = self._number = self._user = None
        self.code = None

    def done(self):
        """Whether the outcome is known here; does not ask the runtime."""
        return self._outcome is not None

    def wait(self, timeout=None):
        """Until it has completed. TimeoutError if that takes longer."""
        deadline, state = _until(timeout), self._state
        completion = _Completion()
        while self._outcome is None:
            left = _slice(deadline)
            status = state.library.aios_async_wait(state.parts.async_, self._id, _nanoseconds(left), byref(completion))
            if status == _OK:
                state.settle(completion)
            elif status == _STALE:      # another thread has taken it and is about to say so
                with state.changed:
                    if self._outcome is None:
                        state.changed.wait(left)
            elif status != _BUSY:
                _need(status, "wait")
            if self._outcome is None and deadline is not None and time.monotonic() >= deadline:
                raise TimeoutError("the request has not completed")
        return self

    def result(self, timeout=None):
        """What the callback returned. Raises what it raised, or Cancelled."""
        self.wait(timeout)
        if self._outcome == 2:
            raise Cancelled("the request was cancelled")
        if self._outcome == 1:
            if self._error is not None:
                raise self._error
            # A Python callback has no codes of its own, so this one is the runtime's.
            kind = Error if self._number is None else _ERRORS.get(self.code, Error)
            raise kind("the request failed with code %d" % self.code, self.code)
        return self._value

    def cancel(self):
        """True: it will not run. False: it is running and has been asked to stop, or is over."""
        if self._outcome is not None:
            return False
        status = self._state.library.aios_async_cancel(self._state.parts.async_, self._id)
        if status not in (_OK, _BUSY, _REFUSED, _STALE):
            _need(status, "cancel")
        return status == _OK

    def resume(self):
        """Continues a request that returned DEFER."""
        _need(self._state.library.aios_async_resume(self._state.parts.async_, self._id), "resume")


# --- objects ---------------------------------------------------------------------
class _State:
    """What Runtime and its parts share; it does not refer back to Runtime."""

    def __init__(self, library, instance, parts):
        self.library, self.instance, self.parts = library, instance, parts
        self.changed = threading.Condition()
        # Weak, or a runtime that nobody uses could never be collected.
        self.contexts, self.shared = weakref.WeakValueDictionary(), weakref.WeakSet()
        self.drones, self.requests = {}, {}

    def settle(self, completion):
        """The completion has been taken from the runtime: tell its request."""
        with self.changed:
            request = self.requests.pop((completion.request.slot, completion.request.serial))
            _running.pop(request._number, None)
            request.code, request._outcome = completion.code, completion.outcome
            if request._outcome != 0:
                request._value = None
            request._function = request._user = None
            self.changed.notify_all()
        return request

    def retire(self, key):
        _need(self.library.aios_context_retire(self.parts.authority, self.drones[key]), "retire")
        del self.drones[key]

    def shut(self, cancel, timeout):
        """Everything in the documented order. Raises and leaves the rest if something remains."""
        deadline = _until(timeout)
        if self.instance is None or self.library.aios_instance_close(self.instance, int(cancel)) == _OK:
            self.instance = None
            return
        # Nothing new is accepted from here on.
        for context in list(self.contexts.values()):
            context.close(cancel, None if deadline is None else max(deadline - time.monotonic(), 0))
        for key in list(self.drones):
            self.retire(key)
        for shared in list(self.shared):
            shared.close()
        # What is left now belongs to native code, or to a view.
        end = time.monotonic() + 1
        while True:
            status = self.library.aios_instance_close(self.instance, int(cancel))
            if status == _OK:
                self.instance = None
                return
            if status != _BUSY or time.monotonic() >= end:
                _need(status, "close")
            time.sleep(0.001)


def _abandon(state):
    """The last resort for a Runtime that was not closed: at exit or when collected."""
    try:
        state.shut(True, 10)
    except Exception:       # still in use: leaving it alone is safe, unmapping it is not
        pass


class Context:
    """A resident context. Leaving the with block waits for its requests."""

    def __init__(self, runtime, private_bytes):
        self._runtime = runtime                 # it stays as long as its contexts are used
        state = self._state = runtime._state
        self._drone = _Drone()
        config = _ContextConfig(private_bytes)
        _need(state.library.aios_context_admit(state.parts.authority, byref(config), byref(self._drone)), "context")
        self._key = self._drone.slot, self._drone.generation
        self._open = True
        state.contexts[self._key], state.drones[self._key] = self, self._drone

    @property
    def handle(self):
        """aios_drone, for native code."""
        return self._drone

    def submit(self, run, *, user=None, width=1, ordered=False, deferrable=False, after=(), max_attempts=0):
        """Never blocks: Busy when every place is taken.

        run: a callable that gets a Task, or a native aios_task_run as a ctypes function
        pointer or address, called with user. after: up to four requests to wait for."""
        state = self._state
        if not self._open or state.instance is None:
            raise Refused("the context is closed")
        after = list(after)
        if len(after) > 4 or any(r._state is not state for r in after):
            raise Invalid("after: at most four requests of the same runtime")
        native = isinstance(run, (int, ctypes._CFuncPtr))
        if not native and (not callable(run) or user is not None):
            raise TypeError("run must be callable or a native function; user goes with a native one")
        request = Request(self, run)            # keeps a ctypes callback alive as well
        spec = _Spec(context=self._drone, width=width, max_attempts=max_attempts, after_count=len(after),
                     flags=(1 if ordered else 0) | (2 if deferrable else 0))
        for i, other in enumerate(after):
            spec.after[i] = other._id
        number = None
        if native:
            spec.run = run if isinstance(run, int) else ctypes.cast(run, c_void_p).value
            spec.user = user if user is None or isinstance(user, int) else ctypes.cast(user, c_void_p).value
            request._user = user
        else:
            number = request._number = next(_numbers)
            spec.run, spec.user = ctypes.cast(_run, c_void_p).value, number
            _running[number] = request
        with state.changed:                     # nobody may settle it before it is known
            status = state.library.aios_async_submit(state.parts.async_, byref(spec), byref(request._id))
            if status == _OK:
                state.requests[request._id.slot, request._id.serial] = request
        if status != _OK:
            _running.pop(number, None)
            _need(status, "submit")
        return request

    def close(self, cancel=False, timeout=None):
        """Waits for its requests, or cancels those that have not started, and retires it."""
        if not self._open:
            return
        mine = [r for r in list(self._state.requests.values()) if r.context is self]
        if cancel:
            for request in mine:
                request.cancel()
        deadline = _until(timeout)
        for request in mine:
            request.wait(None if deadline is None else max(deadline - time.monotonic(), 0))
        self._state.retire(self._key)
        self._open = False

    def __enter__(self):
        return self

    def __exit__(self, kind, value, trace):
        self.close(cancel=kind is not None)


def _let_go(runtime, reference, resource):
    state = runtime._state
    state.library.aios_reference_release(state.parts.resources, None, reference)
    state.library.aios_resource_retire(state.parts.resources, None, resource)


class Shared:
    """An immutable resource and one reference to it."""

    def __init__(self, runtime, resource, reference):
        self.resource, self.reference = resource, reference        # for native code
        state, address, size = runtime._state, c_void_p(), c_size_t()
        _need(state.library.aios_reference_data(state.parts.resources, reference, byref(address), byref(size)), "data")
        self._memory = (c_ubyte * size.value).from_address(address.value)
        # Views refer to _memory, so the reference lives as long as the last of them.
        self._end = weakref.finalize(self._memory, _let_go, runtime, reference, resource)
        state.shared.add(self)

    @property
    def view(self):
        """Read-only memoryview of the memory itself."""
        if self._memory is None:
            raise Refused("the resource is closed")
        return memoryview(self._memory).cast("B").toreadonly()

    def close(self):
        """Gives the reference back. BufferError, and nothing happens, while a view is in use."""
        if self._memory is None:
            return
        memory, watch = self._memory, weakref.ref(self._memory)
        self._memory = None
        del memory
        if watch() is not None:
            self._memory = watch()
            raise BufferError("a view of the resource is still in use")

    def __enter__(self):
        return self

    def __exit__(self, *unused):
        self.close()


class Runtime:
    """A complete runtime in this process.

    profile: None for the defaults, the path of a profile, or a dict with the same
    structure (config/schemas/runtime.schema.json)."""

    def __init__(self, profile=None, *, library=None, timeout=30):
        lib = _load(library)
        settings, tuning, why = (create_string_buffer(1024), create_string_buffer(256), create_string_buffer(256))
        lib.aios_profile_defaults(settings)
        lib.aios_tuning_defaults(tuning)
        if isinstance(profile, dict):
            text = json.dumps(dict({"format": 1}, **profile)).encode()
            status = lib.aios_profile_parse_tuned(text, len(text), settings, tuning, why, len(why))
        elif profile is not None:
            status = lib.aios_profile_load_tuned(os.fsencode(profile), settings, tuning, why, len(why))
        else:
            status = _OK
        if status != _OK:
            raise _ERRORS.get(status, Error)("profile: " + why.value.decode("utf-8", "replace"), status)
        instance, parts = c_void_p(), _Parts()
        _need(lib.aios_instance_open_tuned(settings, tuning, byref(instance)), "open")
        self._state = _State(lib, instance, parts)
        self._end = weakref.finalize(self, _abandon, self._state)
        try:
            _need(lib.aios_instance_get(instance, byref(parts)), "get")
            deadline = _until(timeout)
            while True:
                status = lib.aios_instance_wait(instance, _nanoseconds(_slice(deadline)))
                if status == _OK:
                    break
                if status != _BUSY:
                    _need(status, "wait")
                if deadline is not None and time.monotonic() >= deadline:
                    raise TimeoutError("no capacity: the host may be short of memory")
        except BaseException:
            self._end()
            raise

    @property
    def library(self):
        """The ctypes library, for calls that have no method here."""
        return self._state.library

    @property
    def parts(self):
        """aios_instance_parts: the native objects. They end with close()."""
        return self._state.parts

    @property
    def version(self):
        return self._state.library.aios_version().decode()

    def context(self, private_bytes=0):
        """Refused without capacity. private_bytes bounds what it may allocate."""
        if self._state.instance is None:
            raise Refused("the runtime is closed")
        return Context(self, private_bytes)

    def share(self, data, *, copy=True, type=0):
        """An immutable resource with the contents of a bytes-like object.

        copy=False registers the memory of data itself instead: it must not change, and
        stays locked (a bytearray cannot be resized) until the resource is gone."""
        state = self._state
        if state.instance is None:
            raise Refused("the runtime is closed")
        view, number = _Buffer(), next(_numbers)
        ctypes.pythonapi.PyObject_GetBuffer(ctypes.py_object(data), byref(view), 0)
        lent = False
        try:
            spec = _ResourceSpec(type=type, bytes=view.len, public_rights=3)
            resource, reference, target = _Resource(), _Reference(), c_void_p()
            directory = state.parts.resources
            if copy:
                _need(state.library.aios_resource_create(directory, byref(spec), byref(resource), byref(target)), "share")
                ctypes.memmove(target, view.buf, view.len)
                status = state.library.aios_resource_seal(directory, None, resource, byref(reference))
                if status != _OK:
                    state.library.aios_resource_retire(directory, None, resource)
                    _need(status, "share")
            else:
                external = _External(view.buf, ctypes.cast(_give_back, c_void_p).value, number)
                _buffers[number], lent = view, True
                status = state.library.aios_resource_adopt(directory, byref(spec), byref(external), byref(resource),
                                                           byref(reference))
                if status != _OK:
                    lent = False
                    del _buffers[number]
                    _need(status, "share")
        finally:
            if not lent:
                ctypes.pythonapi.PyBuffer_Release(byref(view))
        return Shared(self, resource, reference)

    def completed(self, timeout=0, limit=64):
        """Requests that have completed since they were last asked for, waiting for the first."""
        state, deadline = self._state, _until(timeout)
        batch, count = (_Completion * limit)(), c_uint32()
        while True:
            status = state.library.aios_async_take(state.parts.async_, batch, limit, _nanoseconds(_slice(deadline)),
                                                   byref(count))
            if status == _OK:
                return [state.settle(batch[i]) for i in range(count.value)]
            if status != _BUSY:
                _need(status, "completed")
            if deadline is not None and time.monotonic() >= deadline:
                return []

    def statistics(self):
        """Counters of the asynchronous requests, as aios_async_stats."""
        stats = _AsyncStats()
        _need(self._state.library.aios_async_get_stats(self._state.parts.async_, byref(stats)), "statistics")
        return {name: getattr(stats, name) for name, _ in stats._fields_}

    def close(self, cancel=False, timeout=None):
        """Finishes the work, or cancels what has not started, and ends the runtime.

        If something is still in use it raises, takes no new work, and can be called again."""
        self._state.shut(cancel, timeout)
        self._end.detach()

    def __enter__(self):
        return self

    def __exit__(self, kind, value, trace):
        self.close(cancel=kind is not None)


ctypes.pythonapi.PyObject_GetBuffer.argtypes = [ctypes.py_object, POINTER(_Buffer), c_int]
ctypes.pythonapi.PyBuffer_Release.argtypes = [POINTER(_Buffer)]
ctypes.pythonapi.PyBuffer_Release.restype = None
