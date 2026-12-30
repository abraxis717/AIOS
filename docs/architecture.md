# AIOS architecture

How the parts behave: [runtime.md](runtime.md) (workers, pressure policy),
[memory.md](memory.md), [governance.md](governance.md), [async.md](async.md),
[communication.md](communication.md). Every public call: [abi.md](abi.md). For applications:
[external-integration.md](external-integration.md).

## Boundaries

- **FMS**: freshness determination and conservative entitlement publication from normalized samples. Host collectors are separate platform adapters.
- **C/RS**: bounded admission and acquisition/retirement of execution lanes under a monotonic entitlement, one exclusive ticket per lane. It does not order application work.
- **Worker pool**: persistent threads that run application callbacks, each run under a C/RS ticket. It holds no entitlement of its own.
- **Ledger**: transactional accounting of memory by ownership class. The FMS reads it.
- **Arena and directory**: bounded runtime-managed memory. Private blocks belong to one context, shared resources to a reference count. They consume the entitlement and never decide it.
- **Control service**: calls the FMS regularly and follows contractions through. It has no policy of its own.
- **Async service**: bounded completions for pool tasks. No threads, no entitlement.
- **Exchange**: bounded channels and versioned publications between contexts of one process.
- **Local service** (`src/service`, Linux): offers operations of one process to others of the same user. A connection is a context and a call a request, so it has no policy, queue or lane of its own; it adds one thread for the sockets.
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

```
                 control service --sample--> FMS --entitlement--> authority
                        |                                            |
              reclaim request (application)        tickets      admission, budgets
                                                      |              |
  application --request--> async --task--> pool ------+      arena + ledger
       ^                     |               |                       |
       +---- completion -----+        lane scratch            directory --- exchange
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

- One authority has at most one publisher (FMS), one bound registry, one ledger,
  one pool, one arena, one directory, one exchange, one table of workloads and one control service. Several
  async services may share the pool.
- The authority's mutex makes publication, admission and ticket transitions
  linearizable. No lock is held while a callback of the application runs, nor
  during operations of the host on memory.
- Lock order: sessions, async, workloads, devices, exchange, port, directory, authority, registry, memory,
  ledger, pool. The control service takes none of them while holding its own. The pool's
  lock is the innermost: ticket calls that the pool makes happen without it.
- A context has *pins*, for what the application must finish first (running tasks,
  pinned blocks), and *holds*, for what the runtime gives back itself. Retirement
  refuses while there are pins, and then releases the holds.
- An FMS tick evaluates a copy of the policy and commits it only if the
  authority accepts the publication. Evaluation is bounded arithmetic with no
  allocation, I/O or clock read; it runs under the authority lock.
- A [managed workload](managed-workloads.md) is a context whose private memory is in a process
  of its own. Its limit is a reservation in the ledger, what it has in use is drawn from that, and it
  holds one ticket while it has requests. There is no second authority for processes.
- A table of [sessions](sessions.md) has facts and steps, and no say in memory: each step that needs
  some asks the FMS for all of it first (`aios_fms_claim`). It is destroyed before the ledger.
- Destroy order: workloads, control service, async services, pool, FMS, exchange, directory,
  arena, ledger and registry, authority. Each refuses (`AIOS_BUSY`) while something
  still depends on it. `close` stops new grants and admissions first.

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
- The arena enforces its capacity, context budgets and the entitlement for
  memory obtained from the runtime. Memory an application gets elsewhere is seen
  only through host measurements. Without a
  ledger the policy assumes an admitted context's state is materialised before
  later samples are measured. With one, memory promised but not committed is
  held back.
- The library owns no application state and no accelerator lanes.
- Local services copy messages between processes. Memory shared by processes, and an
  entitlement shared by them, are deferred ([why](local-services.md#not-included)).
- Separate instances in one process do not know of each other; `aios_instance_open_shared` is
  for those who want one entitlement ([more](external-integration.md#several-runtimes-in-one-process)).
- Withdrawing an entitlement ends admissions and requests of a managed workload, not its process. The
  kernel limits its memory; whoever wants it to stop computing freezes or ends it.
- Deferred: durable state, moving blocks to undo
  fragmentation, hot replacement of an adapter, NUMA placement, work on accelerators
  ([what exists for it](abi-contracts.md)).
- `state_bytes_per_drone` is a policy estimate. A context counts for the larger of
  the estimate and its actual budget, so set the estimate low when budgets are used.
- Handles protect against mistakes, not against hostile code in the same process.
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
