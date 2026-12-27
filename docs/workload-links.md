# Links: frames between AIOS and a program

A link connects AIOS with a [managed workload](managed-workloads.md): one pipe in each direction,
and on both of them frames. `aios/link.h` is the transport alone and can be used without the rest;
`aios_workload_send` and `aios_workload_receive` are the same with an entitlement and a deadline.
What a frame means is the business of the two programs.

## A frame

```
  length, 32 bits, least significant byte first | that many bytes
```

A length is between `payload_min` and `payload_max` of the link, at most 4092. With its length a frame
is never larger than 4096 bytes, which Linux writes to a pipe in one piece or not at all.

## What is kept

One frame in each direction for each link, in buffers that exist from the beginning. No queue. A
second frame while the first is still stored is `AIOS_BUSY`; the application still has it, and
knows it. While a frame that has arrived has not been taken nothing further is read, so a program
that sends more than anybody wants waits at its own pipe.

Nothing here waits, and nothing repeats itself: each call makes a bounded number of attempts and
returns. Each link has its own place in the stream, its own buffers and its own deadline. One that
is stuck delays no other, no other workload and no diagnostics.

## What ends a link

| Condition | Because |
|---|---|
| HUNG_UP | the peer closed between two frames |
| TRUNCATED | the peer closed within a frame |
| BAD_LENGTH | a length of 0, below the minimum or above the maximum |
| SHORT_WRITE | the stream took a part of a frame. The rest is **not** sent later: whoever reads has no way to tell |
| TOO_SLOW | a frame that had begun was not complete within `frame_ns`, or an answer did not come in time |
| FAILED | the stream reported an error |
| CLOSED | this side closed it |

Each of them is final. The position in the stream is lost or would have to be guessed, so there is
no resynchronisation and no reconnection. A frame that had arrived completely can still be taken.
"No room now" and "interrupted" are not errors: the frame stays stored, whole, and is tried again
by the next step until its deadline, `later` counts how often.

A request whose answer does not come in time ends the link, because a late answer could be taken
for that of the next request. A request that could not be written by then was never seen by the
program: it is given up, and the link goes on.

## Diagnostics

Standard output and error are read all the time, whether anybody looks or not, and are not links. The
newest 4 KiB of each are kept (256 bytes to 64 KiB); `dropped_bytes` and `dropped_lines` count what is
no longer there. A program that writes without end slows down at its pipe and holds up nobody. If it
stops writing in the middle of a line, nothing is waiting for the rest.

## For an adapter

Reading and writing return at once and say *done*, *nothing now*, *gone* or *failed*. For different
streams they may run at the same time as each other and as `observe` and `ask`; nothing runs at the
same time as `clear`. The table sees to that.

## Shown

`link` checks frames of 1 to 4092 bytes, wrong lengths, pieces of every size on both sides, the end of
the peer at every byte, short writes, deadlines and closing twice, and does 200,000 operations on
random streams that are compared with what was sent. `process` repeats with real pipes and programs
that misbehave: pieces, half a prefix, a truncated frame, 0, a length that is too long, no answer,
death, a flood, and one that stops reading, while a second program and a second link go on.

Transport is all that this shows. That two programs understand each other's frames is a different
question; [elpis-compatibility.md](elpis-compatibility.md) keeps the two apart.
