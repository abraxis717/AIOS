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
| A call that looks something up by its handle | 29 ns | 30 ns | 33 ns |
| Taking and giving back a reference to shared data | 22 ns | 23 ns | 35 ns |
| Registering memory of the application (`aios_resource_adopt`) | 32 ns | 33 ns | 42 ns |
| Withdrawing it | 24 ns | 25 ns | 26 ns |
| Submitting a request while others follow | 458 ns | 621 ns | 777 ns |
| — until its callback begins | 1.0 µs | 1.3 µs | 1.8 µs |
| — from the end of the callback until the application has the completion | 952 ns | 1.3 µs | 1.5 µs |
| — all of it | 2.0 µs | 2.5 µs | 4.7 µs |
| Submitting 64 requests in a group | 15.3 µs | 20.8 µs | 36.3 µs |
| A request every 0.3 ms: submission | 14.0 µs | 25.7 µs | 40.9 µs |
| — until its callback begins | 84.1 µs | 152.4 µs | 192.0 µs |
| — all of it | 130.5 µs | 241.9 µs | 308.5 µs |
| Capacity withdrawn → the last callback has ended | 162.6 µs | 279.9 µs | 628.7 µs |
| Capacity granted → the first callback has ended | 440.3 µs | 643.9 µs | 888.1 µs |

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
| 1 | 175,423 | 163,334 | 159,066 | 165,225 | 1.0000 | 3,828 KiB |
| 8 | 267,823 | 257,137 | 202,858 | 126,918 | 0.9483 | 3,852 KiB |
| 32 | 268,677 | 243,608 | 279,039 | 238,349 | 0.9989 | 3,864 KiB |
| 128 | 241,191 | 260,769 | 320,522 | 354,972 | 0.9998 | 3,900 KiB |
| 256 | 279,148 | 221,275 | 316,679 | 371,886 | 0.9999 | 3,976 KiB |
| 512 | 257,596 | 286,513 | 279,796 | 406,984 | 0.9999 | 4,832 KiB |
| 1,024 | 270,086 | 289,539 | 292,983 | 409,464 | 0.9997 | 6,556 KiB |

On one lane the steps themselves are the limit. With more lanes it is the one thread of the application, which takes
every completion, compares it and submits the next step; longer steps, or completions taken by several threads, use the lanes
better ([scalability](optimization/scalability.md) has the runtime without such a consumer). One context cannot use a second lane, because its steps follow each other. Eight lanes on four
processors show that nothing breaks, not that it is faster. Fairness is Jain's index over the steps of the contexts: 1 is
equal shares.

## Shared data

One table of 16 MiB, registered once, read by all:

| Contexts | Resident, whole process | Private states, together | Growth per admitted context |
|---:|---:|---:|---:|
| 1 | 17,272 KiB | 208 B | 12,288 B |
| 8 | 17,426 KiB | 1,664 B | 512 B |
| 32 | 17,458 KiB | 6,656 B | 256 B |
| 128 | 17,790 KiB | 26,624 B | 256 B |
| 256 | 18,126 KiB | 53,248 B | 352 B |
| 512 | 18,998 KiB | 106,496 B | 360 B |
| 1,024 | 20,762 KiB | 212,992 B | 340 B |

Pages are 4 KiB, so the figures for few contexts say little. *Growth* is what admission, state and reference added to the resident memory of a runtime opened for that many.
Its reserves for them (tables, places for requests and completions) come before, about 3 KiB for each. A second copy of the table
would have shown as 16,384 KiB; there is none at any number of contexts.

## Another process

The same fixture as service in another process, over a Unix socket. There and back, with the message returned as the answer:

| | p50 | p95 | p99 |
|---|---:|---:|---:|
| 64 B | 28.6 µs | 46.6 µs | 87.5 µs |
| 4 KiB | 32.1 µs | 58.6 µs | 148.0 µs |
| 64 KiB | 79.0 µs | 122.8 µs | 217.6 µs |

| Eight calls at once | Calls per second | Each way |
|---|---:|---:|
| 64 B | 36,608 | 2 MB/s |
| 4 KiB | 25,511 | 104 MB/s |
| 64 KiB | 20,864 | 1,367 MB/s |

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
| Steps per second through one lane, one application thread | 90,000 | 241,191 |
| End of a callback until the application has the completion | 13 µs | 952 ns |

It is off unless asked for. An instance sets it from `execution.spin_us`, like that of its workers; 0 turns both off.

## For a long time

303 seconds of [`soak`](integration-qualification.md#stages): 216 rounds with a stop after each, 15,398,773 steps of the
runtime that lives on, 874,379 of its requests cancelled, 27,788 contexts replaced. In all runs of the receipt together
49,975,629 requests were accepted: 48,980,859 completed, 1,911 failed as they were meant to, 992,859 were cancelled, none is
missing and none came twice. Resident memory grew by 0 KiB from the 12th round to the last.
