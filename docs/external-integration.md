# Using AIOS from an application of your own

For somebody who has a native program and wants to run it on this runtime. Everything here is in the
installed headers; nothing needs the sources. The programs that go with it are in
[`examples/external`](../examples/external), and in
[`rust_consumer`](../examples/rust_consumer) and [`python_consumer`](../examples/python_consumer).

## Who decides what

| Your application | AIOS |
|---|---|
| Data structures, algorithms, what a result means | nothing of it: callbacks and pointers are opaque |
| Which work is ready, what depends on what | whether accepted work may run now, and on which lane |
| What is computed together in one callback | how many callbacks run at once |
| When a context begins, waits and ends | whether there is capacity for another one |
| What to do with a failure | that every accepted request ends exactly once, and how |
| Memory it allocated itself | memory obtained from the runtime: bounds, owners, release |

AIOS never waits for all contexts together, never repeats work, never drops state to make room,
and writes nothing to disk.

## Which way

| | In your process | As a [local service](local-services.md) |
|---|---|---|
| How | link `libaios`, or load it | a socket of the same user |
| Data | shared, by address | messages, copied |
| For | the program that does the work | another program that uses it: the desktop's chat, a tool |
| Needed for the other | no | yes: the service runs on a runtime in its process |

## Getting it

```cmake
find_package(AIOS 0.10 REQUIRED)
target_link_libraries(program PRIVATE AIOS::aios)
```

or `cc program.c $(pkg-config --cflags --libs aios)`. The library is `libaios.so.1`. A program that
is linked against it needs no check: symbol versions make the loader refuse a library that lacks
something. Whoever loads it at run time compares

```c
if (aios_abi_version() != AIOS_ABI_VERSION) return unusable(aios_version());
```

and looks for the newest function it uses. Calls in the version nodes `AIOS_1.1` (0.8), `AIOS_1.2` (0.9) and `AIOS_1.3` (0.10)
are absent from older libraries; [abi.md](abi.md) says which these are.

## The life of an application

```
 application                                    runtime
 -----------                                    -------
 aios_profile_defaults, _load_tuned             
 aios_instance_open_tuned  ------------------>  threads, arena, first measurement
 aios_instance_wait        ------------------>  second measurement: contexts may be admitted
 aios_resource_adopt       ------------------>  one entry for data that all will read
   for each context
     aios_context_admit    ------------------>  capacity checked, budget set aside
     aios_context_set_state                     
     aios_resource_acquire ------------------>  one more reference, no copy
   as long as there is work
     decide what is ready
     aios_async_submit     ------------------>  accepted, or AIOS_BUSY and still yours
                                                a lane is granted -> your callback runs
     aios_async_take       <------------------  completion, once
     update your state
   for each context
     aios_async_end_context ----------------->  its requests are cancelled or drained
     aios_context_retire   ------------------>  blocks, references and ports are given back
 aios_resource_retire, wait for release  <----  your memory is yours again
 aios_instance_close       ------------------>  threads joined, everything freed
```

[`graph.c`](../examples/external/graph.c) is exactly this in about 100 lines. The parts of a runtime can also be
created one by one ([abi.md](abi.md#start-and-stop)); [`revocation.c`](../examples/external/revocation.c)
does so to put a switch of its own in front of the FMS.

## A context is the adapter

There is no application object. What belongs together is found and ended through one handle, `aios_drone`:

| Part of your context | Kept with |
|---|---|
| Your state, whatever it is | `aios_context_set_state`; a callback finds it by `lane->context` |
| Private memory | `aios_memory_allocate`, within the budget of its admission. Or your own allocator, which the runtime then neither counts nor frees |
| References to shared data | `aios_resource_acquire`, `aios_reference_*` |
| Requests, finished or not | `aios_async_*`, each naming the context |
| Channels and publications, if you want them | `aios_port_*` in [`exchange.h`](communication.md) |

A context costs about 3.5 KiB with the reserves of an instance and needs no thread. A thousand of them
may be resident with two lanes. These numbers have nothing to do with each other:

| | Set by | Example |
|---|---|---|
| Contexts | your admissions, up to `contexts` of the profile | 1,024 |
| Requests accepted | your submissions, up to `async_capacity` | 4,096 |
| Worker threads | the profile, once | 8 |
| Lanes granted | the FMS, from moment to moment | 0 to 8 |
| Callbacks running | never more than the lanes | 5 |
| Width of a callback | you: `width`, how many things one callback computes | 16 |

### Conditions

None of these is a state you set. They follow from what was accepted and what is granted:

| A context, or a request, is | when | and leaves it by |
|---|---|---|
| refused | `aios_context_admit` says `AIOS_REFUSED`: no capacity at present, or none left | asking again later; a refusal costs nothing |
| admitted | it says `AIOS_OK` | retirement only |
| idle, *suspended* | nothing is submitted for it. Memory and references stay, also at zero entitlement | your next submission |
| waiting | a request names others in `after` that have not completed, or is ordered behind one | their completion, whatever the outcome |
| ready | nothing of that is left | a lane |
| running | a callback holds a lane | the callback returning. It is never interrupted |
| deferred | the callback returned `AIOS_TASK_DEFER`. No lane, no thread | `aios_async_resume`, or cancellation |
| completed | `DONE`, `FAILED` with your code, or `CANCELLED` | `aios_async_take`, once |
| retired | `aios_context_retire` says `AIOS_OK`. Every copy of the handle is stale from then on | |

To suspend a context, do not submit for it. If work was described already and must wait in order, make its
next ordered request defer; the ones behind it are held until you resume it. Nothing else is affected by either.

## Data that many contexts read

```c
aios_resource_spec spec = {.bytes = size, .public_rights = AIOS_RIGHT_READ};
aios_external mine = {.address = table, .release = finished, .user = me};
aios_resource_adopt(parts.resources, &spec, &mine, &shared, NULL);        /* no copy */
aios_resource_acquire(parts.resources, shared, &context, AIOS_RIGHT_READ, &reference);
aios_reference_data(parts.resources, reference, &address, &bytes);         /* == table */
```

| | Allocated by | Freed by | May it be written? |
|---|---|---|---|
| `aios_resource_create`, then `seal` | the runtime, counted | the runtime, after the last reference | by the creator until sealed, then by nobody |
| `aios_resource_adopt` with `release` | you | you, in `release`: called once, after retirement and the last reference | no: that is your promise, the runtime does not touch the pages |
| `aios_resource_adopt` without | you | you, once `aios_resource_describe` says `AIOS_STALE`, or after the runtime | the same |
| `aios_memory_allocate` | the runtime, from the context's budget | you, or retirement | by its context |

* Every context gets the same address. 16 MiB read by 1,024 contexts are 16 MiB.
* A context that ends gives its references back, and no other context notices.
* `aios_resource_retire` stops new references; the data stays until the last one is gone.
* `aios_reference_pin` keeps an address valid across a transfer or release elsewhere, for a device for example.
* A new version of the data is a new resource; `aios_publication_*` lets readers find the latest while old ones
  finish with theirs.
* Memory of yours is outside the runtime's limits. `aios_directory_limit_external` bounds what may be registered, not
  what you allocate. The FMS sees it only as less available memory on the host.

## Work that depends on other work

```c
aios_request_spec join = {.context = c, .run = run, .user = &step, .width = 1,
                          .after_count = 2, .after = {left, right}};
aios_async_submit(parts.async, &join, &id);
```

| You want | Use |
|---|---|
| B after A | `after`, up to four, of any contexts |
| more than four | requests that join four each; or count completions yourself and submit then |
| the steps of a context one after another | `AIOS_TASK_ORDERED` |
| to wait for something outside: a file, a device, a person | flag `AIOS_TASK_DEFERRABLE`; the callback returns `AIOS_TASK_DEFER`, later somebody calls `aios_async_resume`. A resume that comes first is remembered |
| to submit many at once | `aios_async_submit_group`: all or none, up to 64 |
| to compute many things at once | one callback with a `width`, over data you have laid out for it |

* `after` waits for the *end* of a request, not for its success. Whether a failure stops what depends on it
  is your decision: look at your state, or at the completion, before computing.
* Only requests that were submitted already can be named, so there are no cycles, and no graph is stored:
  the runtime knows which requests wait, not why.
* There is no epoch and no barrier. Completions of different contexts arrive in the order in which they
  happen; a slow or suspended context delays none.
* A group is a cheaper way to submit. Its members are separate requests, which may run on
  different lanes at different times. Nothing is vectorized by it: only what one callback does with its `width`
  is computed together, and that is your code.

What is computed must not depend on the order in which independent callbacks run. The fixture in
`qualification/external` compares its results bit by bit with a serial reference, on 1 to 8
lanes and through revocations; [integration-qualification.md](integration-qualification.md) describes how.

## Work on a device

Optional, and the same requests as before. A callback on a lane begins the operation, submits to the
driver, and returns `AIOS_TASK_SUBMITTED`; the lane is free at once, and the request completes when the
device is done, so `after` works across devices and processors. An application that already has queues,
memory and fences of a driver hands them in with `aios_queue_adopt`, `aios_allocation_adopt` and
`aios_fence_import`, and keeps them.

[`devices.c`](../examples/external/devices.c) lists what there is and copies to each device and back,
with any adapter: `./devices cuda vulkan ./libaios-spare.so`. The last is
[`adapter.c`](../examples/external/adapter.c), a complete small one. [devices.md](devices.md) has the
contracts, [device-adapters.md](device-adapters.md) how to support other hardware. Without a device
nothing changes: no adapter is loaded unless it is asked for, and one that is missing is a refusal
with a reason.

## Being governed

The FMS measures the host and grants lanes and memory, for a limited time. Your application does not
measure anything.

| When | then | your part |
|---|---|---|
| capacity falls | running callbacks finish, fewer begin | return in bounded time; `aios_lane_cancel_requested` tells a long one that it should |
| it falls to zero | nothing begins. Contexts, requests, private memory and references stay | nothing |
| it returns | accepted work goes on where it was | nothing: no resubmission, no rebuilding |
| memory is short | `reclaim` asks for a number of bytes, if a warning level is set in the profile | give back what you can compute again |
| admission or allocation is refused | nothing has changed | try later, or with less |

```c
static void changed(void *user, const aios_entitlement *e) { /* e->permitted, e->lane_ceiling */ }
aios_control_listener_config news = {.changed = changed, .reclaim = reclaim, .user = me};
aios_control_listen(parts.control, &news, &listener);
```

calls when the grant changes. For a look at any time without a measurement: `aios_authority_snapshot` (what is
granted), `aios_fms_get_status` (why), `aios_memory_get_account` (this context's budget), `aios_async_get_stats`.
Outside the process, `aiosctl status` shows the same if the profile has `diagnostics` on.

At zero entitlement these work as always: take, cancel, resume, release, free, retire, close. Submitting works
until the queue is full.

What this is not: a limit on the memory of your process or of the host. The runtime refuses what is asked *of
it*. For a hard limit use the kernel's ([runtime-configuration.md](runtime-configuration.md)).

### Several runtimes in one process

Two instances opened with `aios_instance_open` do not know of each other. Each takes the processor time of the process for
its own and grants what its profile allows: on four processors, two instances with four lanes were granted
seven to eight lanes together, three over nine. This happens easily when two libraries of one program both
use AIOS. `aios_instance_open_shared` gives all who call it one instance, with one entitlement, one
arena and one set of lanes. Each makes an `aios_async` of its own on `parts.pool`, so nobody takes the
completions of another.

It reaches exactly those who use this call through the same copy of the library in the same process. Between
processes there is no agreement: each one leaves room for what it sees the others use, after the fact.

## Ending

```c
while (aios_async_end_context(async, context, AIOS_POOL_CANCEL, &left) == AIOS_BUSY) take_completions();
aios_context_get_state(authority, context, &state);
aios_context_retire(authority, context);              /* AIOS_BUSY: something is pinned or runs */
free(state);
```

`AIOS_POOL_DRAIN` instead lets the requests finish. For the whole runtime `aios_instance_close` with
one of the two, and take completions until it no longer says `AIOS_BUSY`. It frees nothing of yours.
An application that ends without all this harms nobody else: the runtime leaves nothing outside the process.

## Threads and callbacks

Any thread may call anything ([exceptions](abi-contracts.md#threads-and-callbacks)). A callback runs on a thread
of the runtime with none of its locks held. It may submit, allocate, send and resume; it must not wait
for other requests, because it occupies the lane they may need. One thread of yours that takes
completions is enough. With an event loop, give `aios_async_create` a `notify` that writes to an event
descriptor.

## Languages

| | Example | Notes |
|---|---|---|
| C, C++ | [`graph.c`](../examples/external/graph.c), [`revocation.c`](../examples/external/revocation.c), [`devices.c`](../examples/external/devices.c) | headers have `extern "C"` |
| Rust | [`graph.rs`](../examples/rust_consumer/src/bin/graph.rs), [`devices.rs`](../examples/rust_consumer/src/bin/devices.rs) | declarations and a safe wrapper in the example; `Send` state per context |
| Python | [`main.py`](../examples/python_consumer/main.py) | `import aios`. A native function as callback never touches the interpreter; one written in Python takes its lock, so there is no parallel speed-up |
| A program that you start and supervise | [`supervise.c`](../examples/external/supervise.c) | [managed-workloads.md](managed-workloads.md) |
| Another process | [`service.c`](../examples/external/service.c), [`client.c`](../examples/external/client.c), [`service.py`](../examples/python_consumer/service.py) | [local-services.md](local-services.md) |

## Mistakes that are easy to make

* Not taking completions. The service is then full, and submissions answer `AIOS_BUSY` for ever.
* Submitting a dependent before its prerequisite has been accepted: only accepted requests have a number.
* Taking `AIOS_BUSY` from `submit` for an error. It is the backpressure; `user` is still yours.
* `running == 0` in the statistics as proof that a callback has been heard of. The completion is the proof.
* Freeing `user` when a request is cancelled. It is yours again when its completion has been taken.
* More lanes than contexts, with ordered work. One context runs one ordered request at a time.
* Positive return values of a callback: these are the runtime's (`YIELD`, `DEFER`, `SUBMITTED`). Failures are negative.
