# AIOS architecture

The worker pool, ledger and graduated pressure policy are described in
[runtime.md](runtime.md).

## Boundaries

- **FMS**: freshness determination and conservative entitlement publication from normalized samples. Host collectors are separate platform adapters.
- **C/RS**: bounded admission and acquisition/retirement of execution lanes under a monotonic entitlement, one exclusive ticket per lane. It does not order application work.
- **Worker pool**: persistent threads that run application callbacks, each run under a C/RS ticket. It holds no entitlement of its own.
- **Ledger**: transactional accounting of memory by ownership class. The FMS reads it.
- **Drone registry**: logical identities and private state lifecycle; no cloning weights or CGC nodes.
- **Elpis**: full model and session state, exact batching, cognitive dependency graph, HARP evidence, ERSA/APRA, Sophontic geometry, CGC and decoding. TBCC influences swarm time; no mandatory global per-byte barrier.
- **Platform**: host clock/mutex/telemetry (Linux, macOS, future platforms). No platform-specific source in core.

## Data flow

```
typed host telemetry -> normalized resource sample
  -> FMS policy (freshness, classification, headroom, hysteresis)
  -> FMS controller: sole publisher, transactional
  -> C/RS authority: generation/expiry-ordered entitlement
       -> registry admission (resident contexts, called drones)
       -> worker pool: one ticket per lane -> application callback -> retire
          (or the application acquires and retires tickets itself)
```

The `src/core` layer makes no host clock or thread calls of its own: callers pass
monotonic timestamps, and mutexes, threads, condition variables and the pool's
clock are injected operations.

## Publication kinds

| permitted | drain | meaning |
|-----------|-------|---------|
| 1 | 0 | execution, and admission up to `resident_ceiling` |
| 0 | 0 | admission only: host is healthy and no resident drone needs a lane |
| 0 | 1 | contraction: no admission, no new execution |

Contraction never evicts a drone, clears its busy mark or blocks retirement of
it or of an outstanding ticket. Lane count bounds concurrently executing jobs;
batch width is compatible operations in one job; resident count is logical
drones. The three are independent.

## Ownership, locking and lifetime

- One authority has at most one publisher (FMS), one bound registry, one ledger
  and one pool.
- The authority's mutex makes publication, admission and ticket transitions
  linearizable. Lock order is authority, registry, ledger, pool. No lock is held
  while a callback runs.
- An FMS tick evaluates a copy of the policy and commits it only if the
  authority accepts the publication. Evaluation is bounded arithmetic with no
  allocation, I/O or clock read; it runs under the authority lock.
- Destroy order: pool, FMS, registry and ledger, authority. Each refuses (`AIOS_BUSY`) while
  something still depends on it. `close` stops new grants and admissions first.

## FMS policy

- A sample is usable while `now < min(valid_until, timestamp + max_sample_age)`
  and only if newer than every earlier measured sample.
- Severity is the worst of the collector's signal and the configured
  available-byte floors. Only NORMAL is healthy.
- Recovery needs `recovery_samples` consecutive healthy samples; a lapse between
  them restarts the count. Contraction is immediate.
- One lane's scratch is held back from resident drones.
- Headroom measured before the latest admission cannot raise the ceiling.

## Current limitations and deliberate gates

- Parity with the historical Darwin FMS and C/RS artifacts is **not** claimed:
  their sources and digests are not in this repository.
- Memory ceilings are accounting, not a physical allocation fence. Without a
  ledger the policy assumes an admitted context's state is materialised before
  later samples are measured. With one, memory promised but not committed is
  held back.
- The library owns no application state and no accelerator lanes.
- An absurdly large caller timestamp makes later operations fail closed.
- While residents exceed the budget, no lane is granted until headroom returns
  or the runtime retires drones. AIOS never evicts them itself.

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
