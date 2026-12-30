# Public ABI

ISO C11, usable from C++. `AIOS_ABI_VERSION` is 1. The headers are the
specification of each call; this page is the overview and the rules they share.
[abi-contracts.md](abi-contracts.md) has ownership, lifetimes, threads and callbacks,
memory of others, devices, and the use from Rust and Python.
[external-integration.md](external-integration.md) is the way in for an application of your own.

## Rules for every call

- Objects are opaque. `*_create` gives one to the caller, `*_destroy` ends it and
  returns `AIOS_BUSY`, changing nothing, while something depends on it.
- Handles (`aios_drone`, `aios_ticket`, `aios_task_id`, `aios_block`,
  `aios_resource`, `aios_reference`, `aios_request`, `aios_port`) are values. Each
  names its issuer and carries a number that is never used twice, so an outdated
  one is answered with `AIOS_STALE` and one from another object with `AIOS_FOREIGN`.
- Configuration structures are copied. Set them to zero first: zero is the default
  of every optional field, and `reserved` fields must be zero.
- On anything but `AIOS_OK` output parameters are zeroed or NULL, unless the header
  says otherwise, and the state is as before.
- Every call is safe from any thread, except where the header names one: a host
  sampler belongs to one thread, and `aios_control_step` to the caller that steps.
- No call blocks except `aios_pool_wait*`, `aios_async_take`, `aios_async_wait`, those of
  `aios_client_*` that take a time, each with a limit, and the `destroy` and `close` calls that
  join threads.
- Callbacks run with no AIOS lock held. What each may call is said where it is
  registered.

| Status | Meaning | Reaction |
|--------|---------|----------|
| `AIOS_OK` | Done | |
| `AIOS_REFUSED` | Not allowed now: entitlement, budget, rights, or closed | Wait for capacity, free something, or stop |
| `AIOS_BUSY` | Full, in use, or nothing there yet | Try again later |
| `AIOS_INVALID` | The call is wrong | Correct the program |
| `AIOS_STALE`, `AIOS_FOREIGN` | The handle is over, or not from here | Forget it |
| `AIOS_OVERFLOW` | A number is used up | Create a new object |
| `AIOS_NOMEM` | The host, or scratch for a lane, gave no memory | As for BUSY |
| `AIOS_INTERNAL` | A platform operation failed | Shut down |

## Calls

| Header | Purpose | Calls |
|--------|---------|-------|
| `api.h` | Lanes and tickets | `aios_authority_` create, create_lanes, publish, acquire, retire, snapshot, ticket_lane, lanes, close, destroy |
| | Identities | `aios_registry_` create, bind, admit, admit_entitled, begin, end, retire, count, counters, destroy |
| | Bare arithmetic | `aios_governor_` init, evaluate |
| `fms.h` | Policy and publication | `aios_fms_` create, tick, set_graduated, get_status, get_demand, classify, destroy; `aios_fms_policy_` init, evaluate |
| `control.h` | Governance in the background | `aios_control_` create, step, poke, get_stats, set_pace, get_pace_stats, listen, unlisten, destroy |
| `ledger.h` | Accounts | `aios_ledger_` create, bind, reserve, commit, rollback, release, get_usage, get_class, context_bytes, destroy |
| `memory.h` | Arena, private blocks | `aios_memory_` create, grant, allocate, free, pin, unpin, describe, get_account, trim, get_stats, destroy |
| `context.h` | Whole contexts | `aios_context_` admit, retire, get_status, set_state, get_state |
| `resource.h` | Shared resources | `aios_directory_` create, get_stats, limit_external, get_external_stats, destroy; `aios_resource_` create, adopt, seal, acquire, retire, transfer, describe |
| | References | `aios_reference_` data, share, transfer, release, pin, unpin, describe |
| `pool.h` | Execution | `aios_pool_` create, submit, submit_group, execute, resume, cancel, wait, wait_idle, task_state, set_spin, set_lock, trim, get_stats, get_direct_stats, close, destroy; `aios_lane_cancel_requested` |
| `async.h` | Completions | `aios_async_` create, submit, submit_group, resume, cancel, end_context, take, wait, set_spin, get_stats, close, destroy |
| `exchange.h` | Ports | `aios_exchange_` create, get_stats, destroy; `aios_port_` close, destroy, describe |
| | Messages, versions | `aios_channel_` create, send, receive; `aios_publication_` create, publish, acquire, acquire_version |
| `host.h` | Live measurements | `aios_host_platform`; `aios_host_sampler_` create, sample, watch, destroy; `aios_host_source`, `aios_host_look`; `aios_host_notifier_` create, status, destroy |
| `instance.h` | Everything from one profile (libaios) | `aios_profile_` defaults, parse, load, parse_tuned, load_tuned; `aios_tuning_defaults`; `aios_setup_` defaults, parse, load; `aios_instance_` open, open_tuned, open_shared, open_setup, wait, get, get_placement, devices, load_backend, close |
| `topology.h` | The system's processors and memory nodes; where lanes may run (libaios, aios_host) | `aios_topology_` create, describe, processor, get_node, get_class, device, destroy; `aios_placement_` defaults, create, threads, memory, describe, lane, destroy |
| `inventory.h` | What the machine is made of, as a graph; it only describes (libaios, aios_host) | `aios_inventory_` create, describe, unit, list, children, inside, find, relations, fact, get, json, summary, destroy; `aios_unit_name`, `aios_relation_name`, `aios_graphics_assess` |
| `diagnostics.h` | Snapshots for other processes (libaios) | `aios_diagnostics_` create, snapshot, destroy |
| `service.h` | Operations for other processes of the user (libaios, Linux) | `aios_service_` create, resume, get_state, get_stats, close; `aios_call_` describe, answer, piece_bytes, set_state |
| `client.h` | Using such a service, without a runtime (libaios, Linux) | `aios_client_` connect, describe, call, cancel, ask, next, descriptor, close |
| `device.h` | Devices: what may be held and started on them | `aios_devices_` create, attach, scan, detach, list, observe, step, get_stats, destroy; `aios_device_` describe, set_limits, get_status, domain, report_lost, remove; `aios_domain_get_status`; `aios_queue_` create, adopt, describe, destroy; `aios_allocation_` create, adopt, share, native, host, describe, release; `aios_operation_` begin, submitted, withdraw, complete, cancel, transfer, describe; `aios_fence_` create, import, signal, query, wait, await, release |
| `backend.h` | What an adapter for a kind of device implements; adapters found by name (libaios) | `aios_backend_` load, get, symbol, unload |
| `simulated.h` | A deterministic device, for tests | `aios_simulation_` create, backend, submit, advance, set_condition, fail, get_stats, destroy |
| `link.h` | Frames over a pair of streams | `aios_link_` create, send, receive, service, close, get_status, destroy |
| `workload.h` | Programs in processes of their own, whose memory and requests AIOS accounts for; what an adapter implements | `aios_workloads_` defaults, create, list, step, get_stats, destroy; `aios_workload_` register, admit, start, declare_ready, send, receive, step, drain, terminate, freeze, retire, get_snapshot, output |
| `process.h` | The adapter for that on Linux (libaios) | `aios_processes_` create, adapter, wait, descriptor, get_stats, destroy |
| `physical.h` | Figures of physical memory, each with its source and uncertainty | `aios_physical_` init, set, get, derive, check, name; `aios_figure_source_name` |
| `breaker.h` | When the FMS says no for lack of memory, and room for one operation | `aios_breakers_` defaults, init, observe; `aios_breaker_` refuses, name, state_name; `aios_fms_` set_breakers, get_breakers, report_physical, get_physical, claim |
| `session.h` | Applications, windows, documents and pages: what is resident, relevant, protected | `aios_sessions_` defaults, create, list, rank, reclaim, age, get_stats, destroy; `aios_session_` add, retire, find, relate, unrelate, neighbours, reach, set_flags, set_process, is_process, by_process, set_memory, set_user, rename, describe, descriptor, touched, focus, shrink, wake, get; names |
| `codec.h` | Compression for that | `aios_codec_builtin` |
| `version.h` | The loaded library (libaios) | `aios_version`, `aios_abi_version` |
| Adapters | POSIX | `aios_posix_platform`, `aios_posix_threads`, `aios_posix_lock_briefly`, `aios_posix_memory` |

Only `api.h` is needed for tickets alone. A pool adds `pool.h` and `fms.h`; the
rest is optional. `aios_context_admit` and `aios_context_retire` are the calls to
use once there is an arena, instead of those of the registry.

## Compatibility

`tests/test_abi.c` fixes the size and field offsets of every public structure on
64-bit hosts. S3 to S6 added headers and calls and changed no existing structure or
signature, so sources and objects written for S2 keep working. Checked by compiling
13 suites and the example of S2 against the S2 headers and linking them with the
S6 libraries: all pass but `ledger`, which expects memory class 4 not to exist; it
is now `AIOS_MEMORY_COMMUNICATION`, class 5 is `AIOS_MEMORY_DEVICE` since 0.10, and class 6 `AIOS_MEMORY_COMPRESSED`, so `AIOS_MEMORY_CLASS_COUNT` is 7. Status
values, reasons, classes and task results may be added in later versions; a program treats one
that it does not know as a failure. A change to an existing layout or meaning would
raise `AIOS_ABI_VERSION`.

For installation on Linux everything is one library: `libaios.so.1`, whose number is
`AIOS_ABI_VERSION`, and `libaios.a`. The shared one exports exactly the functions of
the public headers; the test `abi_exports` compares the two. The version node `AIOS_1`
holds what 0.7 exported and never changes, which the test checks as well. `AIOS_1.1` holds
the calls added in 0.8: a program that uses one of them is refused by an older library
when it starts, and every other program runs with either. `AIOS_1.2` does the same for the
24 calls added in 0.9: `aios_context_set_state` and `get_state`, `aios_async_end_context` and `set_spin`,
`aios_control_listen` and `unlisten`, `aios_instance_open_shared`, and all of `service.h` and `client.h`.
`AIOS_1.3` has what 0.10 added: `device.h`, `simulated.h`, `topology.h`, the `aios_setup` calls, the `aios_backend` calls, `aios_instance_devices` and `load_backend`, `aios_pool_finish` and
`aios_pool_get_external_stats`. `AIOS_1.4` has the 32 calls of `link.h`, `workload.h` and `process.h`. They were added after 0.10.0 and without a new number: until the next release `aios_version` does not tell the two apart. The same holds for `AIOS_1.5`, the 16 calls of `inventory.h`, and for `AIOS_1.6`: `physical.h`, `breaker.h`, `codec.h`, `session.h`, `aios_host_physical` and `aios_host_process_` started and memory, `aios_workload_get_usage` and `set_soft_limit`, and `aios_processes_adapter_sized`. Two structures that carry their size have grown at the end with it, `aios_workload_adapter` and `aios_setup`; both are still accepted in the size they had (`AIOS_WORKLOAD_ADAPTER_FIRST`, `AIOS_SETUP_FIRST`). A call that fills in such a structure without being told its size, `aios_processes_adapter`, goes on writing the first size and no byte more; the one that is told has the rest. Programs that embed the sources can still take the separate static libraries
`aios_core`, `aios_posix` and `aios_host`, and `-DAIOS_PACKAGE=OFF` leaves the
combined ones out. [arch-packages.md](arch-packages.md) covers installation,
[runtime-configuration.md](runtime-configuration.md) profiles and diagnostics.

## Start and stop

[`minimal_runtime.c`](../examples/minimal_runtime.c) is the least an application
needs, [`services_runtime.c`](../examples/services_runtime.c) uses everything and
shows both orders:

1. Adapters, authority, registry, ledger, arena, directory, exchange.
2. FMS, pool, async services, control service.
3. Contexts, resources, ports, work.
4. In reverse: control service, async services, pool, FMS; contexts and resources;
   exchange, directory, arena, ledger and registry, authority.

At zero entitlement the shutdown is the same, except that queued work is cancelled
(`AIOS_POOL_CANCEL`) since it could not run.
