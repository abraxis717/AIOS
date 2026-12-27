# Managed workloads: which bytes are which

Several numbers describe the memory of a [managed workload](managed-workloads.md). They are
different quantities, and none is computed from another.

| Quantity | In a snapshot | What it is | Who knows it |
|---|---|---|---|
| reservation | `reserved_bytes` | what AIOS keeps free for it, from admission until its end is confirmed | the ledger |
| enforced ceiling | `ceiling_bytes` | the limit at which the kernel stops it; read back, not repeated from the request | `memory.max` |
| in use | `current_bytes` | everything the kernel charges to all its processes, with page cache and kernel memory | `memory.current` |
| most in use | `peak_bytes` | the largest value of that so far | `memory.peak` (Linux 5.19) |
| reclaimable part | `cached_bytes` | of what is in use: file pages that the kernel can take back | `memory.stat` |
| resident | `resident_bytes` | pages of its first process alone, shared ones included | `/proc/PID/statm` |
| declared | `declared_bytes` | what the program says of its own payload. For information; nothing is done with it | the application |
| drawn | `drawn_bytes` | the part of the reservation that counts as committed at the moment | the ledger |
| given back | `reclaimed_bytes` | the reservation, once its end is confirmed | the ledger |
| supervision | `overhead_bytes` of the table, `bytes` of the adapter | what AIOS itself uses for it | the ledger, as metadata |

The peak is never below what is in use in the same snapshot. Each has a bit in `known`. Without the bit it was not measured, and is not zero.

## Charged once

The reservation is an ordinary one of the class *private*, for the context that the workload is.
When something has been measured, a part of the reservation **becomes** committed
(`aios_ledger_draw`), and becomes reserved again when it is less:

```
   reserved by nobody else  = reserved + committed, always the size of the reservation
   committed                = min(current - cached, reservation)
```

So a process of 40 MiB with a reservation of 64 MiB counts as 64 MiB, 40 of them in use. It is
never 104. The FMS sees 40 MiB less available in the host's sample and 24 MiB still promised,
which together are the 64 that it must not promise to anybody else.

Without control groups the resident size of the first process is drawn, because nothing better is
known. Without any measurement nothing is drawn, and the whole reservation stays promised.

## What the ceiling may be

`ceiling_bytes` of the specification is at most the reservation, and the same if it is 0. The
kernel rounds down to whole pages. A ceiling that turns out to be larger than the reservation,
because the program or somebody else has written to its group, ends the workload: it could use what
has not been kept for it. Swap is not used: `memory.swap.max` is 0.

## A payload is not a process

A program may bound its own application data. The published Elpis runtime, for instance, bounds
its resident payload to 64 MiB. That is no estimate of the process: code, libraries, stacks, page
tables, pipes and the memory of the allocator are in addition, and its guard does not even start
under a limit of less than 128 MiB. Put a payload bound into `declared_bytes`, where it is shown and
not used, and find the reservation by measuring `peak_bytes`.

## When something is given back

Only after `clear` has answered `AIOS_OK`: the process collected, its group empty and removed. Until
then the whole reservation counts, `charge` is *pending*, and no other admission can have it. If
the kernel takes a second to end a process that is stuck in it, that second is accounted for.

| Event | Reservation | Counted as |
|---|---|---|
| admission refused | none | `refusals`; the ledger is as before |
| start failed | given back, when what it left has been cleared | `failed` |
| running | held | |
| killed, not confirmed | held, *pending* | |
| end confirmed | given back once | `reclaimed_bytes` |
| `retire` before a start | given back | nothing was in use: not reclaimed |

All sums are checked for overflow by the ledger; a reservation larger than its limit is refused as
such. `workload_stress` compares table and ledger after each of 17,000 rounds of 64 random calls,
and once more after four threads have admitted and retired at the same time.

## What supervision itself costs

Everything is allocated when table and adapter are created, and charged as metadata. Registering,
starting and ending allocate nothing in AIOS. With the usual configuration (frames of up to 4092
bytes, 4 KiB kept of each diagnostic stream), on x86-64:

| | One link each | Two links each |
|---|---|---|
| table and adapter, fixed | 600 bytes | 600 bytes |
| each place, used or not | 18,336 bytes | 26,528 bytes |
| each running workload in addition | 5 descriptors, 6 with a group | 7 descriptors, 8 with a group |

Not in these numbers: what the kernel keeps for a process, its pipes and its group.
