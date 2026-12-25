# Asynchronous execution

`aios/async.h` adds bounded completions to an existing pool. It has no threads and
no entitlement of its own; every request runs as a pool task under a ticket.

## Choosing a mode

| Mode | Call | Use when | Overhead here (p50) |
|------|------|----------|--------------------|
| Immediate | `aios_pool_execute` | The caller can do the work itself | 0.2 µs |
| Queued, with completion | `aios_async_submit` | The caller goes on and collects later | 0.11 µs to submit, 0.2 µs to dispatch when busy |
| Grouped | `aios_async_submit_group` | Many compatible requests at once | 0.08 µs per request |
| Fire and forget | `aios_pool_submit` | `done` or nothing is enough | 0.06–0.08 µs to submit |

Waking a sleeping worker costs about 13 µs and waking the consumer about the
same; both are the operating system's. `aios_pool_set_spin` lets one worker look
for work for a bounded time after each run, which cut the first to about 1.3 µs
when requests followed each other directly. It is off by default. It never runs
while no lane is open.

`aios_async_set_spin` is the same for the thread that takes completions, and matters
as much: without it a worker wakes the application after every callback, and with
callbacks of a few microseconds both spend their time on that. One application
thread that submitted the next step for each completion got 90,000 steps/s through one
lane without it and 275,000 with it; from the end of a callback to the application
took 1.1 µs instead of 13. An instance sets both from `execution.spin_us`
([integration-performance.md](integration-performance.md)).

Persistent execution is what the pool always does: its workers live as long as it
does, and are independent of the number of contexts.

## Lifetime of a request

1. **Accepted.** `user` now belongs to the request. A refusal leaves it with the
   caller, and names why: `AIOS_BUSY` for a full service or pool, `AIOS_REFUSED`
   for a closed one.
2. **Waiting**, if it names other requests in `after`. Then queued, possibly held
   behind an ordered request of its context.
3. **Running**, or deferred. A deferred request holds neither a worker nor a lane.
   `max_attempts` bounds its retries.
4. **Completed**, once, as success, failure or cancellation. The lane, the
   scratch, the pool's place and the context are already released, so the
   consumer may submit again or retire the context at once.
5. **Taken.** `user` is back with the application, and the request's place is free.

A request holds its place until it is taken. A consumer that stops therefore stops
the producers, at a depth fixed when the service was created.

## Order

- Unordered requests are independent. One that is deferred or slow delays nobody.
- Ordered requests of one context run one at a time, and their completions arrive
  in that order. Cancelled ones arrive at once.
- `after` orders requests across contexts, up to four each. The outcome of a
  prerequisite does not matter, only that it is over; the callback decides what a
  failure means. Only requests already submitted can be named, so no cycle can
  arise.

There is no barrier and no epoch. `after` costs one of the pool's deferrable
places while it waits.

## Waiting

`aios_async_take` and `aios_async_wait` block with a time limit, or not at all.
`notify` fires when the queue of completions stops being empty, once, however many
follow; the usual reaction is to write to an event descriptor and take until
`AIOS_BUSY`. For a wait on several services, give each the same `notify`.

## Shutdown

`close(DRAIN)` or `close(CANCEL)`, then take until `AIOS_REFUSED`, then `destroy`,
then the pool. Capacity may be zero throughout with CANCEL.

## Not provided

Priorities, deadlines, retries after failure, and dependency graphs beyond `after`
belong to the application.
