# AIOS — portable cognitive execution substrate

AIOS is a portable C11 resource-governance and execution substrate for independently evolving Elpis drone sessions. This repository starts with an **executable, tested platform-independent foundation**; historical Darwin-only FMS/C/RS source and trained Elpis checkpoints are **not** silently included or declared portable.

A **drone** is a complete Elpis cognitive session with private mutable state. Trained model parameters and immutable assets can be shared. CGC is a component, not a drone. The Elpis runtime owns cognitive dependency scheduling, exact batching, and state updates. AIOS owns bounded lifecycle admission and native execution authorization. TBCC may coordinate temporal evolution without a mandatory per-byte global barrier.

## Build and run

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

This works with clang/AppleClang/GCC on macOS and Linux using a POSIX platform adapter. **The core headers and implementation contain no OS-dependent headers or calls.** The POSIX adapter uses pthreads and CLOCK_MONOTONIC; there are no Darwin-specific headers or frameworks. No GPU runtime is required.

## Design

- `include/aios/` — public, versioned C11 API, opaque authority and registry handles.
- `src/core/` — deterministic governor, exclusive ticket authority, bounded drone registry.
- `src/platform/posix/` — injectable host mutex and monotonic clock implementation for macOS and Linux.
- `src/platform/linux/`, `src/platform/darwin/` — reserved for *optional* verified native telemetry adapters (none currently imported).
- `src/integration/elpis/` — reserved for Elpis cognitive/runtime adapter; no weights or model copies.
- `src/bindings/python/` — reserved for future Python wrappers; native ABI first.
- `tests/` — synthetic resource and lifecycle qualification; no trained model execution.
- `qualification/` — manifest and structured SEND BACK requirements.

### Invariants

1. No platform headers, filesystem I/O, host telemetry or clock calls inside core authorization. All timestamps and resource samples are supplied at the boundary.
2. Entitlement publications are immutable, generation-ordered, expire at an explicit monotonic deadline and fail closed for absent, stale, invalid or critical samples.
3. Exactly one outstanding ticket is allowed per authority. Revocation does not invalidate retirement of an already granted ticket. A batch width is **not** a worker-lane count.
4. Admission owns bounded drone identities and **private** mutable state accounting, not copies of shared model weights. Retire refuses a busy drone.
5. A ready compatible batch is granted at an actual execution boundary; C/RS must not replace the Elpis dependency scheduler.
6. No routine logging, disk persistence or autonomous checkpointing, no hidden swaps or reboot operations. No host-wide OOM prevention is claimed.
7. Capacity, arithmetic, ticket, generation, timestamp and stale-handle failures have explicit return codes; source lineage must be verified before historical code migration.

## Qualification boundaries

This initial version qualifies only the included synthetic tests on the platform where they are run. It does **not** yet qualify Linux PSI/cgroups, Darwin VM pressure, model execution, concurrent revocation in Elpis, physical memory accounting, worker threads, portability of the pre-existing R1E1A/B/C artifacts, or production readiness. See [docs/architecture.md](docs/architecture.md) and [docs/claude-handoff.md](docs/claude-handoff.md).

## Licensing

No project license is selected in this scaffold; choose and add one before publishing if you want to grant redistribution permissions.
