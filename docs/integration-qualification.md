# The external fixture

`qualification/external` stands for an application that somebody else has written. It is a
project of its own, finds AIOS with `find_package`, includes installed headers only, and links the shared
library. No header of `src/` or `tests/` is in it. It computes something of its own, decides
itself what depends on what, and compares every result with a serial reference that does not use AIOS.

It is synthetic. It says that the interface carries such an application, and nothing about any real one:
none has been connected.

```sh
cmake -S qualification/external -B build-fixture -DCMAKE_PREFIX_PATH=/where/aios/is/installed
cmake --build build-fixture
./build-fixture/external_fixture                      # all stages, half a minute, and 20 s of soak
./build-fixture/external_fixture --report r.json --seconds 600 soak
```

In the repository the stages are also tests (`ctest -R external_`), so they run under the sanitizers
and in CI. The packages are checked with a fixture that was compiled against them.

## The application

* **Shared**: a table of 256 KiB, or 16 MiB where memory is measured, registered once with `aios_resource_adopt`. Every context reads
  it at the same address.
* **Private**: a state of 208 bytes per context, in memory from the context's budget. Every step changes it depending on what it was,
  so that a step that is missing, repeated, in the wrong order or applied to another context changes all that follow.
* **Reference**: `model.c`, a loop. States are compared as bytes.
* **Capacity**: declared by the fixture, not measured, through the public `source` of the control service, because
  the tests need a certain number of lanes at a certain time. Contractions to zero are therefore real decisions of the
  FMS on made-up samples. Two runtimes in one process, and the programs in `examples/external`, run on live
  measurements of the host.

## Stages

| Stage | Shows |
|---|---|
| `resources` | 1, 8, 32, 128, 256, 512 and 1,024 contexts read one table: one resource, one address, that many references. Resident memory grows by the contexts, not by the table. Pinned data survives release and retirement. `release` is called once, after the last reference, whoever has it. Stale, foreign and unauthorized handles are refused. Contexts come and go in several threads and the counts agree |
| `contexts` | Contexts at different speeds. One is suspended, in each of the ways that [external-integration.md](external-integration.md#conditions) lists, and the others go on; one retires in the middle and the others go on; blocks of one cannot be reached through the handle of another; the number of lanes changes and the number of contexts does not |
| `dependencies` | A chain; two independent chains; a field in which each step needs two neighbours; one step, then 64 at once, then joined again by eights; three random graphs of 4,000 steps. Each in four ways: submitted when ready, handed over with up to four prerequisites to wait for, in groups, and several steps in one callback. Then a dependency that comes late, one that never comes and is cancelled, completions that overtake each other, and random graphs while lanes are taken away and given back. All results equal the reference |
| `governance` | The whole life in numbers: admission until it is refused, refused allocation, 4 → 2 → 1 → 0 lanes while callbacks run, retirement and release at zero, recovery without submitting anything again, a listener that hears every change, everything released at the end. Then two runtimes in one process, separate and shared, with the lanes they are granted together |
| `service` | A second process offers a service. Several peers at once, each with a state of its own over there, a stream with a piece for every step, cancellation, messages that are too long and operations that do not exist, zero entitlement behind the socket and recovery; the process is killed within a call and started again. Peers that break the protocol or do not read are in `tests/test_local_service.c` |
| `matrix` | 1, 8, 32, 128, 256, 512 and 1,024 contexts with 1, 2, 4 and 8 lanes: throughput, fairness and equality with the reference, in each of the 28 combinations |
| `devices` | Contexts with memory on two simulated devices, one with memory of its own and one that shares the computer's; the same steps there and on processors; one device taken away while everything else goes on, and given back; a fence; the second device lost with what was on it. Results equal the reference |
| `device_matrix` | 1 to 1,024 contexts with no, one and two devices: equal to the reference, and the number of threads depends on the devices, never on the contexts ([device-qualification.md](device-qualification.md)) |
| `latency` | What a call, a submission, a callback, a completion, a contraction, a recovery and a message to another process cost. The figures are in [integration-performance.md](integration-performance.md) |
| `soak` | One runtime lives on under random use by two threads, while all other stages come and go beside it in rounds. After every round it is brought to a stop: every request has ended and been taken, every reference, block and ticket has been given back, results equal the reference, and memory does not grow |

After each stage the fixture asks the runtime for its counters and requires that they agree: accepted = completed +
failed + cancelled = taken, none twice; references, blocks and reserved bytes as many as at the start; no lane
outstanding; every thread joined.

## Required tests

| Required | Where |
|---|---|
| Shared resource identity, memory conservation | `resources` |
| Private isolation, independent progress, context retirement | `contexts`, `matrix` |
| Dependency correctness, request ordering | `dependencies` |
| Completion uniqueness | counters after every stage, `soak` |
| Revocation during execution, zero entitlement, recovery | `dependencies`, `governance`, `service` |
| Cancellation, deferred execution | `dependencies`, `contexts`, `soak` |
| Resource exhaustion | `governance`, `resources` |
| Foreign and stale handles | `resources`, `contexts` |
| Concurrent submission | `soak`, `service`; `async_stress` among the tests |
| Restart of a process | `service` |
| Shutdown | every stage |

## Not covered

A real application. Processors with more than four cores: eight lanes were run on four processors, which shows that it is
correct and says nothing about speed. Physical computers. macOS, where the fixture has not been built; there is no
local service there. Accelerators: the devices of this fixture are simulated and compute nothing.
