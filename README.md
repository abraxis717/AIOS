# AIOS — portable native execution runtime

AIOS is a userspace C11 library that decides how much work a process may do on
the machine it is on, and runs that work on a small set of reusable threads. It
measures host resources, publishes a bounded and expiring entitlement, admits
logical contexts, executes application callbacks on worker lanes, and gives them
bounded memory, shared resources and messages.

The library is not an operating system, kernel module or hypervisor. It does not know what
the callbacks compute, and it limits only memory obtained from it, not that of the
whole process or host.

Arch Linux x86_64 is the primary target and macOS a supported host. The core
depends on neither. There is no GPU, driver or Python requirement; adapters for devices are
libraries of their own, for whoever wants one.

## Build and run

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
./build/aios_example             # the least an application needs
./build/aios_example_services    # every service, start to stop
```

## Use it from a program of yours

An application keeps its data, its algorithms and the knowledge of what depends on what. AIOS
runs what the application says is ready, within what the machine can give at that moment.

| | |
|---|---|
| [docs/external-integration.md](docs/external-integration.md) | from the first call to the last: contexts, shared data, dependencies, revocation, ends |
| [`examples/external`](examples/external) | four small applications in C: a dependency graph, a life through zero capacity, a service and its client |
| [`examples/rust_consumer`](examples/rust_consumer), [`examples/python_consumer`](examples/python_consumer) | the same from Rust and Python |
| [docs/local-services.md](docs/local-services.md) | optional: operations for other processes of the same user, over a socket |
| [docs/integration-qualification.md](docs/integration-qualification.md), [docs/integration-performance.md](docs/integration-performance.md) | what an application made for this purpose showed, and what it costs |

## The operating environment

This repository also builds a bootable Arch Linux system around the library, with
diagnostics and a desktop of its own in gray relief. Arch supplies the kernel, drivers and
most programs. The library needs none of it.

```sh
sudo make builder live-image      # in an isolated root; the result is one ISO file
sudo make qemu-test               # boots it in virtual machines and uses it
sudo make live-image PROFILE=core # the same without a desktop
```

It starts from a CD or USB stick, with BIOS or UEFI, keeps changes in memory, and leaves the
disks of the computer alone. It has run in QEMU only, not on physical hardware.

| | |
|---|---|
| [docs/deployment.md](docs/deployment.md) | parts, owners, boundaries |
| [docs/arch-packages.md](docs/arch-packages.md) | packages: build, install, use the library |
| [docs/live-image.md](docs/live-image.md), [docs/usb-deployment.md](docs/usb-deployment.md) | the image; USB sticks and persistence |
| [docs/inventory.md](docs/inventory.md), [docs/target-builds.md](docs/target-builds.md) | what a machine is made of and what of it can be addressed; an image for one machine |
| [docs/heterogeneous-architecture.md](docs/heterogeneous-architecture.md), [docs/devices.md](docs/devices.md), [docs/topology.md](docs/topology.md) | accelerators: who decides what, memory, queues, fences; processors and placement |
| [docs/device-adapters.md](docs/device-adapters.md), [docs/cuda.md](docs/cuda.md), [docs/vulkan.md](docs/vulkan.md), [docs/metal.md](docs/metal.md) | adapters: write one, and the three that exist |
| [docs/device-qualification.md](docs/device-qualification.md), [docs/physical-devices.md](docs/physical-devices.md) | what has been shown about devices and what not; testing yours |
| [docs/managed-workloads.md](docs/managed-workloads.md), [docs/workload-accounting.md](docs/workload-accounting.md), [docs/workload-links.md](docs/workload-links.md) | programs in processes of their own: life, memory, frames |
| [docs/memory-authority.md](docs/memory-authority.md), [docs/sessions.md](docs/sessions.md) | physical memory and its breakers; sessions, relevance, compression |
| [docs/browser-sessions.md](docs/browser-sessions.md), [docs/sessions-qualification.md](docs/sessions-qualification.md) | web pages without a browser while nobody looks; what of all this was measured |
| [docs/elpis-compatibility.md](docs/elpis-compatibility.md) | what the published Elpis host asks of a supervisor, and what of it has been shown |
| [docs/profiles.md](docs/profiles.md), [docs/runtime-configuration.md](docs/runtime-configuration.md) | which settings for what; profiles, `aiosctl`, limits by the kernel |
| [docs/desktop.md](docs/desktop.md) | the desktop: settings, logo, recovery |
| [docs/relief-style.md](docs/relief-style.md), [docs/metro.md](docs/metro.md), [docs/logo.md](docs/logo.md), [docs/chat.md](docs/chat.md) | its look, launcher, logo, and chat window for a service of yours |

## Design

| Part | Header | Owns |
|------|--------|------|
| FMS | `aios/fms.h` | Freshness, headroom, pressure, recovery; the only publisher |
| C/RS authority | `aios/api.h` | Lanes, tickets, retirement, close |
| Context registry | `aios/api.h` | Identities, admission, residency. Contexts are called drones |
| Ledger | `aios/ledger.h` | Memory by ownership class, reserve/commit/release |
| Worker pool | `aios/pool.h` | Threads, queues, ordering, cancellation, scratch |
| Control service | `aios/control.h` | Regular sampling, following contractions through ([more](docs/governance.md)) |
| Arena, contexts | `aios/memory.h`, `aios/context.h` | Bounded private memory with owners ([more](docs/memory.md)) |
| Shared resources | `aios/resource.h` | Immutable data, references, rights |
| Async service | `aios/async.h` | Bounded requests and completions ([more](docs/async.md)) |
| Exchange | `aios/exchange.h` | Channels and versioned publications ([more](docs/communication.md)) |
| Devices | `aios/device.h`, `aios/backend.h` | Memory domains, queues, operations, fences and entitlements of accelerators ([more](docs/devices.md)) |
| Managed workloads | `aios/workload.h`, `aios/link.h`, `aios/process.h` | Programs in processes of their own: admission, memory, frames, their end ([more](docs/managed-workloads.md)); processes: Linux |
| Memory authority | `aios/physical.h`, `aios/breaker.h` | Who occupies physical memory, counted once; breakers in the FMS; room for the peak of an operation ([more](docs/memory-authority.md)) |
| Sessions | `aios/session.h`, `aios/codec.h` | Which applications, windows and pages there are, what is resident, and how it becomes smaller and comes back ([more](docs/sessions.md)) |
| Topology | `aios/topology.h` | Processors, nodes, classes; optional placement ([more](docs/topology.md)); Linux |
| Inventory | `aios/inventory.h` | What the machine is made of, connected and addressable; it only describes ([more](docs/inventory.md)); Linux, macOS not yet run |
| Host collectors | `aios/host.h` | Linux and Darwin measurements ([differences](docs/platforms.md)) |
| Local services | `aios/service.h`, `aios/client.h` | A versioned protocol for other processes ([more](docs/local-services.md)); Linux |

All below the pool is optional.

`src/core` is ISO C11 with no OS headers. Threads, mutexes, clocks and telemetry
come from adapters under `src/platform`. `src/integration` has what is known of particular
programs, as data and checks; it is optional and not in the library. `src/bindings` is reserved
and empty.

Start with [`examples/minimal_runtime.c`](examples/minimal_runtime.c) or
[`examples/services_runtime.c`](examples/services_runtime.c).
[`examples/integration`](examples/integration) is a whole application of its own that uses the
installed library, [`examples/rust_consumer`](examples/rust_consumer) and
[`examples/python_consumer`](examples/python_consumer) are for other languages.
[docs/abi.md](docs/abi.md) lists every call and the rules they share,
[docs/abi-contracts.md](docs/abi-contracts.md) who owns what for how long,
[docs/runtime.md](docs/runtime.md) explains the behaviour, and
[docs/architecture.md](docs/architecture.md) the structure and limitations.

### Invariants

1. Publications are immutable, generation-ordered and expiring, and fail closed
   for absent, stale, replayed, invalid or pressured samples.
2. Every run holds one exclusive ticket. Revocation stops new tickets and never
   blocks the retirement of outstanding ones.
3. Contraction, also to zero, keeps contexts, accepted tasks, messages and
   memory. Nothing is evicted.
4. Contexts, worker threads, lanes and batch width are independent. No context
   owns a thread.
5. Every queue is bounded, `submit` never blocks, and each accepted task
   finishes exactly once.
6. No AIOS lock is held during a callback. Prohibited or idle workers sleep.
7. References and messages have one owner at a time, handles are never reused,
   and retiring a context gives back all it had.
8. No logging, persistence, swap or reboot operations. No host-wide OOM
   prevention is claimed.

## Status

**Not production qualified.** See [docs/qualification.md](docs/qualification.md)
for what was verified where. Not covered: parity with the historical unpublished
sources, any external application, accelerators as hardware (all was shown with simulations,
imitations and one software driver), macOS for the current sources, memory
limits beyond the runtime's own, and the live system on physical computers.
[docs/optimization](docs/optimization/README.md) says what S8 made smaller and faster, by how much,
what was tried and rejected, and how it was measured. To test on a computer of yours:
[docs/local-qualification.md](docs/local-qualification.md).

## Licensing

No project license is selected in this scaffold; choose and add one before publishing if you want to grant redistribution permissions.
