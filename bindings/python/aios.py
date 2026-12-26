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

* Service offers operations to other processes of the same user, Client uses them.
  A client needs no runtime (docs/local-services.md).
* Runtime.load_backend and Runtime.devices show accelerators, what is known about them and
  what is granted (docs/devices.md). Work on them is native code's: Device.handle and
  Runtime.devices_handle are for it.

A Python callback runs on a worker of the runtime but holds the interpreter lock,
so two of them never compute at the same time. For parallel work give submit() a
native function: a ctypes function pointer or an address. It never touches Python.
Calls into the library release the interpreter lock. No thread is started here; the
library has one of its own for each Service.

Everything else of the C interface is reachable through Runtime.library and
Runtime.parts; docs/abi-contracts.md has the rules.
"""
import collections
import ctypes
import enum
import inspect
import itertools
import json
import os
import sys
import threading
import time
import traceback
import weakref
from ctypes import (CFUNCTYPE, POINTER, Structure, byref, c_char, c_char_p, c_int, c_int32, c_size_t,
                    c_ssize_t, c_ubyte, c_uint32, c_uint64, c_void_p, create_string_buffer)

__all__ = ["Runtime", "Context", "Request", "Task", "Shared", "Listener", "Service", "Call", "Client", "Event",
           "Peer", "Device", "Outcome", "Error", "Refused", "Busy", "Invalid", "Stale", "Foreign", "Overflow", "NoMemory",
           "Internal", "Cancelled", "CallError", "DEFER", "YIELD"]
ABI_VERSION = 1


# --- structures of include/aios, checked by tests/test_python.py -----------------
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


class _Entitlement(Structure):
    _fields_ = ([(name, c_uint64) for name in ("generation", "published_ns", "expires_ns", "memory_ceiling_bytes")] +
                [(name, c_uint32) for name in ("resident_ceiling", "lane_ceiling", "batch_ceiling", "permitted",
                                               "drain")])


class _Reclaim(Structure):
    _fields_ = [("sequence", c_uint64), ("bytes", c_uint64), ("cause", c_uint32), ("lanes", c_uint32)]


class _AsyncConfig(Structure):
    _fields_ = [("capacity", c_uint32), ("reserved", c_uint32), ("notify", c_void_p), ("user", c_void_p)]


class _ServiceState(Structure):
    _fields_ = [(name, c_uint32) for name in ("condition", "lanes", "connections", "connection_limit", "calls",
                                              "reserved")]


class _ServiceInfo(Structure):
    _fields_ = [("name", c_char * 33), ("title", c_char * 65), ("software", c_char * 30), ("protocol", c_uint32),
                ("message_bytes", c_uint32), ("piece_bytes", c_uint32), ("calls", c_uint32),
                ("capabilities", c_uint64), ("state", _ServiceState)]


class _ClientConfig(Structure):
    _fields_ = [("service", c_char_p), ("directory", c_char_p), ("timeout_ns", c_uint64), ("piece_bytes", c_uint32),
                ("reserved", c_uint32)]


class _ClientEvent(Structure):
    _fields_ = [("id", c_uint64), ("type", c_uint32), ("kind", c_uint32), ("outcome", c_uint32), ("code", c_int32),
                ("data", c_void_p), ("bytes", c_size_t)]


class _Peer(Structure):
    _fields_ = [("uid", c_uint32), ("gid", c_uint32), ("pid", c_int32), ("reserved", c_uint32),
                ("connection", c_uint64)]


class _CallInfo(Structure):
    _fields_ = [("id", c_uint64), ("operation", c_uint32), ("bytes", c_uint32), ("data", c_void_p), ("peer", _Peer),
                ("context", _Drone), ("request", _RequestId), ("state", c_void_p)]


class _ServiceConfig(Structure):
    _fields_ = [("name", c_char_p), ("title", c_char_p), ("directory", c_char_p), ("capabilities", c_uint64),
                ("connections", c_uint32), ("calls", c_uint32), ("message_bytes", c_uint32),
                ("answer_bytes", c_uint32), ("private_bytes", c_uint64), ("call_ns", c_uint64), ("flags", c_uint32),
                ("reserved", c_uint32), ("serve", c_void_p), ("connected", c_void_p), ("ended", c_void_p),
                ("disconnected", c_void_p), ("user", c_void_p)]


class _ServiceStats(Structure):
    _fields_ = [(name, c_uint64) for name in
                ("connections", "refused", "closed", "calls", "done", "failed", "cancelled", "expired",
                 "calls_refused", "pieces", "bytes_in", "bytes_out", "held_back", "violations")]


class _Slot(Structure):            # aios_device, aios_domain
    _fields_ = [("devices_id", c_uint64), ("slot", c_uint32), ("generation", c_uint32)]


class _DomainInfo(Structure):
    _fields_ = [("kind", c_uint32), ("known", c_uint32), ("total_bytes", c_uint64), ("alignment", c_uint64),
                ("host_access", c_uint32), ("reserved", c_uint32)]


class _EngineInfo(Structure):
    _fields_ = [("kinds", c_uint32), ("queues", c_uint32)]


class _DeviceInfo(Structure):
    _fields_ = ([("name", c_char * 64), ("backend", c_char * 16), ("identity", c_ubyte * 16)] +
                [(name, c_uint32) for name in ("device_class", "known", "vendor_id", "product_id", "unified",
                                               "peer_transfers", "cancellation", "synchronization", "domains",
                                               "engines")] +
                [("domain", _DomainInfo * 4), ("engine", _EngineInfo * 8)])


class _DeviceLimits(Structure):
    _fields_ = ([(name, c_uint64) for name in ("memory_bytes", "reserve_bytes", "warning_available_bytes",
                                               "critical_available_bytes", "transfer_bytes", "max_sample_age_ns",
                                               "interval_ns")] +
                [(name, c_uint32) for name in ("operations", "warning_operations", "recovery_samples", "unmeasured")])


class _DeviceEntitlement(Structure):
    _fields_ = [("generation", c_uint64), ("published_ns", c_uint64), ("expires_ns", c_uint64),
                ("memory_bytes", c_uint64 * 4), ("transfer_bytes", c_uint64), ("operations", c_uint32),
                ("permitted", c_uint32), ("drain", c_uint32), ("reserved", c_uint32)]


class _DeviceSample(Structure):
    _fields_ = [("timestamp_ns", c_uint64), ("valid_until_ns", c_uint64), ("available_bytes", c_uint64 * 4),
                ("available_known", c_uint32), ("state", c_uint32), ("health", c_uint32), ("pressure", c_uint32),
                ("known", c_uint32), ("load_permille", c_uint32), ("epoch", c_uint64)]


class _DeviceStatus(Structure):
    _fields_ = ([("entitlement", _DeviceEntitlement), ("sample", _DeviceSample)] +
                [(name, c_uint32) for name in ("state", "health", "pressure", "reason", "live", "queues",
                                               "outstanding", "waiting")] +
                [(name, c_uint64) for name in ("transfer_bytes", "begun", "submitted", "completed", "failed", "lost",
                                               "evaluations", "contractions", "recoveries", "sample_failures",
                                               "reclaimed_bytes", "shortfall_bytes")])


class _DomainStatus(Structure):
    _fields_ = ([("info", _DomainInfo)] +
                [(name, c_uint32) for name in ("coupled", "devices", "known", "allocations")] +
                [(name, c_uint64) for name in ("available_bytes", "budget_bytes", "reserved_bytes", "committed_bytes",
                                               "registered_bytes", "shared_bytes", "private_bytes", "scratch_bytes",
                                               "in_flight_bytes", "reclaimable_bytes", "peak_bytes")])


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


class Outcome(enum.IntEnum):
    """What became of a call to a service."""
    DONE = 0
    FAILED = 1          # by the service; the code is its own
    CANCELLED = 2
    EXPIRED = 3         # longer than the service allows
    REFUSED = 4         # not begun
    LOST = 5            # the connection ended first; nobody knows how far it got


class CallError(Error):
    """A call that ended as anything but done: outcome, and code as status."""

    def __init__(self, outcome, code):
        super().__init__("the call ended as %s, code %d" % (outcome.name, code), code)
        self.outcome = outcome


_OK, _REFUSED, _BUSY, _STALE = 0, 1, 2, -2
_ERRORS = {c.status: c for c in (Invalid, NoMemory, Refused, Busy, Stale, Overflow, Internal, Foreign)}


def _need(status, what):
    if status != _OK:
        raise _ERRORS.get(status, Error)("%s: status %d" % (what, status), status)


# --- the library -----------------------------------------------------------------
_RUN = CFUNCTYPE(c_int, c_void_p, POINTER(_Lane))
_RELEASE = CFUNCTYPE(None, c_void_p, c_void_p, c_size_t)
_CHANGED = CFUNCTYPE(None, c_void_p, POINTER(_Entitlement))
_RECLAIM = CFUNCTYPE(None, c_void_p, POINTER(_Reclaim))


class _ListenerConfig(Structure):
    _fields_ = [("reclaim", _RECLAIM), ("changed", _CHANGED), ("user", c_void_p)]


_SERVE = CFUNCTYPE(c_int, c_void_p, c_void_p, POINTER(_Lane))
_CONNECTED = CFUNCTYPE(c_int, c_void_p, POINTER(_Peer), _Drone)
_ENDED = CFUNCTYPE(None, c_void_p, POINTER(_CallInfo), c_uint32)
_DISCONNECTED = CFUNCTYPE(None, c_void_p, POINTER(_Peer), _Drone)
_SETUP_BYTES = 232              # aios_setup: its size, whether shared, and what only the library reads
_SIGNATURES = {
    "aios_version": (c_char_p,),
    "aios_abi_version": (c_uint32,),
    "aios_setup_defaults": (c_int, c_void_p, c_uint32),
    "aios_setup_parse": (c_int, c_char_p, c_size_t, c_void_p, c_char_p, c_size_t),
    "aios_setup_load": (c_int, c_char_p, c_void_p, c_char_p, c_size_t),
    "aios_instance_open_setup": (c_int, c_void_p, POINTER(c_void_p)),
    "aios_instance_wait": (c_int, c_void_p, c_uint64),
    "aios_instance_get": (c_int, c_void_p, POINTER(_Parts)),
    "aios_instance_close": (c_int, c_void_p, c_int),
    "aios_instance_devices": (c_int, c_void_p, c_void_p, POINTER(c_void_p)),
    "aios_instance_load_backend": (c_int, c_void_p, c_char_p, c_char_p, POINTER(_DeviceLimits), POINTER(c_uint32),
                                   c_char_p, c_size_t),
    "aios_device_limits_defaults": (None, POINTER(_DeviceLimits)),
    "aios_device_set_limits": (c_int, c_void_p, _Slot, POINTER(_DeviceLimits)),
    "aios_devices_list": (c_int, c_void_p, POINTER(_Slot), c_uint32, POINTER(c_uint32)),
    "aios_device_describe": (c_int, c_void_p, _Slot, POINTER(_DeviceInfo)),
    "aios_device_get_status": (c_int, c_void_p, _Slot, POINTER(_DeviceStatus)),
    "aios_device_domain": (c_int, c_void_p, _Slot, c_uint32, POINTER(_Slot)),
    "aios_domain_get_status": (c_int, c_void_p, _Slot, POINTER(_DomainStatus)),
    "aios_context_admit": (c_int, c_void_p, POINTER(_ContextConfig), POINTER(_Drone)),
    "aios_context_retire": (c_int, c_void_p, _Drone),
    "aios_context_set_state": (c_int, c_void_p, _Drone, c_void_p),
    "aios_context_get_state": (c_int, c_void_p, _Drone, POINTER(c_void_p)),
    "aios_authority_snapshot": (c_int, c_void_p, POINTER(_Entitlement), c_void_p, POINTER(c_uint32)),
    "aios_control_poke": (c_int, c_void_p),
    "aios_control_listen": (c_int, c_void_p, POINTER(_ListenerConfig), POINTER(c_void_p)),
    "aios_control_unlisten": (c_int, c_void_p),
    "aios_async_create": (c_int, c_void_p, POINTER(_AsyncConfig), c_void_p, POINTER(c_void_p)),
    "aios_async_close": (c_int, c_void_p, c_int),
    "aios_async_destroy": (c_int, c_void_p),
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
    "aios_service_create": (c_int, POINTER(_Parts), POINTER(_ServiceConfig), POINTER(c_void_p)),
    "aios_service_close": (c_int, c_void_p, c_int, c_uint64),
    "aios_service_resume": (c_int, c_void_p, _RequestId),
    "aios_service_get_state": (c_int, c_void_p, POINTER(_ServiceState)),
    "aios_service_get_stats": (c_int, c_void_p, POINTER(_ServiceStats)),
    "aios_call_describe": (c_int, c_void_p, POINTER(_CallInfo)),
    "aios_call_set_state": (c_int, c_void_p, c_void_p),
    "aios_call_answer": (c_int, c_void_p, c_uint32, c_char_p, c_size_t),
    "aios_call_piece_bytes": (c_int, c_void_p, POINTER(c_uint32)),
    "aios_client_connect": (c_int, POINTER(_ClientConfig), POINTER(c_void_p), c_char_p, c_size_t),
    "aios_client_describe": (c_int, c_void_p, POINTER(_ServiceInfo)),
    "aios_client_call": (c_int, c_void_p, c_uint32, c_char_p, c_size_t, c_uint64, POINTER(c_uint64)),
    "aios_client_cancel": (c_int, c_void_p, c_uint64),
    "aios_client_ask": (c_int, c_void_p),
    "aios_client_next": (c_int, c_void_p, c_uint64, POINTER(_ClientEvent)),
    "aios_client_descriptor": (c_int, c_void_p, POINTER(c_int)),
    "aios_client_close": (c_int, c_void_p),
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
            status = state.library.aios_async_wait(state.requests_of, self._id, _nanoseconds(left), byref(completion))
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
        status = self._state.library.aios_async_cancel(self._state.requests_of, self._id)
        if status not in (_OK, _BUSY, _REFUSED, _STALE):
            _need(status, "cancel")
        return status == _OK

    def resume(self):
        """Continues a request that returned DEFER."""
        _need(self._state.library.aios_async_resume(self._state.requests_of, self._id), "resume")


# --- objects ---------------------------------------------------------------------
class _State:
    """What Runtime and its parts share; it does not refer back to Runtime."""

    def __init__(self, library, instance, parts):
        self.library, self.instance, self.parts = library, instance, parts
        self.changed = threading.Condition()
        # Weak, or a runtime that nobody uses could never be collected.
        self.contexts, self.shared = weakref.WeakValueDictionary(), weakref.WeakSet()
        self.drones, self.requests = {}, {}
        self.offers, self.listeners = [], []
        self.requests_of, self.joined = None, False     # aios_async; whether others use the instance too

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

    def leave(self):
        """A shared instance: first what is only ours."""
        if self.requests_of is not None:
            status = self.library.aios_async_close(self.requests_of, 1)
            if status == _OK:
                status = self.library.aios_async_destroy(self.requests_of)
            if status != _OK:
                return status
            self.requests_of = None
        return self.library.aios_instance_close(self.instance, 0)

    def shut(self, cancel, timeout):
        """Everything in the documented order. Raises and leaves the rest if something remains."""
        deadline = _until(timeout)
        if self.instance is None:
            return
        for offer in list(self.offers):
            offer.close(cancel, None if deadline is None else max(deadline - time.monotonic(), 0))
        for listener in list(self.listeners):
            listener.close()
        # Of a shared one this would be the end, whatever is left.
        if not self.joined and self.library.aios_instance_close(self.instance, int(cancel)) == _OK:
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
            status = self.leave() if self.joined else self.library.aios_instance_close(self.instance, int(cancel))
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

    @property
    def state(self):
        """A pointer of your own, as an address, for native code that is given the context."""
        value = c_void_p()
        _need(self._state.library.aios_context_get_state(self._state.parts.authority, self._drone, byref(value)),
              "state")
        return value.value

    @state.setter
    def state(self, address):
        _need(self._state.library.aios_context_set_state(self._state.parts.authority, self._drone, address), "state")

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
            status = state.library.aios_async_submit(state.requests_of, byref(spec), byref(request._id))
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


def _dict(structure):
    return {name: getattr(structure, name) for name, *_ in structure._fields_ if name != "reserved"}


class Listener:
    """See Runtime.listen."""

    def __init__(self, runtime, changed, reclaim):
        self._state, self._handle = runtime._state, c_void_p()
        # A function that does nothing instead of one that is absent would still be waited for.
        config = _ListenerConfig(_RECLAIM(self._wrap(reclaim)) if reclaim else _RECLAIM(),
                                 _CHANGED(self._wrap(changed)) if changed else _CHANGED(), None)
        self._config = config                   # keeps both alive
        _need(self._state.library.aios_control_listen(self._state.parts.control, byref(config), byref(self._handle)),
              "listen")
        self._state.listeners.append(self)

    @staticmethod
    def _wrap(function):
        def tell(_, what):
            try:
                function(_dict(what.contents))
            except Exception:
                _report(function)
        return tell

    def close(self):
        """Not called any more afterwards. Busy from within one of the calls."""
        end = time.monotonic() + 1
        while self._handle is not None:
            status = self._state.library.aios_control_unlisten(self._handle)
            if status == _OK:
                self._handle = None
                self._state.listeners.remove(self)
            elif status != _BUSY or time.monotonic() >= end:
                _need(status, "close")
            else:
                time.sleep(0.001)

    def __enter__(self):
        return self

    def __exit__(self, *unused):
        self.close()


def _named(names, value):
    return names[value] if value < len(names) else "unknown"


def _limits(library, limits):
    """memory_bytes=..., operations=... and whatever else aios_device_limits has; the rest as by default."""
    values = _DeviceLimits()
    library.aios_device_limits_defaults(byref(values))
    for name, value in limits.items():
        if name not in dict(_DeviceLimits._fields_):
            raise TypeError("a device has no limit %r" % name)
        setattr(values, name, value)
    if "warning_operations" not in limits:
        values.warning_operations = min(values.warning_operations, values.operations)
    return values


class Device:
    """A device as Runtime.devices lists it. What is not known is None, never 0."""
    KINDS = ("unknown", "processor", "discrete", "integrated", "virtual", "simulated")
    MEMORY = ("unknown", "system", "device", "unified", "pinned")
    STATES = ("unknown", "available", "unavailable", "gone")
    HEALTH = ("unknown", "good", "degraded", "failed")
    PRESSURE = {1: "normal", 2: "warning", 4: "critical"}

    def __init__(self, runtime, handle):
        self._runtime, self.handle = runtime, handle        # aios_device, for native code
        info, library = _DeviceInfo(), runtime.library
        _need(library.aios_device_describe(runtime.devices_handle, handle, byref(info)), "describe")
        self.name = info.name.decode("utf-8", "replace")
        self.backend = info.backend.decode() or None        # None: the processor
        self.kind = _named(self.KINDS, info.device_class)
        self.identity = bytes(info.identity).hex() if info.known & 1 else None
        self.unified, self.peer_transfers, self.cancellation = (
            (None, False, True)[value] if value < 3 else None
            for value in (info.unified, info.peer_transfers, info.cancellation))
        self._domains = info.domains

    def __repr__(self):
        return "<aios.Device %r, %s%s>" % (self.name, self.kind, " through " + self.backend if self.backend else "")

    def status(self):
        """What is granted and going on now, as a dict. Asks the runtime, not the device."""
        s = _DeviceStatus()
        _need(self._runtime.library.aios_device_get_status(self._runtime.devices_handle, self.handle, byref(s)),
              "status")
        result = {name: getattr(s, name) for name in
                  ("queues", "outstanding", "waiting", "begun", "submitted", "completed", "failed", "lost",
                   "contractions", "recoveries", "shortfall_bytes")}
        result.update(state=_named(self.STATES, s.state), health=_named(self.HEALTH, s.health), live=bool(s.live),
                      pressure=self.PRESSURE.get(s.pressure, "unknown"),
                      operations=s.entitlement.operations, permitted=bool(s.entitlement.permitted),
                      load=s.sample.load_permille / 1000 if s.sample.known & 16 else None)
        return result

    def memory(self):
        """Its memories, each a dict: what there is (total_bytes), what is free for anybody (available_bytes),
        what this runtime may hold (budget_bytes) and holds (committed_bytes), and what others have
        allocated and registered here (registered_bytes). coupled: it is the system's memory."""
        library, devices, result = self._runtime.library, self._runtime.devices_handle, []
        for i in range(self._domains):
            domain, s = _Slot(), _DomainStatus()
            _need(library.aios_device_domain(devices, self.handle, i, byref(domain)), "domain")
            _need(library.aios_domain_get_status(devices, domain, byref(s)), "memory")
            result.append(dict(
                kind=_named(self.MEMORY, s.info.kind), coupled=bool(s.coupled), devices=s.devices,
                total_bytes=s.info.total_bytes if s.info.known & 4 else None,
                available_bytes=s.available_bytes if s.known & 8 else None,
                budget_bytes=s.budget_bytes, committed_bytes=s.committed_bytes, registered_bytes=s.registered_bytes,
                in_flight_bytes=s.in_flight_bytes, peak_bytes=s.peak_bytes))
        return result

    def set_limits(self, **limits):
        """New limits, as for Runtime.load_backend. They count from the next measurement on."""
        values = _limits(self._runtime.library, limits)
        _need(self._runtime.library.aios_device_set_limits(self._runtime.devices_handle, self.handle, byref(values)),
              "set_limits")


class Runtime:
    """A complete runtime in this process.

    profile: None for the defaults, the path of a profile, or a dict with the same
    structure (config/schemas/runtime.schema.json).

    shared=True: the one instance of this process that all who ask for it this way have in
    common, opened with the profile of the first. Separate instances do not know of each
    other and grant the same processors twice. close() ends the part of this object."""

    def __init__(self, profile=None, *, library=None, timeout=30, shared=False):
        lib = _load(library)
        settings, why = (c_uint64 * (_SETUP_BYTES // 8))(), create_string_buffer(256)
        _need(lib.aios_setup_defaults(settings, _SETUP_BYTES), "defaults")
        ctypes.cast(settings, POINTER(c_uint32))[1] = int(bool(shared))
        if isinstance(profile, dict):
            text = json.dumps(dict({"format": 1}, **profile)).encode()
            status = lib.aios_setup_parse(text, len(text), settings, why, len(why))
        elif profile is not None:
            status = lib.aios_setup_load(os.fsencode(profile), settings, why, len(why))
        else:
            status = _OK
        if status != _OK:
            raise _ERRORS.get(status, Error)("profile: " + why.value.decode("utf-8", "replace"), status)
        instance, parts = c_void_p(), _Parts()
        while True:
            status = lib.aios_instance_open_setup(settings, byref(instance))
            if status != _BUSY or not shared:   # the one before is just being ended
                break
            time.sleep(0.001)
        _need(status, "open")
        self._state = _State(lib, instance, parts)
        self._state.joined = bool(shared)
        self._end = weakref.finalize(self, _abandon, self._state)
        try:
            _need(lib.aios_instance_get(instance, byref(parts)), "get")
            if shared:
                stats, own = _AsyncStats(), c_void_p()
                _need(lib.aios_async_get_stats(parts.async_, byref(stats)), "get")
                config = _AsyncConfig(capacity=stats.capacity)
                _need(lib.aios_async_create(parts.threads, byref(config), parts.pool, byref(own)), "requests")
                self._state.requests_of = own
            else:
                self._state.requests_of = parts.async_
            deadline = _until(timeout)
            while True:
                status = lib.aios_instance_wait(instance, _nanoseconds(_slice(deadline)))
                if status == _OK:
                    break
                if status != _BUSY:
                    _need(status, "wait")
                if deadline is not None and time.monotonic() >= deadline:
                    raise TimeoutError("no capacity: the host is short of memory, or its processors are busy")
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
            status = state.library.aios_async_take(state.requests_of, batch, limit, _nanoseconds(_slice(deadline)),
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
        _need(self._state.library.aios_async_get_stats(self._state.requests_of, byref(stats)), "statistics")
        return _dict(stats)

    def entitlement(self):
        """What is granted now. Asks the runtime, not the host, so it may be asked often."""
        if self._state.instance is None:
            raise Refused("the runtime is closed")
        grant, executing = _Entitlement(), c_uint32()
        _need(self._state.library.aios_authority_snapshot(self._state.parts.authority, byref(grant), None,
                                                          byref(executing)), "entitlement")
        return dict(_dict(grant), executing=executing.value)

    def poke(self):
        """Asks for a new measurement of the host now, for instance after the first context."""
        _need(self._state.library.aios_control_poke(self._state.parts.control), "poke")

    def listen(self, changed=None, reclaim=None):
        """Calls changed(entitlement) once and then whenever lanes or admission change, and
        reclaim(request) when the runtime is short of memory, both with a dict and from a
        thread of the runtime that waits for them. Until close() of what is returned."""
        if self._state.instance is None:
            raise Refused("the runtime is closed")
        return Listener(self, changed, reclaim)

    @property
    def devices_handle(self):
        """aios_devices of this runtime, for native code. The first use makes it."""
        if self._state.instance is None:
            raise Refused("the runtime is closed")
        devices = c_void_p()
        _need(self.library.aios_instance_devices(self._state.instance, None, byref(devices)), "devices")
        return devices

    def load_backend(self, name, options=None, **limits):
        """Uses the devices of an adapter: "cuda", "vulkan", or the file of another one. Returns
        how many there are. Refused, with the reason, if it is not installed or finds nothing.

        limits: what may be used of each of them, by the names of aios_device_limits. Without
        memory_bytes nothing can be allocated there."""
        if self._state.instance is None:
            raise Refused("the runtime is closed")
        values, found, why = _limits(self.library, limits), c_uint32(), create_string_buffer(256)
        status = self.library.aios_instance_load_backend(
            self._state.instance, os.fsencode(name), None if options is None else options.encode(), byref(values),
            byref(found), why, len(why))
        if status != _OK:
            text = why.value.decode("utf-8", "replace") or "%s: status %d" % (name, status)
            raise _ERRORS.get(status, Error)(text, status)
        return found.value

    def devices(self):
        """All devices as they are now, the processor first."""
        devices, count = self.devices_handle, c_uint32()
        handles = (_Slot * 64)()
        _need(self.library.aios_devices_list(devices, handles, 64, byref(count)), "devices")
        return [Device(self, _Slot(h.devices_id, h.slot, h.generation)) for h in handles[:count.value]]

    def close(self, cancel=False, timeout=None):
        """Finishes the work, or cancels what has not started, and ends the runtime.

        If something is still in use it raises, takes no new work, and can be called again."""
        self._state.shut(cancel, timeout)
        self._end.detach()

    def __enter__(self):
        return self

    def __exit__(self, kind, value, trace):
        self.close(cancel=kind is not None)


# --- local services ----------------------------------------------------------------
Peer = collections.namedtuple("Peer", "uid gid pid connection")
Event = collections.namedtuple("Event", "id kind data outcome code state")
Event.__doc__ = """What Client.next gives: a piece of an answer (data is not None), the end of a call
(outcome is not None), or an answer to ask() (state is not None)."""
CONDITIONS = {1: "ready", 2: "waiting", 3: "closing"}
_offers = {}                       # number -> _Offer
_calls = {}                        # number -> Call


def _report(function):
    """An exception that has nobody to go to; as Python does it for its own callbacks."""
    kind, value, trace = sys.exc_info()
    if sys.unraisablehook is sys.__unraisablehook__:    # takes nothing but what the interpreter makes
        if sys.stderr is not None:
            print("Exception ignored in AIOS callback: %r" % (function,), file=sys.stderr)
            traceback.print_exception(kind, value, trace)
        return
    sys.unraisablehook(type("UnraisableHookArgs", (), dict(
        exc_type=kind, exc_value=value, exc_traceback=trace, err_msg="Exception ignored in AIOS callback",
        object=function)))


def _state_of(state):
    return dict(_dict(state), condition=CONDITIONS.get(state.condition, state.condition))


class Call:
    """What a function behind a Service gets. state is yours, for as long as the call lasts."""

    def __init__(self, info, piece_bytes, library):
        self.id, self.operation, self.piece_bytes = info.id, info.operation, piece_bytes
        self.data = ctypes.string_at(info.data, info.bytes)
        self.peer = Peer(info.peer.uid, info.peer.gid, info.peer.pid, info.peer.connection)
        self.context = _Drone(info.context.slot, info.context.generation, info.context.registry_id)
        self.state = None
        self._request = _RequestId.from_buffer_copy(info.request)
        self._library, self._lane, self._steps, self._piece = library, None, None, None

    @property
    def cancel_requested(self):
        """Also when it takes too long or the peer has gone."""
        lane = self._lane
        return lane is None or bool(self._library.aios_lane_cancel_requested(lane))

    def _run(self, function, native):
        """One run on a lane. The answers are the steps of an iterator, so that one which finds
        no room is sent in the next run, and nothing before it is done twice."""
        if self._steps is None:
            value = function(self)
            if isinstance(value, _Special):
                return value.code
            if value is None:
                return 0
            self._steps = value if inspect.isgenerator(value) else iter((value,))
        while True:
            if self._piece is None:
                if self.cancel_requested:
                    return Stale.status
                try:
                    value = next(self._steps)
                except StopIteration:
                    return 0
                if isinstance(value, _Special):
                    return value.code
                kind, data = value if isinstance(value, tuple) else (0, value)
                self._piece = kind, bytes(data)
            kind, data = self._piece
            status = self._library.aios_call_answer(native, kind, data, len(data))
            if status == _BUSY:
                return DEFER.code
            if status != _OK:
                _need(status, "answer")
            self._piece = None


class _Offer:
    """What the callbacks of a service need; it does not refer back to Runtime."""

    def __init__(self, state, function, connected, ended, disconnected):
        self.state, self.function, self.handle = state, function, c_void_p()
        self.connected, self.ended, self.disconnected = connected, ended, disconnected
        self.number, self.native = next(_numbers), None

    def close(self, cancel, timeout):
        deadline, library = _until(timeout), self.state.library
        while self.handle is not None:
            status = library.aios_service_close(self.handle, int(cancel), _nanoseconds(_slice(deadline)))
            if status == _OK:
                self.handle = None
                self.state.offers.remove(self)
                _offers.pop(self.number, None)
            elif status != _BUSY or (deadline is not None and time.monotonic() >= deadline):
                _need(status, "close")


@_SERVE
def _serve(number, native, lane):
    offer, info, call = _offers[number], _CallInfo(), None
    library = offer.state.library
    try:
        _need(library.aios_call_describe(native, byref(info)), "call")
        call = _calls.get(info.state)
        if call is None:
            piece, key = c_uint32(), next(_numbers)
            _need(library.aios_call_piece_bytes(native, byref(piece)), "call")
            call = _calls[key] = Call(info, piece.value, library)
            _need(library.aios_call_set_state(native, key), "call")
        call._lane = lane
        code = call._run(offer.function, native)
        return code if isinstance(code, int) else Invalid.status
    except Error as error:                  # raised to fail the call with this code
        return error.status if error.status < 0 else Internal.status
    except BaseException:                   # it must not reach the C caller
        _report(offer.function)
        return Internal.status
    finally:
        if call is not None:
            call._lane = None


@_CONNECTED
def _connected(number, peer, context):
    offer = _offers[number]
    try:
        peer = peer.contents
        if offer.connected(Peer(peer.uid, peer.gid, peer.pid, peer.connection)) is False:
            return _REFUSED
        return _OK
    except BaseException:
        _report(offer.connected)
        return _REFUSED


@_ENDED
def _ended(number, info, outcome):
    offer, call = _offers[number], _calls.pop(info.contents.state, None)
    try:
        if call is None:                    # it never ran
            call = Call(info.contents, 0, offer.state.library)
        if inspect.isgenerator(call._steps):
            call._steps.close()
        if offer.ended is not None:
            offer.ended(call, Outcome(outcome))
    except BaseException:
        _report(offer.ended or offer.function)


@_DISCONNECTED
def _disconnected(number, peer, context):
    offer = _offers[number]
    try:
        peer = peer.contents
        offer.disconnected(Peer(peer.uid, peer.gid, peer.pid, peer.connection))
    except BaseException:
        _report(offer.disconnected)


class Service:
    """Operations for other processes of the same user, on the lanes of a runtime.

    serve(call) runs on a lane. What it returns is the answer: None for none, bytes for one
    piece, or it is a generator that yields bytes or (kind, bytes) as they are ready. It may
    also return or yield DEFER, until resume(call), or YIELD. To fail the call with a code of
    your own, raise Error(message, code) with a negative code. A native aios_service_config.serve
    is accepted as well, and called with user; then there are no hooks.

    connected(peer) may return False to turn a peer away. ended(call, outcome) comes once for
    each call, disconnected(peer) after its last one. A service goes on until close() or until
    its runtime is closed. The other arguments are those of aios_service_config, 0 for the
    default."""

    def __init__(self, runtime, name, serve, *, title=None, directory=None, capabilities=0, connections=0, calls=0,
                 message_bytes=0, answer_bytes=0, private_bytes=0, call_timeout=None, ordered=False, connected=None,
                 ended=None, disconnected=None, user=None):
        state = runtime._state
        if state.instance is None:
            raise Refused("the runtime is closed")
        native = isinstance(serve, (int, ctypes._CFuncPtr))
        if (native and (connected or ended or disconnected)) or (not native and user is not None):
            raise TypeError("hooks go with a Python function, user with a native one")
        self._runtime = runtime             # it stays as long as this object is used
        offer = self._offer = _Offer(state, serve, connected, ended, disconnected)
        config = _ServiceConfig(
            name=os.fsencode(name), title=title.encode() if title else None,
            directory=os.fsencode(directory) if directory else None, capabilities=capabilities,
            connections=connections, calls=calls, message_bytes=message_bytes, answer_bytes=answer_bytes,
            private_bytes=private_bytes, call_ns=_nanoseconds(call_timeout) if call_timeout else 0,
            flags=1 if ordered else 0, user=offer.number)
        if native:
            config.serve = serve if isinstance(serve, int) else ctypes.cast(serve, c_void_p).value
            config.user = user if user is None or isinstance(user, int) else ctypes.cast(user, c_void_p).value
            offer.native = user
        else:
            config.serve, config.ended = (ctypes.cast(f, c_void_p).value for f in (_serve, _ended))
            config.connected = ctypes.cast(_connected, c_void_p).value if connected else None
            config.disconnected = ctypes.cast(_disconnected, c_void_p).value if disconnected else None
        _offers[offer.number] = offer
        status = state.library.aios_service_create(byref(state.parts), byref(config), byref(offer.handle))
        if status != _OK:
            del _offers[offer.number]
            _need(status, "service %s" % name)
        state.offers.append(offer)

    def resume(self, call):
        """Runs a call again that returned or yielded DEFER."""
        _need(self._runtime.library.aios_service_resume(self._handle(), call._request), "resume")

    def _handle(self):
        if self._offer.handle is None:
            raise Refused("the service is closed")
        return self._offer.handle

    def state(self):
        state = _ServiceState()
        _need(self._runtime.library.aios_service_get_state(self._handle(), byref(state)), "state")
        return _state_of(state)

    def statistics(self):
        """Counters, as aios_service_stats."""
        stats = _ServiceStats()
        _need(self._runtime.library.aios_service_get_stats(self._handle(), byref(stats)), "statistics")
        return _dict(stats)

    def close(self, cancel=False, timeout=None):
        """Lets the accepted calls finish, or stops them, and withdraws the service."""
        if self._offer.handle is not None:
            self._offer.close(cancel, timeout)

    def __enter__(self):
        return self

    def __exit__(self, kind, value, trace):
        self.close(cancel=kind is not None)


class Client:
    """A connection to a service of the same user: its name, or the path of its socket.

    Refused: nobody listens there, or it takes nobody now. Busy: no answer in time, or no
    connection is free. Foreign: not a service of this user, or of another protocol."""

    def __init__(self, service, *, directory=None, piece_bytes=0, timeout=5, library=None):
        self._library, self._handle = _load(library), c_void_p()
        self._later = collections.deque()
        why, info = create_string_buffer(300), _ServiceInfo()
        config = _ClientConfig(os.fsencode(service), os.fsencode(directory) if directory else None,
                               _nanoseconds(timeout), piece_bytes)
        status = self._library.aios_client_connect(byref(config), byref(self._handle), why, len(why))
        if status != _OK:
            why = why.value.decode("utf-8", "replace") or "connect: status %d" % status
            raise _ERRORS.get(status, Error)(why, status)
        self._end = weakref.finalize(self, self._library.aios_client_close, self._handle)
        self._library.aios_client_describe(self._handle, byref(info))
        self.info = dict(_dict(info), state=_state_of(info.state),
                         **{k: getattr(info, k).decode("utf-8", "replace") for k in ("name", "title", "software")})

    def _open(self):
        if self._handle is None:
            raise Refused("the client is closed")
        return self._handle

    def fileno(self):
        """For select, asyncio and the like: readable when next(0) may have something."""
        value = c_int()
        _need(self._library.aios_client_descriptor(self._open(), byref(value)), "descriptor")
        return value.value

    def call(self, operation, data=b"", timeout=5):
        """Sends a call and returns its number; what comes back is given by next(). Busy: as many
        as the service allows are unfinished."""
        number, data = c_uint64(), bytes(data)
        _need(self._library.aios_client_call(self._open(), operation, data, len(data), _nanoseconds(timeout),
                                             byref(number)), "call")
        return number.value

    def cancel(self, number):
        """Its end comes all the same. Stale: it has come already."""
        _need(self._library.aios_client_cancel(self._open(), number), "cancel")

    def ask(self):
        """Asks how the service is."""
        _need(self._library.aios_client_ask(self._open()), "ask")

    def next(self, timeout=None):
        """The next Event, or None if none comes in time. Refused: the connection is over."""
        if self._later:
            return self._later.popleft()
        return self._next(_until(timeout))

    def _next(self, deadline):
        event = _ClientEvent()
        while True:
            status = self._library.aios_client_next(self._open(), _nanoseconds(_slice(deadline)), byref(event))
            if status == _OK:
                break
            if status != _BUSY:
                _need(status, "next")
            if deadline is not None and time.monotonic() >= deadline:
                return None
        if event.type == 1:
            return Event(event.id, event.kind, ctypes.string_at(event.data, event.bytes), None, None, None)
        if event.type == 2:
            return Event(event.id, None, None, Outcome(event.outcome), event.code, None)
        return Event(0, None, None, None, None, _state_of(_ServiceState.from_address(event.data)))

    def stream(self, operation, data=b"", timeout=None):
        """One call from beginning to end: yields (kind, bytes) as they come. CallError if it ends
        as anything but done, TimeoutError if a piece takes longer. Leaving the loop early
        cancels it. Events of other calls are kept for next()."""
        number, over = self.call(operation, data), False
        try:
            while True:
                deadline = _until(timeout)
                event = self._next(deadline)
                if event is None:
                    raise TimeoutError("the service has not answered in time")
                if event.id != number:
                    self._later.append(event)
                elif event.outcome is None:
                    yield event.kind, event.data
                else:
                    over = True
                    if event.outcome != Outcome.DONE:
                        raise CallError(event.outcome, event.code)
                    return
        finally:
            if not over and self._handle is not None:
                try:
                    self.cancel(number)
                    while True:
                        event = self._next(_until(5))
                        if event is None or (event.id == number and event.outcome is not None):
                            break
                        if event.id != number:
                            self._later.append(event)
                except Error:               # the connection is over, and so is the call
                    pass

    def request(self, operation, data=b"", timeout=None):
        """The whole answer to one call, its pieces put together."""
        return b"".join(piece for _, piece in self.stream(operation, data, timeout))

    def close(self):
        if self._handle is not None:
            self._handle = None
            self._end()

    def __enter__(self):
        return self

    def __exit__(self, *unused):
        self.close()


ctypes.pythonapi.PyObject_GetBuffer.argtypes = [ctypes.py_object, POINTER(_Buffer), c_int]
ctypes.pythonapi.PyBuffer_Release.argtypes = [POINTER(_Buffer)]
ctypes.pythonapi.PyBuffer_Release.restype = None
