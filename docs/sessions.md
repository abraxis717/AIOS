# Sessions: what is open, and what of it is in memory

`aios/session.h` keeps a graph of applications, their instances, processes, windows, documents and
web pages. How many are known has nothing to do with how many are resident: a dormant one costs a
place in a table and a descriptor, no process, no engine and no connection.

It is not a second authority. It holds facts and carries out steps; whether there is room for a
step is decided by the FMS ([memory-authority.md](memory-authority.md)), and what memory it holds
itself is in the ledger. It has no thread and starts nothing on its own.

## Names

A session has a *logical number* that stays, a *handle* (place, generation, table) that fits this
one session and never a later one, and perhaps a *process*: number and time of start together,
because the system gives the number to somebody else later. Before anything is done to a process
`aios_session_is_process` is asked with the time of start read again.

## Links

| Relation | Meaning | Effect |
|---|---|---|
| owns | an application its instance, that its window | one owner, no circles, 16 levels |
| depends | the first needs the second | the second stays while the first is ACTIVE |
| shares | several use the second | its memory is counted there and not here |
| presents | a window what is in it | touching the window touches it |
| executes, restores | which process runs it; what it comes back from | |
| protects | | the second stays while the first is resident |

## States

    ACTIVE → IDLE → QUIESCED → COMPACTED → COMPRESSED → RECONSTRUCTIBLE        RETIRED
       ↑______________________________________________________|

| Step | Needs | Accounts |
|---|---|---|
| to IDLE | not in front, not busy | nothing changes |
| to QUIESCED | a contract with `quiesce`; no protection | nothing changes: **standing still gives nothing back** |
| to COMPACTED | `compact` | what `measure` says afterwards |
| to COMPRESSED | `view`, `release`, `restore`; not EXTERNAL; room for result and scratch | compressed bytes in the ledger, class `compressed` |
| to RECONSTRUCTIBLE | a descriptor; `release`, `restore`; not EXTERNAL | nothing left but the place |
| to ACTIVE | room for the whole peak; not too soon after the last time | as measured |

The original is released only after its copy has been compressed, *checked against it* and entered.
A restoration expands, compares a checksum, hands over, and only then drops the copy. If any part
fails, what was there before is still there. A process that holds what cannot be made again — a
connection, a device, unsaved work — is marked and stays; there is no general hibernation of
processes and none is claimed.

## Relevance

`R(t) = R0 · 2^(−t/half life)` since the last explicit act of the user: focus, opening, input,
activation, restoration. In whole numbers of 1/65536, calculated when somebody asks. Processor
time, network traffic and timers do not refresh it.

Relevance alone authorizes nothing. `aios_sessions_reclaim`, which takes without being asked for a
particular session, needs all of: no protection (pinned, in front, dirty, busy, essential, needed
by something active), the owner's leave (`AUTHORIZED`), little relevance, and that it has been
resident for long enough. The best are first: much memory, little relevance, quickly back. After
each restoration a session stays longer before it can be taken again, up to 64 times as long, so
nothing goes back and forth.

## Compression

Only for state that an application shows as bytes. The store has a limit; what does not become
smaller by an eighth is refused and not tried again until it has been used. The codec that is
built in writes the block format of LZ4, was written for this, and needs 16 KiB while it works.
Measurements against liblz4 and zstd: [sessions-qualification.md](sessions-qualification.md).

Everything is in memory only and gone when the program ends.
