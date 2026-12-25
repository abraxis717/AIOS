# Execution runtime

The public contracts are in the headers: `aios/api.h` (lanes and tickets),
`aios/pool.h` (workers and callbacks), `aios/ledger.h` (memory ownership) and
`aios/fms.h` (policy). `examples/minimal_runtime.c` is a complete embedding. This
page says how the parts fit and why.

## Numbers that are independent

| Number | Set by |
|--------|--------|
| Resident contexts | Admission, up to `resident_ceiling` |
| Worker threads | `aios_pool_config.workers`, fixed at creation |
| Running callbacks | `lane_ceiling` and lane capacity, enforced by tickets |
| Batch width of one run | `batch_ceiling`, per ticket |

## One run

1. A worker takes the oldest ready task, releases the pool lock and asks the
   authority for a ticket at the current clock.
2. Refused: the task returns to its place. The pool does not ask again until a
   publication or a retirement could change the answer, so nothing spins.
3. Granted: the worker takes a scratch block, or allocates one through the
   ledger, and calls `run` with no AIOS lock held.
4. `done` is called for a finished task while the lane is still held. Then the
   ticket retires, the context is unpinned and the next ordered task becomes
   ready.

The pool caches the published lane ceiling only to decide whether waking a worker
is worthwhile. The ticket decides whether work runs.

## Capacity changes

| Change | Effect |
|--------|--------|
| Raised | The publication wakes one worker; each claim wakes the next |
| Lowered | Running callbacks finish. No new ticket until fewer are outstanding than the ceiling. Excess idle scratch is freed |
| Zero | The same, down to nothing running and no scratch. Queued, held and deferred tasks and contexts are kept |
| Expired without a publication | The first worker to ask is refused, frees idle scratch and sleeps. A pool with nothing queued keeps its scratch until the next publication or `aios_pool_trim` |

A task whose scratch cannot be allocated keeps its place. It is tried again after
the next publication or completion.

## Bounds

- Ordinary and deferrable tasks have separate capacities, so parked work cannot
  use up the room for ready work. `context_capacity` limits any one context.
- A full capacity is `AIOS_BUSY` from `submit`. Nothing blocks and nothing grows.
- A deferrable task keeps its seat until it finishes, so a resume always succeeds
  and `peak_ready` can exceed `queue_capacity` by the deferrable capacity.
- A task that always yields uses its lane for ever. That is the application's
  error; cancel ends it at its next yield.

## Waiting for work

| Policy | Set by | Cost |
|--------|--------|------|
| Sleep at once | default of a pool | a wake-up through the kernel, about 50 µs on the development host |
| Look for work, then sleep | `aios_pool_set_spin(pool, max_ns)`, at most 1 ms; 20 µs in an instance | a processor for at most `max_ns` after a run |
| Look for completions, then sleep | `aios_async_set_spin(async, max_ns)`, the same | a processor for at most `max_ns` in a wait |

At most one worker of a pool looks, once after each run, without the pool's lock. If it
looks in vain, the next chance is still taken, then every third, seventh, up to one in
127, until work arrives in time again: work that comes too rarely to be waited for costs
next to nothing. Nobody looks while no lane is open, so there is none of it at zero
entitlement.

The pool has one mutex, held for less than a microsecond at a time. `aios_pool_set_lock`
says how it is taken: by the platform's `mutex_lock` (the default of a pool) or by
`aios_posix_lock_briefly`, which tries for up to half a microsecond before it sleeps (what an
instance uses).

A worker that finishes a task and finds the next one waiting exchanges the ticket
instead of retiring one and acquiring another: one visit to the authority, under the
same checks and in the same order. Expiry, a lower ceiling or a drain refuse it, and the
lane is given back as before.

## Shutdown

`close(DRAIN)` keeps running accepted work while entitled; deferred tasks still
need a resume or a cancel. `close(CANCEL)` finishes everything that is not
running and asks running tasks to stop. `destroy` refuses until nothing is
unfinished, so shutdown during contraction is: close with CANCEL, wait, destroy.

If a mutex or condition operation fails, the pool stops for good: every call
returns `AIOS_INTERNAL` and it cannot be destroyed, because a worker may still
refer to it.

## Memory ownership

The S1 accounting multiplied configured estimates by counts. With a ledger bound:

- Private memory names its context, which must be resident and cannot be retired
  while the reservation is open.
- What contexts are expected to need but have not committed is subtracted from
  the measured headroom. So is anything reserved, and anything committed since
  the previous publication, which the sample may not show yet.
- Shared and metadata bytes, and private bytes beyond the estimate, count
  against `memory_cap_bytes`.
- New application reservations need a live, non-draining publication and must fit
  its budget. Commit, rollback and release always work.
- The pool's own scratch and metadata are bounded by the ledger limit only: a
  lane that was granted may allocate the scratch its grant accounted for.

This is accounting. A callback that allocates behind the ledger's back is not
seen, except through the host's measurements.

## Graduated WARNING

S1 revokes everything on the first WARNING. That is still the default. It is
safe, but a brief WARNING stops all work for a full recovery period.

`aios_fms_set_graduated` lets a grant that is still live continue under WARNING
with fewer lanes and no admission. One lane goes at once, then one per `step_ns`
of sample time. The rate depends on time and not on how often the host is
sampled, and flapping between WARNING and NORMAL cannot speed it up. The full
ceiling returns only after the usual consecutive healthy samples. CRITICAL,
missing, stale or replayed evidence and lack of headroom still revoke at once,
and WARNING never starts execution from zero.

`aios_fms_get_demand` tells the application how many bytes would clear the
warning. Freeing them, or retiring a context, is its decision.

One change applies to both policies. When more lanes are running than now fit,
the FMS publishes the lower ceiling instead of revoking. With one lane, which is
all S1 had, the result is identical.
