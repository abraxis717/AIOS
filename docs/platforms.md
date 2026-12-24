# Platform adapters

Arch Linux x86_64 is the primary target, macOS x86_64 a compatibility target that
is qualified [locally](local-qualification.md). The core is the same code on both; only `aios_host_platform` and the collector behind `aios/host.h`
differ. Both produce the same `aios_resource_sample`, but the numbers behind it
are not identical measurements.

| Signal | Linux (`src/platform/linux`) | Darwin (`src/platform/darwin`) |
|--------|------------------------------|--------------------------------|
| Available memory | `MemAvailable`, further limited by cgroup v2 `memory.max`/`memory.high` minus working set, at every ancestor | Free pages plus `min(inactive, file-backed)` pages. An AIOS estimate; compressor and swap are not counted |
| Pressure | PSI `avg10`: some >= 10 % or full >= 1 % is WARNING, full >= 10 % is CRITICAL | `kern.memorystatus_vm_pressure_level` (1, 2, 4) |
| Pressure signal missing | PSI absent or disabled: NORMAL, signal bit clear (a normal configuration) | sysctl unreadable: UNKNOWN (an anomaly) |
| Pressure signal garbled | UNKNOWN | UNKNOWN |
| CPU capacity | Processors in the affinity mask, or the tightest cgroup `cpu.max` quota | `hw.activecpu` |
| External load | `/proc/stat` ticks on the allowed processors, minus this process; steal is busy, iowait is idle; same-quota neighbours from `cpu.stat` | `HOST_CPU_LOAD_INFO` ticks (32-bit, wrap handled), minus this process |
| Clock | `CLOCK_BOOTTIME` | `CLOCK_MONOTONIC` |

Both clocks advance while the machine sleeps, so an entitlement cannot survive a
suspend.

Policy is deliberately not in the adapters: memory floors, the freshness horizon
and hysteresis are `aios_fms_config`, and apply identically on both.

## The adapter contract

A new platform supplies four small tables of functions and touches nothing in the
core. `context` in each is passed back unchanged. All are copied when the object
they are given to is created. `src/platform/posix` is the reference.

| Table | Must provide | Rules |
|-------|--------------|-------|
| `aios_platform` (`api.h`) | Mutexes, monotonic clock | 0 on success. A failing lock or clock stops new grants; it never invents a time. The clock should advance during suspend |
| `aios_thread_ops` (`pool.h`) | Condition variables, thread creation and joining | Conditions work with the mutexes above. `cond_timedwait` takes a relative time and returns 1 on timeout. Spurious wakeups are fine |
| `aios_memory_ops` (`memory.h`) | `acquire` zeroed address space, `release` | `granularity` is a power of two of at least 64. `discard` and `protect` may be NULL: then trimming returns nothing to the host and sealed resources are immutable by contract only |
| `aios_sample_source` (`control.h`) | One measurement per call, in bounded time | `AIOS_BUSY` if there is nothing new; an error if telemetry is lost. Never repeat an old value under a new time stamp |

The allocator behind `AIOS_CALLOC` (the C library by default) must return memory
aligned to 16 bytes. An object must stay valid while the operations given to it can
be called. None of the operations may call AIOS.

`test_unified.c` shows an injected sample source, `tests/support/test_rig.c` tables
that wrap others to make them fail.

## Limits of the collectors

- cgroup **v1** limits are not read. On a v1 host a container limit is invisible
  to the sample.
- Child processes of the calling process count as external load.
- CPU figures have tick granularity. Use a measurement window of at least 100 ms.
  A call inside the window, or before the counters advance, returns `AIOS_BUSY`
  and no sample.
- macOS rate-limits `host_statistics` and hands frequent callers a cached answer,
  so CPU and memory figures there can be about a second old. Use `validity_ns` of
  at least 2 s.
- Available memory is an estimate on both systems, and neither is an allocation
  fence.

PSI and cgroup v2 are optional: the collector compiles and runs without them.
The CPU-only reference path needs no accelerator runtime on either system.
