# The machine as a graph

[`aios/inventory.h`](../include/aios/inventory.h) describes what a machine is made of, how the
parts are connected, and which of them a program can address. A snapshot is read once, is bounded,
and never changes. It registers no device, grants nothing and schedules nothing: that stays with
[`aios/device.h`](devices.md) and the authority. [topology.md](topology.md) is still what places lanes.

    aiosctl inventory              for people
    aiosctl inventory --json       for programs, and to take to a builder (target-builds.md)
    aiosctl inventory --stable     the same without what changes by itself
    aiosctl inventory --root DIR   a recorded machine instead of this one

[`examples/external/inventory.c`](../examples/external/inventory.c) uses the interface.

## Naming a unit is not addressing it

Every node says what it can be addressed by, on what that claim rests, and what does not go.

| `address.as` | Meaning | Units |
|---|---|---|
| `inventory` | has a name; nothing can be sent to it | cores, caches, PCI functions, slices, subslices, execution units |
| `affinity` | a thread can be confined to it | logical processors that this process may use |
| `device` | work is given to the whole | a GPU or accelerator with a driver |
| `engine` | work can be queued to it | engines of i915 and xe |
| `subdevice` | an interface offers the part as a target | connectors, for pictures; no part that computes: no such interface is asked |
| `unknown` | nothing here says | GPUs on macOS |

Twenty-nine execution units in the list are twenty-nine names. What runs on them is decided inside the
device. Their hardware threads are a separate number (`eu.threads`), unknown on Linux because the two
drivers have no query for it that is asked here. Work-items, SIMD width, the largest workgroup and
threads that are active now are none of these numbers and are never derived from them. Numbers of
different units are never added. Nor does a drawing say anything: a picture of eight units as four by
two is a picture. Only the driver's own slice, subslice and unit numbers are in the graph.

## Facts

A fact has a value or a reason, never a zero for "not known":

`reported` · `derived` (the reason says from what) · `unavailable` · `denied` · `unsupported` ·
`contradictory` · `truncated`

and a scope that says how long it means anything:

| `scope` | Until |
|---|---|
| `hardware` | something is rebuilt |
| `boot` | the next start, or devices come and go: numbers of processors, PCI addresses, `card0`, drivers |
| `process` | valid for the process that asked: affinity, quota, access |
| `moment` | already past: free memory, link speed now, connectors. Not in the fingerprint |

Node numbers are valid in one snapshot. Keys are the system's own names. Neither is an identity of a
piece of hardware, and nothing here is one: there are no serial numbers, machine identifiers, network
addresses or EDIDs in a snapshot.

These five are different things: `cpu.maximum` (the kernel's ceiling), `cpu.present`, `cpu.online`,
`cpu.allowed` (this process), and `cpu.quota`, which is time in thousandths of a processor and no number
of processors.

Inside a GPU, `x.maximum` is the size of the driver's mask, `x.enabled` and `x.disabled` the numbers in it,
`x.count` how many are there. `subslice` nodes have the label that the driver uses. A node of kind
`aggregate` is a number only; its units can not be named.

## Relations

Containment is a tree (`in`). Everything else is a relation: `shares` (processor, cache), `local`
(processor or device, memory node), `distance`, `class`, `backed` (a memory region that is part of the
machine's memory: not to be added to it), `function` (functions of one device), `virtual` (virtual to
physical function).

## Sources

| | Linux | macOS |
|---|---|---|
| Processors, caches | `/sys/devices/system/cpu`: cores, siblings, sharing sets | `sysctl hw.*`: numbers, and how many share a cache; not which |
| Memory nodes | `/sys/devices/system/node` | none |
| Quota | `cpu.max` of control groups, version 2 | does not exist |
| PCI | every function in `/sys/bus/pci/devices`, with the way up | `IOPCIDevice` of the IORegistry |
| GPUs, accelerators | PCI class and `/sys/class/{drm,accel}`; one node per device however many entries it has | `IOAccelerator`, `IOFramebuffer` |
| Intel, i915 | queries for topology, engines, memory regions | nothing documented |
| Intel, xe | queries for configuration, memory, GTs, engines, topology masks | |
| AMD | `/sys/class/kfd` and files of `amdgpu` | |
| NVIDIA and others | PCI, DRM, connectors | |
| Connectors | `status`, `enabled`, `modes` | numbers of outputs and displays |

xe has other masks than i915 and they are not read as if they were the same: it gives dual subslices for
geometry and compute, and one mask of units that is valid for each of them. So units of xe are a number.

What would be needed for what is missing: units of NVIDIA devices are known to its own middleware
(NVML, CUDA) and to no interface of the kernel; hardware threads and caches of Intel devices to
OpenCL, Level Zero or Vulkan. The adapters of [device-adapters.md](device-adapters.md) can say it, in their own
records; they are not consulted here.

Drivers are asked through the render node only. Whoever opens the card node first becomes the master of
the display. Opening a render node may wake a device that sleeps. No buffer is made, no mode is set, no
register or configuration space is written.

The queries of i915 and xe are built if the kernel's headers `drm/i915_drm.h` and `drm/xe_drm.h` are
there (`-DAIOS_NATIVE_DRM=ON|OFF|AUTO`), and checked against them when compiling.

The part for macOS has **never run on a Mac**. What it makes of answers is tested; that it gets them is not.
Whether macOS shows a mask of the units of an Intel device is open: no documented property does, so it is
reported as unsupported until somebody looks. On a Mac, from a clone, without installing anything:

    cmake -S . -B /tmp/aios-mac -DCMAKE_BUILD_TYPE=Release && cmake --build /tmp/aios-mac --target aios_example_inventory
    /tmp/aios-mac/aios_example_inventory --json > mac.json
    ioreg -l -w0 -r -c IOAccelerator | grep -iE 'core|slice|eu[-_ ]|mask' | head -40

## A receipt from a computer

`aios-topology` prints on one screen what a computer is made of, for people who do not have it: processors and
caches, how PCI devices are connected, each graphics device with its driver, engines and the masks that its driver
gives, what of it can be addressed, what is hidden and why. It takes the inventory twice and says whether both are the same.

It then holds the inventory against what the system says in another way. `AGREES`, `DIFFERS` and `NOT_COMPARED`
with the reason stand for themselves; none is made of another.

| | Linux | macOS |
|---|---|---|
| Processors, cores, packages | `/proc/cpuinfo`; the affinity mask | `host_info` |
| Caches of one processor | CPUID, on x86 | CPUID, on x86 |
| PCI functions, their identities and drivers | `/proc/bus/pci/devices` | nothing: `NOT_COMPARED` |
| Graphics | entries of `/dev/dri` | `system_profiler`, devices, numbers and displays |
| Execution units | i915's status in debugfs, which only root may read | nothing documented |

`RESULT` is `CONSISTENT`, `INCONSISTENT`, `UNSTABLE` (the scans differ) or `INCOMPLETE`; the exit status is 0 only for
the first. `EVIDENCE` says what was read: `linux-physical` and `darwin-native` are hardware; `linux-virtual`, `linux-lima`,
`linux-container` and `recorded` are not, whatever the result. `DISPLAY_CONTINUITY`, who shows a picture now, and
`COMPUTE_ELIGIBLE` are separate answers. No unit is said to take work, and no grouping is made that a mask does not have.

Nothing is written or kept, no work is given to a device, no rights are needed, and it ends after 40 s at the latest.
The receipt has models and counts, no serial numbers, bus addresses, host, user or network names, and no fingerprint.
It is evidence about an inventory. It does not qualify a device: that is [physical-devices.md](physical-devices.md).

**Linux on the hardware itself**, also from the live USB stick, where it is installed (package `aios-tools`):

```bash
aios-topology
```

From a clone, with a C compiler and CMake 3.18 and without installing anything:

```bash
cmake -S . -B /tmp/aios-topology -DCMAKE_BUILD_TYPE=Release && cmake --build /tmp/aios-topology --target aios_topology_receipt && /tmp/aios-topology/aios-topology
```

With i915, once more as root, which adds the comparison of execution units: `sudo /tmp/aios-topology/aios-topology`.

**An Intel Mac**, in macOS, with Xcode's command line tools (`xcode-select --install`) and CMake:

```bash
cmake -S . -B /tmp/aios-topology -DCMAKE_BUILD_TYPE=Release && cmake --build /tmp/aios-topology --target aios-topology && /tmp/aios-topology/aios-topology
```

**Lima on that Mac** is a third, separate machine: the command for Linux inside of it says `EVIDENCE=linux-lima`. It
shows what the virtual machine is given and nothing about the Mac's graphics; keep the receipts apart.

## Bounds

| | Default | Most |
|---|---|---|
| Graph with its text and work space | 8 MiB | 64 MiB |
| Nodes, relations, facts | 32768, 65536, 131072 | 32 times that |
| One file or answer of a driver | 1 MiB | 4 MiB |
| Entries of a directory | 8192 | 65536 |
| Again from the start, if devices came or went | 2 | 8 |
| Time | 2 s | 60 s |
| JSON | 4 MiB | |

They are checked before memory is taken. What does not fit is left out, `truncated` says in which part, and
no decision is based on it: the assessment says `complete: 0`, the planner refuses. The time is looked at
between two reads. A driver that does not return from a call can not be interrupted from inside the
process, so `aiosctl` ends itself after 10 s and the unit of the live system is ended after 20 s.

## Which device for what

`aios_graphics_assess` recommends, per role, from one snapshot: who drives each display now, who could
drive one, who could draw, who could compute. Candidates have a verdict (`working` means seen working at
that moment, `eligible` that nothing speaks against it) and a reason. If several are equally good there is
no choice but a number of ties. A device whose driver shows no connector is excluded from displays; what
could not be read is unknown and makes the result incomplete, and then what works now should be kept.
Speed, memory, vendor, order and the firmware's boot device are no reasons. **Reliability is untested for
every one of them**; a recorded error counts against a device, its absence proves nothing. Nothing is
switched.

## The format

One object: `schema` "aios-inventory", `version` 1, `fingerprint`, `recorded`, `changing`, `truncated`,
`nodes`, `relations`. Whole numbers only, printable ASCII, a fixed order: nodes after what they are in, and
within one container in the order of the system's names. The same machine gives the same text whatever order a
directory lists it in.

    {"id":7,"kind":"subslice","in":6,"key":"0/2","label":"subslice","address":{"as":"inventory","by":"…","not":"…"},
     "facts":{"eu.count":{"state":"reported","value":5,"unit":"execution units","source":"…","scope":"hardware"}}}

### In another process

Hand over text, never a pointer: every pointer of the interface belongs to the process that made the
snapshot. A receiver

1. takes at most 4 MiB, over a pipe or socket of its own,
2. checks `schema` and `version`, and refuses a version that it does not know,
3. checks that node *n* has `id` *n* and an `in` below *n*, and that relations stay inside,
4. ignores kinds, relations and facts that it does not know: new ones may come in version 1,
5. refuses to conclude anything from what is missing if `truncated` is not empty or `changing` is true,
6. compares `fingerprint` before it uses parts of two messages, or an old message, together.

[`target_plan.py`](../distribution/deployment/target_plan.py) does this and may be read as an example. The
diagnostics socket of [local-services.md](local-services.md) is not used: its answers are at most 1 MiB and stay so.
A program that needs only a few facts should ask for these in its own process.

## A recorded machine

With `root`, or `--root`, the same code reads files below a directory: `sys`, `proc`, `cgroup` (version 2) as on the
machine, and in `query/<card0 or renderD128>/` what a driver would answer: `access` ("granted" or "denied"),
`i915.topology`, `i915.engines`, `i915.memory`, `xe.config`, `xe.memory`, `xe.gts`, `xe.engines`, `xe.topology`. Nothing of the
real machine gets in; what is not recorded is unknown. `tests/test_inventory.c` makes such machines.
