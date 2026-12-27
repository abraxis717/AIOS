# Compatibility with the published Elpis host

[Elpis](https://github.com/abraxis717/Elpis) publishes a native runtime in C and Rust whose
program `elpis_cognitive_host` expects a supervisor: somebody who gives it six pipes, a control
group and the right moment to end. This document compares what it asks for with what
[managed workloads](managed-workloads.md) give. AIOS does not contain, need, build or start any
part of Elpis.

| | |
|---|---|
| Reference | commit `182064efd19c00eb79e3698d0c16583d532bb11a`, tree `f5bc606cfc3b9d53098b832ec61c50fda07b994d` |
| Read | `source/native/runtime/model_protocol` and `ELPIS_SYSTEM.json`; SHA-256 of each file in [reference_check.py](../qualification/elpis/reference_check.py) |
| Profile | [src/integration/elpis](../src/integration/elpis): data and checks; optional (`AIOS_ELPIS_PROFILE`), not in the library, not installed |

If the published source says something else than this page, it is right and this page is old.

## Four answers, not one

| | Asks | How | Result |
|---|---|---|---|
| Static contract | can AIOS express everything it asks for? | `aios-elpis-check`, test `elpis_profile`, `reference_check.py` | PASS |
| Synthetic transport | do frames, numbers, deadlines and ends work with a program that behaves as published? | test `elpis_transport` with a stand-in | PASS |
| Host prerequisites | could it run *here*? | `aios-elpis-check` on the machine in question | depends on the machine |
| Live external runtime | does Elpis run under AIOS? | not done | **NOT_RUN** |

The first two do not add up to the fourth. The stand-in
([elpis_contract_guest.c](../tests/fixtures/elpis_contract_guest.c)) was written from the published
contract. If that was misread, both sides misread it in the same way, and only the real program
can show it.

## Matrix

| Published requirement | Where | Given by AIOS |
|---|---|---|
| Linux on x86-64, not the superuser, no effective or permitted capabilities | `ipc_guard.c` | checked by `aios-elpis-check`; the adapter refuses to run as the superuser unless told otherwise |
| no arguments | `host_main.rs` | arguments are passed as they are given; the profile gives only the name |
| one task, only private mappings | `ipc_guard.c` | a new program after `execve`; the profile sets `pids.max` to 1 |
| standard output and error: anonymous pipes, write only | `ipc_guard.c` | the two diagnostic streams |
| 3 and 5 read only, 4 and 6 write only; nonblocking; no `O_DIRECT`, no `O_ASYNC` | `ipc_guard.c`, `model_ipc.c` | the descriptor map of the launch, `AIOS_LAUNCH_NONBLOCKING` |
| six different pipes | `ipc_guard.c` | one new pipe for each stream |
| `PIPE_BUF` at least 2312 | `ipc_guard.c` | 4096 on Linux |
| cgroup v2 alone, one line in `/proc/self/cgroup` | `ipc_guard.c` | the system; a hybrid hierarchy is not enough |
| `memory.max` between 128 MiB and 4 GiB | `ipc_guard.c` | the ceiling, required to be enforced |
| `memory.swap.max` 0, nothing swapped | `ipc_guard.c` | always |
| **no swap on the whole machine** | `ipc_guard.c` | only looked at: AIOS never changes swap |
| Landlock ABI 5 or later (Linux 6.10), seccomp filters, `close_range` | `ipc_guard.c` | only looked at; nothing AIOS sets keeps the program from using them |
| ready: `GUARD_ARMED=PASS ABI=n` on standard output | `ipc_guard.c` | `AIOS_READY_LINE`, compared as a whole line with the ABI of this kernel |
| frames of 1 to 2308 bytes after 32 bits of length, in one write, never continued after a part of it | `model_ipc.h`, `model_ipc.c` | [links](workload-links.md) do the same on their side |
| one reply at a time on each lane | `model_ipc.c` | one request at a time on each link |
| numbers from 1 without a gap, at most 4096 on each lane | `host_loop.rs`, `model_dispatch.rs` | `elpis_ask` counts, refuses the next one, and does not use up a number for what was not sent |
| the wrong number, length or operation ends the lane; no reconnection | `host_loop.rs` | a lane that is over stays over; the other goes on |
| ends well when both lanes are closed: `HOST_LOOP_CLOSE=PASS`, status 0 | `host_loop.rs` | `AIOS_STOP_BY_INPUT` |
| life of at most 65,536 rounds of up to 100 ms | `host_loop.rs` | the end is noticed as exit status 1; nothing starts it again |
| 125 when the guard refuses | `ipc_guard.c` | exit code in the snapshot, the reason among the diagnostics |

## Where it differs from what one might expect

- **It ends by itself.** An idle host is over after 65,536 rounds, at most 1 hour 49 minutes, with
  status 1. That is part of the contract, not a failure of supervision, and still FAILED.
- **Closing one lane is not a shutdown.** It ends only when both are closed. AIOS closes both at once.
- **It closes descriptor 0 and all from 7 on.** Nothing may be passed there.
- **Its 64 MiB** (`RESIDENCY_MAX_BYTES`) bound its application payload. The profile shows them as
  *declared* and does not compute with them; the least ceiling its guard accepts is twice that.
  See [workload-accounting.md](workload-accounting.md#a-payload-is-not-a-process).
- **Standard output and error need not be nonblocking**, and are not.
- The whole contract is of one version. Another commit needs `reference_check.py` first, which
  compares every number and says which line is different.

## Two questions and nothing else

`elpis_ask` can form exactly two requests: `INSPECT` on the model lane and `STATUS` on the operator
lane. Both only read. Their replies have exactly 160 (or 32, a refusal) and 128 bytes, and everything
in them that is fixed is compared: magic, version, operation, number, length, reserved bytes, and the
zeros where there is no coordinate. Any difference ends the lane.

There is no function for `LOOKUP`, `READ_ROW`, `PROPOSE_ADAPT`, `REVIEW`, `APPROVE` or `REJECT`, and none
is to be added here. Approval belongs to whoever is trusted with the operator lane by the owner
of the Elpis session. A supervisor that could approve would be that person. `STATUS` tells whether a
proposal is waiting; the profile hands that number on and does nothing with it.

## Before a first live run

It needs the decision of the owners of both projects, and then:

1. A build of `elpis_cognitive_host` from the commit above, made and identified by its own project,
   with its SHA-256. AIOS does not build it.
2. A machine for which `aios-elpis-check` says `HOST_PREREQUISITES=PASS`, inside
   `aios-run --delegate`: cgroup v2 alone, no swap at all, Linux 6.10 or later with Landlock enabled.
   Machines with swap or zram do not qualify, and AIOS will not turn it off.
3. A reservation found by measurement. Begin with 1 GiB, and look at `peak_bytes`.
4. `reference_check.py` against the very source that was built.
5. A run in this order: ready; one `STATUS`; one `INSPECT`; drain; status 0 and
   `HOST_LOOP_CLOSE=PASS`; nothing left in the group. Then the same with an entitlement that is
   withdrawn while it runs, and with a kill.
6. Its result under its own name, `LIVE_EXTERNAL_RUNTIME`, and not in place of one of the others.
