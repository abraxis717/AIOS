# What the boundary costs

Measured by the [external fixture](integration-qualification.md), which was built against the installed library, on the
machine of [S8's measurements](optimization/README.md#method): a virtual machine with 4 processors. Every figure is
the median of three runs; all runs are in `qualification/s9_integration_receipt.json`. They are results of one machine
and no promise for another one.

## In the process

Callbacks take about 0.3 µs here and are not part of the figures, except in *all of it* and in the last two rows, where
they take about 0.15 ms to have something to interrupt.

| | p50 | p95 | p99 |
|---|---:|---:|---:|
| A call that looks something up by its handle | 33 ns | 44 ns | 49 ns |
| Taking and giving back a reference to shared data | 26 ns | 28 ns | 34 ns |
| Registering memory of the application (`aios_resource_adopt`) | 37 ns | 51 ns | 56 ns |
| Withdrawing it | 28 ns | 45 ns | 47 ns |
| Submitting a request while others follow | 524 ns | 985 ns | 1.4 µs |
| — until its callback begins | 1.2 µs | 1.9 µs | 2.6 µs |
| — from the end of the callback until the application has the completion | 1.1 µs | 1.4 µs | 2.7 µs |
| — all of it | 2.4 µs | 3.1 µs | 7.3 µs |
| Submitting 64 requests in a group | 16.1 µs | 25.7 µs | 44.9 µs |
| A request every 0.3 ms: submission | 14.9 µs | 25.1 µs | 39.8 µs |
| — until its callback begins | 77.2 µs | 153.5 µs | 208.4 µs |
| — all of it | 125.1 µs | 215.4 µs | 293.6 µs |
| Capacity withdrawn → the last callback has ended | 181.0 µs | 329.8 µs | 381.1 µs |
| Capacity granted → the first callback has ended | 477.1 µs | 681.2 µs | 890.6 µs |

* *Now and then* is the price of sleeping: the operating system wakes a worker and then the application, 40 to 80 µs each
  here. Nobody looks for work that comes so rarely ([runtime.md](runtime.md#waiting-for-work)).
* Withdrawal and grant include the control service's thread being woken, one evaluation by the FMS, and callbacks that finish.
  They were triggered with `aios_control_poke`; without it a change is noticed with the next look at the host
  ([governance](optimization/governance.md)).

## Contexts against lanes

One application thread submits the next step of a context whenever the last one is complete, for 0.1 s per
combination. A step takes 3 µs, and every context always has one to do. Steps per second:

| Contexts | 1 lane | 2 lanes | 4 lanes | 8 lanes | Fairness, worst | Resident with 8 lanes |
|---:|---:|---:|---:|---:|---:|---:|
| 1 | 148,198 | 143,346 | 130,644 | 135,194 | 1.0000 | 3,914 KiB |
| 8 | 230,415 | 295,008 | 189,128 | 106,220 | 0.9570 | 3,938 KiB |
| 32 | 272,676 | 244,177 | 266,413 | 214,942 | 0.9987 | 3,950 KiB |
| 128 | 224,953 | 220,834 | 278,357 | 326,751 | 0.9998 | 3,994 KiB |
| 256 | 259,135 | 242,580 | 277,352 | 371,481 | 0.9999 | 4,070 KiB |
| 512 | 229,963 | 259,469 | 287,294 | 365,193 | 0.9999 | 4,926 KiB |
| 1,024 | 219,864 | 281,551 | 285,854 | 366,600 | 0.9995 | 6,634 KiB |

On one lane the steps themselves are the limit. With more lanes it is the one thread of the application, which takes
every completion, compares it and submits the next step; longer steps, or completions taken by several threads, use the lanes
better ([scalability](optimization/scalability.md) has the runtime without such a consumer). One context cannot use a second lane, because its steps follow each other. Eight lanes on four
processors show that nothing breaks, not that it is faster. Fairness is Jain's index over the steps of the contexts: 1 is
equal shares.

## Shared data

One table of 16 MiB, registered once, read by all:

| Contexts | Resident, whole process | Private states, together | Growth per admitted context |
|---:|---:|---:|---:|
| 1 | 17,390 KiB | 208 B | 12,288 B |
| 8 | 17,544 KiB | 1,664 B | 512 B |
| 32 | 17,576 KiB | 6,656 B | 256 B |
| 128 | 17,912 KiB | 26,624 B | 256 B |
| 256 | 18,244 KiB | 53,248 B | 352 B |
| 512 | 19,116 KiB | 106,496 B | 360 B |
| 1,024 | 20,876 KiB | 212,992 B | 340 B |

Pages are 4 KiB, so the figures for few contexts say little. *Growth* is what admission, state and reference added to the resident memory of a runtime opened for that many.
Its reserves for them (tables, places for requests and completions) come before, about 3 KiB for each. A second copy of the table
would have shown as 16,384 KiB; there is none at any number of contexts.

## Another process

The same fixture as service in another process, over a Unix socket. There and back, with the message returned as the answer:

| | p50 | p95 | p99 |
|---|---:|---:|---:|
| 64 B | 32.9 µs | 99.6 µs | 206.3 µs |
| 4 KiB | 36.9 µs | 113.3 µs | 266.3 µs |
| 64 KiB | 83.8 µs | 175.9 µs | 330.8 µs |

| Eight calls at once | Calls per second | Each way |
|---|---:|---:|
| 64 B | 30,568 | 2 MB/s |
| 4 KiB | 23,102 | 95 MB/s |
| 64 KiB | 16,628 | 1,090 MB/s |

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
| Steps per second through one lane, one application thread | 90,000 | 224,953 |
| End of a callback until the application has the completion | 13 µs | 1.1 µs |

It is off unless asked for. An instance sets it from `execution.spin_us`, like that of its workers; 0 turns both off.

## For a long time

41 seconds of [`soak`](integration-qualification.md#stages): 28 rounds with a stop after each, 1,896,440 steps of the
runtime that lives on, 106,600 of its requests cancelled, 3,368 contexts replaced. In all runs of the receipt together
8,022,010 requests were accepted: 7,797,640 completed, 392 failed as they were meant to, 223,978 were cancelled, none is
missing and none came twice. Resident memory grew by 0 KiB from the 12th round to the last.
