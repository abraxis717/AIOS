# Devices: audit, architecture and plan (S10A)

What the runtime could already say about processors, accelerators and their memory,
what it could not, and what S10 adds for it. The contracts of the calls are in the
headers and in [devices.md](devices.md); this page has the terms, who decides what,
and why it was built this way.

## Starting point

| | |
|---|---|
| Base | `a779654bbc6cc3df978c0e32d6724b8c08153d79`, the merge of S9 into `main` |
| Tree | identical to the S9 development head `b817fe71be9ab9f4a809cf7c4272aeef1d6fa600` |
| Buildable sources | digest `fb78f980ff52d39d1ddb5351498f6a78a9f717619073ce8fd2e3c1cdd121120c`, as qualified in S9 |
| ABI | version 1; `AIOS_1` 135, `AIOS_1.1` 16, `AIOS_1.2` 24 functions |
| Baseline here | 62 of 62 suites with GCC Release on this tree |
| Devices on the development machine | none: no `/dev/dri`, no `/dev/nvidia*`, one NUMA node |

The last row decides what can be claimed: everything about physical accelerators in
S10 is source, contract tests against a stand-in, or software emulation, and says so.

## Audit

*enough*: used as it is. *extended*: gets something added. *gap*: new.

| Need | What there is | |
|---|---|---|
| Execution rights on processors | `aios_authority`, tickets, lanes | enough |
| Entitlement of the host | `aios_entitlement`, FMS | enough for the host; **gap** for anything else: it knows one memory and one number of lanes |
| Freshness, floors, hysteresis | `aios_fms_policy` | rules enough, reused for devices; the arithmetic is about lanes and contexts |
| Resource samples | `aios_resource_sample` | **gap**: one `available_bytes` |
| Regular observation | `aios_control` | extended: the same cycle also observes devices |
| Accounts | `aios_ledger`, five classes | extended: one class for system memory that devices use |
| Memory of others | `aios_resource_adopt` | enough for what the host can read; **gap** for device addresses, which it would hand out as pointers |
| Lifetime during a transfer | `aios_reference_pin`, `aios_memory_pin` | enough for the host's side, used by operations |
| A callback that starts something and returns | `AIOS_TASK_DEFER` and a second run | extended: the second run needs a lane, so a device could finish and the request not, while no lane is granted; and cancelling such a request ended it while the device still used its memory |
| Dependencies | `aios_request_spec.after` | enough, once a request ends when its device work does |
| Completions | `aios_async_take`, exactly one per request | enough |
| Ending a context | `aios_context_retire` | extended: also asks the devices |
| Identities that cannot be confused | slot and generation or serial, everywhere | the same pattern for devices |
| Platform interfaces | `aios_platform`, `aios_thread_ops`, `aios_memory_ops`: tables of functions | the same pattern for adapters: `aios_backend` |
| Processors | a count of cores in the sample | **gap**: cores, siblings, nodes, classes |
| Diagnostics | snapshot of an instance | extended: a section for devices, absent without any |

`docs/abi-contracts.md` said in S8 that a device interface was deferred because it had
never met a device. That is still true of physical ones. What has changed is that the
interface now meets three quite different implementations: a deterministic one, Vulkan
in software, and the documented interface of CUDA with a stand-in for its driver.

## Nine terms

They are separate objects or values, because each pair of them can differ.

| Term | Here | Not to be confused with |
|---|---|---|
| Physical device | `aios_device`, with an identity that survives a restart | an engine or a queue of it; two adapters may both show it |
| Memory domain | `aios_domain`: one physical memory with one budget | the device: one device can have several, several can share one |
| Execution engine | an entry of `aios_device_info.engine` | a queue: many queues can feed one engine |
| Execution queue | `aios_queue`, with a capacity and perhaps an order | a worker thread: nothing runs on the host for it |
| Logical context | `aios_drone`, as before | anything of the device; a driver's "context" is called native context here |
| Entitlement | `aios_device_entitlement`, published by the FMS and expiring | capacity, which is what the device has |
| Allocation | `aios_allocation`: a handle; native value inside | a pointer: the host cannot read through it |
| Operation | `aios_operation`: from permission to the end on the device | the callback that submitted it, which returns long before |
| Completion fence | `aios_fence`: says once that something is over | the operation, whose record goes when it is over; the fence stays until it is released |

## Who decides what

```
 the operating system      drivers, access, virtual memory, scheduling of threads
        |
 adapter (optional)        finds devices, measures, allocates, copies, asks for completion;
        |                  translates, decides nothing
        v
 +--------------------- one runtime ------------------------------------------------+
 |  control service --- samples of the host ----> FMS --> authority --> lanes        |
 |        |                                        |                                 |
 |        +------------ samples of each device --> FMS --> device entitlement        |
 |                                                             |                     |
 |  pool: callbacks under a ticket ---- begin ---> C/RS: may this queue take it now? |
 |        ^                                                    |                     |
 |        | finish                                    operation outstanding           |
 |  async: one completion per request <--- observer: the device is done ----+        |
 +----------------------------------------------------------------------------------+
        ^
        | which device, which queue, what depends on what, what to compute, what it means
 the application
```

- **The FMS** remains the only publisher. A device gets a publication of its own, from a
  sample of its own, by the same rules: fresh or nothing, contraction at once, recovery
  after several good samples in a row.
- **C/RS** remains what grants the right to run. For a device the right is an operation:
  it is counted against the queue, the device and the bytes in flight, and it ends when
  the device says so.
- **There is no scheduler for accelerators.** AIOS answers whether an operation may start
  now. It never picks a device, moves work to another one or joins operations.
- **An application without devices** has none of this: the object does not exist, no thread
  is started, and no path of the processor asks about it.

## Who owns what

```
 application ---- owns ----> native context, native queues and buffers it brings (adopted)
     |
     +-- handle --> allocation --- shares ---> storage --- in ---> domain
                        ^                        ^  pins
                        | uses                   |
     +-- handle --> operation ------------------+----> references, blocks of the host
                        |                              context (kept resident)
                        +--- signals ---> fence        place in the queue
```

- Memory that the runtime has made is freed when the last handle has been released *and*
  the last operation that uses it is over. Memory that was adopted is never freed, only
  given back to its owner, under the same two conditions.
- An operation keeps everything it uses until the device is done with it, or the adapter
  has established that the device can never touch it again. Neither a cancelled request,
  nor a deadline, nor a contraction, nor the end of a context shortens that.
- An owner is a context or the application. Handles of a context end with it.

## One memory is counted once

| Domain | Physical memory | Charged to |
|---|---|---|
| device memory of a discrete device | its own | the domain's budget |
| unified memory | the system's | the ledger of the host, class *device*; the domain shows it as a view |
| pinned host memory | the system's | the same |
| the host's | the system's | not offered here: `aios_memory` and `aios_resource` exist |
| the same device seen through two adapters | the same | one domain, found by the identity of the device |

So a budget for unified memory and one for the host cannot together exceed the machine:
they are one budget.

## Plan

| Stage | Adds | Where |
|---|---|---|
| S10B | registry, descriptions, adapters' interface, deterministic device | `aios/backend.h`, `aios/device.h`, `aios/simulated.h` |
| S10C | processors, nodes, classes; optional placement of workers and arena | `aios/topology.h`, `src/platform` |
| S10D | domains, allocations, budgets, reclamation, transfers | `src/core/device_memory.c` |
| S10E | queues, operations, fences, observer; requests that end elsewhere | `src/core/device_queue.c`, `AIOS_TASK_EXTERNAL` in `aios/pool.h` |
| S10F | entitlement per device, coupling with the host | `src/core/device_policy.c`, `aios/fms.h` |
| S10G, H, I | adapters for CUDA, Vulkan and Metal, each a library of its own | `src/backends` |
| S10J, K | the same through requests; C, Rust, Python; a fixture | `examples`, `bindings`, `qualification/devices` |

Everything new is exported as `AIOS_1.3`. Nothing that exists changes its layout,
signature or meaning.
