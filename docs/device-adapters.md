# Writing an adapter for a device

An adapter lets the runtime use a kind of device that it does not know: another
accelerator, a remote memory, a test instrument. It is a library with one exported object
and fills in one table of C functions. The runtime does not change, and programs find it by
name.

[`examples/external/adapter.c`](../examples/external/adapter.c) is a complete one of 140 lines. It
makes a device of a thread, and shows every function that is required and those that
most will want. The adapters of this repository, in `src/backends`, are the larger examples.
[devices.md](devices.md) describes what applications are promised; this page, what an adapter
owes for it. The precise text is `aios/backend.h`.

## What it does, and what not

| Adapter | Runtime | Application |
|---|---|---|
| finds devices and describes them | decides what may start and be held | decides what to compute, where, in which order |
| measures them when asked | asks, judges, publishes | sets the limits |
| allocates and frees native memory | keeps the accounts, frees at the right moment | says whose it is |
| creates native queues, submits copies | orders nothing and batches nothing | submits its own work with the driver's calls |
| says whether a fence is done | tells everybody who waits, once | waits, or not |

It has no policy, no queue of its own before the driver's, and no budget. What it cannot
do it leaves `NULL`, and what the driver does not say it reports as unknown. **Zero is never
the way to say unknown**: the bits in `known` are.

## The entry

```c
extern const aios_backend_library aios_backend_library_1;
const aios_backend_library aios_backend_library_1={
    sizeof(aios_backend_library),AIOS_BACKEND_VERSION,"spare",open_spare,close_spare};
```

`open` gets a string of options, makes the adapter and fills in its table. If the driver is
missing or there is no device, it answers `AIOS_REFUSED` and writes a line for a human
into `why`: programs show it and go on. Load the driver there with `dlopen`, not by linking to it, so
that the library can be installed anywhere. Look only where the system looks for libraries, unless an
option names a file.

`close` answers `AIOS_BUSY` as long as memory, queues or fences of the adapter are left. The library
itself stays in the process afterwards, because many drivers do not survive being unloaded.

```bash
cc -std=c11 -shared -fPIC -pthread $(pkg-config --cflags aios) adapter.c -o libaios-spare.so.1
```

Where the linker finds it, `aios_instance_load_backend(instance,"spare",…)` does too; elsewhere,
give the path. It needs the headers and not the library.

## The table

`size` and `version` come first and have to be those of the headers it was compiled with. Every
function may be called from any thread, several at a time, also for the same device, and none may
block for long. None is called with a lock of the runtime held, so a slow one delays its caller only.

| Function | Needed | Notes |
|---|---|---|
| `count`, `describe`, `sample` | always | An index means the same device for as long as the adapter lives, even after it is gone. `count` may grow |
| `allocate`, `free` | for memory | Any alignment that is a power of two may be asked for. `free` is called exactly once, and never while an operation uses the memory |
| `queue_create`, `queue_destroy` | unless applications bring theirs | |
| `copy` | for `aios_operation_transfer` | Submits all of the pieces or none, does not wait, and gives a fence. `host` ends are ordinary memory; refuse them if the driver cannot reach it, never copy behind the scenes |
| `peer` | for copies between devices | Asked for each pair and each time |
| `fence_query`, `fence_free` | with `copy`, or if applications submit with native fences | Must not wait |
| `fence_wait` | if the driver can sleep on several | Bounded by the timeout |
| `notify` | if the driver calls back | `ring` may be called from the driver's thread; it is short. After `notify(…,NULL,…)` has returned, `ring` is not running and is not called again |
| `cancel` | if submitted work can be dropped | |

With none of `fence_wait` and `notify` the runtime asks for fences at growing intervals, while something
is outstanding.

## Descriptions

- `identity` is for recognising the same hardware through another adapter or in another process. Use
  the driver's UUID. Without one, leave the bit out rather than make something up.
- `unified` means that the processor and the device use one physical memory. Then its domain is
  `AIOS_DOMAIN_UNIFIED`, and the memory of the host that a driver pins is `AIOS_DOMAIN_PINNED`. Both
  are charged to the host's account; as `AIOS_DOMAIN_DEVICE` the same bytes would be counted twice.
- `host_access` is a promise that `allocate` returns a `host` address. A handle of the driver is not
  an address.
- A software implementation of a real interface is `AIOS_DEVICE_VIRTUAL`, whatever it calls itself.

## Measurements

`sample` runs in the background, once per interval for every device, and never when work is authorised.
`available_bytes` is what is free for anybody, not what this program may take. `pressure` is for
drivers that have such a signal; leave it unknown otherwise, and the runtime judges by the floors that the
operator has set. If a reset can be noticed, `epoch` has to change with it.

## Errors and loss

| Answer | When | Effect |
|---|---|---|
| `AIOS_OK` | | |
| `AIOS_BUSY` | there is no room at the moment; for a fence: not done | the caller may try again |
| `AIOS_REFUSED` | not for this device or pair; for a fence: dropped | |
| `AIOS_LOST` | the device is gone, **and nothing on it will touch memory again** | everything on it ends, its memory is given back |
| anything else, negative | an error | the operation has failed, the device stays |

The second half of `AIOS_LOST` is the important one. If work may still be running, a fence stays
`AIOS_BUSY` until it certainly is not, even if that is never: memory that is kept too long costs
memory, and memory that is given back too early belongs to somebody else when the device writes to
it. The table has no way of saying "probably".

## Qualification

1. The table by itself, against an imitation of the driver: a library with the same functions that
   records what it is asked, and fails on demand. `tests/mocks` has those of this repository. They show errors
   that no hardware produces when it should. They do not show that the adapter works.
2. The same through the runtime. `tests/test_device.c`, `test_device_faults.c` and `test_heterogeneous.c` have the cases: loss with
   work outstanding, a budget that shrinks, cancellation, closing in every state.
3. AddressSanitizer and ThreadSanitizer, with the imitation.
4. A software implementation, if there is one, with its validation enabled.
5. Hardware: `aios-device-qualify --backend NAME` ([physical-devices.md](physical-devices.md)) for discovery, measurement,
   transfers, fences and budgets within fixed limits.

Only the last says something about a device. Name each result after what was used for it.
