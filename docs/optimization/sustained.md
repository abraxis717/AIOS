# Sustained use

Short tests find what is wrong at once. What grows slowly, or happens once in a million times, needs
a long one. How to run these: [../local-qualification.md](../local-qualification.md#sustained-use).

## What the runtime goes through (`benchmarks/soak.c`)

Several threads own 256 contexts and do at random what an application may do: ordered and free
requests that finish, fail, yield, defer and are cancelled, direct execution, private memory,
shared and adopted resources, messages with and without references, publications, and the end of
a context with all of that still attached. Meanwhile the host seems to run short of memory, to
lose its telemetry, and to recover, while the control service works as always.

Twice a second everything is brought to a stop and counted. Then must hold, to the unit:

| | |
|---|---|
| Requests | accepted = completed + failed + cancelled; each reported once, to the one who asked |
| Order | ordered requests of a context ran in order, one at a time |
| Memory | the ledger = the sum of what everybody holds, class by class; blocks contain what was written |
| Reservations, references | taken = given back + still held |
| Messages, publications | accepted = delivered + discarded + expired + queued; no version is lost or stays |
| Withdrawal | with zero lanes nothing runs, nothing is lost, and it goes on afterwards |
| Threads | created = joined + there |

After ten stops the runtime is taken down, must leave nothing, and a new one is made. The resident
memory of the process may not grow from the first third of the time to the last.

## The desktop (`desktop/tests/soak.py`)

One session on a virtual display. Again and again: Start menu, Metro, programs, foreign windows,
the chat, a changed configuration, now and then a broken one, all windows hidden and shown. After
every tenth round, with everything closed, exactly the processes, windows and connections of the
beginning must be there. With `--runtime` the soak of the runtime runs at the same time (*integrated*).

## What really ran

Only finished runs are listed, with the time they really took.

**The runtime alone**, 25 December 2026, 4 processors, `benchmarks/soak.sh 2400` on commit `f08c522`,
whose runtime is the one of the present source:

| | release | ASan + UBSan | TSan |
|---|---:|---:|---:|
| Time | 24 min | 8 min | 8 min |
| Operations | 321,452,545 | 66,518,157 | 11,720,164 |
| Requests accepted | 261,358,438 | 53,474,523 | 8,927,303 |
| — completed | 222,339,515 | 46,250,096 | 7,832,844 |
| — failed on purpose | 26,932,211 | 5,682,464 | 965,725 |
| — cancelled | 12,086,712 | 1,541,963 | 128,734 |
| — reported twice or never | 0 | 0 | 0 |
| Contexts admitted and retired | 2,523,589 | 453,140 | 93,937 |
| Messages accepted | 57,557,186 | 10,048,321 | 1,588,790 |
| Versions published | 14,301,186 | 2,477,141 | 577,113 |
| References taken and given back | 102,114,113 | 17,808,862 | 3,104,855 |
| Stops at which everything was counted | 3,115 | 1,037 | 1,032 |
| Withdrawals to zero lanes, each checked | 6,230 | 2,074 | 2,064 |
| Longest until nothing ran after the withdrawal | 2.2 ms | 0.1 ms | 0.1 ms |
| Threads created and joined | 1,560 | 520 | 520 |
| Resident memory, first to last third | +36 KiB | not judged | not judged |

**The desktop**, on commit `29cfcbf`, X server Xvfb:

| | alone | with the runtime at work |
|---|---:|---:|
| Time | 40 min | 15 min |
| Rounds | 1,986 | 744 |
| Start menu, Metro, a program, a foreign window, all hidden and shown | 1,987 times each | 745 times each |
| Messages to the chat | 662 | 248 |
| Changed configurations, of them broken | 1,987, 397 | 745, 149 |
| Checks, failed | 22,750, 0 | 8,541, 0 |
| Private memory of the shell, first to last third | +0 KiB | +1,028 KiB |
| — third to last quarter | −4 KiB | +4 KiB |
| — window manager, X server, first to last third | +4 KiB, +88 KiB | +0 KiB, −4 KiB |
| Answer of the shell, p50 / p95 / p99 | 1.0 / 2.5 / 6.5 ms | 0.6 / 3.0 / 7.0 ms |
| Start menu opens | 25.2 / 26.9 / 28.5 ms | 25.1 / 26.8 / 27.9 ms |
| Metro opens | 6.6 / 10.4 / 11.9 ms | 7.4 / 13.1 / 15.3 ms |
| A program opens | 69.2 / 81.8 / 90.5 ms | 69.8 / 80.6 / 87.1 ms |
| A configuration is applied | 9.5 / 12.6 / 14.4 ms | 10.2 / 16.2 / 18.6 ms |
| Operations of the runtime at the same time | — | 192,799,509 |
| — times its lanes were withdrawn | — | 3,894 |

Under the sanitizers growth is not judged: they keep freed memory on purpose.

The shell's private memory over the 40 minutes, median of each twelfth, in MiB: 20.25, 20.80, 21.29,
21.55, and from there 21.54 to 21.56 to the end. It fills Qt's store of pictures and stops.
In 15 minutes the first part of that weighs more; the last quarter is level there, too.

**What the soaks found**: the desktop's first run of 15 minutes passed, but the shell had gained
1.6 MiB where 2 were allowed. The causes and what was done are in [desktop.md](desktop.md#what-was-changed) (D9).
The figures above are from after that.

**What GitHub's machines found**, all three faults of a test, not of what it tests: the soak counted a
thread that had just ended as one of the sanitizer's own; Python was started with the
wrong compiler's sanitizer; and a comparison of two pictures depended on whether the window manager
or the menu was faster. Following up the last one led to a fault that was real, the lost keyboard of
the notice at login ([desktop.md](desktop.md#the-same-to-look-at-and-to-use)).

## Not done

Nobody has run eight or 24 hours, nor any of this on a physical computer. The programs for it are
the same: `benchmarks/soak.sh 24h`, `aios-qualify --soak 24h`.
