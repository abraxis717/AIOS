# Sessions, memory and browser engines: what was checked and measured

R10R2 on one virtual machine (4 processors, 15.7 GiB, no swap, no GPU) and in machines emulated by QEMU on it.
**No physical computer was involved**, and no figure here is a promise for one. What the parts are:
[memory-authority.md](memory-authority.md), [sessions.md](sessions.md), [browser-sessions.md](browser-sessions.md).

```sh
ctest --test-dir build -R "breaker|physical|session|codec|workload|web_pages|keeper|programs"
build/aios_sessions_bench seconds 900            # calls, states, and waves of memory pressure
build/aios_codecs FILE...                        # the built-in codec, liblz4 and zstd, if they are there
build/aios-web-check --help                      # pages in a real engine, from a server of its own
sudo qualification/sessions/firefox_check.sh     # Firefox, in a fresh root of the Arch builder
distribution/arch/scripts/qemu_test.py --only desktop_sessions --memory 4096     # inside the builder
```

## The arms

| | Arm | Shown by | |
|---|---|---|---|
| 1 | concurrent admission near the limit | `breaker`: 4 threads and 8,000 claims for the last room; never more given than there was | PASS |
| 2 | reservations are conserved | `workload`, `session`, `aios_sessions_bench` (10,000 cycles): the ledger is the same before and after | PASS |
| 3 | pressure from programs that are not managed | `aios_sessions_bench`: another process takes and frees memory; `desktop_sessions` | PASS |
| 4 | the graph is full | `session`, `aios_sessions_bench`: refused, everything registered stays as it was | PASS |
| 5 | stale handles, PIDs used again | `session`: 87,624 stale handles refused, none accepted; a PID counts only with its start time | PASS |
| 6 | protected programs; a program put away stays away until somebody wants it | `session`, `keeper`, `programs`, the desktop's `sessions` scenario | PASS |
| 7 | relevance | `session`: the same input gives the same number, it never rises, and is within 4 of 65,536·2^(-t/h) | PASS |
| 8 | compressible and incompressible state | `codec`, `session` | PASS |
| 9 | too little room | `session`, `session_faults`: nothing is begun | PASS |
| 10 | a restoration that fails | the same, and every tenth cycle of the benchmark: the compressed copy stays and serves the next time | PASS |
| 11 | over and over | `session`: 127,365 transitions, 5,681 compressions, 9,727 restorations | PASS |
| 12 | an engine that hangs or dies | `web_pages` with a made-up engine, `aios-web-check` with the real one | PASS |
| 13 | pages are kept apart | `aios-web-check`: a cookie of one page is not there in another | PASS |
| 14 | no swap | `physical`, `desktop_sessions`: `memory.swap.max` is 0, `/proc/swaps` empty | PASS |
| 15 | nothing is written | `write_bytes` of keeper, engine and benchmark: 0; `desktop_sessions`: the disk of the machine is the same, byte by byte | PASS |
| 16 | the desktop under pressure | `desktop_sessions`, below | PASS |
| 17 | older parts | the whole suite, packages, images, both wheel layouts, below | PASS |

## What the table costs

1,024 sessions, 4,096 links, the largest object 2 MiB. Times contain one reading of the clock, 21 ns.

| | p50 / p95 / p99, µs |
|---|---|
| admission: decided, reserved | 0.072 / 0.074 / 0.089 |
| find by its number | 0.033 / 0.045 / 0.062 |
| everything known about one | 0.13 / 0.141 / 0.144 |
| what can be reached from it, up to 64 | 0.5 / 0.624 / 0.784 |
| the user touched it | 0.112 / 0.145 / 0.163 |
| the best 16 of 1,024 to be reclaimed | 25.1 / 27 / 40 |

The whole table with room for 1,024 sessions, 4,096 links and its descriptors is 1,534,696 bytes, taken once. 10,000
admissions, of which 625 asked for more than there is and were refused.

An owner pays 308 bytes for a session, 40 for a link and, for a descriptor, its size and 12. A
relevance is computed when somebody asks (7 ns); nothing runs for a session that is only there.

## Compression

| | 64 KiB, 1,000 times | 1 MiB, 200 times |
|---|---|---|
| to compressed, checked and published, p50 / p95 / p99 | 276 / 295 / 303 µs | 4,683 / 4,735 / 4,800 µs |
| and back | 88.9 / 104 / 110 µs | 1,575 / 1,624 / 1,690 µs |
| ratio, made-up JSON | 2.25 | 2.27 |
| most that is reserved while compressing | 73,728 bytes | 933,888 bytes |
| while restoring, besides the compressed copy | 65,536 bytes | 1,048,576 bytes |

The built-in codec writes the block format of LZ4, needs 16 KiB while it works and no library. Compared on the same data, with
each result read by the other library:

| | ratio, page text | ratio, JSON | compress 256 KiB | expand | memory while it works |
|---|---|---|---|---|---|
| built-in | 1.69 | 2.08 | 1.10 ms | 0.37 ms | 16 KiB |
| liblz4 | 1.71 | 2.07 | 0.57 ms | 0.06 ms | 16 KiB |
| zstd, level 1 | 2.50 | 3.70 | 0.90 ms | 0.18 ms | 1,017 KiB, 94 KiB to expand |
| zstd, level 3 | 2.67 | 3.48 | 1.22 ms | 0.21 ms | 1,017 KiB, 94 KiB to expand |

Zstd would keep a third less. It also wants a megabyte at the moment when there is none, and a library
in the core. For at most 256 MiB of store on the largest profile that is not worth a mandatory dependency. liblz4 is faster by a millisecond that nobody waits for. **Neither is required.**

## Under pressure

`aios_sessions_bench seconds 900`: 192 sessions with 2 MiB each. Another process takes 768 MiB in steps and frees them again, over and
over. The limits stand just below what is free at the start, so the breakers work for real, and the
computer is never short of memory. The kernel counts pages that were just freed as available only when they
leave the lists of its processors ([memory-authority.md](memory-authority.md)). In a computer that frees that much that fast,
the emergency breaker therefore opens although the memory is there. That is counted below, and the breakers are never late because of it.

| | |
|---|---|
| waves | 335 |
| breakers changed their state | 920 times |
| admissions refused at the hard limit | 12,754 |
| emergency breaker | opened 13 times, by the number of the kernel; really free were always at least 224 MiB more than its limit |
| freed, and still in the lists of the processors | up to 855 MiB |
| transitions, compressions, restorations | 147,645, 24,649, 24,649 |
| given back, by the table and by the kernel | 26.9 and 27.0 GiB in all |
| the process, all in memory and at its smallest | 392 and 175 MiB |
| somebody at the keyboard, 100 times a second, p50 / p95 / p99 | 1.21 / 3.04 / 4.38 µs, 3.3 ms at most |
| written to storage | 0 bytes |
| at the end | ledger as at the beginning, every state compared and whole |

## The desktop, short of memory

`desktop_sessions` starts the image with the browser engine in an emulated machine, puts a program and pages away and
brings them back, and then lets another program take memory until only little more than the emergency reserve is left.

| | sold as 4 GiB | 8 GiB |
|---|---|---|
| usable memory | 3.8 GiB | 7.7 GiB |
| engines at once | 1 of 256.0 MiB | 2 of 495.0 MiB |
| a program put away, back again | 1543 ms | 1835 ms |
| a page opened, engine included | 1521 ms | 1824 ms |
| a dormant page back again | 916 ms | 918 ms |
| two pages, charged by the kernel | 50 MiB | 73 MiB |
| available, before and in the shortage | 3394 to 343 MiB | 7424 to 692 MiB |
| of it never given to anybody | 243.7 MiB | 495.3 MiB |
| the desktop answers | 66 ms, 69 at most | 72 ms, 76 at most |
| the same in the shortage | 70 ms, 427 at most | 79 ms, 189 at most |

While the breaker is open a new page is refused, a page that was read a moment ago keeps its text and gives up its engine, no
program of the desktop is ended, and the kernel had to end nothing. When the memory is there again, all breakers close
and pages open. No swap is used, and the disk of the machine is afterwards what it was, byte by byte.

## Pages

A virtual machine of 3 GiB with control groups and no desktop, emulated, and this host without control groups. The
server is part of the check.

| | this host | emulated, contained |
|---|---|---|
| first page, engine included | 913 ms | 2,252 ms |
| a further page in the same engine, p50 / p95 / p99 | 23.2 / 24.5 / 38.2 ms | 630 / 694 / 718 ms |
| active, static page | 42.8 MiB | 19.7 MiB charged |
| active, 200,000 objects made by a script | 106.2 MiB | 113.4 MiB charged |
| compacted: text only | 75,689 bytes | the same |
| compressed | 6,096 bytes (12.4) | the same |
| dormant | 2,368 bytes | the same |
| from dormant to active, p50 / p95 / p99 | 32.9 / 35.5 / 36.9 ms | 847 / 896 / 898 ms |
| endless script, and a silent server | given up after 8.0 s, the limit | given up after 20.0 s, the limit |
| endless answer | given up at 64 MiB | the same, 0.7 s |
| wants all memory | not tried without control groups | ended by its own limit after 2.8 s, nothing else was touched |
| requests that were not GET | 0 of 318 | 0 of 321 |
| written to storage by the engine | 0 bytes | 0 bytes |
| 256 dormant pages | no process, no connection | the same |

The two columns count differently: proportional share of the process tree, and what the kernel charges the group
(shared pages of the program file only once, to whom read them first). Restoring needs an engine that runs; if one has to be started first, that
is the first line. What a script leaves uncollected varies: in another run the kernel charged 79 MiB for the 200,000 objects.

| Firefox 162.0.2, no window, profile in memory | |
|---|---|
| cold start | 1,136 ms |
| no page | 400 MiB in 6 processes |
| static page | 28 MiB more, 52 ms |
| the page with 200,000 objects | 35 MiB more, 98 ms |
| 6 tabs of one site | 4 isolated and 1 general content process |
| 6 tabs unloaded | 44 MiB given back; the first is there again after 148 ms |
| written to storage | 192 KiB |

One page in Obscura costs a tenth of a Firefox without a page. A second page costs more there than a
second tab in Firefox. What it cannot show is in [browser-sessions.md](browser-sessions.md).

## Packages, images, wheels

| | packages | free of 1,536 MiB | since R10R | started |
|---|---|---|---|---|
| portable | 485 | 555,569,152 bytes | +294,912 | PORTABLE, desktop there |
| browser | 486 | 536,166,400 bytes | +19,402,752 over portable | PORTABLE, desktop there |
| virtio | 489 | 554,745,856 bytes | +294,912 | MATCH, desktop there |
| intel | 489 | 547,016,704 bytes | +294,912 | DIFFERS, desktop there |
| amd | 490 | 483,061,760 bytes | +294,912 | DIFFERS, desktop there |

The geometry of R10R is unchanged, and there is no deficit. The optional engine is 22,201,242 bytes as a package. A bundle of the older layout (1,024 MiB) is still accepted and starts.

## Whole suite

| | |
|---|---|
| gcc-release | RESULT=PASS TESTS=107/108 SKIPPED=["process_contained"] ASSERTIONS=1727355 |
| gcc-debug | RESULT=PASS TESTS=107/108 SKIPPED=["process_contained"] ASSERTIONS=1727355 |
| gcc-asan-ubsan | RESULT=PASS TESTS=107/108 SKIPPED=["process_contained"] ASSERTIONS=1727353 |
| gcc-tsan | RESULT=PASS TESTS=107/108 SKIPPED=["process_contained"] ASSERTIONS=1727352 |
| clang-release | RESULT=PASS TESTS=107/108 SKIPPED=["process_contained"] ASSERTIONS=1727397 |
| clang-debug | RESULT=PASS TESTS=107/108 SKIPPED=["process_contained"] ASSERTIONS=1727355 |
| valgrind-memcheck | RESULT=PASS BINARIES=63 SLOWEST=test_metal_qualify:35s LIMIT=600s |
| clang-asan-ubsan | RESULT=BLOCKED on this host, which has no sanitizer runtime for Clang |
| clang-tsan | RESULT=BLOCKED on this host, which has no sanitizer runtime for Clang |
| clang-release, in a fresh Arch root | PASS |
| clang-asan-ubsan, in a fresh Arch root | PASS |
| clang-tsan, in a fresh Arch root | PASS |
| with control groups, in an emulated machine | process_contained ASSERTIONS=85 RESULT=PASS; process_cycles ASSERTIONS=16 RESULT=PASS; elpis_transport ASSERTIONS=189 RESULT=PASS; web_pages ASSERTIONS=462 RESULT=PASS |
| programs of the base with this library | 100% tests passed, 0 tests failed out of 27; 58 functions added, 0 removed |
| packages, used and removed again | ASSERTIONS=63 RESULT=PASS |
| desktop | shell ASSERTIONS=67 RESULT=PASS; metro ASSERTIONS=73 RESULT=PASS; start ASSERTIONS=41 RESULT=PASS; displays ASSERTIONS=180 RESULT=PASS; two_displays ASSERTIONS=21 RESULT=PASS; devices ASSERTIONS=20 RESULT=PASS; recovery ASSERTIONS=39 RESULT=PASS; keyboard ASSERTIONS=14 RESULT=PASS; chat ASSERTIONS=9 RESULT=PASS; service ASSERTIONS=36 RESULT=PASS; sessions ASSERTIONS=26 RESULT=PASS; scales ASSERTIONS=70 RESULT=PASS; idle ASSERTIONS=5 RESULT=PASS; desktop_session ASSERTIONS=601 RESULT=PASS |
| portable image in QEMU | ASSERTIONS=198 RESULT=PASS |

## Not shown

- **No physical computer**, no GPU of any kind, no real shortage of memory on hardware, no swap on a disk: that breaker was shown with made-up tables only.
- The breakers can open earlier than they had to, by what the lists of the processors hold: up to 1 GiB of 16 was seen here.
- `process` cannot be run under Valgrind, which does not let a program lower its own limit of open files. `process_cycles` and `web_pages` were run
  under it once with that one call replaced, without an error, on the commit before the tested one; `elpis_transport` needs control groups and was not.
- Emulated machines are slow. Their times say that something works, not how fast it is.
- Nobody looked at Obscura's own source line by line: 482 crates and V8. It is contained instead.
- The page checks used an engine built here from the pinned source; the images carry the one of the package, and `desktop_sessions` uses that.
- The compatibility of Obscura was tried on pages made for this check, not on the web: this environment cannot reach it.
- 16 and 64 GiB were checked as policies (`aios-sessions --policy`), not as machines.
