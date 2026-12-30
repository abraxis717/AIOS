# Runtime configuration and diagnostics

Nothing here is needed to use the library: an application can create every object
itself. A *profile* is a file with the limits for a complete set, which
`aios_instance_open` creates and `aios_instance_close` takes down in the documented
order ([`aios/instance.h`](../include/aios/instance.h)).

## Profiles

`aiosctl` looks for `NAME.json` in `~/.config/aios/profiles`, `/etc/aios/profiles` and
`/usr/share/aios/profiles`, in this order. An application names a file.

| Setting | Default | Meaning |
|---------|---------|---------|
| `name` | `default` | also the instance's name in diagnostics |
| `lanes` | 2 | callbacks that may run at once, and worker threads |
| `contexts` | 32 | contexts that may be resident |
| `queue.ready`, `.deferrable`, `.completions` | 256, 64, 128 | bounds; a full queue refuses |
| `objects.resources`, `.references`, `.ports` | 64, 256, 32 | handles |
| `memory.arena_mib` | 16 | fixed size of the arena |
| `memory.cap_mib` | 64 | everything obtained from the runtime |
| `memory.host_reserve_mib` | 256 | available memory never counted on |
| `memory.scratch_kib`, `.context_kib` | 64, 64 | per lane; expected per context |
| `memory.warning_available_mib`, `.critical_available_mib` | off | below: fewer lanes; none |
| `cpu.reserved_cores`, `.cores_per_lane` | 0, 0.25 | processors left alone; needed per lane |
| `cpu.placement` | `system` | which processors lanes may run on: `system`, `processors`, `cores`, `node`; see [topology.md](topology.md) |
| `cpu.reserved_processors` | 0 | logical processors that no lane uses; not with `system` |
| `sampling.interval_ms`, `.validity_ms`, `.recovery_samples` | 500, 2000, 2 | measuring the host |
| `execution.spin_us` | 20 | how long a worker without work, or an application waiting for completions, looks for more before it sleeps, at most; 0: not at all |
| `sampling.idle_interval_ms` | 1000 | measuring interval while nothing runs, at most half the validity; 0: as usual |
| `sampling.watch_ms` | 5 | shortest time between two looks at the available memory; 0: none |
| `sampling.pressure_events` | `true` | also listen to the kernel's notice of memory stalls, where it offers that |
| `memory.trim_after_ms` | 5000 | without an allocation for so long, free pages go back; 0: never |
| `memory.breakers` | `false` | memory breakers with limits that follow from this machine; see [memory-authority.md](memory-authority.md) |
| `memory.refuse_disk_swap` | `false` | no admission while a swap area on a device exists; needs breakers |
| `memory.gpu_shared_mib`, `.usable_mib` | 0, 0 | kept out for integrated graphics; act as if the machine had only so much |
| `sessions.…` | see the schema | bounds and times of the session graph, for programs that keep one; see [sessions.md](sessions.md) |
| `diagnostics` | `true` | serve snapshots |

What is absent keeps its default. An unknown name, a number out of range or a
contradiction is an error with the line, and nothing of the file is applied.
`aiosctl config validate FILE` checks a file, `aiosctl config show NAME` prints the
result. The schema is `config/schemas/runtime.schema.json`.

## Seeing what an instance does

An instance with diagnostics on listens on `$XDG_RUNTIME_DIR/aios/NAME.PID.sock` and
answers every connection with one JSON snapshot, at most 16 KiB. It reads nothing, so
it cannot be told to do anything. The directory belongs to you alone, and the
instance also checks who asks: only the same user and root get an answer. There is no
network access. The cost is one sleeping thread and, per question, the time to read
the counters.

| Command | Shows |
|---------|-------|
| `aiosctl status` | instances of your applications: what they may do and why |
| `aiosctl contexts`, `lanes`, `memory` | one aspect of them |
| `aiosctl devices` | what they have registered: state, entitlement, memory, and how old the measurement is |
| `aiosctl workloads [NAME]` | the programs they supervise: state, entitlement, reservation, limit and use of memory, links, why they ended |
| `aiosctl processors` | cores, kinds of core and memory nodes, as far as the system reports them |
| `aiosctl resources` | the host, the limits of your session, each instance's share |
| `aiosctl snapshot NAME` | the JSON |
| `aiosctl doctor` | whether the runtime can work on this machine |
| `aiosctl demo` | an instance in `aiosctl` itself with made-up work, to look at |

`status` exits with 3 if no instance answers. That is normal: no service runs in the
background, and an application need not serve diagnostics.

## Limits by the operating system

```sh
aios-run --memory 2G --cpus 4 --processes 200 -- my-application
```

puts the command into a control group of its own through your systemd user manager.
No privileges are needed and nothing remains afterwards. The kernel enforces these
limits on everything the command does, while a profile limits only what the runtime
gives out. Set the profile's `memory.cap_mib` below `--memory`. `--processors 2-5`
restricts the command to these processors, also where there is no systemd.

With `--delegate` the command may divide that group further. It runs in the subgroup `supervisor`, and
`AIOS_GROUP` names an empty subgroup `workloads` in which it can put each program that it starts, with
limits of its own ([managed-workloads.md](managed-workloads.md)). The limits above are then for all of them together.
