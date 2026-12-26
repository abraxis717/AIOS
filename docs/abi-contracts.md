# Contracts of the public ABI

[abi.md](abi.md) lists the calls and the rules they share. This page says, for each
kind of object, who owns it, how long it lives, who may call what from where, and what
a refusal means. The headers have the details of each call and win in a contradiction.

## Objects

Whoever creates an object destroys it. `destroy` answers `AIOS_BUSY`, and changes
nothing, while something named in the last column exists; it must not race other calls
on the same object.

| Object | Created on | At most | Must be gone first |
|--------|-----------|---------|--------------------|
| `aios_authority` | platform operations | any number | tickets, pool, FMS, registry, ledger; closed |
| `aios_registry` | platform operations, bound to an authority | one per authority | contexts, FMS |
| `aios_ledger` | platform operations, bound to an authority | one per authority | reservations, FMS, pool |
| `aios_memory` | authority with registry and ledger, before the pool | one per authority | blocks, budgets, pool, directory, control |
| `aios_directory` | memory | one per authority | resources, references, exchange |
| `aios_exchange` | directory | one per authority | ports |
| `aios_fms` | authority | one per authority | control |
| `aios_pool` | authority with registry | one per authority | tasks, completion services; closed |
| `aios_async` | pool | any number per pool | pending requests, untaken completions; closed |
| `aios_control` | FMS | one per FMS | nothing: joins its thread |
| `aios_host_sampler`, `aios_host_notifier` | platform operations | any number | nothing |
| `aios_diagnostics` | the objects it shows | any number | nothing: joins its thread |
| `aios_control_listener` | control | 64 per control service | nothing |
| `aios_service` | the parts of an instance | one per name and directory | nothing: ends its connections, and with them their contexts and requests |
| `aios_client` | nothing | any number | nothing: open calls are cancelled by the service |
| `aios_instance` | a profile | any number per process | contexts, requests, references that the application made |

Configuration structures, platform, thread and memory operations are copied at creation;
the `context` pointers inside them must outlive the object. Profiles and tuning are
values without pointers.

## Values

| Handle | Valid from | Until | Afterwards |
|--------|-----------|-------|------------|
| `aios_drone` (context) | admit | retire | `AIOS_STALE` |
| `aios_ticket` | acquire | retire, exactly once, also after revocation or close | `AIOS_FOREIGN` |
| `aios_reservation` | reserve | rollback or release | `AIOS_STALE` |
| `aios_block` | allocate | free, or the end of its context | `AIOS_STALE` |
| `aios_resource` | create, adopt | retired and the last reference gone | `AIOS_STALE` |
| `aios_reference` | seal, adopt, acquire, share, receive | release, transfer, or the end of its holder | `AIOS_STALE` |
| `aios_task_id` | submit | the task has finished and `done` has returned | `AIOS_STALE` |
| `aios_request` | submit | its completion was taken | `AIOS_STALE` |
| `aios_port` | create | destroy, or the end of its owner | `AIOS_STALE` |

Handles may be copied, stored and passed between threads. They cannot be passed to
another process; [local-services.md](local-services.md) is the way to one.

## Memory

| Memory | Belongs to | Valid until | Written by |
|--------|-----------|-------------|------------|
| Private block | its context | `aios_memory_free` or retirement; a pin prevents both | the application |
| Lane scratch (`lane->scratch`) | the lane | the callback returns; contents undefined at the start | that callback |
| Resource being built | its creator | seal or retire | the creator |
| Sealed resource | the directory | the last reference is released | nobody |
| Adopted memory | its owner | its owner's promise ends when `release` is called, see below | nobody |
| `user` of a task or request | the application | completion | the application; the runtime never reads it |
| Message data | copied at send, copied at receive | - | - |

No address handed out ever changes: the arena does not move blocks. Free pages may go
back to the host, which nobody can observe except by measuring.

## Threads and callbacks

Every call may be made from any thread at any time between creation and destruction,
with these exceptions: a host sampler belongs to one thread at a time, `aios_control_step`
to the caller that steps, `*_destroy` to one caller while nobody else uses the object.

| Callback | Runs on | May call | Must not call |
|----------|---------|----------|---------------|
| `aios_task_run` | a worker, or the caller of `aios_pool_execute` | everything else | waits, `destroy`; retiring its own ticket or context |
| `aios_task_done` | a worker or the cancelling thread | everything else | waits, `destroy`; retiring the task's context |
| `aios_async_config.notify` | the completing thread | everything else | waits, `close`, `destroy` |
| `aios_port_notify` | the thread that sent, received, published or closed | any port, submit, resume | destroying this port, retiring its owner |
| `aios_external.release` | the thread that lets go of the last reference | everything else | retiring a context that is being retired |
| `reclaim` of the control service; `reclaim`, `changed` of a listener | the control thread, or who steps | everything else | `aios_control_step`, `aios_control_destroy` |
| `serve` of a service | a worker | what a `run` may | what a `run` must not |
| `connected`, `ended`, `disconnected` of a service | see `service.h` | submit, resume, allocate | closing the service, waiting |
| `source`, `look` of the control service | the control thread, or who steps | what the host offers | the same two |

No AIOS lock is held during any of them, so a callback may take locks of the
application, also ones that are held elsewhere while calling AIOS. A callback is never
interrupted. It must return in bounded time: revocation, expiry and cancellation take
effect when it does, and `aios_lane_cancel_requested` tells it to hurry.

Reentrancy follows from this: a callback may submit, send, publish, allocate and free
as any other code does. A `run` that submits meets the same limits as everybody, and
must be prepared for `AIOS_BUSY` without waiting for itself.

## Refusal, backpressure, failure

Nothing waits inside the runtime unless the call is named wait or take. Whoever offers
too much is told so:

| Answer | Means | Who has to act |
|--------|-------|----------------|
| `AIOS_BUSY` from submit, send | every place is taken | the producer, after completions or messages were taken |
| `AIOS_BUSY` from execute, acquire | every permitted lane is in use | the caller, or it submits instead |
| `AIOS_REFUSED` from execute, acquire, allocate, admit, create | no entitlement, or over a budget | nobody: capacity returns by itself; or free something |
| `AIOS_REFUSED` from submit, send | closed | nobody: it is the end |
| `AIOS_STALE`, `AIOS_FOREIGN` | the program lost track | the programmer |

A refusal changes nothing, not even counters other than those of refusals; `user`,
references and blocks remain the caller's. What was accepted is never lost: every task
has one `done`, every request one completion, every message is delivered, expired or
discarded, and the statistics balance at any time, not only at rest.

Zero entitlement stops growth and new execution. It never prevents free, release,
retire, cancel, take, receive, close or destroy, and accepted work waits.

A failing callback is an outcome (`AIOS_TASK_FAILED` with its code), not a failure of
the runtime. `AIOS_INTERNAL` is one: a mutex, a condition or a protection call of the
platform did not work, and the only sensible reaction is to shut down.

## Memory that belongs to somebody else

`aios_resource_adopt` registers memory that the runtime did not allocate: a mapped file,
a buffer of a driver, an array of another language. It becomes a resource with rights,
references and pins like any other, under the address it already has. Nothing is copied
or touched; the test registers pages that cannot even be read.

*Owned* registration names a `release`. It is called exactly once, when the resource is
retired and the last reference has gone, by the thread that caused this. *Borrowed*
registration does not; then the owner asks `aios_resource_describe` until it says
`AIOS_STALE`, or keeps the memory for the lifetime of the runtime.

It counts neither in the ledger nor in the FMS budget. The runtime could not give this
memory back under pressure, so promising its bytes to the governor would be a lie; its
effect on the host appears in the samples like everybody else's memory.
`aios_directory_limit_external` bounds it, `aios_directory_get_external_stats` shows it.
Write protection stays with the owner, because only the owner knows what else is on
those pages.

## Devices

Since 0.10 there is an interface for them, in `device.h`; [devices.md](devices.md) has its
contracts. It is optional: a device can still be used without it, as an external resource
and a deferrable request whose completion handler calls `aios_async_resume`. What that way
lacks is a budget for the memory of the device, an entitlement that follows its state, and
the certainty that a request does not end while the device still uses its memory.

| Object | Made by | Ended by |
|---|---|---|
| `aios_devices` | `aios_devices_create`, `aios_instance_devices` | `aios_devices_destroy`, the close of the instance |
| device | the adapter, at `attach` and `scan` | `detach`, or `remove` after its loss |
| queue | `create` or `adopt` | `destroy`; the native queue only if it was created |
| allocation | `create`, `adopt` or `share`, one handle each | `release`, or the end of its owner; the memory after the last handle and the last operation |
| operation | `begin` | itself, when the device is done |
| fence | `create` or `import` | `release`, once it is over |

An adapter is a table of functions, `aios_backend`, that starts with its own size and a
version, so that a later library can tell the tables of earlier adapters from its own. This
one takes exactly its own and answers `AIOS_INVALID` to others.
[device-adapters.md](device-adapters.md) goes through the functions.

## Languages

| Language | Example | How |
|----------|---------|-----|
| C, C++ | [`consumer`](../examples/consumer/main.c), [`integration`](../examples/integration/main.c), [`external`](../examples/external) | headers; pkg-config or CMake |
| Rust | [`rust_consumer`](../examples/rust_consumer/src) | declarations of its own, no crate |
| Python | [`python_consumer`](../examples/python_consumer) | `import aios`, below |

`integration` is a program with an event loop, data and an algorithm of its own. It is
compiled against the installed package only.

### Python

[`aios.py`](../bindings/python/aios.py) is one file of ctypes for CPython 3.9 or later,
without other dependencies. It finds `libaios.so.1` through the dynamic linker,
`$AIOS_LIBRARY` or an argument, and refuses a library with another ABI. `tests/test_python.py`
compares every structure it declares with the C headers.

- **Interpreter lock.** Calls into the library release it, callbacks written in Python
  take it. Python callbacks therefore never compute at the same time, whatever the
  number of lanes. A native function given to `submit` runs without it.
- **Ownership.** `Runtime`, `Context` and `Shared` are context managers. `close` may be
  repeated and raises while something stands in the way. A runtime that is forgotten is
  closed when it is collected or at exit, cancelling what has not started.
- **Views.** `Shared.view` and `Task.scratch` are memoryviews of the memory itself. A
  resource stays as long as a view of it exists. A callback that keeps a view of its
  scratch fails with `BufferError`, because the next callback will write there.
- **Errors.** Every status is an exception of its own class with the number in `status`;
  what a callback raises is raised again by `Request.result`.
- **Devices.** `Runtime.load_backend` and `Runtime.devices` show what there is, what is
  known about it and what is granted; what is not known is `None`. Queues, fences and
  operations have no Python side: work on a device begins on a lane, in a native callback,
  which gets `Runtime.devices_handle` and `Device.handle`.
- **Cost.** In the test machine a request with a native callback takes 8 µs from `submit`
  to `result`, one with a Python callback 73 µs, or 58 µs each in batches: a worker
  enters the interpreter anew for every callback. Pieces of work in Python should be
  larger than that.
