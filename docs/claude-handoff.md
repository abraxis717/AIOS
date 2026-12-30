# AIOS DEV — Claude implementation contract

Repository: `abraxis717/AIOS`. Initial artifact: portable foundation, **not** a production-qualified cognitive operating system. Work in a dedicated development branch and open a PR; do not merge autonomously.

## Objective

Build a native **platform-independent** C/RS + FMS substrate for Elpis swarm execution. The core is ISO C11, using an injected clock, locks, memory and telemetry boundary. The canonical targets are Arch Linux x86_64 and macOS x86_64, neither architecture making the other a dependency. Build and test both. Optional accelerators must be isolated from the core.

## Architecture constraints

1. A drone is a full Elpis session, not a CGC cell. Trained weights may be shared; HARP/ERSA/APRA/Sophontic/CGC/Decode mutable states are per drone.
2. C/RS grants bounded execution rights, handles life cycle and retirement; Elpis owns cognitive dependency scheduling, exact batching, ready work and private session semantics.
3. FMS owns resource entitlements and contraction/recovery; no host sampling/IO/allocations/logging on the byte-critical path. Never imply host-wide OOM prevention from sample arithmetic.
4. Preserve pending work, suspended tickets, private state and completion semantics when entitlement falls to zero. A revoked publication prevents new acquisition but does not prevent retirement of an already granted ticket.
5. Keep lanes, batch width and logical drone count distinct. No per-drone model-weight clones or implicit reinitialization of trained components.
6. Core has no Darwin/Arch/POSIX runtime dependencies. Platform backends provide telemetry and mutex/clock implementations, including controlled degradation when unavailable.
7. Avoid system-wide installations, reboot, swap changes, disk-backed cognitive state or uncontrolled output. Build/evidence under the user's selected workspace. Never silently alter `Elpis_DEV` or promote to production.

## Immediate stages

- **S0**: audit scaffold for API/concurrency arithmetic defects, build Linux/macOS, compile `include/aios` and `src/core` on both, preserve reproducible receipts; fix defects with regression tests.
- **S1**: obtain exact historical native FMS and C/RS artifacts (R1E1A/B/C), migrate verified logic behind injected platform interfaces, pin hashes, replay inherited native qualification. Existing synthetic tests are insufficient for parity.
- **S2**: establish a native integrated authority: atomic entitlement-to-admission semantics, bounded registry, persistent reusable execution lanes, drained retirement, rejection/recovery and invariant-preserving shutdown. No second cognitive scheduler. *Implemented as a workload-neutral runtime; status in `docs/qualification.md`.*
- **S3**: expose a compact stable FFI API, connect the actual `Elpis_DEV` `SwarmRuntime.step()` execution boundary, test trained direct and mixed trajectories, exception-safe retirement, publish revocation and exact equality.
- **S4**: implement Linux and Darwin host collectors separately, cover PSI/cgroups and Darwin VM pressure, qualify with actual host variability and freshness horizons. Preserve CPU reference mode.
- **S5**: run matched operating-system qualification and report per-arm status, source SHA256, tests/assertions, allocation/lane/drone counters, p50/p95/p99, exact quality, full pending-state conservation, source/runtime authority pins, and production flags.

The programme of S3 to S6 as carried out differs from this list: they became native
memory, governance, asynchronous execution and shared resources, without an external
application. S7 then added packages, a live image and a desktop around the runtime
(`docs/deployment.md`), without changing its core. S8 measured and optimized all of it
(`docs/optimization/README.md`): what was tried and rejected is there, so that nobody has to try
it again without a new reason. S9 made the boundary to independent applications complete
(`docs/external-integration.md`, with the audit in `docs/integration-audit.md`): state and end of a
context, listeners, one runtime for several parts of a process, and a protocol for other processes. No real
application has been connected yet; Elpis would be one, on its own side of that boundary.
S10 added devices of any kind behind one contract (`docs/heterogeneous-architecture.md`,
`docs/devices.md`): the FMS entitles each by its own evidence, the pool runs what they need, and adapters
for CUDA, Vulkan and Metal are libraries of their own. None of them has met hardware
(`docs/device-qualification.md`). The desktop got a grid of squares and a launcher over the whole display.
R9 added programs in processes of their own (`docs/managed-workloads.md`): each is a context of the one registry, with
a reservation in the one ledger and a ticket of the one authority. Control groups of the kernel enforce what is
only promised here. The published Elpis host is compared with it and was not started
(`docs/elpis-compatibility.md`, with what a first live run needs); `src/integration/elpis` must never learn to approve anything.
Status in `docs/qualification.md`.

## R9 in brief

| | |
|---|---|
| Portable part | `src/core/workload.c` (states, reservation, ticket, output), `src/core/link.c` (frames) |
| Linux | `src/platform/linux/linux_process.c`, the only file that knows processes and control groups |
| Run it | `ctest -R 'workload\|link\|process\|elpis'`; `make workload-vm KERNEL=vmlinuz` for real limits; `aios-run --delegate` on a machine with systemd |
| Lock order | async, workloads, devices, …; none is held while an adapter is called |
| Never | a second ledger or scheduler for processes; a function of a library between copy and `execve`; a zero for what was not measured; anything that approves in `src/integration/elpis` |

Open: containment has run in virtual machines only, and CI skips it; only Linux has an adapter; the new calls carry the version
0.10.0 until somebody makes a release.
Next: `process_contained` on a computer with systemd, then the first live run of
[elpis-compatibility.md](elpis-compatibility.md#before-a-first-live-run), if both owners want it.

## R10 in brief

| | |
|---|---|
| Graph | `aios/inventory.h`; `src/platform/common/inventory*.c`: store, answers of i915 and xe, assessment, text. No header of a system in there |
| Read by | `src/platform/linux/linux_{inventory,graphics,drm}.c`; `src/platform/darwin/darwin_graph.c` (tested) and `darwin_inventory.c` (compiled against stubs, never run on a Mac) |
| Plan | `distribution/deployment/target_plan.py` and `distribution/arch/archiso/target/policy.json`; acts in `image_build.sh`, where `packages.x86_64` is made |
| Start | `aios-inventory.service`, `aiosctl reconcile` |
| Never | a unit inside a GPU as a target because it has a name; a zero for unknown; the builder for the target; a package name from anywhere but the policy; a plan taken at its word; the card node opened by a scan |

Boot the image after any change of the unit: three faults of it showed only there. The live suites fail while an image is built beside them.

Open: no Intel, AMD or NVIDIA device and no Mac has been read; every answer of a driver in the tests is made up or
random. First on hardware: `aios-topology` (docs/inventory.md, "A receipt from a computer"), on Linux once more as root for
the numbers in debugfs, then on the Mac in macOS. Its receipt is what to send back.

R10R corrected what R10 claimed too easily. Keep it so:

| | |
|---|---|
| Planner | a snapshot is held against itself (`Snapshot.survey`); a graphics function without a described device is an error or an unknown, never "no GPU" |
| Start | `tools/aiosctl_reconcile.c`: MATCH needs a stable, whole scan and an intact plan; DIFFERS needs something seen; everything else is UNKNOWN. PORTABLE only if the image's own note says so |
| Bundle | a claim about plan B needs an image built with plan B: the start reads the plan that is inside |
| Layout | `LAYOUTS` in `bundle.py`, by manifest schema. A new size is a new schema; never edit an old row, never take a size from a manifest |
| Memcheck | it runs one thread at a time and the mutexes are not fair: a test thread that calls without a pause starves the others. `sched_yield` outside of every lock |

## R10R2 in brief

| | |
|---|---|
| Memory | `aios/physical.h`, `aios/breaker.h`; in the FMS (`src/core/controller.c`). The breakers publish nothing of their own. `aios_fms_claim` is the only way to memory for an operation: by its peak, decided and reserved in one step |
| Sessions | `aios/session.h`, `src/core/session.c`: a table with a contract of its owner. No thread, no process, no file |
| Keeper | `tools/sessions/keeper.c`: main thread answers, a second one does what takes time. `web.c` pages, `programs.c` windows, `engine.c` managed workloads |
| Engine | `tools/sessions/engine.h` is the protocol, `obscura.c` the bridge, `distribution/arch/packages/aios-obscura` the pin |
| Desktop | `desktop/shell/reporter.cpp` tells what is there; it stores nothing up, but compares |
| Never | a second place that decides about memory; ending a program that did not say it can be started again; cookies in the table; relevance from processor time or traffic; a compressed copy published before it was compared; `/tmp` taken for memory because of its name |

## SEND BACK

Return a compact terminal receipt with `PHASE`, `SOURCE_HEAD`, `STATUS`, `PLATFORMS`, `BUILD_EXIT`, `TEST_COUNTS`, `ARM_RESULT`, `SHAS`, `BLOCKERS`, `PRODUCTION_QUALIFIED=false` unless comprehensively demonstrated, and `NEXT`. Retain verbose logs and archives locally; no user-upload requirement. No invented PASS or parity claims.
