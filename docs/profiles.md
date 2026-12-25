# Profiles

A profile is a choice of settings for one purpose. None is needed, each can be taken back, and
none changes the computer: no kernel setting, no service, no privilege.

| For | What to take | Back again |
|-----|--------------|------------|
| Core console | the *core* image, or the boot entry for the text console | start another entry |
| Default desktop | nothing: the shipped settings | `aios-config reset NAME` |
| Low-memory desktop | `aios-config preset low-memory` | `aios-config preset low-memory off` |
| Balanced | runtime profile `balanced` | name another one |
| High throughput | runtime profile `high-throughput` | |
| Low latency | runtime profile `low-latency` | |
| Conservative, idle | runtime profile `conservative` | |

`live` and `workstation` are there as before.

## Runtime profiles

They limit one instance of the runtime in one application. Applications name a file to
`aios_profile_load_tuned`; whoever writes none gets the defaults of the library. Copy one from
`/usr/share/aios/profiles` to change it ([runtime-configuration.md](runtime-configuration.md)).

```sh
aiosctl config list
aiosctl config show low-latency
aiosctl demo --profile low-latency --seconds 20      # and look at it: aiosctl status
```

Measured on a virtual machine with 4 processors (Xeon, 2.1 GHz) by `benchmarks/profiles.c`:

| | live | workstation | balanced | high-throughput | low-latency | conservative |
|---|---|---|---|---|---|---|
| Lanes in force here | 2 | 2 | 4 | 4 | 2 | 1 |
| Requests of 20 µs per second, as many as it takes | 56,000 | 53,000 | 140,000 | 142,000 | 54,000 | 32,000 |
| One request of 5 µs, 100 µs after the last: p50 / p99 | 36 / 95 µs | 72 / 233 | 36 / 79 | 78 / 207 | 21 / 88 | 27 / 134 |
| the same: processor time per request | 46 µs | 54 | 47 | 55 | 142 | 41 |
| One request every millisecond: p50 | 150 µs | 166 | 150 | 181 | 172 | 151 |
| Idle: processor time | 0.03 % | 0.06 % | 0.06 % | 0.03 % | 0.29 % | 0.03 % |
| Idle: proportional memory, 8 contexts | 0.8 MiB | 3.1 | 1.4 | 9.1 | 1.0 | 0.8 |

What this says, and what it does not:

- `low-latency` pays with processor time, and only helps if the next request comes within the
  time that a worker keeps looking (500 µs). For rarer ones the time is that of waking a
  thread, which no profile changes.
- `high-throughput` has room for 16 lanes. With 4 processors it is no faster than `balanced`.
- The more memory an arena has, the more bookkeeping is resident from the start.
- Lanes follow from the processors that are free: `(processors - reserved_cores - use by
  others) / cores_per_lane`, rounded down. With a whole number the slightest use by others
  costs a lane; therefore the profiles say 0.9.

## Low-memory desktop

```sh
aios-config preset                       # what there is
aios-config preset low-memory            # keeps a backup of your files, if you have any
aios-config reload
aios-config preset low-memory off        # takes back what is still as the preset had it
```

It sets three values in your own files. The one that matters is `display.acceleration = false`:
from the next session the X server draws without OpenGL and loads neither Mesa nor LLVM.
Programs that need OpenGL do not run then. The figures are in
[optimization/desktop.md](optimization/desktop.md).
