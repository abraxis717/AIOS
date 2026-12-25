# What the boundary costs

Measured by the [external fixture](integration-qualification.md), which was built against the installed library, on the
machine of [S8's measurements](optimization/README.md#method): a virtual machine with 4 processors. Every figure is
the median of three runs; all runs are in `qualification/s9_integration_receipt.json`. They are results of one machine
and no promise for another one. An earlier receipt of the same day, for the same sources of the library and before
a restart of the machine, had medians 6 to 25 % lower and p95 down to 39 % of these: so much differs without any change of
the code. These are the later ones.

## In the process

Callbacks take about 0.3 µs here and are not part of the figures, except in *all of it* and in the last two rows, where
they take about 0.15 ms to have something to interrupt.

| | p50 | p95 | p99 |
|---|---:|---:|---:|
| A call that looks something up by its handle | 34 ns | 43 ns | 52 ns |
| Taking and giving back a reference to shared data | 26 ns | 28 ns | 43 ns |
| Registering memory of the application (`aios_resource_adopt`) | 36 ns | 46 ns | 56 ns |
| Withdrawing it | 27 ns | 39 ns | 50 ns |
| Submitting a request while others follow | 591 ns | 974 ns | 1.3 µs |
| — until its callback begins | 1.4 µs | 1.9 µs | 3.1 µs |
| — from the end of the callback until the application has the completion | 1.1 µs | 1.4 µs | 3.6 µs |
| — all of it | 2.5 µs | 3.0 µs | 7.5 µs |
| Submitting 64 requests in a group | 17.2 µs | 31.0 µs | 52.2 µs |
| A request every 0.3 ms: submission | 16.5 µs | 29.0 µs | 44.7 µs |
| — until its callback begins | 89.4 µs | 170.7 µs | 228.7 µs |
| — all of it | 139.3 µs | 249.1 µs | 326.6 µs |
| Capacity withdrawn → the last callback has ended | 198.3 µs | 357.0 µs | 649.2 µs |
| Capacity granted → the first callback has ended | 505.3 µs | 807.6 µs | 2.42 ms |

* *Now and then* is the price of sleeping: the operating system wakes a worker and then the application, 45 to 90 µs each
  here. Nobody looks for work that comes so rarely ([runtime.md](runtime.md#waiting-for-work)).
* Withdrawal and grant include the control service's thread being woken, one evaluation by the FMS, and callbacks that finish.
  They were triggered with `aios_control_poke`; without it a change is noticed with the next look at the host
  ([governance](optimization/governance.md)).

## Contexts against lanes

One application thread submits the next step of a context whenever the last one is complete, for 0.1 s per
combination. A step takes 3 µs, and every context always has one to do. Steps per second:

| Contexts | 1 lane | 2 lanes | 4 lanes | 8 lanes | Fairness, worst | Resident with 8 lanes |
|---:|---:|---:|---:|---:|---:|---:|
| 1 | 158,425 | 136,038 | 118,445 | 120,625 | 1.0000 | 3,812 KiB |
| 8 | 232,189 | 258,608 | 160,103 | 96,734 | 0.9691 | 3,836 KiB |
| 32 | 232,739 | 219,604 | 242,052 | 213,816 | 0.9986 | 3,848 KiB |
| 128 | 201,269 | 229,682 | 249,596 | 287,179 | 0.9998 | 3,884 KiB |
| 256 | 227,000 | 226,924 | 271,764 | 330,601 | 0.9999 | 3,956 KiB |
| 512 | 204,425 | 232,659 | 252,075 | 340,008 | 0.9999 | 4,812 KiB |
| 1,024 | 218,144 | 234,498 | 263,824 | 354,043 | 0.9995 | 6,524 KiB |

On one lane the steps themselves are the limit. With more lanes it is the one thread of the application, which takes
every completion, compares it and submits the next step; longer steps, or completions taken by several threads, use the lanes
better ([scalability](optimization/scalability.md) has the runtime without such a consumer). One context cannot use a second lane, because its steps follow each other. Eight lanes on four
processors show that nothing breaks, not that it is faster. Fairness is Jain's index over the steps of the contexts: 1 is
equal shares.

## Shared data

One table of 16 MiB, registered once, read by all:

| Contexts | Resident, whole process | Private states, together | Growth per admitted context |
|---:|---:|---:|---:|
| 1 | 17,264 KiB | 208 B | 12,288 B |
| 8 | 17,418 KiB | 1,664 B | 512 B |
| 32 | 17,450 KiB | 6,656 B | 256 B |
| 128 | 17,778 KiB | 26,624 B | 256 B |
| 256 | 18,114 KiB | 53,248 B | 336 B |
| 512 | 18,978 KiB | 106,496 B | 336 B |
| 1,024 | 20,727 KiB | 212,992 B | 336 B |

Pages are 4 KiB, so the figures for few contexts say little. *Growth* is what admission, state and reference added to the resident memory of a runtime opened for that many.
Its reserves for them (tables, places for requests and completions) come before, about 3 KiB for each. A second copy of the table
would have shown as 16,384 KiB; there is none at any number of contexts.

## Another process

The same fixture as service in another process, over a Unix socket. There and back, with the message returned as the answer:

| | p50 | p95 | p99 |
|---|---:|---:|---:|
| 64 B | 34.7 µs | 95.4 µs | 220.3 µs |
| 4 KiB | 39.5 µs | 150.6 µs | 291.5 µs |
| 64 KiB | 90.5 µs | 221.9 µs | 379.7 µs |

| Eight calls at once | Calls per second | Each way |
|---|---:|---:|
| 64 B | 30,614 | 2 MB/s |
| 4 KiB | 21,284 | 87 MB/s |
| 64 KiB | 15,154 | 993 MB/s |

Most of a small call is two processes waking each other. Copying 64 KiB four times (into the socket and out of it, twice)
adds about 50 µs. Memory shared between the processes would save that part and none of the other. No application here
is limited by it, so it stays out until one is ([why that is not free](local-services.md#not-included)).

## Compared with S8

`benchmarks/bench.c`, compiled once, on the library of S8 (`f3156b9`) and on this one, ten rounds in random order
([method](optimization/README.md#method)). Of 170 metrics that are judged, 44 were proven unchanged within 5 %, 1 improved
(submission of a request with completion, p99 372 → 311 ns), 123 differ by less than this machine can tell, and 2 were
flagged as worse:

* *Processor time of an idle pool at zero lanes*: 0.1 → 0.3 ‰, that is 0.15 ms in half a second. Repeated: 0.2 and
  0.2.
* *p95 and p99 of `aios_pool_submit`*, × 1.13 for p99, and × 1.34 for p95 when it was repeated. Measured again with 40 rounds in
  random order: mean × 0.99 [0.96–1.04], p95 × 1.01 [0.89–1.11], p99 × 0.99 [0.96–1.03]. No slowdown is
  established, and one of up to about a tenth in p95 is not excluded either. How far this machine can be trusted here:
  two copies of the same library file, byte for byte equal, differed by 8 ns in the mean (110 and 101).

What S9 made faster on purpose. A new instance with the default profile, five times each on both libraries:

| | S8 | S9 |
|---|---:|---:|
| From opening an instance to its first callback | 2.00 s | 0.76 s |
| — from admitting the first context | 1.00 s | 0.13 s |

It asks the host again as soon as the host can answer, and does not wait for the next sample when the first context comes.

`aios_async_set_spin` is new: the thread that takes completions looks for a moment before it sleeps, as workers have done since
S8. Measured by the fixture on the library of S9, off and on:

| | Off | On |
|---|---:|---:|
| Steps per second through one lane, one application thread | 90,000 | 201,269 |
| End of a callback until the application has the completion | 13 µs | 1.1 µs |

It is off unless asked for. An instance sets it from `execution.spin_us`, like that of its workers; 0 turns both off.

## For a long time

301 seconds of [`soak`](integration-qualification.md#stages): 207 rounds with a stop after each, 13,615,683 steps of the
runtime that lives on, 774,669 of its requests cancelled, 24,607 contexts replaced. In all runs of the receipt together
41,594,367 requests were accepted: 40,699,057 completed, 1,862 failed as they were meant to, 893,448 were cancelled, none is
missing and none came twice. Resident memory grew by 32 KiB from the 12th round to the last.
