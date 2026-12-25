# Many contexts on few lanes

`benchmarks/scale.c`: 1, 8, 32, 128, 256, 512 and 1024 contexts on 1, 2, 4 and 8 lanes, a process for
each combination. Every context always has one task waiting; as soon as it is done the next is
submitted, so all of them always want to run. The callback works on 4 KiB of its context's private
memory and reads 256 KiB that all share. Two sizes of it: about 3 µs, which shows the runtime,
and about 50 µs, which shows the lanes.

The machine has **4 processors**. Eight lanes are allowed there and tested, but cannot be twice as fast.

## Memory

The memory of the process (PSS, four lanes) is a straight line: **932 KiB + 4,752 bytes for each context that has run** (R² 0.9998), and 4,096 of those bytes are the context's own state. Tables of the runtime: 14 KiB + 695 bytes for each place. A context that exists and has not run: 51 bytes more. A lane: about 9 KiB of stack and tables, and its working memory. The largest cell, 1,024 contexts on 8 lanes: PSS 5,773 KiB, RSS 7,308 KiB (S7: 5,757, 7,304).

- A context has no thread. 1,024 contexts on 8 lanes need 8 worker threads.
- What the context itself keeps (here 4 KiB) is the application's affair and the larger part.
- An idle context costs its place in the tables, whether it ever runs or not. The tables have
  a fixed size that the application chooses, and are allocated at the start.
- Lanes own the working memory (16 KiB each here): it grows with lanes, not with contexts.

## Throughput, waiting, fairness

| Contexts | Lanes | Runs/s, 3 µs | Runs/s, 50 µs | Fairness | Least | Wait p50 / p99, 50 µs |
|---:|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 314,512 | 20,030 | 1.0000 | 1.000 | 0 µs / 1 µs |
| 1 | 2 | 299,446 | 20,251 | 1.0000 | 1.000 | 0 µs / 1 µs |
| 1 | 4 | 300,417 | 20,382 | 1.0000 | 1.000 | 0 µs / 1 µs |
| 1 | 8 | 299,834 | 20,634 | 1.0000 | 1.000 | 0 µs / 1 µs |
| 8 | 1 | 328,230 | 20,040 | 1.0000 | 1.000 | 328 µs / 410 µs |
| 8 | 2 | 392,111 | 39,407 | 1.0000 | 0.997 | 148 µs / 188 µs |
| 8 | 4 | 488,522 | 69,463 | 0.9995 | 0.975 | 55 µs / 86 µs |
| 8 | 8 | 442,939 | 69,193 | 0.9926 | 0.892 | 1 µs / 35 µs |
| 128 | 1 | 299,021 | 20,037 | 0.9999 | 0.996 | 6.0 ms / 6.8 ms |
| 128 | 2 | 408,304 | 33,829 | 1.0000 | 0.995 | 3.7 ms / 3.8 ms |
| 128 | 4 | 480,953 | 78,141 | 1.0000 | 0.995 | 1.5 ms / 1.8 ms |
| 128 | 8 | 536,012 | 79,384 | 0.9995 | 0.930 | 1.4 ms / 1.8 ms |
| 1,024 | 1 | 281,367 | 20,335 | 0.9998 | 0.966 | 48.2 ms / 50.3 ms |
| 1,024 | 2 | 390,179 | 32,991 | 1.0000 | 0.996 | 30.4 ms / 31.5 ms |
| 1,024 | 4 | 508,385 | 66,999 | 0.9999 | 0.984 | 14.7 ms / 16.8 ms |
| 1,024 | 8 | 511,162 | 71,203 | 0.9998 | 0.954 | 13.6 ms / 16.8 ms |

Median of 3 runs; the other sizes lie between these and are in [measurements.json](measurements.json). Against S7 the rate over all 28 cells is ×1.16 with tasks of 3 µs and ×1.00 with 50 µs. Fairness is at least 0.9995 up to four lanes and 0.9926 with eight (S7: 0.9994, 0.9959).

*Fairness* is Jain's index of the runs of all contexts (1: all the same). *Least* is the
share of the context that ran least, of the mean. *Wait* is the time from submitting to running.

- With tasks of 50 µs the rate follows the lanes up to the processors there are.
- The rate does not depend on the number of contexts: the longest queue costs nothing.
- Waiting grows with contexts divided by lanes, as it must when all want to run at once.
- Every context makes progress in every cell. Unevenness appears with eight lanes on four
  processors, where the operating system decides which worker runs.

## One that wants more than its share

| Contexts | Lanes | Work of context 0 | Its runs | Runs of each other | wait p50 us | p99 us | max us |
|--|--|--|--|--|--|--|--|
| 256 | 4 | x1 | 569 | 569 | 508 | 819 | 3430 |
| 256 | 4 | x16 | 553 | 598 | 475 | 623 | 1071 |
| 256 | 4 | x256 | 248 | 647 | 442 | 623 | 2549 |
| 256 | 4 | x1024 | 85 | 557 | 524 | 623 | 4123 |

A context that does up to 1,024 times the work per run gets a lane as often as others or less often, and
keeps one lane for as long as it takes. The others go on, on the lanes that remain. A callback
that never ends would keep its lane for good: the runtime asks (cancellation, revocation), it
never interrupts.

## Withdrawal

In every cell all lanes are withdrawn at the end: nothing runs any more, no task is lost, and with
new lanes all of them go on. 1,024 contexts on 8 lanes are therefore qualified for this machine.
More contexts have not been tried.
