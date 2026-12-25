# Authorization, dispatch, parking

What each call does is in [../runtime.md](../runtime.md). All figures: one benchmark program compiled
against the headers of S7, run alternately on both libraries ([method](README.md#method)).

## Result

| | S7: p50 / p95 / p99 ns | S8 | p50 | Verdict |
|---|---:|---:|---:|---|
| Authorize (claim) | 52.0 / 63.0 / 160 | 53.5 / 64.0 / 158 | +8 % | INCONCLUSIVE |
| Give back | 41.5 / 52.5 / 57.5 | 44.5 / 54.5 / 58.5 | +14 % | INCONCLUSIVE |
| Execute directly (`sync`) | 220 / 269 / 412 | 215 / 267 / 413 | +1 % | INCONCLUSIVE |
| Submit a task | 93.5 / 150 / 279 | 97.0 / 148 / 285 | +2 % | INCONCLUSIVE |
| Submit to run, one lane, queue full | 198 / 368 / 506 | 188 / 346 / 454 | -6 % | INCONCLUSIVE |
| Submit a group of 64 | 3,236 / 4,154 / 7,868 | 1,942 / 2,612 / 3,663 | -41 % | IMPROVED |
| Wake a sleeping worker | 44,633 / 80,388 / 152,854 | 46,087 / 87,816 / 158,726 | +1 % | INCONCLUSIVE |
| — spinning one | 1,382 / 2,074 / 7,556 | 1,600 / 2,117 / 6,588 | +15 % | REGRESSED |
| — after a while without work | 79,102 / 143,561 / 208,973 | 77,068 / 142,369 / 209,837 | -3 % | INCONCLUSIVE |
| Asynchronous: submit | 140 / 246 / 350 | 140 / 252 / 366 | +1 % | UNCHANGED |
| — take the result | 60.5 / 201 / 284 | 60.0 / 200 / 270 | +2 % | INCONCLUSIVE |
| — there and back | 30,416 / 50,844 / 71,370 | 30,598 / 51,158 / 72,611 | +1 % | UNCHANGED |
| Send a message | 70.0 / 94.0 / 220 | 69.0 / 99.0 / 259 | -3 % | INCONCLUSIVE |
| Receive | 59.0 / 72.5 / 194 | 55.5 / 81.0 / 242 | -3 % | INCONCLUSIVE |
| Publish a version | 70.0 / 106 / 132 | 82.0 / 107 / 143 | +0 % | INCONCLUSIVE |
| Acquire a version | 61.0 / 94.0 / 212 | 70.0 / 104 / 188 | -1 % | INCONCLUSIVE |
| Admit a context beside 1,023 | 725 / 912 / 1,038 | 238 / 270 / 354 | -69 % | IMPROVED |
| Retire a context | 121 / 148 / 248 | 128 / 148 / 217 | +1 % | INCONCLUSIVE |
| Withdraw all lanes: publish | 1,350 / 1,934 / 2,820 | 1,367 / 1,964 / 2,970 | +2 % | INCONCLUSIVE |
| — until nothing runs | 11,366 / 35,580 / 53,458 | 7,496 / 25,777 / 36,801 | -39 % | IMPROVED |
| First run after recovery | 26,448 / 39,450 / 62,547 | 26,494 / 41,776 / 62,500 | -0 % | UNCHANGED |

| Per operation, over a loop | S7 | S8 | | Verdict |
|---|---:|---:|---:|---|
| Claim and give back, one thread | 59.3 ns | 65.6 ns | +4 % | INCONCLUSIVE |
| — four threads | 280 ns | 269 ns | -4 % | INCONCLUSIVE |
| — four threads, CPU | 755 ns | 719 ns | -4 % | INCONCLUSIVE |
| Execute directly, four threads | 658 ns | 671 ns | +3 % | INCONCLUSIVE |
| Tasks, one lane | 163 ns | 153 ns | -8 % | INCONCLUSIVE |
| Tasks, four lanes | 676 ns | 554 ns | -18 % | IMPROVED |
| — CPU | 1,749 ns | 1,583 ns | -11 % | INCONCLUSIVE |
| Tasks of 1 µs, four lanes | 1,418 ns | 974 ns | -35 % | IMPROVED |
| Tasks of 10 µs, four lanes | 2,951 ns | 2,805 ns | -5 % | INCONCLUSIVE |
| Stream of empty tasks, no spinning | 1,426 ns | 1,017 ns | -34 % | IMPROVED |
| — spinning | 1,076 ns | 807 ns | -22 % | IMPROVED |
| Stream of 1 µs, four lanes | 2,098 ns | 1,480 ns | -27 % | IMPROVED |
| Stream of 3 µs, four lanes | 2,393 ns | 1,806 ns | -24 % | IMPROVED |
| Rare work: CPU of one processor | 99.2 ‰ | 59.3 ‰ | -40 % | IMPROVED |
| Versions, four threads | 588 ns | 596 ns | +2 % | INCONCLUSIVE |

Of 170 figures 30 are better, 25 unchanged, 114 inconclusive and 1 worse: `wake_spin.p50_ns` (1,382 → 1,600). All of them, with quartiles and intervals: [measurements.json](measurements.json).

*op*: per operation over a loop, or per task. *CPU*: processor time of the whole process.
The verdict needs a change of 5 % and the interval of the ratio on one side of it.

What became slower is waking a worker that is looking for work, by 0.2 µs, about half of it with E3 and
half with E12. It is what a task pays instead of 45 µs through the kernel.

## What was changed

**E1. Groups.** A group of tasks pinned each context under the registry's lock. Now one hold of
the lock pins all, before anything is accepted; if one fails, all are released.

**E2. Exchanging tickets.** A worker that has finished a run and has more to do gave its ticket back
and claimed a new one: two rounds through the most contended lock. `aios_ticket_exchange` does both
in one. All checks of a claim are made: entitlement, freshness, generation, revocation, capacity.
If the new ticket is refused, the old one is still given back. While a pool is idle no ticket
is outstanding, as before.

Alone it had a price: one thread that submits **empty** tasks one by one while workers take them
(*stream* in the table) was slower than in S7, by a fifth to a half. The workers had become faster than
the thread that feeds them, found the queue empty more often, fell asleep, and had to be woken through
the kernel. Exchanging only with 1 to 256 tasks waiting, or looking for work more often (E3), changed
nothing beyond the noise. E12 did.

**E3. Spinning less in vain.** After a run a worker may look for more work before it sleeps
(`execution.spin_us`, 20 µs by default, 0 turns it off). One worker at a time does so, only while
it is entitled to run, never with zero lanes. New: if looking found nothing, it is skipped the
next time, then the next three times, up to 127; the first find resets this. Rare work pays
almost nothing, dense work keeps its latency.

**E4. A place in the registry.** Admission looked for a free slot from the start. The registry now
remembers below which slot nothing is free. Retirement updates that, which costs about 25 ns.

**E12. Waiting briefly for the pool's mutex.** Submitters and workers hold it for a fraction of a
microsecond, but whoever finds it taken was put to sleep and woken again, which costs tens. A pool
can now be told how to take its mutex (`aios_pool_set_lock`). The POSIX adapter supplies a lock that
tries for up to 500 ns, by the clock, before it sleeps, and an instance uses it. The core still knows
no adapter; a pool made by hand keeps its platform's lock until told otherwise. The step alone, on
otherwise equal code, medians of 9 paired runs:

| | Without | With |
|---|---:|---:|
| Four lanes, tasks of 1 µs, per task | 1276 ns | 1039 ns |
| the same, CPU | 3699 ns | 3408 ns |
| Four lanes, a stream of 3 µs tasks | 2267 ns | 2038 ns |
| Contraction until the lanes are empty | 18.5 µs | 7.1 µs |
| Four lanes, empty tasks, CPU | 1469 ns | 1681 ns |
| Waking a worker that is looking for work | 1520 ns | 1578 ns |

The last two are its price. 250 ns did less for tasks of 1 µs, 1000 ns cost empty tasks more CPU.

## What was tried and not kept

| | Measured | |
|---|---|---|
| E5 adaptive mutexes (glibc) | contended authorization 276 → 413 ns, CPU 748 → 1312 ns; contended allocation better on average, p50 worse | The critical sections are shorter than one failed attempt |
| E6 trying 8, 20, 40 times before sleeping | 689, 1054, 1092 ns | the same, more so |
| E7 mutexes on cache lines of their own | authorization 276 → 299, allocation 1445 → 1399 ns | within the noise |
| E8 waking after unlocking | waking no faster (51 µs), stream 1374 → 1990 ns, switches +31 % | Linux already moves the waiter over |
| E9, E10 limiting how many workers are being woken | four lanes busy after 162 and 238 µs instead of 72 | the aim is the opposite |
| E11 padding the pool's counters | synchronous execution 179 → 193 ns, contended 681 → 625 | gain and loss cancel |
| E13 the brief wait of E12 for every mutex | contended authorization 272 → 418 ns, its CPU 712 → 1297 ns; contended allocation 1503 → 1414 | what the pool gains, the authority loses |

Queues and tables without locks were not built. The locks are held for tens of nanoseconds, and the
contended cost is that of moving a cache line between processors, which lock-free structures pay,
too. What would have to be proved for them (reclamation, order, progress) stands in no
proportion.

## Locks

In this order, the first outermost: async service, exchange, port, directory, authority, registry,
memory, ledger, pool. No lock is held while a callback of the application runs. Authorization
takes one lock and reads neither a file nor the clock of the system more than once; it never
measures the host.

## Idle

With zero entitlement all workers sleep and nothing spins: 0.027 % of one processor (S7: 0.023 %), nearly all of it the program that measures. With lanes granted and nothing to do: 0.016 % (0.015 %).
