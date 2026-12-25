# Devices: the contracts

How a program lets AIOS govern work on something other than processors: which devices
there are, what may be held and started on them, and what stays in place until they are
done. The calls are described in `aios/device.h`, `aios/backend.h` and
`aios/simulated.h`; terms and reasons are in
[heterogeneous-architecture.md](heterogeneous-architecture.md). A program without
devices needs none of this and pays nothing for it.

## In short

```c
aios_devices *devices;aios_backend adapter;aios_device_limits limits;uint32_t found;   /* adapter: from its library */
aios_instance_devices(instance,NULL,&devices);
aios_device_limits_defaults(&limits);limits.memory_bytes=8ull<<30;
aios_devices_attach(devices,&adapter,&limits,&found);          /* found may be 0: go on with the processor */
```

and in a callback whose task has `AIOS_TASK_EXTERNAL | AIOS_TASK_DEFERRABLE`:

```c
aios_operation_spec s={.queue=queue,.kind=AIOS_OPERATION_COMPUTE,.flags=AIOS_OPERATION_WAIT,
                       .context=view->context,.lane=view,.uses=uses,.use_count=n};
switch(aios_operation_begin(devices,&s,&operation)) {
case AIOS_OK: break;
case AIOS_BUSY: return AIOS_TASK_DEFER;       /* a place in the line is kept; runs again when it is its turn */
default: return MY_ERROR;                     /* negative, the application's own */
}
/* the native submission, with the native queue of aios_queue_describe */
aios_operation_submitted(devices,operation,&native_fence,1);
return AIOS_TASK_SUBMITTED;                   /* the request ends when the device is done */
```

The lane is free from the `return` on. The request has its one completion when the device
is done, and whatever waits for it with `after` becomes ready then, not before.

## Descriptions

`aios_device_info` holds what the adapter found out at discovery, and nothing is asked
again for it. Every property that a driver may not tell has a third value:
`AIOS_SUPPORT_UNKNOWN`, or a missing bit in `known`. An unknown property is never
reported as absent or as zero, and nothing is derived from a product name.

- **Identity**: sixteen bytes that the driver gives the hardware (the UUID of CUDA and
  Vulkan). Two adapters that show the same device are recognised by it, and its memory
  is then one domain with one budget. Without an identity they count as two.
- **A handle** names one appearance of a device. After a loss the same hardware gets a new
  handle from `aios_devices_scan`, because nothing of before is on it.
- **Device 0** is the processor. It has a description and a status; its execution is
  governed by lanes, its memory by the ledger.

Without an adapter, a library, a driver, a permission or a device, `attach` finds zero
devices and is `AIOS_OK`, or the adapter could not be opened at all. Either way the
runtime works as before.

## Adapters

| Adapter | For | Verified with |
|---|---|---|
| [`cuda`](cuda.md) | NVIDIA devices | an imitation of the driver |
| [`vulkan`](vulkan.md) | devices with a Vulkan driver | a software driver under validation, and an imitation |
| [`metal`](metal.md) | Macs | an imitation; not built on a Mac yet |

None has run on hardware. [physical-devices.md](physical-devices.md) is how to change that.

Each is a library of its own, `libaios-<name>.so.1`, that the runtime does not know. A
program is linked to one, or finds it by name:

```c
char why[160];
if(aios_instance_load_backend(instance,"cuda",NULL,&limits,&found,why,sizeof(why))!=AIOS_OK)
    fprintf(stderr,"without CUDA: %s\n",why);          /* and goes on */
```

`aios_backend_load` does the same without an instance, `aios_backend_symbol` gives the
functions of its own header. Options are `driver=FILE` and `management=FILE` for `cuda`,
`loader=FILE` and `software` for `vulkan`. Another adapter needs an `aios_backend` and
the entry `aios_backend_library_1` (`aios/backend.h`); a name with a `/` is taken as a file.

| State | Meaning | Entitlement |
|---|---|---|
| `AVAILABLE` | usable | by the rules below |
| `UNAVAILABLE` | there, but not for us now | none |
| `GONE` | removed, reset or failed for good; does not come back under this handle | none, everything on it ends |
| `UNKNOWN` | the adapter cannot tell | none |

A reset shows itself as another `epoch` in a sample and is treated as a loss: what the
device held has gone.

## Memory

A domain is one physical memory. A device lists the domains it can use, and a domain may
belong to several devices.

| Kind | Physical memory | Budget |
|---|---|---|
| `DEVICE` | the device's own | that of the domain |
| `UNIFIED` | the system's, used by both | the host's (`coupled`) |
| `PINNED` | the system's, held in place | the host's (`coupled`) |
| `HOST` | the system's | not allocated here: `aios_memory`, `aios_resource` |

What is allocated in a coupled domain is charged to the ledger of the host, once, as class
*device*. The numbers of the domain are then a view of that and not to be added to it.

`aios_domain_status` keeps apart what is different:

| | |
|---|---|
| `info.total_bytes` | what the device has |
| `available_bytes` | what was free for everybody at the last measurement; only with `known` |
| `budget_bytes` | what the runtime may hold there now |
| `reserved_bytes` | being allocated at this moment |
| `committed_bytes` | allocated by the runtime = `private` + `shared` + `scratch` |
| `registered_bytes` | adopted; outside the budget, since the runtime could not give it back |
| `in_flight_bytes` | used by operations that are not over |
| `reclaimable_bytes` | scratch that nothing uses |

What a driver keeps for itself (page tables, code, its context) is in none of them; it
shows up only as less `available_bytes`. What another program holds is not known at all.

**Handles.** An allocation has an owner, a context or the application, and gives back its
own handles only. A shared one can have any number, and is read only from the second one
on. The native value stays the same as long as the handle. `aios_allocation_native` is
the only way to it; it is not a pointer and the host cannot read through it. Where the
host can, `aios_allocation_host` says so.

**When memory goes.** With the last handle *and* the last operation that uses it, in
either order. The same holds for adopted memory, except that it is not freed: `release` is
called, once.

**Scratch** is worth nothing between operations. When the device is short of memory, what
no operation uses is freed by the runtime and its handle turns `AIOS_STALE`. Nothing else
is ever taken away: a shortage of private or shared memory is reported in
`shortfall_bytes`, and the application decides.

## Queues

A queue belongs to one engine of one device. It is made by the adapter or adopted. An
adopted one is never destroyed here and has to outlive its registration.

- `capacity` is how many operations may be outstanding, and the only thing that is
  bounded by it: the runtime submits nothing by itself and does not batch.
- With `AIOS_QUEUE_ORDERED` the application says that the device works in the order of
  submission. The observer then asks about the oldest only.
- Those who wait for a place are served in the order in which they asked. A place that
  has been granted is kept until the task runs; if that ends or wants something else, it goes
  to the next.
- `destroy` refuses new operations at once, tells those that wait, and is `AIOS_BUSY`
  until the last one is over.

No thread belongs to a queue. One thread observes all devices; it exists from the first
`attach` on, and sleeps while nothing is outstanding.

## Operations

| Step | Call | Says |
|---|---|---|
| request accepted | `aios_async_submit` | nothing about a device |
| execution authorised | `aios_operation_begin` = `AIOS_OK` | counted, and everything it uses is held |
| host submission | the native call | the runtime is not involved |
| submitted | `aios_operation_submitted` | the device has it; state `OUTSTANDING` |
| device done | the native fence, or `aios_operation_complete` | |
| resources released | | uses, blocks, references and the context are given back |
| completion published | the fence, `done`, the request | in this order, after the release |
| retired | | the handle is `AIOS_STALE` |

Each operation ends once. A second report is dropped, counted in `duplicates` and answered
with `AIOS_STALE`. A report may come before that of the submission; it is kept until then.

**What can go wrong**

| | Told as | What it uses |
|---|---|---|
| native submission fails: `aios_operation_withdraw(code)` | failed, `code` | given back at once |
| device reports an error | failed, that code | given back at once |
| `timeout_ns` passes | failed, `AIOS_EXPIRED`, `outstanding` = 1 | held until the device is done |
| device lost | failed, `AIOS_LOST` | held until the adapter says that nothing runs any more |

**Cancelling** has four different meanings, and the call depends on the one that is meant:

| Work is | Call | Effect |
|---|---|---|
| not begun | `aios_pool_cancel`, `aios_async_cancel` | never starts; its place goes to the next |
| on the device, which can drop work | `aios_operation_cancel(…,0)` | ends as cancelled if it was dropped, otherwise as it ended |
| on the device, which cannot | the same | `AIOS_BUSY`: goes on and ends as usual |
| on the device, and nobody wants to wait | `aios_operation_cancel(…,1)` | told as cancelled now, `outstanding` = 1; held until the device is done |

A task whose work is on a device is not ended by cancelling the task or closing the pool.

## Fences

A fence says once that something is over and how. It is ended by the one operation it was
given to, by `aios_fence_signal`, or by a native fence that has been imported. It may be
asked any number of times until it is released.

| To wait | |
|---|---|
| a request on another one | `after`: no fence needed |
| a callback | `aios_fence_await`, then `AIOS_TASK_DEFER`: no lane is held |
| a thread of the application | `aios_fence_wait` with a timeout |
| an event loop | `aios_fence_query`, or the `done` of the operation |

There is no barrier over all queues or devices, and none is ever used internally.

**How ends are noticed.** The observer uses what the adapter offers, in this order: a
notification from the driver; one bounded call that sleeps for any of several fences;
asking, from every 20 µs to every 1 ms and ever less often. It asks nothing while nothing is
outstanding.

## Entitlement

Each device has a publication of its own, made by the FMS from a sample of its own:

1. No sample, an untrusted one, an old one or a replayed one: nothing new may start.
2. The pressure is the worst of what the driver reports, of available memory against the
   two floors, and, for a unified device, of the host.
3. `CRITICAL` or an unavailable device: nothing. `WARNING`: `warning_operations`, and
   memory does not grow. Less takes effect at once.
4. More is granted only after `recovery_samples` good ones in a row.
5. Budget of a domain = the least of `memory_bytes`, and what the runtime holds there plus
   what is available, less `reserve_bytes`. If several devices use it, the least of theirs.
6. It expires by itself. Nobody has to notice.

Devices do not affect each other, except through memory that they share: revoking one
leaves the operations of the others alone, and the same device when it recovers has all its
allocations, queues and contexts. Zero for one device and progress on another is an
ordinary state.

Revoking never ends what has begun. It stops `begin`, `create` and `transfer`, and the
tasks that wait for a place go on waiting.

`aios_device_set_limits` is the only place where an operator's decision enters. The
defaults grant execution and no memory. A device that does not measure its available
memory gets none unless `unmeasured` is set, which says that `memory_bytes` is
known to be free.

## Transfers

`aios_operation_transfer` is an operation whose native submission is done by the adapter. The
direction is an argument and has to agree with both ends; a mistake, or two ends that
overlap, is `AIOS_INVALID`, not a copy. Nothing else in the runtime copies between memories.

Between two devices it works only if the adapter answers for that pair, as asked at that
time. If not, the answer is `AIOS_REFUSED`, and going through the host is two transfers that
the application asks for.

## Without a device

`aios/simulated.h` is an adapter whose devices are software: deterministic with a clock of
the test's, or with a thread of its own. It can delay, reorder, fail, lose and reset, and it
keeps its own account: `premature` counts memory that was freed while work still used it.
It exists to test this contract and applications of it, computes nothing by itself and
says nothing about the speed of any hardware.

## Limits

- Everything is allocated by `aios_devices_create`: up to 64 devices, 4096 queues, 2^20
  allocations, operations and fences. A full table is `AIOS_BUSY`.
- Host threads: one observer per `aios_devices`, whatever the number of devices, queues and
  operations. A driver may start its own.
- The entitlement covers what is asked for here. A program that calls the driver directly
  is seen only in the next measurement, and cannot be stopped.
- After a loss, memory that a device may still write to is kept until the driver says that it
  is done. If it never does, neither does `aios_devices_destroy`.
