# S8: what was made smaller and faster, and how we know

Every figure here compares two states of this repository on the same machine: the source
qualified in S7 (`5d7905a`, the *baseline*) and the present one (the *candidate*). The reports:

| Report | About |
|--------|-------|
| [memory.md](memory.md) | the allocator: refusals, fragmentation, pages given back |
| [execution.md](execution.md) | authorization, dispatch, parking, contention |
| [governance.md](governance.md) | from a shortage of memory to fewer lanes, and back |
| [scalability.md](scalability.md) | 1 to 1024 contexts on 1 to 8 lanes |
| [desktop.md](desktop.md) | the graphical session |
| [distribution.md](distribution.md) | packages and images |
| [sustained.md](sustained.md) | soaks: how long, how much, what was checked |

## Method

**Machine.** A virtual machine with 4 processors (Intel Xeon, 2.1 GHz) and 15.7 GB of memory,
Linux 6.18, without hardware virtualization for guests of its own. It is not a quiet
laboratory: neighbours on the same host show up as slow phases. Nothing here was measured on
the physical computers that AIOS is made for; QEMU without KVM says nothing about their speed,
and its start-up times are not quoted as if it did.

**Baseline.** Built again from the commit that S7 qualified, with the same compiler and flags as
the candidate (`Release`: `-O3 -DNDEBUG`, GCC 13.3). Figures in the S7 receipts are history from
other runs; they are not compared with new ones. Where a report says *historical* it quotes them.

**Runtime.** `benchmarks/bench.c` is compiled once, against the headers of S7. The same program
then runs on either `libaios.so.1`, so workload, compiler and flags cannot differ. It sets a pool up
as an instance of the library at hand does, which in S8 includes E12:

```sh
gcc -std=c11 -O2 -Ibaseline/include -Ibenchmarks benchmarks/bench.c -o bench -Lbaseline/build -laios -lpthread
benchmarks/compare.py --program ./bench --baseline baseline/build --candidate build --rounds 12
```

- Each workload runs in a process of its own and warms up first. Cold figures are named as such.
- Rounds alternate in random order. What counts is the ratio of the two within a round, so that
  a slow phase of the machine meets both.
- A verdict needs the bootstrapped 95 % interval of the median ratio, and a change of at least
  5 %. `INCONCLUSIVE` is what neither shows an improvement nor rules one out.
- Comparing the baseline with itself gives 0 improvements and 0 regressions.
- Wall time and processor time are separate columns. p50 to p99 include two readings of the
  clock (about 40 ns here); costs per operation over a loop do not.

**Memory.** *RSS* counts shared pages in every process and cannot be added up. *PSS* divides
them among their users and can. *Private* is what would be free if the process ended.

**Sessions.** `desktop/tests/footprint.py` measures a whole graphical session from outside, both
versions alternating, each from its own Arch root.

## Decisions

`PROMOTED` is in the source. `REJECTED` was built and measured and is not. Nothing rejected is
left behind a switch: there is one path through each piece of code. The figures are those the
decision was made on, usually of the one change alone; the reports show the finished source.

| | Change | Decision | Because |
|---|---|---|---|
| M1 | Small blocks in 64 KiB zones of their own | PROMOTED | up to 33,110 refusals become 0 |
| M2 | Bit scan by compiler builtin, plain C without it | PROMOTED | pays for M1 |
| M3 | Small blocks from the other end of the arena | REJECTED | helps only one of the traces (`scattered`) |
| M4 | Zones of 16, 32 or 128 KiB, limits of 512 B, 1 or 4 KiB | REJECTED | none better in all traces |
| M5 | Free pages go back after 5 s without an allocation | PROMOTED | memory of a burst is not kept |
| M6 | No transparent huge pages in arenas below 64 MiB | PROMOTED | ten touches: 20 MiB, now 40 KiB |
| E1 | A group of tasks pins its contexts under one lock | PROMOTED | group of 64: −32 % |
| E2 | A worker exchanges its ticket for the next in one step | PROMOTED | full queue, 4 lanes: −18 % wall, −20 % CPU |
| E3 | A worker looks for work less often after it found none | PROMOTED | −39 % CPU with rare work |
| E4 | The registry remembers its lowest free slot | PROMOTED | admission beside 1023 others: −58 % |
| E5 | Adaptive mutexes of glibc | REJECTED | contended authorization +50 % |
| E6 | Trying a lock some times before sleeping | REJECTED | contended authorization +150 % and more |
| E7 | Mutexes on cache lines of their own | INCONCLUSIVE | 276 or 299 ns; not adopted |
| E8 | Waking a worker after releasing the lock | REJECTED | a stream of tasks +45 % |
| E9 | At most one worker being woken at a time | REJECTED | four lanes busy after 162 µs, not 72 |
| E10 | At most a counted number | REJECTED | 238 µs |
| E11 | Padding between the counters of the pool | REJECTED | synchronous execution +8 % |
| E12 | Trying the pool's mutex for up to 500 ns before sleeping | PROMOTED | 4 lanes, 1 µs tasks: −19 %; lanes empty after a contraction in 7 instead of 18 µs |
| E13 | The same for every mutex | REJECTED | contended authorization +54 % |
| G1 | Looking at available memory between samples | PROMOTED | contraction p50 46 → 1.6 ms |
| G2 | Rarer samples while nothing runs | PROMOTED | −50 % CPU while idle |
| G3 | The kernel's own notice of memory stalls | PROMOTED | optional; an addition, never the only source |
| G4 | Reading `/proc` without stdio | PROMOTED | a sample 252 → 172 µs |
| D1 | Shell, settings and tools without QtNetwork | PROMOTED | 30 libraries fewer |
| D2 | The chat's network code as a module | PROMOTED | loaded with the first message |
| D3 | The background painted by the X server | PROMOTED | no picture as large as the screen |
| D4 | Metro made when it opens, given back when it closes | PROMOTED | |
| D5 | Applications read once at start | PROMOTED | |
| D6 | The caret rests after 10 s | PROMOTED | an idle chat no longer wakes up |
| D7 | Environment switches (one arena, trimming, no GL, no input method…) | REJECTED | no effect |
| D8 | Telling the kernel to forget library pages after the start | REJECTED | moves a number, saves nothing |
| D9 | Qt's store of scaled pictures limited to 1 MiB in the shell | PROMOTED | S7 grew by 1.9 KiB per changed configuration or started program, up to 10 MiB |
| I1 | Initramfs without graphics drivers | PROMOTED | two copies of 146 MiB of firmware |
| I2 | Firmware that no driver of this kernel can ask for | PROMOTED | left out |
| I3 | Switch firmware and manuals only in *extended* | PROMOTED | |
| I4 | fvwm3 without SVG, Go modules and translations | PROMOTED | no Python, Perl, librsvg |
| I5 | One copy of kernel and microcode, not two | PROMOTED | |
| I6 | zstd level 22 instead of 19 | REJECTED | −0.01 % |
| I7 | SquashFS blocks of 256 KiB | REJECTED | +2.9 %, slower to read |
| I8 | xz | REJECTED | −3.3 %, ten times the CPU for every read |
| I9 | Kernel modules stored uncompressed inside the image | REJECTED | −2.8 %, but files differ from their package |
| I10 | the same with firmware | REJECTED | −3.5 %, same reason |
| P1 | 0.9 instead of 1 processor per lane in profiles | PROMOTED | a trace of other load no longer costs a lane |
| X1 | The X server without OpenGL by itself where there is no graphics processor | DEFERRED | would save 90 MiB there, but take software OpenGL away without asking; today a preset |
| X2 | Memory and lanes near each other on machines with several memory nodes | DEFERRED | no such machine at hand; nothing could be measured |
| X3 | Work on accelerators | DEFERRED | no device, no user yet; [what exists for it](../abi-contracts.md) |
| X4 | Caches that the live system rebuilds at every start | DEFERRED | about a tenth of an emulated start; found last, [details](distribution.md#memory-and-time-of-the-running-system) |
