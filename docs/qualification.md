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

A longer soak of the lifecycle stress:

```sh
AIOS_STRESS_ROUNDS=400 ./build/test_pool_stress
```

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
| Bounded timing | `timing`, `runtime_timing` |
| Lanes: identity, exhaustion, contraction, revocation and close races | `lanes`, `pool_faults` |
| Capacity 1-2-1-0-1-2, expiry while running, revocation while queued | `pool` |
| Backpressure, ordering, deferral, cancellation, shutdown while contracted | `pool` |
| Producers, resumes, cancels, context churn and capacity changes together | `pool_stress` |
| Creation, allocation and thread failure rollback | `pool_faults` |
| Reservation conservation, ledger-based headroom | `ledger` |
| Graduated contraction, independence from sampling rate | `graduated` |
| Public embedding | `example` |

`runtime_timing` keeps callback time (`callback_ns`) apart from the runtime's own.
`dispatch_queued` is the whole cost between two callbacks on a busy lane;
`dispatch_from_idle` and `recovery_first_run` include the operating system waking
a thread.

All resource samples outside `host_smoke`, `live_contraction` and `example` are
synthetic. Nothing here measures
physical resource enforcement or runs a model.

## Receipts

| File | Contents |
|------|----------|
| `qualification/local_receipt.json` | S0 historical evidence, unchanged |
| `qualification/s1a_receipt.json` | S1A, pinned to its source commit |
| `qualification/s1_receipt.json` | S1 final on Ubuntu, pinned to its source commit |
| `qualification/s1_arch_receipt.json` | The same source commit on Arch Linux |
| `qualification/s2a_baseline_receipt.json` | S1 as merged, the S2 baseline, on Ubuntu |
| `qualification/s2_receipt.json` | S2 on Ubuntu, pinned to its source commit |
