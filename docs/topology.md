# Processors: what is there, and where work may run

Caches, buses and graphics devices are in [inventory.md](inventory.md); this is what lanes are placed by.

[`aios/topology.h`](../include/aios/topology.h) says what the operating system reports
about the processors of the machine, and lets an application choose which of them the
lanes of its runtime may use. Both are optional. By default nothing is pinned.

## What is reported

`aios_topology_create` reads once; `aiosctl processors` prints the result.

| Fact | Linux | Darwin |
|------|-------|--------|
| Logical processors | `cpu/present`, `cpu/online` | `hw.logicalcpu` |
| Cores, and who shares one | `core_cpus_list`, older kernels `thread_siblings_list` | number only, `hw.physicalcpu` |
| Packages | `physical_package_id` | `hw.packages` |
| Kinds of core | `cpu_core`, `cpu_atom`, `cpu_lowpower` (x86), else `cpu_capacity` (Arm and others) | `hw.perflevel*` |
| Memory nodes, their processors and memory | `node*/cpulist`, `meminfo` | not reported |
| What this process may use | `Cpus_allowed_list`: affinity and cpusets together | not reported |
| Processor time of its control groups | the least `cpu.max` from its group to the root | does not exist |

The Darwin reader has been written against Apple's documentation and never been compiled or run.

`known` says which of these the system answered. The rest stays 0 or
`AIOS_TOPOLOGY_NONE`: a virtual machine without topology files has a number of logical
processors and an unknown number of cores, not half as many. A list that contradicts
itself counts as not reported. The files have no part in authorization or dispatch:
the FMS works with processor time as before (`cpu.max` and the affinity mask are in the
samples of [`host.h`](../include/aios/host.h)), while the topology takes several files per
processor.

A quota is processor time, not processors. 1.5 cores on 16 processors means that all 16
may be used, together for 1.5 s of every second. It is reported and never turned into a
set of processors.

## Placement

| Policy | Lanes run | For |
|--------|-----------|-----|
| `system` | where the operating system puts them | the default |
| `processors` | on all allowed processors but the reserved ones | leaving cores to a desktop or another program |
| `cores` | each on a physical core of its own, with its siblings; the most capable first | work that fills a core's own caches, on a machine that has nothing else to do |
| `node` | all on one node, and the arena preferably there | several nodes, and a runtime that fits one of them |

In a profile: `cpu.placement` and `cpu.reserved_processors`. In a program:
`aios_setup.placement` with `aios_instance_open_setup`, or `aios_placement_create` and
the wrapped thread and memory operations for whoever builds a pool by hand.

- A placement is a set of processors given to `sched_setaffinity`, never a priority or a
  real-time class. Which of them runs a lane, and when, remains with the system. No
  privileges are needed, and only the pool's own threads are touched.
- It stays inside what the process may use. What cannot be had is had as far as
  possible: `cores` with more lanes than cores becomes `processors`, and an instance
  whose placement the system refuses opens without. `aios_instance_get_placement` and
  the snapshot (`placement`) tell what became of it.
- Reserved processors go in whole cores, of the least capable kind first, then the
  lowest numbers, and one core always remains for lanes.
- Memory is preferred from the node, not bound to it. When the node has none left it
  comes from another.
- A thread that cannot be placed runs unplaced and is counted (`not_placed`).
- A set of processors that is changed afterwards from outside, for example by a
  container manager, is the system's to resolve; the runtime does not look again.

## Separating a desktop from other programs

Each program is restricted by itself, and the runtime in it respects that:

```sh
aios-run --processors 2-7 --cpus 4 -- my-application
```

`--processors` is `taskset`, and needs neither privileges nor systemd. The desktop then
has processors 0 and 1 to itself as far as that application goes; other programs may
still use them.

## What was measured

`aios_placement` (`benchmarks/placement.c`) runs the same work under every policy, in
rounds with changing order, alone and with as many other busy threads as lanes. On the
development host, a virtual machine with 4 processors that the system reports as 4 cores
on one node, 9 rounds of 60 ms ([figures](../qualification/s10_placement.md)):

- On this machine `processors` and `node` without a reservation allow the same set as
  `system`. Their median still differs from it by up to 25 % for the memory-bound work and
  up to 19 % for tiny callbacks. That is what this machine's noise looks like, and nothing
  smaller means anything.
- `cores` helps nowhere reliably. With one memory-bound lane it was 35 % faster alone and
  30 % slower beside a busy thread, where identical sets already differ by a quarter. Its
  one clear gain, 19 % for compute-bound work on 4 lanes beside 4 busy threads, came with
  14 % less for those threads: it moved processor time, it did not make any.
- Reserving a core when there are as many lanes as cores costs what one would expect:
  22 % of compute-bound, 24 % of memory-bound throughput. It is a decision for the
  other programs, not for this one. Only callbacks that do nothing were
  faster, by 57 %, and for those a single lane is faster still, by a factor of five.

So the default stays `system`. Nothing here says anything about machines with several
nodes, with siblings or with kinds of core: none was available. The planning for them is
tested against recorded layouts (`tests/test_topology.c`), its benefit is not known. Run
`aios_placement` there before choosing a policy.

Evaluated and left out: preferring the lane that ran a context last. It could matter only
where moving a context's memory between caches or nodes is expensive, which this host
cannot show, and it would add a search to every dispatch.
