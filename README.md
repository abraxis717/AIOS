# AIOS — portable native execution runtime

AIOS is a userspace C11 library that decides how much work a process may do on
the machine it is on, and runs that work on a small set of reusable threads. It
measures host resources, publishes a bounded and expiring entitlement, admits
logical contexts, executes application callbacks on worker lanes, and gives them
bounded memory, shared resources and messages.

It is not an operating system, kernel module or hypervisor. It does not know what
the callbacks compute, and it limits only memory obtained from it, not that of the
whole process or host.

Arch Linux x86_64 is the primary target and macOS a supported host. The core
depends on neither. There is no GPU or Python requirement.

## Build and run

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
./build/aios_example             # the least an application needs
./build/aios_example_services    # every service, start to stop
```

## Design

| Part | Header | Owns |
|------|--------|------|
| FMS | `aios/fms.h` | Freshness, headroom, pressure, recovery; the only publisher |
| C/RS authority | `aios/api.h` | Lanes, tickets, retirement, close |
| Context registry | `aios/api.h` | Identities, admission, residency. Contexts are called drones |
| Ledger | `aios/ledger.h` | Memory by ownership class, reserve/commit/release |
| Worker pool | `aios/pool.h` | Threads, queues, ordering, cancellation, scratch |
| Control service | `aios/control.h` | Regular sampling, following contractions through ([more](docs/governance.md)) |
| Arena, contexts | `aios/memory.h`, `aios/context.h` | Bounded private memory with owners ([more](docs/memory.md)) |
| Shared resources | `aios/resource.h` | Immutable data, references, rights |
| Async service | `aios/async.h` | Bounded requests and completions ([more](docs/async.md)) |
| Exchange | `aios/exchange.h` | Channels and versioned publications ([more](docs/communication.md)) |
| Host collectors | `aios/host.h` | Linux and Darwin measurements ([differences](docs/platforms.md)) |

All below the pool is optional.

`src/core` is ISO C11 with no OS headers. Threads, mutexes, clocks and telemetry
come from adapters under `src/platform`. `src/integration` and `src/bindings` are
reserved and empty.

Start with [`examples/minimal_runtime.c`](examples/minimal_runtime.c) or
[`examples/services_runtime.c`](examples/services_runtime.c).
[docs/abi.md](docs/abi.md) lists every call and the rules they share,
[docs/runtime.md](docs/runtime.md) explains the behaviour, and
[docs/architecture.md](docs/architecture.md) the structure and limitations.

### Invariants

1. Publications are immutable, generation-ordered and expiring, and fail closed
   for absent, stale, replayed, invalid or pressured samples.
2. Every run holds one exclusive ticket. Revocation stops new tickets and never
   blocks the retirement of outstanding ones.
3. Contraction, also to zero, keeps contexts, accepted tasks, messages and
   memory. Nothing is evicted.
4. Contexts, worker threads, lanes and batch width are independent. No context
   owns a thread.
5. Every queue is bounded, `submit` never blocks, and each accepted task
   finishes exactly once.
6. No AIOS lock is held during a callback. Prohibited or idle workers sleep.
7. References and messages have one owner at a time, handles are never reused,
   and retiring a context gives back all it had.
8. No logging, persistence, swap or reboot operations. No host-wide OOM
   prevention is claimed.

## Status

**Not production qualified.** See [docs/qualification.md](docs/qualification.md)
for what was verified where. Not covered: parity with the historical unpublished
sources, any external application, accelerators, macOS for the current sources, and
memory limits beyond the runtime's own.

## Licensing

No project license is selected in this scaffold; choose and add one before publishing if you want to grant redistribution permissions.
