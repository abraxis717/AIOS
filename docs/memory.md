# Runtime memory

Headers: `aios/ledger.h` (accounts), `aios/memory.h` (arena and private blocks),
`aios/resource.h` (shared resources), `aios/context.h` (lifecycle). All optional:
a runtime without an arena works as before.

## Who decides what

The FMS decides how much may be promised. The ledger holds every promise and
every allocation by class and refuses what the FMS budget does not cover. The
arena hands out blocks and can never exceed its fixed capacity. None of them
evicts anything by itself.

| Class | Allocated by | Owner | Ends with |
|-------|--------------|-------|-----------|
| Shared immutable | `aios_resource_create` | A context or the application | Retired and last reference released |
| Private context | `aios_memory_allocate`, inside the context's budget | One context | `aios_memory_free` or `aios_context_retire` |
| Lane scratch | The pool | The lane whose ticket is held | Contraction, `aios_pool_trim`, pool destruction |
| Communication | `aios_channel_create` | The channel | `aios_port_destroy` or its owner's retirement |
| Runtime metadata | Create functions | The runtime | Destroy functions |

A private budget is *reserved* when the context is admitted and becomes
*committed* block by block. Everything else is reserved and committed in one
step. Metadata of the authority, registry, ledger, arena, directory and pool is
charged once an arena exists.

## Contracts

- **Handles.** Blocks and references carry a serial number that is never reused,
  resources a slot generation that never wraps. A finished handle gives
  `AIOS_STALE`, one from elsewhere `AIOS_FOREIGN`; neither changes anything.
- **Refusal.** A refused operation leaves no trace: no reservation, block, hold
  or reference. The statistics say which limit refused it.
- **Entitlement.** While draining, expired or critical nothing new is allocated.
  Freeing, releasing and retiring always work. Under graduated WARNING no new
  budget is granted, but a context may still use the one it has: the FMS already
  counted it.
- **Pins.** A pinned block or reference can be neither freed nor lose its context.
  Pin what a callback uses if another thread might release it.
- **Retirement.** `aios_context_retire` returns blocks, budget, references and
  owned resources as one unit, or returns `AIOS_BUSY` and changes nothing. Other
  contexts keep reading resources of a retired owner until they release them.
- **Immutability.** After seal nobody writes: a contract, with `const` pointers.
  `AIOS_RESOURCE_PROTECT` adds page protection through the adapter
  (`mprotect` in the POSIX one). The suites check that protection is applied and
  lifted, not that a stray write faults.
- **Zeroing.** Private blocks and resources arrive zeroed. Scratch does not: it is
  reused as it is, also across contexts. Clear it if that matters.
- **Residency.** Pages of a block are touched before it is returned, so the next
  host sample shows memory the ledger calls committed.

## Scratch

Each lane has at most one buffer, created when the lane first runs a task that
needs it. Whoever holds the lane's ticket takes the buffer and puts it back
before retiring the ticket, so no two tasks ever see the same one. In steady
state nothing is allocated. When the lane ceiling falls, idle buffers beyond it
are freed at once and those in use when their task ends; they return with the
lanes. If a buffer cannot be had, the task keeps its place in the queue and is
tried again after the next retirement, `aios_pool_trim` or publication.

## Allocation strategy

Segregated fit with immediate merging and all bookkeeping outside the arena. The
alternatives were run on the same traces: a 16 MiB arena, filled until the first
refusal, freed by 5 %, repeated for 200 000 operations (release build, this
development host). *Payload* is the share of the arena in use when a request was
first refused.

| Strategy | 64 B–8 KiB uniform | 64 B–64 KiB logarithmic | 256 B / 32 KiB | Take, p50 |
|----------|------|------|------|------|
| Segregated fit | 96.7 % | 92.1 % | 98.2 % | 36–72 ns |
| Best fit | 97.3 % | 93.3 % | 98.0 % | 540–749 ns |
| First fit by address | 93.5 % | 90.5 % | 94.3 % | 127–220 ns |
| Power-of-two classes | 74.5 % | 57.9 % | 97.8 % | 34–48 ns |

Small blocks that stay would, spread over the arena, leave no room for large ones. So
blocks of up to 2 KiB go into *zones*, aligned ranges of 64 KiB with free lists of their
own. A zone begins with the first block that needs it and is ordinary space again when
its last block goes; the last one stays, so that a lone small block does not make and
unmake it each time. Nothing is refused because of a zone: whoever finds no room
elsewhere is served from one. Arenas below 1 MiB have none. A block never moves while it is allocated.

What cannot be cured without moving blocks: whoever frees all but one small block of
every 64 KiB leaves an arena nearly empty in which nothing large fits
([the numbers](optimization/memory.md)). Give long-lived small blocks to one context,
or allocate them first.

Before refusing, the arena searches exhaustively, so a refusal always means that
no free range fits (`test_memory.c` checks this against a model).

## What this does not enforce

It bounds memory obtained through the runtime. It does not see `malloc` in the
application, thread stacks or mappings, and cannot limit the process or the
host; use a cgroup for that. Whose memory it is, on the whole computer, and when nothing more is
admitted, is in [memory-authority.md](memory-authority.md).

## Giving pages back

Free extents keep their physical pages, because taking them again is then cheap.
They go back to the host

- when the application calls `aios_memory_trim`,
- during a contraction for lack of memory, and
- after the arena has been quiet: with `trim_after_ns` of `aios_control_set_pace` no
  allocation for that long returns them (instances: `memory.trim_after_ms`, 5 s, from
  1 MiB on).

The core only knows an operation "discard this range". What it does is the adapter's
matter: the POSIX one uses `madvise(MADV_DONTNEED)`, and asks for ordinary pages for
arenas below 64 MiB, because with transparent huge pages ten small blocks can hold
20 MiB. An adapter without the operation is fine; nothing goes back then. Nothing is
ever written to disk or swap by the runtime.
