# AIOS substrate architecture

## Boundaries

- **FMS**: resource sampling adapters, freshness determination and conservative entitlement publication. This repository's initial governor accepts normalized samples; real host collectors and their quality/freshness policies are not yet imported.
- **C/RS**: exclusive acquisition/retirement of a bounded batch under a monotonic entitlement. It is not a second OODA scheduler.
- **Drone registry**: logical identities and private state lifecycle; no cloning weights or CGC nodes.
- **Elpis**: full model and session state, exact batching, cognitive dependency graph, HARP evidence, ERSA/APRA, Sophontic geometry, CGC and decoding. TBCC influences swarm time; no mandatory global per-byte barrier.
- **Platform**: host clock/mutex/telemetry (Linux, macOS, future platforms). No platform-specific source in core.

## Data flow


typed host telemetry -> normalized resource sample -> FMS governor (single publisher)
-> immutable generation/expiry entitlement -> C/RS authority (one active ticket)
-> Elpis runtime executes ready compatible batch -> ticket retirement -> next batch.

The `src/core` layer is intentionally free of host clock and thread calls: callers pass monotonic timestamps and injected mutex operations. The POSIX adapter is one possible implementation. A zero-entitlement publication revokes **future** work; in-flight work must retire its original ticket even after revocation. Lane count is capacity for concurrently executing jobs; batch width is compatible operations dispatched in one owned job. These are independent dimensions.

## Current limitations and deliberate integration gates

- `aios_governor_evaluate` accepts a normalized sample and tracks only a simple repeated-fresh hysteresis counter. It does not duplicate the qualified Darwin FMS tracker, VM-pressure reclaim heuristic, or fully qualified D0E3 response. Those need provenance-pinned migration and matched test parity.
- Admission is currently a bounded registry with capacity limits. `aios_registry_admit` is **not yet atomically coupled** to the governor's memory or resident ceiling. The calling runtime must enforce the same entitlement while the S2 integration work closes this gap.
- This foundation does not own actual workers, GPU lanes, memory allocation or Elpis session objects.
- `aios_authority_close` marks closing even while a ticket remains outstanding. The ticket may retire, after which a quiescent caller can destroy the authority. Never call destroy concurrently with a live user.
- A stale monotonic timestamp sampled before another thread acquires the lock may be rejected rather than retried; this is intentionally fail-closed, and callers should use a fresh monotonic timestamp for a new acquisition attempt.
- Memory ceilings and samples are bookkeeping, not a physical allocation fence. Host-wide memory guarantees require platform-specific evidence and limits.

## Portability rules for contributors

Every source in `include/aios` and `src/core` must compile as ISO C11 with both AppleClang and GCC/Clang, using only standard C headers plus AIOS public headers. A Linux collector may use `/proc`, PSI, cgroups; a Darwin collector may use Mach and sysctl. Each stays in `src/platform/<target>` and produces the same normalized sample. Neither host-specific backend may alter the core ABI. CPU-only reference execution is mandatory; Metal/CUDA/MPS are optional acceleration adapters, not architecture authorities.

## Migration plan from qualified private evidence

1. Pin the original R1E1A/B/C source and receipt digests. Source names alone are not authority.
2. Compare algorithms and interfaces from the original FMS (host/freshness/governor/pressure), C/RS authority and binding against this portable foundation. Migrate one module at a time behind platform-neutral interfaces.
3. Run inherited deterministic matrices on Darwin and Linux, preserving counts, semantics and exact ticket life cycles. Change expected outputs only with explicit documented explanation.
4. Add real host Linux backend (proc/PSI/cgroups v2 where present) and macOS backend in isolated platform directories. Record evidence for cases where a signal is absent. Never fabricate data.
5. Integrate with `Elpis_DEV` PyTorch code by API, preserving independent drone sessions, identical immutable parameter identities, isolated mutable state and exact byte trajectory comparisons.
6. Add robust rollback on failed publications, native admission, work-lane reuse, deadlines and bounded deferred work. Test exceptions/cancellation, recovery, controller races and shutdown.
7. Accept full-portability and production gates only with actual cross-platform CI, ASan/UBSan, trained model tests and resource-accounting evidence.
