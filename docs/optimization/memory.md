# The allocator

The arena is one range of addresses of fixed size, and no block ever moves: applications keep
pointers. Fragmentation can therefore be avoided but never repaired. How the allocator works
is in [../memory.md](../memory.md).

## What was wrong

S7 placed every block into the best-fitting free extent. A few small blocks that stay then lie
all over the arena, and though most of it is free nowhere is room for a large block. That is
what applications do: many blocks come and go, a few stay.

`benchmarks/fragmentation.c` replays fixed traces through the public interface, 16 MiB of arena
and up to 200,000 requests each. They are the same for both, to the byte, and give the same
figures every time. *Refused although enough was free:*

| Trace | | S7 | S8 |
|-------|---|---:|---:|
| `lasting_small_50` | nine in ten blocks go, small ones stay; arena half full | 1,351 | 0 |
| `lasting_small_60` | six tenths full | 17,881 | 0 |
| `lasting_small_80` | eight tenths full | 33,110 | 0 |
| `wide_mixed` | 64 B to 256 KiB at random, always full | 6,375 | 444 |
| `scattered` | small ones between large ones; then the large ones go | 200 | 0 |
| `large` | only large blocks, always full | 1,200 | 1,160 |
| `adversarial_small`, `adversarial_pages` | exactly every eighth unit stays | 64 | 64 |
| the other seven | | 0 | 0 |

*External fragmentation*, mean over the trace (free bytes outside the largest free extent), and
how often 64 KiB could have been had:

| Trace | S7 | S8 | 64 KiB: S7 | S8 |
|-------|---:|---:|---:|---:|
| `lasting_small_80` | 94.1 % | 22.2 % | 21 % | 100 % |
| `lasting_small_60` | 82.1 % | 13.6 % | 48 % | 100 % |
| `lasting_mixed_60` | 48.9 % | 21.1 % | 100 % | 100 % |
| `wide_mixed` | 97.3 % | 93.9 % | 1 % | 76 % |
| `scattered` | 99.9 % | 50.7 % | 0 % | 100 % |
| `fixed_256` | 4.4 % | 4.9 % | 100 % | 100 % |
| `generations` | 8.4 % | **26.1 %** | 100 % | 100 % |
| `adversarial_small` | 99.9 % | 99.9 % | 0 % | 0 % |

*Internal fragmentation* (rounding up to 64 bytes) is that of the sizes asked for: 0 to 7.5 %, in
no trace more than before.

## What was changed

**M1. Zones.** Blocks up to 2 KiB live in zones of 64 KiB that are taken from the arena whole and
given back when empty. Small blocks that stay keep company with each other. An arena smaller than
1 MiB has no zones. A zone is no pool for one size: inside, best fit goes on as before.

*The price.* When blocks leave in the order in which they came (`generations`), a half-empty
zone is in the way that would not have been there: 26 % instead of 8 %, without a refusal.

**M2. Finding a set bit** in the size index uses the compiler's builtin where there is one, and
plain C otherwise (`AIOS_PLAIN_C` forces it; the tests run both). This pays for the additional
steps of M1.

**M5. Free pages go back.** Once nothing has been allocated for `memory.trim_after_ms` (5 s) and
at least 1 MiB is free but resident, the control service returns it. Before, that happened
only under pressure. Addresses stay, contents of blocks are never touched, and the next use
brings zeroed pages. Reading and discarding lie in the platform's adapter; the portable core
only names the range.

**M6. No huge pages in small arenas.** Where the system hands out transparent huge pages always, ten
blocks of 64 bytes in different places of an arena took 20 MiB of memory. Below 64 MiB the
arena asks not to get them: 40 KiB. Larger arenas keep them, as filling them is much faster
with (64 MiB in 9 ms instead of 25).

## What was tried and not kept

- **M3. Two ends**: small blocks from the top of the arena, large ones from the bottom. Helps
  `scattered`, and none of the other traces.
- **M4. Other zones**: 16 KiB with blocks up to 512 B, 32 KiB (1 KiB, 2 KiB), 64 KiB (1 KiB,
  4 KiB), 128 KiB (4 KiB). None is better in all traces; 16 KiB is worse in most.
- Size classes with a list of their own, or a slab for each size: not built. They would lose
  what they round up (S7 and S8 lose at most 63 bytes a block), and the refusals of the
  traces are gone without them.

## What stays

- Against an application that frees exactly what is worst, there is no remedy without
  moving blocks: `adversarial_*` leaves every eighth unit in use, 12.5 % of the arena, and no
  extent above seven units. The worst moment in the S7 receipt, 95.6 %, comes from such a
  moment in `test_memory_stress` and is there again.
- A block is refused, never searched for with force: nothing is evicted, nothing moved, nothing
  written to disk.
- An application that knows its largest block can allocate it first, or keep it in a
  resource; a budget of its own for each context keeps one from taking the room of others.

## Time

| Allocate | S7: p50 / p95 / p99 ns | S8 | p50 | Verdict |
|---|---:|---:|---:|---|
| 256 bytes | 126 / 162 / 283 | 111 / 154 / 276 | -2 % | INCONCLUSIVE |
| — free | 80.0 / 97.5 / 244 | 71.0 / 94.5 / 242 | -1 % | INCONCLUSIVE |
| Sizes of all kinds | 168 / 302 / 443 | 152 / 294 / 447 | -7 % | INCONCLUSIVE |
| — free | 146 / 302 / 364 | 149 / 296 / 372 | +4 % | INCONCLUSIVE |
| 16 to 512 bytes | 108 / 156 / 232 | 122 / 178 / 258 | +6 % | INCONCLUSIVE |
| — free | 63.0 / 106 / 140 | 81.5 / 130 / 208 | +13 % | INCONCLUSIVE |

Four threads at once: 1,426 → 1,490 ns per operation (INCONCLUSIVE). Method: [README](README.md#method).
