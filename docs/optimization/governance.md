# From a shortage of memory to fewer lanes

What the parts are and how they are set is in [../governance.md](../governance.md).

## Where the time went

S7 needed up to 409 ms (*historical*, one figure in its receipt) from the moment the system's
free memory fell below the reserve until no lane could run. `benchmarks/governance.c` takes
the way apart. Another process really takes 768 MiB of memory, at a random moment, and gives
it back. The floor lies just below what is available, so the machine never comes under pressure.
An observer that has nothing to do with the runtime notes when the shortage can be read from the
kernel, and when fewer lanes are granted; the time counts from the first to the second.

| Sampling every 100 ms; ms, p50 / max | S7 | S8 |
|---|---:|---:|
| **Visible in the kernel → fewer lanes granted** | 39.85 / 94.33 | 2.13 / 5.15 |
| of it: until the runtime has read it | 39.67 / 93.96 | 1.85 / 4.70 |
| of it: deciding and publishing | 0.23 / 0.40 | 0.14 / 0.43 |
| then: running tasks (1 ms each) have finished | 1.66 / 1.73 | 1.67 / 1.76 |
| then: scratch memory given back | 1.78 / 1.91 | 1.81 / 1.92 |
| Coming back, from when memory is there again | 286.53 / 297.48 | 274.58 / 333.64 |

Medians over three runs of the median and of the maximum of 15 shortages.

In S7 nearly everything is *observation*: the next sample comes when it comes. The rest of
the way never took more than about 4 ms. Therefore:

**G1. Look between samples.** While something is entitled to run, the control service reads only
`MemAvailable` and the memory pressure every 5 ms (`sampling.watch_ms`), which takes
30 to 90 µs. If memory fell below a floor or the pressure rose, it decides at once with
the CPU figures it already has. Looking can only take away, never grant: that needs a whole
sample. Nothing polls without a pause, and nothing on the way to an authorization reads
anything.

**G3. The kernel's own notice.** Where `/proc/pressure/memory` accepts a trigger, the kernel wakes the
service when tasks stall for memory (`sampling.pressure_events`). It is an addition: if
the kernel refuses, the reason is reported, and samples go on as before. No notice is no
evidence of health.

**G2. Rarer samples while nothing runs.** With nothing granted, nothing waiting and nothing
draining the interval grows to 1 s (`sampling.idle_interval_ms`), inside the validity of the
sample.

**G4. Plain reads** of `/proc` instead of stdio.

## What it costs

| Processor time of the control service, of one processor | S7 | S8 |
|---|---:|---:|
| Every 100 ms, nothing runs | 0.252 % | 0.131 % |
| — and memory only 384 MiB above the floor | 0.275 % | 0.334 % |
| — tasks run | 0.243 % | 0.259 % |
| — tasks run, memory 384 MiB above the floor | 0.272 % | 0.373 % |
| Every 500 ms (default), nothing runs | 0.051 % | 0.027 % |
| — tasks run | 0.049 % | 0.045 % |

A whole sample takes 169 µs (S7: 224), a look 28 µs. The nearer the floor, the more often it looks. Then, and while tasks run, it costs more than S7 spent; that buys the first line of the table above.

## Coming back

Recovery needs three good samples in a row and is as slow as before (250 ms at an interval of
100 ms), sometimes one sample slower, since the short reading in between does not count as a good
one. That is meant: going away quickly and coming back slowly keeps the system from swinging.

## Pressure that the kernel itself measures

S7 left this BLOCKED: producing it on the development machine could harm it. Now it happens
inside a virtual machine of 3 GB that is thrown away afterwards (`qemu_test.py --only core_pressure`).
A program is held at `memory.high`, the kernel makes it wait and reports the waiting as
stalls; nothing is made up, and nothing runs out of memory.

| Second | What happens | Kernel: some / full, mean of 10 s | The runtime says | Lanes |
|---:|---|---:|---|---:|
| 79 | before | 0 / 0 % | normal | 2 |
| 85 | a program stalls, another one works | 0 / 0 % | normal | 1 (less processor time free) |
| 86 | | 7.8 / 1.8 % | **warning** | 1 |
| 100 | | 47 / 3.9 % | warning | 1 |
| 109 | nothing else works any more | 32 / 6.1 % | warning | 1 |
| 110 | | 38 / 12 % | **critical** | 0 |
| 131 | | 70 / 46 % | critical | 0 |
| 142 | the program is gone | 31 / 20 % | critical | 0 |
| 152 | | 9.2 / 6.1 % | warning | 0 |
| 174 | | 1.3 / 0.8 % | **normal** | 2 |

The level changed in the first of four snapshots per second that showed the kernel's
new figure. No task failed, the instance closed cleanly. The 40 s until the lanes come back are the
kernel's own mean over ten seconds running out; the runtime does not second-guess it.

This qualifies the path from the kernel's figure to the runtime's decision on Linux in a
virtual machine. How soon a physical computer under real load reaches those figures is another
question, and open. The memory of the *host* is never controlled by the runtime: it withdraws its
own lanes and frees its own pages.

## Found, and left as it is

If other programs keep all processors busy, no lane is granted, for as long as that lasts. That is the
rule since S1: the runtime takes what is left over. On a workstation that compiles something for an
hour, an application then waits for an hour, where the scheduler of Linux would have given it a fair
share. A guaranteed minimum would be a change of policy, not an optimization, and is open for
a decision together with the first real application. Until then: `aios-run --cpus` can hold the
others back, or `nice` them.
