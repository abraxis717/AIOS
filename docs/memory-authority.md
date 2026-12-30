# Physical memory: accounts and breakers

The FMS stays the only one that publishes an entitlement. This adds two things to it: a coherent
picture of who occupies physical memory (`aios/physical.h`), and breakers that make it say no in
time and yes again not too early (`aios/breaker.h`). Both are off unless asked for: with
`memory.breakers` in a profile, or `aios_fms_set_breakers`.

## Three things called "used"

| | Who says so | Example |
|---|---|---|
| reserved | the ledger: promised, not allocated | a workload that may use 512 MiB and uses 40 |
| committed | the ledger: allocated, as it was told | the arena, compressed state |
| observed | the operating system, in pages | `AnonPages`, `memory.current` |

They are never added up across kinds. `HEADROOM` is what the system calls available, less what
is reserved and not there yet, less the protected reserve. `UNMANAGED` is anonymous and shared
memory of all programs, less the larger of what the ledger has as committed and what the groups of
the workloads are charged: both describe the same pages.

## Figures

Every figure has a source (`measured`, `derived`, `estimated`, `declared`, `accounted`) and an
uncertainty. What nobody could measure is `unknown` and never 0.

| Figure | From | |
|---|---|---|
| installed | memory blocks that are online | to one block (often 128 MiB) |
| usable | `MemTotal` | |
| kernel | `SUnreclaim`, `PageTables`, vmalloc and stacks, `Percpu` | what drivers took page by page is in no counter; that much is stated as uncertainty |
| anonymous, shared | `AnonPages`, `Shmem` | each page once, however many map it; tmpfs is in here |
| file | `Cached` + `Buffers` − `Shmem` | |
| available, reclaimable | `MemAvailable` | the kernel's own estimate. Not all page cache is lost, not all of it is free |
| compressed, its content | `Zswap`, `mm_stat` of zram | the pages it occupies count as occupied |
| graphics, shared | `mem_info_gtt_used`; otherwise what clients report in `fdinfo` | from below: only processes that may be looked into |
| graphics, dedicated | `mem_info_vram_*` | never part of system memory |
| swap | `/proc/swaps`, each area on a device or in memory | zram with a device behind it counts as a device |

`aios_physical_check` says whether they can be true together. Size of address space is not a
figure anywhere. One process at a time can be asked for its proportional share
(`aios_host_process_memory`); that walks its pages and is not for every second.

`MemAvailable` can be too small. Linux keeps freed pages in a list for each processor and does not count
them as free while they are there. After hundreds of MiB were given back at once, up to 1 GiB of 16 GiB was
in these lists for seconds to minutes (`count:` in `/proc/zoneinfo`). Breakers go by what the kernel counts,
so they may open early then, never late. The kernel empties the lists itself when memory is really short, and
the lists are not added here: that would promise memory twice when it does so at that moment.

## Breakers

| Breaker | Watches | Usual limit, with e = 1/16 of usable memory, 192 MiB to 2 GiB | Open |
|---|---|---|---|
| admission | headroom | e/2 + graphics | no further contexts or reservations |
| soft | available | 2.5 e + graphics | the owner is asked for memory (`aios_fms_get_demand`) |
| hard | available | 1.5 e | as WARNING pressure |
| emergency | available | e | as CRITICAL pressure |
| compression | available | 1.25 e | no compression is begun |
| restoration | headroom | 1.5 e + graphics | nothing is restored |
| unmanaged | programs that are not managed | above 3/4 of usable, less graphics | as admission |
| swap | swap areas on devices | any | reported: "no disk swap" is not satisfied; as admission only with `refuse_disk_swap` |

Pressure reported by the kernel (PSI) counts beside all this. It is about waiting, not about room: after
a large program was started or built it can say WARNING for some seconds with gigabytes free, and then
nothing is admitted either. Who can wait should ask again; the session keeper does for up to 15 s.

`lanes_kept` is for owners whose work needs memory rather than speed. Usually busy processors alone
can withdraw every lane, and with them all admissions. With `lanes_kept = 1` that many lanes stay
however busy other programs are; memory decides as before. The keeper sets it, profiles cannot.

One opens at once. It closes after its minimum time *and* a number of samples in a row a quarter
beyond its limit; without evidence it stays open. Nothing here ends a process, and AIOS never
changes swap.

## Room for one operation

`aios_fms_claim` decides by the most an operation needs at any moment, and reserves that in the
same step under the same lock. Two that ask at once cannot both be given the last room, and what
was given since the latest sample is taken off before the operating system has seen it.
Compression may use what is above the emergency reserve, because it is meant for hard times;
restoration has to leave more free than that.

## What the kernel enforces

For workloads with a control group: `memory.max`, `memory.swap.max = 0` and `memory.oom.group`,
as before; `memory.high` through `aios_workload_set_soft_limit`, below which the kernel slows down
and takes back but ends nothing. `aios_workload_get_usage` has processor time, the parts of memory,
`memory.events` and the stall information of the group. AIOS kills no process but one it started
and was asked to end.

## Limits

- Between two samples (usually 500 ms) other programs can take memory. The reserve is there for
  that; nobody can promise that it always suffices.
- The figures cost 15 µs for each sample, and 270 µs every 32nd time, on the machine of the
  qualification. Hosts with many open files of graphics clients pay more for the latter.
- macOS has no such collector yet: `aios_host_physical` answers `AIOS_REFUSED`, and the breakers
  that live on samples still work.
