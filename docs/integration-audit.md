# Integration boundary: audit and plan (S9A)

What an independently developed native application can already do with the public
interfaces, what it could not do, and what S9 therefore adds. Checked against the
sources and by programs that include only installed headers.

## Starting point

| | |
|---|---|
| Base | `f3156b99b8e792d9a05392c0f7650ff5e3a217d9`, the merge of S8 into `main` |
| Tree | identical to the S8 development head `9d29407f0c74fa7074f8aae9ec8afc24eca16728` |
| Buildable sources | digest `0c0d79676dd5788083a036d04c04a5f9c083979e050ccca45ed7330898a3cafd`, the same as at the S8 qualified source `29cfcbf` |
| ABI | version 1; `AIOS_1` with 135 functions, `AIOS_1.1` with 16 |
| Baseline | `qualification/s9a_baseline_receipt.json`: 51 of 51 suites and 1,469,677 assertions in each of six arms, 35 programs under valgrind; `clang-asan-ubsan` and `clang-tsan` BLOCKED on this machine (no runtime installed) |
| Reference measurements | `qualification/s8_runtime_receipt.json`, `docs/optimization/`; reference results of one machine, not guarantees |

No earlier source than this repository's was available, so nothing here says anything
about parity with it.

## Compatibility matrix

*present*: sufficient as it is. *gap*: see below.

| Need of an application | Interface | |
|---|---|---|
| Native C program | headers, `libaios.so.1`, CMake and pkg-config files | present |
| Rust through its C interface | the same; `examples/rust_consumer` | present |
| Python through ctypes | `bindings/python/aios.py`; native callbacks do not touch the interpreter | present |
| Check of the ABI | `aios_abi_version`, `aios_version`, symbol versions | present |
| Its own configuration | `aios_profile`, `aios_tuning`, as structures or JSON | present |
| Long-lived runtime | `aios_instance_open_tuned`, `wait`, `get`, `close` | present |
| Its own completion queue in a runtime | `aios_async_create` on `parts.pool`, any number of them | present |
| Many independent contexts | `aios_context_admit`, bounded and entitled | present |
| State of a context found from its handle | none: every callback needed a table of the application's | **gap 1** |
| Shared data, stored once | `aios_resource_create`, `seal`, `acquire`, `aios_reference_*` | present |
| Data that belongs to the application | `aios_resource_adopt`, `aios_directory_limit_external` | present |
| Private data | `aios_memory_allocate` within the budget of the context | present |
| Asynchronous requests | `aios_async_submit`, `take`, `wait`, `notify` | present |
| Dependencies | `aios_request_spec.after` (4), `AIOS_TASK_ORDERED`, defer and resume | present |
| Groups | `aios_async_submit_group` (64) for submission, `width` for one callback | present |
| Messages and publications | `aios_port_*`, `aios_channel_*` in `aios/exchange.h` | present |
| Cancellation of one request | `aios_async_cancel`, `aios_lane_cancel_requested` | present |
| Ending everything of one context | handles of all its requests had to be kept | **gap 2** |
| Suspension | three existing ways, below | present |
| Revocation, contraction, recovery | FMS, control service; state and queues stay | present |
| Asking what is granted | `aios_authority_snapshot`, `aios_authority_lanes`, `aios_fms_get_status` | present |
| Being told that it changed, or that memory is short | only for whoever creates the control service, so not for users of `aios_instance` | **gap 3** |
| Several runtimes in one process | possible, but together they grant too much | **gap 4** |
| Orderly end | `aios_context_retire`, `aios_instance_close`, both repeatable | present |
| Another process | read-only diagnostics only | **gap 5** |
| Finding a local service, its version and state | none; the chat window knows HTTP endpoints | **gap 6** |

## Gaps

1. **State of a context.** `aios_drone` is what callbacks, completions and messages
   carry. An application had to keep a table from handles to its own state and guard it
   against stale handles, which the registry does already.
2. **Ending a context.** `aios_context_retire` releases blocks, references, ports and
   resources in one step, but answers `AIOS_BUSY` while requests are unfinished. Finding
   these was left to the application.
3. **Listening.** `aios_control_config.reclaim` is fixed when the control service is
   created. `aios_instance_open` creates it without one, so an application on an instance
   never hears that it should give memory back, and learns of zero entitlement only by asking.
4. **Several instances.** Every instance subtracts the processor time of its *process* from
   what the host is busy with, so it takes the work of a second instance for its own.
   Measured on 4 processors, each instance with 4 lanes of one core each and enough work:

   | instances | lanes granted, together | lanes executing, together |
   |---|---|---|
   | 1 | 3.20 | 3.20 |
   | 2 | 6.20 | 6.20 |
   | 3 | 9.20 | 9.20 |

   Memory corrects itself once pages are touched, processors do not. Nothing in the
   interface had promised otherwise: the documentation never said that instances share an entitlement.
5. **Other processes.** Handles, pointers and locks of the runtime mean nothing outside
   their process, and nothing translated them.
6. **Local services.** No common way to describe, find or test one.

## No gap: suspension

"Suspended" is not a state of the runtime and does not become one. A context that is
resident and has nothing submitted costs its memory and about 51 bytes of tables; it needs no thread
and no lane, and it stays as long as the application wants, at zero entitlement too.

| Wanted | Existing mechanism | Ends with |
|---|---|---|
| Nothing new runs | do not submit; the application decides what is ready | the next submission |
| Work already described waits, in order | an ordered request that defers: those after it stay held | `aios_async_resume` |
| One step waits for something outside | the same request, with `AIOS_TASK_DEFER` | `aios_async_resume` |
| Everything stops for lack of capacity | zero entitlement | recovery, by itself |

In all four accepted requests, references and private memory are conserved and no other
context is affected. `tests/test_integration.c` checks each of them.

## Plan

The smallest additions that close the gaps, all in the new symbol version `AIOS_1.2`.
Nothing existing changes its meaning, layout or symbol version.

| Gap | Addition | Where |
|---|---|---|
| 1 | `aios_context_set_state`, `aios_context_get_state` | portable core |
| 2 | `aios_async_end_context` | portable core |
| 3 | `aios_control_listen`, `aios_control_unlisten` | portable core |
| 4 | `aios_instance_open_shared`: the parts of a program join one runtime | service layer |
| 5, 6 | `aios/service.h`: a versioned protocol over a Unix socket, with both of its sides | service layer, Linux |

Deliberately not added:

- *An application object, a session, a second scheduler or a second kind of request.* With
  1 and 2 the context itself is the adapter: handle, state, private memory, references, ports
  and requests are found and ended through it.
- *A coordinator between instances.* It would have to divide processors and memory between
  parties that may not want to be divided. One shared runtime already has one entitlement, and needs
  no new policy. What it cannot reach (instances opened separately, other processes, a
  second copy of the library) is said where it is declared.
- *More prerequisites per request.* Four stay four. Wider joins are trees, or a request that
  defers until the application resumes it.
- *Automatic retries, failure of dependents, persistence.* These are decisions of the application.
- *Shared memory between processes*, unless measurements show that it is worth its rules.
