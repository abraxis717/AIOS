# Web pages as sessions

A page that nobody looks at needs no browser. `aiosctl web` keeps pages as sessions of the graph
([sessions.md](sessions.md)): while one is used it has an engine of its own; dormant it is a
descriptor of at most 2 KiB, without a process, a JavaScript heap, a document tree or a connection.

    aiosctl web open URL          a new session; its text can be read at once
    aiosctl web list              every page, with or without an engine
    aiosctl web read ID [OFFSET]  its text, without starting an engine if there is still text
    aiosctl web go ID URL         another address in the same session
    aiosctl web focus ID          in front: it stays as it is
    aiosctl web compact ID        the text stays, compressed; the engine ends
    aiosctl web dormant ID        only address, title and how far it was read stay
    aiosctl web restore ID        an engine and the page again
    aiosctl web pin|unpin ID      nothing is taken from it by itself
    aiosctl web close ID

Firefox stays the browser for everything that has to be seen, signed in to or filled in.

## Who does what

    aiosctl, Session Inspector ──> aios-sessions ──> aios-obscura ──> obscura-worker
                                   keeper: table,      bridge: one       V8, documents,
                                   FMS, store          engine            network
                                   └── each engine is a managed workload in a control group ──┘

- `aios-sessions` (the keeper) runs for one user, listens on a socket in the runtime directory that
  only this user can open, and is the only one that asks the FMS. It has no network code and no
  parser for HTML.
- An engine is any program that speaks the frames of `tools/sessions/engine.h` on two pipes: load
  an address, look again, give text from an offset. What it answers is data: lengths, numbers and
  addresses are checked, control characters taken out, text cut to 256 KiB. There is no frame by
  which a page could ask for memory, a process or another session.
- `aios-obscura` is such a program. It starts one worker of Obscura for one page.

If no engine is installed the rest works as before: descriptors, the list, programs as sessions.

## What is kept

The logical number, address, title, position in the text, the status of the last answer, whether
text was cut, and flags. A name and password in an address (`http://user:secret@…`) is refused.
**No cookie, token or form is in the table.** They live in the process of the engine and end with it,
so two pages never share a sign-in, and a restored page is signed out.

## What a restoration is

The page is asked for again, with `GET`, at the address where it was last. Nothing else is ever
repeated: no `POST`, no form, no script state, no WebSocket. If that fails, the descriptor stays as it
was. Be aware that a page's own scripts run again when it is loaded and may themselves send what they
like, as in any browser.

Dormant pages have no connections. There is no option to keep some: the count, memory and life of
retained connections are all 0.

## Limits

They follow from usable memory ([keeper's policy](sessions.md)):

| Usable memory | Engines at once | Each at most | Compressed text | Never given away |
|---|---|---|---|---|
| 3.7 GiB (sold as 4) | 1 | 256 MiB | 59 MiB | 237 MiB |
| 7.5 GiB (8) | 2 | 481 MiB | 120 MiB | 481 MiB |
| 15.4 GiB (16) | 4 | 987 MiB | 246 MiB | 987 MiB |
| 62.5 GiB (64) | 8 | 1024 MiB | 256 MiB | 2048 MiB |

An engine is admitted with *all* the memory it may ever use, before it starts; `memory.max`,
`memory.swap.max = 0` and a number of tasks hold it to that. A page gets 45 s to load, a script 30 s. More pages than
engines is normal: the page used least recently becomes text.

The kernel may report that programs wait for memory although much is free, for some seconds after
something large was started or built. Nothing is admitted then. The keeper asks again for up to 15 s
before it refuses. Room for a page's text is reserved before the page is asked for, so nothing
that was loaded is thrown away.

Without a delegated control group no engine is started: V8 reserves tens of gigabytes of address
space, so no other limit would hold. `AIOS_WEB_UNCONTAINED=1` overrides that for tests.

## Obscura

| | |
|---|---|
| Source | <https://github.com/h4ckf0r0day/obscura>, `v0.3.0` = `3714d27a5fd620052bc95f129dd0ce218a858291` |
| License | Apache-2.0; its 482 crates are listed with theirs in the package |
| Engine | V8 of `rusty_v8` 150.4.0, compiled by that project; the archive is pinned by its digest |
| Machines | x86-64 with SSE2 and up from the engine; `aarch64` upstream, not tried here |
| Package | `aios-obscura`, 22 MB, 65 MB installed; needs only the C library and libgcc |

It is pinned, never follows upstream, and is not part of any image unless one is built with
`make live-image BROWSER=1`.

**Why a process and not the Rust interface.** Upstream offers a library, a command line, a
debugging server (CDP), an MCP server and a worker that speaks lines on its input and output. The
library would put V8 — 85 MB of code and an address space of 50 GB — into a program of ours, where
one bad page would take the keeper with it. A server listens on the network. The worker does
neither, ends with its input, and can be bounded and killed alone.

What is used and what is not:

- Not built: stealth, WebGL, rendering, server, MCP. No proxy unless `AIOS_WEB_PROXY` names one.
- Kept: its refusal of private and local addresses. `AIOS_WEB_LOCAL=1` permits them, for tests.
- Kept: its limit of 64 MiB for an answer and of 30 s for a script.

**Rendering** exists upstream as a build option that draws on the processor. Built and tried here: it
passes the same checks and writes a picture of a page, and costs 28 MB more on the disk and about
3 MiB more for each page. It is not in the package, because a terminal has no place for a picture.
The frames have room for another kind of answer if that changes.

**One engine for several pages** exists too: `obscura serve` has contexts that keep cookies apart. It is
much cheaper: 4 MiB for a further static page instead of 43, 42 instead of 106 for a heavy one. It
is not used, because the pages then share their fate: while one page of eight was in an endless
loop, another answered after 31 seconds, and one that wants all memory takes the others with it. What
a single page needs could not be limited, told or given back. Dormant pages are the answer to the
price: they cost 2 KiB.

## Firefox

Firefox unloads tabs by itself (`about:unloads`, `browser.tabs.unloadOnLowMemory`, and
`tabs.discard()` for extensions): the entry stays, the document goes, selecting it loads it again. The
live image switches on unloading when memory is low and switches off the cache on disk.

AIOS treats all of Firefox as **one** program. Its processes are not its tabs: several tabs of one
site share a content process, one tab with frames has several, and spare ones have none. So nothing
here ends or freezes a content process. There is no interface by which a program from outside could
unload one tab without the debugging port or an extension; neither is switched on for that.

Measurements of both: [sessions-qualification.md](sessions-qualification.md).
