# Qualification

```sh
cmake -DPHASE=MY_RUN -DOUT=receipt.json -P qualification/qualify.cmake
```

Run it from the repository root. It needs CMake 3.19, a C compiler and git, and
keeps logs in `build-qual/logs`. Arms: release, debug, ASan+UBSan and TSan for
each compiler present (GCC and Clang on Linux, AppleClang on macOS), then
Valgrind memcheck on Linux.

- `BLOCKED`: the host cannot run the arm. Any blocked arm makes the receipt
  `PARTIAL`, never `PASS`.
- `NOT_APPLICABLE`: the arm does not exist on that platform.
- `source_manifest_sha256` is the SHA-256 of the sorted `digest  path` lines of
  every tracked or new file, receipts excluded. The per-file list is in the
  receipt.
- Assertion counts are reproducible. Concurrency counters and timing are not.
- Timing is reported per arm and has no thresholds. Sanitizer and debug timings
  are not performance figures.

## Verification status

| Platform | Evidence |
|----------|----------|
| Ubuntu 24.04 x86_64, GCC 13 and Clang 18 | `s1_receipt.json`. Clang sanitizer arms BLOCKED (no runtime on that host) |
| Arch Linux x86_64, GCC 16 and Clang 23 | `s1_arch_receipt.json`. Arch userspace in a container on a non-Arch 6.18 kernel; no Valgrind arm |
| macOS x86_64 and arm64 | `DEFERRED_LOCAL_HOST`: no CI since S3; run [the local procedure](local-qualification.md). Historical: S2 passed in CI on both for source `7296fd0` |

S1 as merged (`9ac5c02`), re-run before S2 on Ubuntu: `s2a_baseline_receipt.json`,
18/18 tests and 898434 assertions per arm. Its source manifest
(`3dc68007...`) is the one the CI jobs for `f69ad70` reported on Ubuntu (Clang
sanitizers included), Arch and macOS x86_64 (17/17).

### S2 status

| Stage | State | Evidence |
|-------|-------|----------|
| S2A baseline | PASS | `s2a_baseline_receipt.json`; S1 CI runs |
| S2B multi-lane authority | PASS | `lanes`, `pool_faults` (generation exhaustion) |
| S2C worker pool | PASS | `pool`, `pool_faults`, `pool_stress` |
| S2D dynamic entitlement | PASS | `pool`, `pool_stress`; `live_contraction` on Linux |
| S2E ownership and pressure | PASS | `ledger`, `graduated`, `live_contraction` |
| S2F independent progress | PASS | `pool`, `pool_stress` |
| S2G qualification | PASS on Linux and macOS x86_64 | `s2_receipt.json` and the CI jobs |
| Clang sanitizers on the development host | BLOCKED | No runtime installed there; they run in CI |
| Contraction under operating-system pressure (PSI, Darwin levels) | HOLD | Only synthetic samples and recorded files |
| Physical memory enforcement | HOLD | The ledger accounts; it is not a fence |
| Historical source parity | BLOCKED | No authenticated source available |
| Production | false | |

`live_contraction` allocates an eighth of the available memory (384 MiB to
1.5 GiB), sees `MemAvailable` fall below a floor set a third of that under the
starting value, and checks that a running pool drops to one
lane and returns to two after the memory is freed. It prints `result=NOT_RUN` if
less than 1 GiB is available.

`MemAvailable` belongs to the whole host, so other processes can move it across
the floor during the test. The sample decides: if it asks for a ceiling that the
FMS does not publish, the test fails with `RUNTIME_FAULT`; if the host itself
moved, the test prints `HOST_MOVED` and starts over with a new floor, and fails
after five such attempts. `live_contraction_host attempts=` records the count, and
each further attempt adds assertions, so the total can differ between arms.

### S3 to S6 status

Every stage ran the full matrix on Ubuntu from a clean checkout of its commit, and
again in CI on Ubuntu and Arch. The receipts say `PARTIAL` for one reason: the Clang
sanitizer runtimes are missing on the development host. CI has them.

| Stage | State | Evidence |
|-------|-------|----------|
| S3A CI on Linux only | PASS | `s3a_receipt.json`; no workflow names a macOS runner |
| S3 memory ownership, arena, shared resources, scratch, budgets | PASS | `memory`, `memory_stress`, `memory_faults`, `scratch`, `resource`; `s3_receipt.json` |
| S4 control service, contraction, reclamation, recovery | PASS | `control`, `live_governance`; `s4_receipt.json`, and `s5_receipt.json` for a later correction |
| S5 requests, completions, deferral, independent progress | PASS | `async`, `async_stress`, `pool_faults`; `s5_receipt.json` |
| S6 directory, channels, publications, retirement | PASS | `exchange`, `exchange_stress`, `resource`, `memory_faults`; `s6_receipt.json` |
| S6 transport between processes | DEFERRED | [Reason](communication.md#deferred-other-processes) |
| Everything together | PASS | `unified`; `s3_s6_unified_receipt.json` |
| Live contraction by processor load and by a memory floor | PASS on Linux | `live_governance` |
| Memory pressure reported by the kernel (PSI WARNING, CRITICAL) | BLOCKED | Needs a host brought close to exhaustion, which these tests must not do |
| Arch on physical hardware; macOS for these sources | DEFERRED | [Local procedure](local-qualification.md) |
| Production | false | |

The S4 correction: a lack of processors alone made the FMS report missing memory
and the service ask the application to free some. Two live tests at the same time
showed it; `control` now covers it.

### Unified workload

`test_unified.c` runs 1, 2, 4 and 8 lanes with 1, 8, 32, 128 and 256 contexts,
never more lanes than contexts. Sessions keep checked private memory, read an 8 MiB
shared resource and the latest published version, use scratch, and write to each
other by value and by reference, some of them parked until the next message.
Another thread publishes versions, executes work directly, and retires and admits
one context over and over. Capacity goes full, one lane, zero and back four times in each
configuration, by processors and by memory in turn.

Checked: contents of all memory, order and conservation of messages, one completion
per request, no run and no loss at zero, threads equal to lanes plus one whatever
the number of contexts, and an empty arena before shutdown. Runs with more lanes than
processors are marked `oversubscribed=1` and show correctness only. Telemetry is
injected, one sample per millisecond, so its contraction and recovery times include
up to that much waiting for the next sample. `callback_ns` is the time inside
callbacks, apart from the runtime's.

### Compared with S2

`timing` and `runtime_timing` are the S2 sources unchanged. Built from `7296fd0` and
from S6 with the same compiler and flags, run alternately 24 times on the same host,
medians in nanoseconds:

| Measurement | S2 p50/p95/p99 | S6 p50/p95/p99 |
|-------------|----------------|----------------|
| FMS tick | 146/195/253 | 147/190/212 |
| Lane authorization | 41/55/62 | 43/57/67 |
| Lane retirement | 34/46/50 | 34/47/53 |
| Submit | 71/106/288 | 78/118/269 |
| Dispatch, busy lane | 158/303/427 | 155/331/465 |
| Dispatch from idle | 13674/22197/47533 | 13953/22927/54328 |
| Recovery to first run | 23891/38610/70357 | 24145/39686/63897 |

Submission costs about 7 ns more, in two separate series. All other differences are
smaller than those between runs.

## S7: packages, desktop, live system

```sh
sudo make builder qualify         # everything, from the last commit
```

This installs the packages into empty Arch roots, uses them, builds the image, starts it in
virtual machines, and derives `build-arch/out/results/receipt.json` from the logs of these
steps. A step that did not run is `NOT_RUN` and the receipt then says `PARTIAL`. The runtime's
own matrix stays separate, as above.

| Suite | Checks |
|-------|--------|
| `service`, `abi_exports`, `aiosctl`, `tools` | profiles, instances, the diagnostics socket, exported names, the commands, and what `aios-usb-write` refuses |
| `packages` | dependencies, C and Rust programs against the installed library, removal without leftovers |
| `desktop_config` | layers, validation, last working and factory settings |
| `desktop_relief` | every border pixel by pixel, nested 1, 2, 4 and 8 deep, at five scales |
| `desktop_chat`, `desktop_apps` | the chat protocol against a made-up service, its limits and errors; System Properties, Settings, menus |
| `desktop_session` | whole sessions on a virtual display: mouse, keyboard, windows, Metro, recovery after crashes, five sizes and scales, 16 and 24 bits, cost at rest |
| `live_profile` | the start-up choices of the live system, and that it does nothing elsewhere |
| `image` | contents of the finished ISO: boot entries, protections, accounts, package list |
| `qemu` | the ISO in seven virtual machines, see below |

| Virtual machine | Start | Checks |
|---|---|---|
| `desktop_uefi` | UEFI, USB | desktop by mouse and keyboard, runtime, limits by the kernel, network, shutting down from the menu |
| `desktop_bios` | BIOS, CD | desktop on another graphics card |
| `console_bios` | BIOS, USB | text console, commands typed there |
| `persist_uefi` | UEFI, USB and a second stick | persistence only when chosen; settings and documents come back, the rest does not |
| `persist_missing` | BIOS, USB | persistence chosen without such a stick: the desktop comes, and says that nothing is kept |
| `safe_uefi`, `safe_bios` | both | desktop with factory settings and the display of the firmware |

Each has an internal disk with an EFI partition, swap and files, and compares it byte by byte
afterwards.

### Results for commit `5d7905a`

All suites passed: `s7_environment_receipt.json` has the digests of packages, image and
pictures, `s7_runtime_receipt.json` the runtime's matrix. S7 changed no source of the core or
the platform adapters; it added three headers and the files in `src/service`.
The runtime receipt says `PARTIAL` because the development host has no Clang sanitizers; CI
has them and passed every arm on Ubuntu and Arch with the same source digest.

| Measurement | Value | Conditions |
|---|---|---|
| Image | 1,633,009,664 bytes, 401 packages, 2.2 GB unpacked | |
| Desktop at rest | 64 MB resident, no measurable processor time in 10 s | Xvfb, without the X server |
| Metro with live widgets | 5 measurements in 10 s, 0.1 % of a processor, which is one clock tick | the same |
| Chat at rest | 44 MB resident | the same |
| Runtime at rest | 2.5 MB resident, 0.5 MB of it the instance; 0.04 % of a processor | profile `live` |
| Start a program from the desktop | 31 ms | a small Qt program |
| Read the configuration again | 22 ms | |
| Kernel to console, to desktop | 73 s, 99 s | QEMU without hardware virtualization, 2 processors, 3 GB; says nothing about a real computer |
| Memory of the running live system | 471 MB | the same, desktop open |

What the tests found before that, each now covered by one: letters in the wrong place on 16 bit
displays, windows changing places in the taskbar, Alt+F4 closing the taskbar, and persistence
that failed without a word because its service waited for itself.

| Not covered | Why |
|---|---|
| Physical computers and USB sticks, Secure Boot, Wi-Fi, sound, real graphics cards | No hardware; [local procedure](local-qualification.md#the-live-system-on-a-real-computer) |
| Writing a USB stick | `aios-usb-write` was run against made-up systems and files, never a device |
| Fixed package versions (`AIOS_SNAPSHOT`) | The archive was not reachable from the development host. S8 has [local snapshots](optimization/distribution.md) |
| Start-up times that mean anything | The virtual machines ran without hardware virtualization |

## S8: optimization and sustained use

The reports in [optimization/](optimization/README.md) say what changed, by how much, and what
did not work. This section says what was checked. `sudo make qualify` does all of it but the
runtime's own matrix and the long soaks.

| Stage | Status | Evidence |
|-------|--------|----------|
| S8A baseline | PASS | S7's qualified commit built again; [method](optimization/README.md#method); comparing it with itself finds nothing |
| S8B distribution | PASS | `image`, `qemu`; [report](optimization/distribution.md); built twice, byte for byte the same; archive of Arch BLOCKED, local snapshot PASS |
| S8C desktop | PARTIAL | `desktop_session`, `desktop_soak`; [report](optimization/desktop.md); less memory, but not as much less as aimed for |
| S8D memory | PASS | `memory*`, `fragmentation`; [report](optimization/memory.md) |
| S8E execution | PASS | `bench` against the baseline; [report](optimization/execution.md) |
| S8F governance | PASS | `control`, `live_*`, `core_pressure`; [report](optimization/governance.md) |
| S8G scalability | PASS | `scale`, 1,024 contexts on 8 lanes; [report](optimization/scalability.md) |
| S8H sustained use | PASS for what ran | `soak`, `desktop_soak`; [report](optimization/sustained.md); 8 and 24 hours NOT_TESTED |
| S8I public ABI | PASS | `abi_exports` against the frozen list, `packages` (C, Rust, Python, integration); [contracts](abi-contracts.md) |
| S8J consolidation | PASS | [profiles](profiles.md), images, virtual machines, `aios-qualify` |

Added to the suites of S7:

| Suite | Checks |
|-------|--------|
| `soak` | everything of the runtime at once for some seconds, balanced every half second; longer by hand |
| `desktop_soak` | the desktop and the runtime in use together, no leftovers, no growth |
| `core_uefi`, `core_bios` | the image without a desktop, in virtual machines |
| `core_pressure` | memory stalls measured by the kernel itself: warning, critical, no lanes, recovery |
| `desktop_pressure` | menu and shell while no lane may run |
| `desktop_memory` | the session with and without the preset `low-memory` |

### Results for commit `29cfcbf`

`s8_environment_receipt.json` has the digests of packages, images and pictures, and what every stage
came to: all passed, 1,755 checks besides the runtime's own suites. `s8_runtime_receipt.json` has the
matrix of the runtime: 51 of 51 suites with GCC and Clang, release and debug, GCC's address, undefined
and thread sanitizers, and Valgrind. It says `PARTIAL` because the development host has no Clang
sanitizers; GitHub has them and passed all of it on Ubuntu 24.04 and Arch with the same source digest
(`0c0d7967…`).

Later commits change documentation and receipts only. The figures of the runtime (benchmarks,
governance, scalability) were taken with `b0849f9` and its soak ran with `f08c522`: no file
of `src/` or `include/` has changed since.

| Measurement | S7, measured again | S8 | |
|---|---:|---:|---|
| Image | 1,633,009,664 B | 959,787,008 B | [distribution](optimization/distribution.md) |
| — without a desktop | | 690,302,976 B | |
| Shortage of memory → fewer lanes, p50 / max | 39.9 / 94.3 ms | 2.1 / 5.2 ms | [governance](optimization/governance.md) |
| Tasks of 1 µs on 4 lanes, each | 1,418 ns | 974 ns | [execution](optimization/execution.md) |
| Admission beside 1,023 contexts, p50 | 725 ns | 238 ns | |
| Refused allocations, worst trace | 33,110 | 0 | [memory](optimization/memory.md) |
| Programs of the graphical session, PSS | 80.1 MiB | 73.6 MiB | [desktop](optimization/desktop.md) |
| Runtime with 1,024 contexts on 8 lanes, PSS | 5.6 MiB | 5.6 MiB | [scalability](optimization/scalability.md) |

Not reached: −20 % for the memory of the shell (−17 %) and −25 % for the chat client (−10 %).
Slower than before: waking a worker that is looking for work already (1.4 → 1.6 µs).

| Not covered | Why |
|---|---|
| Physical computers, USB sticks, Secure Boot, real graphics cards | No hardware; `aios-qualify` is made for it |
| 8 and 24 hours | Nobody ran them |
| Darwin | No Mac; [local procedure](local-qualification.md#darwin-x86_64-is-the-target-arm64-also-works) |
| `archive.archlinux.org` | Not reachable from the development host |

## S9: applications from outside

What was missing at the boundary and why it was added is in [integration-audit.md](integration-audit.md), how it
was tested in [integration-qualification.md](integration-qualification.md), what it costs in
[integration-performance.md](integration-performance.md). The application of these tests was written for
them. **No real external application has been connected.**

| Stage | Status | Evidence |
|-------|--------|----------|
| S9A boundary audit | PASS | [integration-audit.md](integration-audit.md); S8 as merged, qualified again: `s9a_baseline_receipt.json` |
| S9B lifecycle | PASS | `integration`, `external_governance`; [the life of an application](external-integration.md#the-life-of-an-application) |
| S9C shared resources | PASS | `external_resources`: 1 to 1,024 contexts, one table |
| S9D independent contexts | PASS | `external_contexts` |
| S9E dependencies | PASS | `external_dependencies`: equal to the serial reference in each of four ways of submitting |
| S9F governance | PASS | `external_governance`, `integration` |
| S9G native integration | PASS | `example_*`, `packages`: C, Rust, Python against the installed library |
| — another process (optional) | PASS | `local_service`, `external_service`, `example_local_service` |
| S9H local services in the desktop | PASS | `desktop_chat`, `service` in `desktop_session` |
| S9I integration qualification | PASS | `external_matrix`, `external_fixture latency`, `external_soak` |
| S9J consolidation | PASS | packages, images, virtual machines; [the guide](external-integration.md) |

Added to the suites of S8:

| Suite | Checks |
|-------|--------|
| `integration` | state and end of a context, listeners, shared runtimes, each way to suspend |
| `local_service` | the protocol from both sides, with peers that break every rule of it |
| `external_*` | the external fixture, stage by stage |
| `external_soak` | all of them in rounds beside a runtime that lives on; by `benchmarks/soak.sh` |
| `example_graph`, `example_revocation`, `example_local_service` | the programs of the documentation, the last one across processes and languages |
| `service` of `desktop_session` | the chat with a service on a runtime of its own: absent, crashing, hanging, coming back |

### Results for commit `550c32f`

* **Runtime**: 62 of 62 suites with GCC and Clang, release and debug, with GCC's address, undefined and thread sanitizers, and
  37 programs under Valgrind: `s9_runtime_receipt.json`. It says `PARTIAL` because the development host has no Clang sanitizers;
  GitHub has them and passed all of it on Ubuntu 24.04 and Arch with the same source digest (`fb78f980…`).
* **External fixture**: every stage three times, then 300 s of soak, in `s9_integration_receipt.json`. 41,594,367 requests, none
  missing, none twice.
* **Soak** of 600 s: the runtime plain and under both sanitizers, and the fixture. All passed. It ran with `1564db2`; no file of
  `src/` or `include/` has changed since.
* **Packages, desktop, images, virtual machines**: every stage passed in one run with `254a412`, which has the same source
  digest: `s9_environment_receipt.json`. Twelve virtual machines, with UEFI and BIOS, in software emulation.
* **Compared with S8**: no slowdown established, a faster start ([figures](integration-performance.md#compared-with-s8)).

| Measurement | S8 | S9 | |
|---|---:|---:|---|
| Image with desktop / without | 959,787,008 / 690,302,976 B | the same | rounded to 1 MiB; unpacked 138 / 41 kB more |
| Packages in them | 382 / 189 | 382 / 189 | |
| Start of the desktop, median of 60 | 92.5 ms | 88 ms | measured in turns in one system |
| Shell in the virtual machine, PSS | 27.0 MiB | 27.0 MiB | |
| Whole graphical session there, PSS | 135.0 MiB | 135.9 MiB | |
| Real shortage of memory over → lanes run again | | 1.3 s after the kernel says so | the kernel needs 94 s after the check begins |

Of 25 pictures that S8 has as well, 11 are the same to the last pixel. The others differ where they show the time, a measurement,
a port, a temporary name, or which element has the focus. The virtual machines took up to 24 % longer to
start than those of S8. A run some hours earlier took 74 s to the desktop, S8 78 s and this one 93 s; the computer was restarted
in between, and nothing that starts there was changed.

What the qualification itself found, and what was done:

| Found | By | Now |
|---|---|---|
| After the process was stopped or the machine slept, a local service turned everybody away for half a second | the session test of the chat | a greeting waits for the next measurement |
| A test of the fixture continued a step that could already have passed by itself | CI, once | the step says when it waits; the order that failed, forced, passes |
| Packages built side by side destroyed each other's downloads when the cache was empty | CI, once | one downloads at a time; three builds of three with an empty cache |
| The test of the Python binding looked once at what other threads do on their own time: whether a listener had been told, and whether joined threads were gone from `/proc` | CI, once | it waits for both, and passes with every callback delayed. Which of the two it was in CI is not known: its log was out of reach. A failed package build now prints what the test said |
| The test of the virtual machines asked a machine that was already shutting down how the restart had ended | the first run of all stages, once in 12 places | it does not ask; what follows is seen from outside, as before |
| After a shortage of memory, the desktop's machine had no lanes for more than two minutes, which was the limit of the test | the third run of all stages, once; eight other machines passed | not known whether the kernel still reported the shortage or the runtime was late: nothing had been written down. The test now asks both. In four machines the kernel needed 89 to 93 s, and lanes ran 1.3 s after it |

One soak of the fixture, before the second of these corrections, ended after about 280 of 300 s with a call that had failed, and the
script lost which one. The same error is likely, because the soak runs that stage in every round, but it is not proven.
Since the correction the soak has run for 48 minutes in all, 1,534 rounds, without a failure, and the script
keeps what was said.

The suites that open a runtime on the real host need some of its processors. While other programs use all of them
nothing is granted ([profiles](profiles.md)), and seven of these tests fail after 30 s: tried with a busy loop on each processor.

| Not covered | Why |
|---|---|
| A real external application | None was available; the fixture says nothing about any |
| More than 4 processors, physical computers | No hardware |
| Darwin | No Mac; [local procedure](local-qualification.md#darwin-x86_64-is-the-target-arm64-also-works). Local services do not exist there |
| Memory shared between processes | Deferred: [no measured need](integration-performance.md#another-process) |

## S10: devices, and a desktop of squares

What was missing for devices, and who decides what, is in [heterogeneous-architecture.md](heterogeneous-architecture.md), what
has been shown in [device-qualification.md](device-qualification.md). **No accelerator was available. No adapter has ever run on
hardware.**

| Stage | Status | Evidence |
|-------|--------|----------|
| S10A audit | PASS | [heterogeneous-architecture.md](heterogeneous-architecture.md) |
| S10B discovery | PASS | `device`: identity, adapters that find nothing or lie, the same device through two of them |
| S10C processors and nodes | PASS on one node | `topology`: recorded machines with several nodes and classes, this one live; [topology.md](topology.md) |
| S10D memory domains | PASS | `device`, `device_policy`, `device_faults` |
| S10E queues, operations, fences | PASS | `device_queue`, `device_stress` |
| S10F entitlement of devices | PASS | `device_policy`, `external_devices` |
| S10G CUDA adapter | PASS as far as it goes without a device | `cuda`, `cuda_qualify`, `qualification/cuda_contract.sh`; hardware `NOT_TESTED_NO_DEVICE` |
| S10H Vulkan adapter | PASS as far as it goes without a device | `vulkan`, `qualification/vulkan_software.sh`; hardware `NOT_TESTED_NO_DEVICE` |
| S10I Metal adapter | `DEFERRED_LOCAL_HOST` | `metal` with an imitation; never built on a Mac |
| S10J execution across devices | PASS | `heterogeneous`, `external_devices`, `external_device_matrix` |
| S10K integration kit | PASS | `example_devices`, `example_no_devices`, `python`, `packages` |
| S10L squares | PASS | `desktop_grid`, `metro`, `displays` |
| S10M launcher over the whole display | PASS | `metro`, `start`, `displays`, `two_displays` |
| S10N surfaces in surfaces | PASS | `desktop_relief` to depth 8, `desktop_grid` |
| S10O logo | PASS; not cleared for distribution | `desktop_logo`, [logo.md](logo.md) |
| S10P devices in the desktop | PASS | `desktop_apps`, `devices` in `desktop_session` |
| S10Q integration | PASS | [below](#results-for-commit-7035126); [device-qualification.md](device-qualification.md) |
| S10R consolidation | PASS | packages with adapters apart, both images, virtual machines; hardware stays `NOT_TESTED` |

Added to the suites of S9:

| Suite | Checks |
|-------|--------|
| `device`, `device_queue`, `device_policy`, `device_stress`, `device_faults` | the contracts of [devices.md](devices.md), one behaviour at a time and all at once |
| `heterogeneous` | chains and independent work across processors and devices, in the pool that exists |
| `topology` | processors, nodes and classes from recorded machines; placement |
| `cuda`, `vulkan`, `metal`, `backend_library` | the adapters against imitations, and what happens without them |
| `external_devices`, `external_device_matrix` | the external fixture with devices; 1 to 1,024 contexts |
| `metro`, `start`, `displays`, `two_displays`, `devices` of `desktop_session` | squares, both launchers, sizes, scales and places of displays, devices as the desktop shows them |

CI runs processors alone, simulated devices, the CUDA adapter and the Vulkan adapter each as a job of its own besides the whole.
A dependency that is missing there is reported as `NOT_TESTED`, not as a success and not as a fault of the adapter.

### Results for commit `7035126`

Everything below has the source digest `1491c53f…`, whatever its commit.

* **Runtime**: 83 of 83 tests with GCC and Clang, release and debug, with GCC's address, undefined and thread sanitizers, and
  49 programs under Valgrind: `s10_runtime_receipt.json`. It says `PARTIAL` because the development host has no Clang
  sanitizers; GitHub has them and passed all of it on Ubuntu 24.04 and Arch, and each path by itself.
* **External fixture**: every stage three times, then 300 s of soak, in `s10_integration_receipt.json`. 47,417,442 requests, none
  missing, none twice. 363,138 operations on simulated devices: 363,135 completed, 3 ended with the device that was taken
  away, which is what the test does once in every run.
* **Packages, desktop, images, virtual machines**: every stage passed in one run with `57a89ce`: `s10_environment_receipt.json`.
  Twelve virtual machines, with UEFI and BIOS, in software emulation; the disks in them stayed the same, byte by byte. 91 pictures
  are named there by their hash.
* **Compared with S9**: no slowdown of the runtime without devices is established; the desktop rests, starts and opens applications
  as before ([figures](device-qualification.md#the-same-without-devices-s9-and-s10)).

| Measurement | S9 | S10 | |
|---|---:|---:|---|
| Image with desktop / without | 959,787,008 / 690,302,976 B | 953,495,552 / 685,060,096 B | smaller because Arch dropped old firmware of Intel |
| Packages in them | 382 / 189 | 382 / 190 | `linux-firmware-amd` is a package of its own now |
| Whole graphical session in the virtual machine, PSS | 135.9 MiB | 135.6 MiB | |
| An idle runtime, RSS | 2.4 MiB | 2.5 MiB | |
| Its processor time | 0.21 ‰ | 0.24 ‰ | one measurement of 10 s each |
| Real shortage of memory over → lanes run again | 1.3 s | 1.3 s | after the kernel says so |

What went wrong on the way, and is in the tests now: reading the configuration again had become slower, and Metro left a picture
behind each time it was opened ([both](device-qualification.md#the-desktop)). Two threads of an imitation raced, and one outlived
its program. Arch moved firmware between packages while this was going on, and the core image lacked it until the check said so.

The soak ended with 2.3 MiB more than after its twelfth round, S9 with 32 KiB. Repeated for 300 s on a quiet machine with
a sample of the memory all along, it ended with 131 KiB less than after the twelfth round, and went up and down between 3.8 and
7.9 MB from the first minute to the last. The first figure was one such moment, not growth.

Not shown, in one place:

| | Status |
|---|---|
| CUDA on a device; Blackwell, Turing, several NVIDIA devices | `NOT_TESTED_NO_DEVICE` |
| Vulkan on a device, integrated graphics | `NOT_TESTED_NO_DEVICE`; lavapipe, which is software, passed |
| Metal, and everything else on a Mac | `DEFERRED_LOCAL_HOST` |
| Memory a real device shares with the computer; copies and contraction on hardware | `NOT_TESTED_NO_DEVICE` |
| Several memory nodes, more than 4 processors | recorded machines only |
| A physical computer started from the image | `NOT_TESTED` |

[physical-devices.md](physical-devices.md) has the procedures.

## R9: programs in processes of their own

What they are is in [managed-workloads.md](managed-workloads.md), which bytes are which in
[workload-accounting.md](workload-accounting.md), the frames in [workload-links.md](workload-links.md).
**The published Elpis host was read, and neither built nor started**
([elpis-compatibility.md](elpis-compatibility.md)).

| Stage | Status | Evidence |
|-------|--------|----------|
| R9A lifecycle | PASS | `workload`, `workload_stress`, `workload_faults` |
| R9B accounting | PASS | the same; `process_contained` for the limit and the measurements of the kernel |
| R9C supervision on Linux | PASS in virtual machines; `process_contained` is *skipped* where there is no delegated group | `process`, `process_cycles`, `process_contained`, `make workload-vm`, `systemd_vm.py` |
| R9D frames | PASS | `link`, `process` |
| R9E entitlement | PASS | `workload`, `workload_stress`, `process_contained` |
| R9F profile of Elpis | contract PASS, synthetic transport PASS, live `NOT_RUN` | `elpis_profile`, `elpis_transport`, `reference_check.py`, `aios-elpis-check` |
| R9G snapshot | PASS | `service`, `example_supervise`, `desktop_apps` |
| R9H integration | PASS within the bounds above | `r9_runtime_receipt.json`, `r9_workloads_receipt.json` |

| Suite | Checks |
|-------|--------|
| `workload` | every state and every call that does not fit it, handles after their time, entitlement that is there, zero, expired, taken away and back, what is charged and given back |
| `workload_stress` | 150,000 transitions by random calls, table and ledger compared after every 64; four threads at the same workloads |
| `workload_faults` | every allocation, every mutex and every answer of an adapter fails once; nothing is lost |
| `link` | the contract of frames; 200,000 operations on random streams |
| `process` | real programs: pieces, truncated frames, silence, floods, death, descendants, descriptors that must not be there, each step at which a start can fail |
| `process_without_clone3` | the same where the system has no `clone3`, as in many containers |
| `process_without_core` | the same where no core file is allowed to begin with, as under `sudo` |
| `process_cycles` | 1,820 processes one after the other and side by side; descriptors, children, heap and resident memory before and after |
| `process_contained` | memory and process limits hold, swap is off, a group is frozen and killed as a whole, processor time is limited, entitlement withdrawn from a program that computes |
| `elpis_profile` | every byte of both questions and both kinds of reply, each wrong in turn |
| `elpis_transport` | a stand-in that behaves as published: guard, 4,096 questions on each lane, one lane closed, both closed, its own end |
| `example_supervise` | the example against the installed library, seen with `aiosctl workloads` |

### Results for commit `4e90491`

* **Runtime**: 90 of 91 tests with GCC and Clang, release and debug, and with GCC's address, undefined and thread sanitizers;
  53 programs under Valgrind: `r9_runtime_receipt.json`. The other one is `process_contained`, *skipped* because this host has no
  delegated group. Clang's sanitizers are missing here, so the receipt says `PARTIAL`. On Arch the same with GCC 16.2, and it builds
  with Clang 23.1.
* **Containment**: under Linux 7.3.11 with nothing but cgroup v2, as an ordinary user, in two virtual machines: a minimal one, and the
  core image of S10 with systemd 263 and `aios-run --delegate`. Software emulation: the kernel is real, the times are not those of
  a computer. **Never on a computer itself.**
* **Counts**: 150,011 transitions compared with the ledger, 200,000 operations on frames, 1,820 processes in each of three
  environments: `r9_workloads_receipt.json`, with the latencies.
* **Packages, desktop, deployment**: the four packages of Arch built from this commit, with 49 checks of installing, using and
  removing them; the seven suites of the desktop; 136 tests of sticks and persistence. No new image was built.
* **Files**: 10,820 calls that open or make something, none of them for writing outside control groups.

What the full matrix and the systemd machine found is fixed and has a test: a hang between copying a process and `execve`, crashes
that reached `systemd-coredump`, a peak below the present, arguments that `systemd-run` changed, and starts in containers without `clone3`.

### Results for commit `02d5cd6`

The first run of all this on GitHub failed, in tests that assumed something about their surroundings. No limit, state or picture
that is shipped has changed for it; `r9r_environment_receipt.json` has each cause.

| Failed | Because | Now |
|--------|---------|-----|
| `process` in the packages | `sudo` allows no core file, so the workload got 0 and not 1; [a lower limit stays](managed-workloads.md) | what is expected follows from the limit of the test itself; `process_without_core` |
| `process` in a container | its first process collects nothing, and what was killed stayed as a zombie | the test collects it and sees what ended it |
| `desktop_grid` | the clock changed between two pictures when one scale took more than 9 s | the tiles paint a moment that stands still |
| `desktop_session` | 27 checks described the desktop before its wallpaper; also on `main` | they describe the one that is shipped |
| `service` of `desktop_session` | the window gave up on a hanging service later than the terminal | the test waits for the window |

* **Runtime**: 91 of 92 tests in every build, `process_contained` skipped. Here with GCC and Clang, and GCC's sanitizers
  (`r9r_runtime_receipt.json`, `PARTIAL` for want of Clang's); on GitHub, Ubuntu 24.04 and Arch, with Clang's as well.
* **Containment**: again in both virtual machines, `r9r_workloads_receipt.json`. **On a computer: BLOCKED**, and a green run on
  GitHub says nothing about it.
* **Desktop**: 7 suites, and 575 checks of whole sessions, here and on GitHub.
* **Packages**: built under `sudo`, installed, used and removed with 49 checks, here and on GitHub. 136 tests of sticks and persistence.
* **ABI**: no symbol of the base is gone or has another version, no public header of it has changed; `AIOS_1.4` has 32 calls.

## Coverage

| Requirement | Suites |
|-------------|--------|
| Deterministic resource arithmetic | `governor`, `fms_policy`, `model` |
| Publication translation and rollback | `publication`, `fault_injection` |
| Freshness, expiry, recovery | `fms_policy`, `admission`, `concurrency` (expiry race) |
| Ticket conservation | `authority`, `concurrency`, `model` |
| Admission and retirement concurrency | `concurrency`, `admission` |
| Resource contraction | `admission`, `publication`, `concurrency` |
| Shutdown and reclamation | `authority`, `fault_injection`, `concurrency` (close race), sanitizers |
| Source and ABI compatibility | `aios_substrate` (S0 test, unmodified), `abi`, header checks |
| Platform independence | `portability`, `adapters` |
| Host collectors | `host_linux` (recorded files), `host_smoke` (live machine) |
| Bounded timing | `timing`, `runtime_timing`, `memory_timing`, `async_timing`, `exchange_timing` |
| Lanes: identity, exhaustion, contraction, revocation and close races | `lanes`, `pool_faults` |
| Capacity 1-2-1-0-1-2, expiry while running, revocation while queued | `pool` |
| Backpressure, ordering, deferral, cancellation, shutdown while contracted | `pool` |
| Producers, resumes, cancels, context churn and capacity changes together | `pool_stress` |
| Creation, allocation and thread failure rollback | `pool_faults` |
| Reservation conservation, ledger-based headroom | `ledger` |
| Graduated contraction, independence from sampling rate | `graduated` |
| Arena arithmetic, ownership, exhaustion, fragmentation, handle reuse | `memory`, `memory_stress`, `memory_faults` |
| Scratch reuse and reclamation | `scratch` |
| References, rights, transfer, protection of sealed data | `resource` |
| Whole contexts, private budgets | `memory`, `resource`, `memory_stress` |
| Governance, telemetry loss, repeated contraction | `control`, `live_governance` |
| Completions, prerequisites, groups, cancellation races | `async`, `async_stress` |
| Channels, publications, retirement with messages outstanding | `exchange`, `exchange_stress` |
| All services under one workload | `unified` |
| Public embedding | `example`, `example_services` |
| Profiles, diagnostics, installed library, desktop, live system | [S7](#s7-packages-desktop-live-system) |
| Everything at once, for as long as wanted | `soak`; [S8](#s8-optimization-and-sustained-use) |
| Compatibility of the binary interface | `abi_exports` (names and versions), `packages` (programs in C, Rust, Python) |
| An application from outside, start to end | `external_*`, `example_*`; [S9](#s9-applications-from-outside) |
| Programs in processes of their own | `workload*`, `link`, `process*`; [R9](#r9-programs-in-processes-of-their-own) |
| Other processes | `local_service`, `external_service`, `example_local_service`, `service` of the desktop |

## R10: the machine as a graph, and an image for one machine

| Part | Status | Shown by |
|------|--------|----------|
| R10A graph, limits, format | PASS | `inventory`, `abi`, `abi_exports`, valgrind and sanitizers |
| R10B Linux | PASS on one virtual machine and on made-up trees; **no GPU of Intel, AMD or NVIDIA was read** | `inventory`, a comparison with `lscpu` and `/sys` |
| R10C macOS | what is made of answers: PASS; **the collector never ran** | `darwin_inventory`, compiled against stubs |
| R10D which device for what | PASS on made-up machines and two virtual cards; reliability `NOT_RUN` | `inventory`, `desktop_uefi`, `desktop_bios` |
| R10E image and bundle | PASS for a virtio and an Intel plan; the one with server firmware does not fit a stick and is refused | `target_plan`, three images, two bundles |
| R10F at the start | PASS in QEMU: `MATCH`, `PORTABLE`, `DIFFERS` | `qemu_test.py`, a bundle started from a disk image |

`runtime_timing` keeps callback time (`callback_ns`) apart from the runtime's own.
`dispatch_queued` is the whole cost between two callbacks on a busy lane;
`dispatch_from_idle` and `recovery_first_run` include the operating system waking
a thread.

All resource samples outside `host_smoke`, `live_contraction`, `live_governance`
and the examples are synthetic. Nothing here enforces a limit on the process or the
host, or runs a model.

### R10R: what R10 claimed too easily

| Part | Before | Now | Shown by |
|---|---|---|---|
| Memcheck in CI | `test_workload_stress` failed at `s.starts>=ENOUGH`; the receipt named the binary and no reason | the calling threads yield; the receipt has the class of a failure, its exit, time and first lines | `failure_report`; below |
| Planner | a snapshot whose GPU node was missing gave a plan without graphics and no unknown | refused, or a precise reason in `unknown` and `complete` false | `target_plan` |
| Start | a scan that was changing or cut was compared all the same | `MATCH`, `DIFFERS` and `PORTABLE` each need evidence of their own, everything else is `UNKNOWN` | `reconcile`, `qemu_test.py` |
| Claims of a bundle | an image with the right packages and another plan inside was accepted | refused, with both digests and what to build | `target_plan` |
| System partition | 1024 MiB; the plan with server firmware did not fit | 1536 MiB as schema 2; schema 1 as before | `test_bundle`, `test_assemble`, `test_loop_transaction` |
| Hardware | nothing to ask for | `aios-topology` | `topology_receipt`, `topology_observe`; **not run on hardware yet** |

**The failure in CI.** Memcheck runs one thread at a time, and the mutex of the table is not fair. Two threads that called
`step` without a pause held it nearly whenever their turn ended; the four owners, which have 20 s, got through with 205 to
some thousand starts, and 500 are asked for. There was no error of memory. It is older than R10: of 27 repetitions
on the base one failed in the same place, and neither the runtime nor that test had been changed. With a `sched_yield`
every 16th pass, outside of every lock, over 400 repetitions had no failure and no fewer than 700 starts. No number was lowered.

**A busy host.** With all processors taken by others the FMS grants nothing, and live programs are refused. That is
its purpose, and why `example_graph`, `example_devices`, `example_supervise`, `example_local_service`, `external_governance`
and `python` fail while an image is built beside them, on the base as well: they have a limited time in which work must be
permitted. Run them alone. `aiosctl` failed for the same reason after 4 s and now waits up to 50.

**What was run.** At `c6e2152`: all nine configurations, seven of them on this host and the two of Clang's sanitizers in CI,
which passed as a whole; Memcheck on 57 programs in the order of the suite; four images and four bundles, each started in
a virtual machine, with the answers `PORTABLE`, `MATCH`, `DIFFERS` and `DIFFERS` (there is no Intel or AMD device in such a
machine); the transaction on loop devices with both layouts. The bundles have 461 to 530 MiB free in their system
partition. The two that ask for hardware say nothing about hardware: **no computer was read, and no stick was written.**

## R10R2: memory, sessions and browser engines

Its arms, measurements and limits have a page of their own: [sessions-qualification.md](sessions-qualification.md). In short: accounts of physical memory
and breakers in the FMS, a graph of sessions, a store of compressed state in memory, a session keeper with an inspector, and an
optional browser engine in a process that is bounded by the kernel. All of it was run on virtual machines only, down to a machine of 4 GiB of
which another program took nearly everything. **No physical computer was involved.**

Faults that only the whole run found, all corrected:

- A program of R10R that supervises processes crashed with the new library: `aios_processes_adapter` fills in a structure of
  the caller's, and wrote the 16 bytes by which it had grown beyond the room the program had. It writes the first size again;
  `aios_processes_adapter_sized` gives the rest. No test of the new sources could show this, only the old programs.
- Users may not enter the directory of the layer below the live system, so the keeper could not say that it is in memory.
- A page that had just been read could not be reclaimed even in an emergency.
- In the inspector the names had no room left when the other columns were wide, and typing did not find a program then.
- A program that had just been put away sometimes came back at once. When the desktop reported anything of a window while that
  program was still closing, the keeper took it for a program that its user had started again. `tests/test_programs.c` reports
  at exactly that moment.
- A test of the governor read contexts that were still being made, when the computer was short of memory right at its start. Only
  the test was wrong.
- The endurance run took `MemAvailable` for all that is free. It is not: see [memory-authority.md](memory-authority.md).

## Receipts

| File | Contents |
|------|----------|
| `qualification/local_receipt.json` | S0 historical evidence, unchanged |
| `qualification/s1a_receipt.json` | S1A, pinned to its source commit |
| `qualification/s1_receipt.json` | S1 final on Ubuntu, pinned to its source commit |
| `qualification/s1_arch_receipt.json` | The same source commit on Arch Linux |
| `qualification/s2a_baseline_receipt.json` | S1 as merged, the S2 baseline, on Ubuntu |
| `qualification/s2_receipt.json` | S2 on Ubuntu, pinned to its source commit |
| `qualification/s3a_receipt.json`, `s3_`, `s4_`, `s5_`, `s6_receipt.json` | Each stage on Ubuntu, pinned to its source commit |
| `qualification/s3_s6_unified_receipt.json` | The final sources of S3 to S6 on Ubuntu |
| `qualification/s7_runtime_receipt.json` | The runtime with S7's additions on Ubuntu, full matrix |
| `qualification/s7_environment_receipt.json` | Packages, desktop, image and virtual machines; digests of all of them |
| `qualification/s8_runtime_receipt.json` | The runtime with S8's optimizations on Ubuntu, full matrix |
| `qualification/s8_environment_receipt.json` | Packages, desktop, both images and virtual machines of S8 |
| `qualification/s9a_baseline_receipt.json` | S8 as merged, measured again before S9 |
| `qualification/s9_runtime_receipt.json` | The runtime with S9's additions on Ubuntu, full matrix |
| `qualification/s9_integration_receipt.json` | The external fixture built against the installed library: every stage, latencies, soak |
| `qualification/s9_environment_receipt.json` | Packages, desktop, both images and virtual machines of S9 |
| `qualification/s10_runtime_receipt.json` | The runtime with S10's additions on Ubuntu, full matrix |
| `qualification/s10_integration_receipt.json` | The external fixture with simulated devices: every stage, latencies, soak |
| `qualification/s10_environment_receipt.json` | Packages, desktop, both images and virtual machines of S10 |
| `qualification/r9_runtime_receipt.json` | The runtime with managed workloads on Ubuntu, full matrix |
| `qualification/r9_workloads_receipt.json` | Managed workloads: real processes, virtual machines, measurements, the profile of Elpis |
| `qualification/r9r_runtime_receipt.json` | The same matrix after the corrections for GitHub |
| `qualification/r9r_workloads_receipt.json` | Managed workloads again, with the same source |
| `qualification/r9r_environment_receipt.json` | What failed on GitHub and why; packages, desktop, ABI, both runs there |
| `qualification/r10_environment_receipt.json` | The inventory, images and bundles for one machine, what three boots said, and what is not shown |
| `qualification/r10r_runtime_receipt.json` | The full matrix after the corrections of R10R |
| `qualification/r10r_environment_receipt.json` | Why CI failed; images, bundles, boots, the transaction on loop devices, digests of all logs |
| `qualification/r10r2_runtime_receipt.json` | The full matrix with the memory accounts, breakers and sessions of R10R2 |
| `qualification/r10r2_environment_receipt.json` | Packages, images, wheels, machines of 4 and 8 GiB short of memory, pages, Firefox, the endurance run, digests of all logs |
| `docs/optimization/s10.json` | S9 and S10 compared, runtime and desktop; what the bookkeeping for devices costs |
| `docs/optimization/measurements.json` | Every figure of the comparison with S7, and the soaks |
