# AIOS — portable cognitive execution substrate

AIOS is a portable C11 resource-governance and execution substrate for independently evolving Elpis drone sessions. This repository holds an **executable, tested platform-independent foundation**; historical Darwin-only FMS/C/RS source and trained Elpis checkpoints are **not** silently included or declared portable.

A **drone** is a complete Elpis cognitive session with private mutable state. Trained model parameters and immutable assets can be shared. CGC is a component, not a drone. The Elpis runtime owns cognitive dependency scheduling, exact batching, and state updates. AIOS owns bounded lifecycle admission and native execution authorization. TBCC may coordinate temporal evolution without a mandatory per-byte global barrier.

## Build and run

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

Targets GCC and Clang on Linux and AppleClang on macOS. Linux is verified; macOS
is not yet (see [docs/qualification.md](docs/qualification.md)). No GPU runtime
and no Python are needed.

## Design

- `include/aios/api.h` — C/RS: publication, exclusive tickets, drone registry, entitled admission.
- `include/aios/fms.h` — FMS: resource policy and the single-publisher controller.
- `include/aios/host.h` — optional host telemetry interface.
- `src/core/` — the portable core. No OS headers, threads, clocks or file access.
- `src/platform/posix/` — mutex and monotonic clock for macOS and Linux.
- `src/platform/linux/`, `src/platform/darwin/` — host collectors ([differences](docs/platforms.md)).
- `src/integration/elpis/`, `src/bindings/python/` — reserved; nothing there yet.
- `tests/`, `qualification/` — synthetic qualification and receipts.

Minimal flow: create an authority and a registry, `aios_registry_bind`, create an
FMS, then per sample `aios_fms_tick`; admit with `aios_registry_admit_entitled`
and execute between `aios_authority_acquire` and `aios_authority_retire`.

### Invariants

1. The core reads no clock or host state. Timestamps and samples come from the caller.
2. Publications are immutable, generation-ordered, expiring, and fail closed for
   absent, stale, replayed, invalid or pressured samples.
3. One outstanding ticket per authority. Revocation never blocks its retirement.
   Batch width is not a lane count.
4. Admission owns drone identities and private-state accounting, never model weights.
   Contraction preserves residents and pending work.
5. C/RS grants execution at a boundary; it does not replace the Elpis dependency scheduler.
6. No logging, persistence, swap or reboot operations. No host-wide OOM prevention is claimed.

## Qualification boundaries

This is **not production qualified**. The tests use synthetic resource samples,
apart from a smoke test of the live collector. Not covered: parity with the
historical Darwin FMS and C/RS artifacts, Elpis model execution or trajectories,
worker lanes, accelerators and physical memory enforcement. The
[architecture](docs/architecture.md) lists the current limitations.

## Licensing

No project license is selected in this scaffold; choose and add one before publishing if you want to grant redistribution permissions.
