# Devices: what has been shown, and what not

No accelerator was at hand. Everything here ran on processors: simulated devices of the runtime itself, imitations of
drivers, and one Vulkan driver that is software. That shows whether AIOS keeps its [contracts](devices.md). It shows nothing about
any hardware, and no figure on this page says how fast a device is.

| | Built | Imitation | Software | Hardware |
|---|---|---|---|---|
| Runtime with simulated devices | PASS | PASS | | |
| CUDA adapter | PASS, and compared with NVIDIA's headers and libraries | PASS | there is none | **`NOT_TESTED_NO_DEVICE`** |
| Vulkan adapter | PASS | PASS | PASS, lavapipe under the validation layer | **`NOT_TESTED_NO_DEVICE`** |
| Metal adapter | Its C, with an imitation; its Objective-C only read by a compiler | | there is none | **`DEFERRED_LOCAL_HOST`** |

[physical-devices.md](physical-devices.md) is how to change the last column.

## Configurations

| | Where |
|---|---|
| Processors alone; no adapter built | `ctest -L '^runtime$'` with `-DAIOS_BACKEND_CUDA=OFF -DAIOS_BACKEND_VULKAN=OFF` |
| One and two independent simulated devices | `device*`, `heterogeneous`, `external_device_matrix` |
| A device in the memory of the computer | `test_device.c: test_coupled`, `test_device_policy.c: test_shared_pressure`, `external_devices` |
| Several memory domains, several queues | `test_device.c`, `test_device_queue.c: test_order, test_limits` |
| Adapter absent; adapter there and its driver not | `backend_library`, `example_no_devices`, `test_cuda.c`, `test_vulkan.c: test_absence`, and with the installed packages `package_check.sh` |
| A step of the initialisation fails | `test_device.c: test_adapters`, `test_vulkan.c: test_failures`, `test_device_faults.c: test_creation` |
| Device lost, reset, back again | `test_device.c: test_loss, test_reset`, `test_heterogeneous.c: test_loss` |
| Old measurements | `test_device_policy.c: test_stale` |
| Contraction and recovery, each device by itself | `test_device_policy.c`, `test_heterogeneous.c: test_contraction`, `external_devices` |
| End of the pool with work outstanding | `test_device_queue.c: test_task_ends` |

## Faults

| Fault | Where | What has to follow |
|---|---|---|
| Allocation fails | `test_allocation`, `test_no_memory` | `AIOS_NOMEM`; nothing charged, nothing kept |
| Queue cannot be made | `test_queues` | refused, no place used |
| Initialisation fails | `test_creation`, `test_adapters`, `test_failures` | every step fails once; nothing is left, and trying again works |
| Device removed | `test_loss` | its operations end with `AIOS_LOST`; others do not notice |
| Device reset | `test_reset` | told by the epoch; old names stay `AIOS_STALE` |
| Submission fails | `test_stages`, `test_transfers` | withdrawn with the code; nothing counted as submitted |
| Work ends in an error | `test_stages` | the code is told once |
| End told twice | `test_told` | the second is `AIOS_STALE` and counted, not told |
| End does not come | `test_timeout` | `AIOS_EXPIRED` in time; memory stays until the device lets go |
| Measurement fails | `test_stale` | no entitlement for this device alone |
| Entitlement goes during a submission | `test_between`, `device_stress` | what was permitted ends normally, nothing else begins |
| Shutdown with work outstanding | `test_task_ends`, `device_stress` | `AIOS_BUSY` until the end has been told |

`device_stress` does most of it at once: many contexts on several devices in real threads, while devices are measured, revoked,
lost and attached again. After every suite the counters have to agree, those of the runtime and those of the simulation:
no memory freed that an operation still uses, no queue, fence or byte left.

## Contexts and threads

`external_device_matrix` runs 1, 8, 32, 128, 256, 512 and 1,024 contexts with no, one and two devices. States equal the serial
reference in all 21 combinations. The number of threads was read from the kernel in each, and does not depend on the contexts:

| | No device | One | Two |
|---|---:|---:|---:|
| Lanes | 4 | 4 | 4 |
| Observer of devices | | 1 | 1 |
| The simulation, in the place of hardware and driver | | 1 | 2 |
| Control service, and the application itself | 2 | 2 | 2 |
| **Threads of the process**, with 1 to 1,024 contexts | **6** | **8** | **9** |

A real device needs no thread of the third line. One observer serves all devices and queues.

## What the runtime adds

`benchmarks/devices.c`, three runs of 50,000 rounds each (2,000 for latencies), median of the runs, in nanoseconds unless it says
otherwise, on a virtual machine with four processors (Xeon, 2.1 GHz). The devices are simulated: this is the bookkeeping, with two
readings of the clock (about 30 ns) in every figure. **It is not the speed of any accelerator.**

| | p50 | p95 | p99 |
|---|---:|---:|---:|
| Permission for a callback on a processor, no device attached | 41 | 42 | 87 |
| — two devices attached | 41 | 42 | 52 |
| — and 64 operations outstanding | 41 | 42 | 43 |
| Permission for an operation on a device | 88 | 97 | 135 |
| — that uses four allocations | 123 | 140 | 194 |
| Its submission reported | 70 | 72 | 94 |
| Its end found, booked and told | 173 | 205 | 306 |
| Copy begun: permission, submission and report | 236 | 239 | 266 |
| Memory granted, and given back | 185 and 97 | 214 and 111 | 307 and 203 |
| Memory of somebody else registered | 78 | 100 | 169 |
| Fence signalled | 35 | 37 | 53 |
| Two devices measured and judged | 629 | 665 | 737 |

Processors do not pay for devices: their permission costs the same whatever is attached or outstanding.

With threads that sleep and are woken:

| | p50 | p95 | p99 |
|---|---:|---:|---:|
| End on the device until the application hears of it: the driver calls | 24.8 µs | 85.3 µs | 131.6 µs |
| — the driver can wait | 14.6 µs | 22.3 µs | 39.2 µs |
| — neither: it is asked | 46.7 µs | 67.7 µs | 86.5 µs |
| End on one device until the callback for the next one runs | 29.9 µs | 48.6 µs | 74.6 µs |
| — until its work is submitted to that device | 56.0 µs | 74.9 µs | 103.0 µs |
| Pressure seen until nothing begins any more | 2.0 µs | 15.1 µs | 23.3 µs |
| Entitlement given back until a waiting callback has submitted | 43.2 µs | 86.2 µs | 161.4 µs |

Most of these is Linux waking a thread. Asking starts at the interval of `poll_min_ns`, here 20 µs, and gets rarer.

## The same without devices, S9 and S10

`benchmarks/bench.c`, compiled once, on the library of S9 (`a779654`) and on this one, 12 rounds in random order
([method](optimization/README.md#method)). Of 171 figures that are judged, **none is worse and none better**: 46 are proven equal
within 5 %, 125 differ by less than this machine can tell.

| ns, median of 12 runs | S9 | S10 | Ratio within a round, 95 % interval |
|---|---:|---:|---|
| Authorization, p50 / p95 / p99 | 41 / 47 / 129 | 41 / 53 / 119 | p50 0.78–1.00, p99 0.60–1.69 |
| Submission to the pool, p50 / p99 | 83 / 281 | 86 / 275 | p50 0.90–1.14, p99 0.85–1.06 |
| Submission of a request, p50 / p99 | 110 / 281 | 109 / 298 | p50 0.96–1.00, p99 1.00–1.13 |
| Completion taken, p50 / p99 | 47 / 229 | 47 / 250 | p50 0.98–1.02, p99 0.99–1.16 |
| From one callback to the next on a busy lane, p50 / p99 | 157 / 499 | 167 / 475 | p50 0.98–1.11, p99 0.88–1.04 |
| Request and answer, p50 | 26,500 | 26,350 | 0.97–1.03 |
| Memory of 256 bytes granted and given back | 155 | 127 | 0.66–0.98 |
| Message sent and received | 40.5 | 41.1 | 0.98–1.06 |
| Version published, p50 | 69 | 69 | 0.99–1.03 |
| Lanes empty after a contraction, p50 | 7,133 | 7,050 | 0.94–1.16 |
| First callback after a recovery, p50 | 23,600 | 23,110 | 0.96–1.02 |
| Processor time of an open, idle pool | 0.15 ‰ | 0.16 ‰ | 0.85–1.13 |

An interval that includes 1 establishes no difference; one that reaches 1.13 does not exclude one of 13 % either. Every figure:
[s10.json](optimization/s10.json).


### The desktop

Both desktops as packages, in turns on a virtual display of 1024 × 768, six times each (`desktop/tests/footprint.py`), medians:

| | S9 | S10 | |
|---|---:|---:|---|
| Start | 167 ms | 167 ms | |
| Memory of the session at rest, PSS | 70.2 MiB | 70.2 MiB | of that the shell 27.0 and 27.0 |
| Processor time at rest | none seen | none seen | in 4 s |
| Application opened | 96 ms | 96 ms | |
| Metro opened | 13.0 ms | 16.9 ms | S9 opened a panel with 7 tiles, S10 fills the display with 13 |
| Metro closed | 5.2 ms | 5.6 ms | |
| Memory of the session with Metro open | 72.3 MiB | 74.3 MiB | |
| Configuration read again | 3.5 ms | 2.7 ms | 300 times, twice; see below |

This comparison found that reading the configuration again had become slower, 4.4 ms: what had been checked was checked once more
for every file that does not exist. It is not any more.
Opened and closed 160 times, Metro left about 3 KiB behind each time: Qt kept a picture of the logo for every window that had ever
shown it. The shell now empties that store when it gives Metro back, and its memory levels off as that of S9 does.

## Programs that were built before

Programs compiled and linked against the library of S9 ran on this one: `aiosctl`, three examples, the test of local services and
five stages of the external fixture. All passed. One more, `test_service`, stops where it wants the library to be called 0.9.0.
All 175 functions of `AIOS_1`, `AIOS_1.1` and `AIOS_1.2` are there under the same version; 82 are new, all in `AIOS_1.3`.
