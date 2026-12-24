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
| macOS x86_64 and arm64 | The CI jobs on the pull request. Results belong to the run for a given commit; no macOS receipt is committed |

S1 as merged (`9ac5c02`), re-run before S2 on Ubuntu: `s2a_baseline_receipt.json`,
18/18 tests and 898434 assertions per arm. Its source manifest
(`3dc68007...`) is the one the CI jobs for `f69ad70` reported on Ubuntu (Clang
sanitizers included), Arch and macOS x86_64 (17/17).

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
| Bounded timing | `timing` |

All resource samples outside `host_smoke` are synthetic. Nothing here measures
physical resource enforcement or runs a model.

## Receipts

| File | Contents |
|------|----------|
| `qualification/local_receipt.json` | S0 historical evidence, unchanged |
| `qualification/s1a_receipt.json` | S1A, pinned to its source commit |
| `qualification/s1_receipt.json` | S1 final on Ubuntu, pinned to its source commit |
| `qualification/s1_arch_receipt.json` | The same source commit on Arch Linux |
| `qualification/s2a_baseline_receipt.json` | S1 as merged, the S2 baseline, on Ubuntu |
