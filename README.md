# AIOS — portable native execution runtime

AIOS is a userspace C11 library that decides how much work a process may do on
the machine it is on, and runs that work on a small set of reusable threads. It
measures host resources, publishes a bounded and expiring entitlement, admits
logical contexts, and executes application callbacks on worker lanes.

It is not an operating system, kernel module or hypervisor. It does not know what
the callbacks compute, does not order an application's internal dependencies, and
does not enforce physical memory.

Arch Linux x86_64 is the primary target and macOS a supported host. The core
depends on neither. There is no GPU or Python requirement.

## Build and run

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
./build/aios_example
```

## Design

| Part | Header | Owns |
|------|--------|------|
| FMS | `aios/fms.h` | Freshness, headroom, pressure, recovery; the only publisher |
| C/RS authority | `aios/api.h` | Lanes, tickets, retirement, close |
| Context registry | `aios/api.h` | Identities, admission, residency. Contexts are called drones |
| Ledger | `aios/ledger.h` | Memory by ownership class, reserve/commit/release |
| Worker pool | `aios/pool.h` | Threads, queues, ordering, cancellation, scratch |
| Host collectors | `aios/host.h` | Linux and Darwin measurements ([differences](docs/platforms.md)) |

`src/core` is ISO C11 with no OS headers. Threads, mutexes, clocks and telemetry
come from adapters under `src/platform`. `src/integration` and `src/bindings` are
reserved and empty.

Typical use: create an authority with `aios_authority_create_lanes`, a registry
and a ledger; bind both; create the FMS, then the pool. Give the FMS a sample
periodically with `aios_fms_tick`, admit contexts, and submit tasks.
[`examples/minimal_runtime.c`](examples/minimal_runtime.c) does all of it.
[docs/runtime.md](docs/runtime.md) explains the behaviour and
[docs/architecture.md](docs/architecture.md) the structure and limitations.

### Invariants

1. Publications are immutable, generation-ordered and expiring, and fail closed
   for absent, stale, replayed, invalid or pressured samples.
2. Every run holds one exclusive ticket. Revocation stops new tickets and never
   blocks the retirement of outstanding ones.
3. Contraction keeps resident contexts and accepted tasks. Nothing is evicted.
4. Contexts, worker threads, lanes and batch width are independent. No context
   owns a thread.
5. Every queue is bounded, `submit` never blocks, and each accepted task
   finishes exactly once.
6. No AIOS lock is held during a callback. Prohibited or idle workers sleep.
7. No logging, persistence, swap or reboot operations. No host-wide OOM
   prevention is claimed.

## Status

**Not production qualified.** See [docs/qualification.md](docs/qualification.md)
for what was verified where. Not covered: parity with the historical unpublished
sources, any external application, accelerators, and physical memory enforcement.

## Licensing

No project license is selected in this scaffold; choose and add one before publishing if you want to grant redistribution permissions.
