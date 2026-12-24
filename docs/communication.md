# Shared resources and communication

`aios/resource.h` is the directory of shared, immutable data; `aios/exchange.h`
adds channels and publications on top of it. Everything stays inside one process.

## Which one

| Need | Use | Why |
|------|-----|-----|
| Tell one context something | Channel owned by that context (mailbox) | First in, first out; the sender is told when it is full |
| Hand work to whoever is free | Channel owned by the application | Each message goes to one receiver |
| Pass large data on | Transient resource, reference in a message | The reference moves; the data does not |
| Let many see the current state | Publication | Readers take the latest version when they want it |
| Every reader must see every message | One mailbox each, one shared reference per message | A slow reader fills its own box and nobody else's |

A separate publish/subscribe service was considered and left out: its queue per
subscriber would be the last row under another name.

## Contracts

- **Delivery.** An accepted message is delivered once, discarded with its channel,
  or expired. `accepted = delivered + discarded + expired + queued` at all times.
- **Ownership.** A reference in a message leaves the sender exactly when the
  message is accepted, and reaches the receiver exactly when it is delivered. After
  any refusal it is where it was, under the same handle. In between it belongs to
  the channel, so the sender may retire.
- **Order.** Messages of a channel are numbered in the order of acceptance and
  taken in that order. Between channels there is none.
- **Backpressure.** Queues are allocated when they are created and never grow. A
  full one answers `AIOS_BUSY`.
- **Old messages.** One past its `expires_ns` is dropped instead of delivered.
  Handles of destroyed ports answer `AIOS_STALE`, also after their slot was reused.
- **Versions.** Numbers rise by one and never repeat. Only sealed resources can be
  published, so no reader sees half a version, and memory is reused only after the
  last reference to it is gone. At most `retain` versions are kept for new readers.
- **Closing.** Senders are refused from then on; receivers still get what is
  queued and then `AIOS_REFUSED` instead of `AIOS_BUSY`.
- **Zero entitlement.** Queued messages, versions and references stay, and all calls
  but creation work.
- **Retirement.** `aios_context_retire` destroys the ports the context owns and
  gives back what they held. Messages it sent elsewhere stay. A successor in the
  same registry slot has access to none of it.

Rights: only the holder of a reference with `AIOS_RIGHT_SHARE` can pass it on, and
never with more rights than it has. Only the owner of a port may receive, publish,
close and destroy; any resident context that knows the handle may send or read.
This keeps contexts from mistakes. It is not a defence against hostile code, which
shares the address space.

## Waiting for a message

No call blocks. Let a deferrable request do the waiting: it reads until
`AIOS_BUSY` and defers, and the port's `notify` resumes it. While the box is empty
it holds neither a lane nor a worker. `test_exchange.c` (`test_deferred_reader`)
shows it whole.

`notify` fires when a queue stops being empty, so a reader must always read until
`AIOS_BUSY` before it defers. A resume that arrives while it still runs is
remembered by the pool, so none is lost.

## Cost

This development host, release build, clock reads included (about 25 ns):

| Operation | p50 | p99 |
|-----------|-----|-----|
| Send or receive 64 bytes | 70 / 54 ns | 204 / 87 ns |
| Send or receive a reference | 78 / 73 ns | 132 / 146 ns |
| Publish, acquire, release a version | 150 / 84 / 60 ns | 242 / 223 / 200 ns |
| Copy 1 MiB, for comparison | 45 000 ns | 128 000 ns |
| Message to a parked request | 14 µs | 57 µs |

A queue takes 72 bytes per message plus its inline size, rounded up to 16.

## Deferred: other processes

There is no transport between processes. Nothing in this repository or its stated
use runs AIOS contexts in more than one process, and references are pointers into
one arena, which another process does not have. It would need shared mappings with
position-independent handles, locks that survive the death of a holder, and a
notion of trust. A bridge can be built on this ABI: a context that receives from a
channel and writes to a socket.
