# Managed native workloads

A managed workload is a program of its own, in a process of its own, that AIOS admits,
starts, bounds, watches and clears away. The application says which program, with which
arguments and which limit; AIOS never looks for programs, never restarts one and never
decides anything on its behalf. One thread serves all workloads.

| Read | For |
|---|---|
| this document | the decision, the states, ownership, entitlement, enforcement |
| [workload-accounting.md](workload-accounting.md) | which bytes are which, and when they are given back |
| [workload-links.md](workload-links.md) | the framed transport and the diagnostic streams |
| [elpis-compatibility.md](elpis-compatibility.md) | the profile for the published Elpis host |

## The decision

**Question.** Can the existing objects stand for a process that executes independently?

**Findings.**

1. Every AIOS object lives in one address space. A mutex, a ticket or a ledger slot cannot be
   handed to a program that was not linked to this library, and must not be: the program
   would then be able to damage the accounts. So the process gets nothing of AIOS. What it
   gets are pipes, and a limit that the kernel keeps.
2. What such a process *needs* from AIOS is what a context needs: an identity that no later one
   can be mistaken for, admission under the publication of the FMS, a budget in the ledger, and
   an end that gives everything back exactly once. `aios_registry` and `aios_ledger` do that
   already, and the FMS already counts both.
3. A reservation can be *drawn* in part (`aios_ledger_draw`, used by the arena): reserved and
   committed bytes change places and their sum stays. That is the relation between a limit and
   what a process uses of it at the moment. No new kind of account is needed, and memory is
   never charged twice.
4. The right to begin work is a ticket, for everybody. While a workload has requests without an
   answer it occupies one of the lanes that the FMS allows, like a callback of the pool: one
   lane, however many of its links are waiting, because the FMS never allows more lanes than
   there are contexts, and a workload is one context.
5. Revocation stops admission and tickets. It cannot stop a process, and does not claim to. What
   the kernel enforces (`memory.max`, `cpu.max`, `cgroup.freeze`, `cgroup.kill`) is a separate
   thing with separate evidence.

**Decision.** A managed workload *is* a context of the registry, whose private memory is in
another address space. Added is one bounded table in the portable core (`aios/workload.h`) that
holds the states of the process, and calls an adapter for what only an operating system can do.
There is no second authority, scheduler, registry or ledger, and no new class of memory.

```
 application ── aios/workload.h ── table of workloads (portable C11, no thread, no OS call)
                    │      │                  │
        a context of the   │ a reservation    │ a ticket while it has requests
        registry           │ of the ledger    │ of the authority
                    └──────┴───── FMS publishes ───┘
                                      │
                    adapter: aios/process.h (Linux: cgroup v2, clone, pidfd, pipes)
                                      │
                    the program: its own process, memory, control group; pipes only
```

**Rejected.**

- *A class of memory for processes.* The FMS estimates a context by the larger of an average and
  its budget. With a class of its own the same process would count as both.
- *Sharing the ledger with the process.* See finding 1; it is also what
  [local services](local-services.md#not-included) decided for clients.
- *A thread for every workload*, or one of AIOS's own. The table is served by whoever calls
  `aios_workloads_step`. The Linux adapter can wait for all of them at once.
- *Stopping a process when entitlement goes away.* It would lose accepted work, and contradict
  what revocation means everywhere else. An application that wants it can freeze or end the
  workload, by name.
- *Restarting.* A workload that is over is over. Who wants another one registers another one.

## In short

```c
aios_processes_create(&(aios_processes_config){.capacity=8,.group=getenv("AIOS_GROUP")},&processes);
aios_processes_adapter_sized(processes,&adapter,sizeof(adapter));    /* or aios_processes_adapter: without usage and soft limits */
aios_workloads_create(platform,NULL,&adapter,authority,&table);       /* NULL: the defaults */

aios_workload_register(table,&spec,&w);     /* a place, nothing else */
aios_workload_admit(table,w);               /* a resident context, and its memory kept free */
aios_workload_start(table,w,&launch);       /* a process */
for(;;) {
    aios_workloads_step(table,&next);
    aios_workload_get_snapshot(table,w,&now);
    /* send, receive, or decide that it is enough */
    if(next)aios_processes_wait(processes,next);
}
```

A whole program is [examples/external/supervise.c](../examples/external/supervise.c). To give it a
control group of its own, without being the superuser and without changing anything of the
system:

```
aios-run --memory 2G --delegate -- ./my-supervisor
```

`aios-run` asks systemd for a scope with `Delegate=yes`, moves the program into the subgroup
`supervisor`, and names the subgroup for workloads in `AIOS_GROUP`. All of it ends with the
program. Any other way to a delegated group of cgroup v2 is as good.

## States

| State | Holds | Goes on to |
|---|---|---|
| REGISTERED | a place in the table | ADMITTED by `admit`; gone by `retire` |
| ADMITTED | also a context and its reservation | STARTING by `start`; gone by `retire` |
| STARTING | also a process, which is not ready yet | RUNNING when it is; STOPPING when its time is over |
| RUNNING | the same | DRAINING by `drain`; STOPPING by `terminate` |
| DRAINING | the same; takes no requests | asked to end once the last request is over; STOPPING when its time is over, if `escalate` |
| STOPPING | the same; it has been killed | CLEARING when its end has been collected |
| CLEARING | what the process held is being removed | ENDED or FAILED when the system has confirmed it |
| ENDED, FAILED | its place, its name, why it is over, its last output | gone by `retire` |

The process may end by itself in any state that has one; CLEARING follows. A call that does not
fit the state answers `AIOS_INVALID`, is counted, and changes nothing. A handle is place,
generation and table: after `retire` it is `AIOS_STALE` for ever, also when the place is used
again. A place whose 2^32 generations are used up is not used again.

`start` may fail at any point, from the arguments to `execve`. What had been made until then is
taken back in the reverse order, now or by the next steps, the state is FAILED, and the
statistics of the adapter name the step and the system's error. A failed start counts as a start
and as a failure, never as a process that is still there.

ENDED is an end that somebody wanted: exit status 0, the signal of a drain, `terminate`. All
others are FAILED, with a cause: exit code, signal, memory limit, not started, not ready in
time, overdue. A program that had to be killed because it did not drain in time is FAILED.

## Who owns what

| Object | Owner | Until |
|---|---|---|
| place, handle | the application | `retire` |
| context, reservation | the table | the end of the process is confirmed, or `retire` before a start |
| execution lane | the table | the last outstanding request is answered or given up |
| process, control group, pipes | the adapter | `clear` has answered `AIOS_OK` |
| specification, launch | the application | the call has returned; all that is needed is copied |
| the memory of the table | the table, charged as metadata when it is created | `aios_workloads_destroy` |

Destroy in the order table, adapter, and then the rest of the runtime. Each of them answers
`AIOS_BUSY` while something of it is in use, `aios_instance_close` as well.

There is no thread. `aios_workloads_step` does one bounded round: it looks at the process, reads at
most a few blocks of each diagnostic stream, serves each link once, decides, and asks the adapter
for at most four things. Several threads may call everything; two of them are never at the same
workload.

## Entitlement and enforcement are different things

| | Decided by | Valid entitlement | Missing, expired, zero or draining |
|---|---|---|---|
| registering | capacity of the table | yes | yes |
| admission | FMS: contexts and memory | yes | `AIOS_REFUSED` |
| start | FMS: the publication is valid | yes | `AIOS_REFUSED`, still ADMITTED |
| a request | FMS: lanes | yes | `AIOS_REFUSED`; what is under way goes on |
| an answer, diagnostics, a snapshot | nobody | yes | yes |
| drain, terminate, retire, clearing | nobody | yes | yes |
| memory of the process | the kernel, `memory.max` | the same limit | the same limit |
| processor time of the process | the kernel, `cpu.max` if asked for | as asked for | **the same: it goes on** |

**Withdrawing an entitlement does not stop a process.** It ends what AIOS gives: admissions,
starts, requests. A program that computes without being asked computes on. The test
`process_contained` shows that: with no entitlement at all a busy program got about 290 of 300 ms. Who
wants it to stop says so: `aios_workload_freeze` (measured: 0 of 300 ms), `drain` or `terminate`.
Nothing here does that by itself, because a request that was accepted under a valid entitlement
is work that nobody may lose.

A workload can always be cleared away, whatever the FMS says: no state waits for an entitlement
to be ended.

## What the Linux adapter does

Before there is a process: the control group is made, `memory.max`, `memory.swap.max` (0),
`memory.oom.group`, `pids.max`, `cgroup.max.descendants` (0) and if asked for `cpu.max` are written
and **read back**; pipes are made. Then `clone3` creates the process inside that group
(`CLONE_INTO_CGROUP`). It waits at a gate until the parent has seen it there, alone. Only then it
goes on: session of its own, death with its supervisor, umask 077, directory `/`, its descriptors
where it wants them and no others, limits for core files (see below), written files (0 unless
asked for) and descriptors, `no_new_privs`, all signals as at the start, `execve` with exactly the arguments
and the environment that were given. There is no shell and no `PATH`. From the copy to `execve` there are only
system calls: whatever lock another thread held when the copy was made cannot matter.

**No core file.** The limit is 1 byte, soft and hard. That is less than any core file, and the one value
with which the kernel does not call a program for cores either (`systemd-coredump`): with 0 it does.
A limit that is lower already is never raised. So where the supervisor itself may have 0 at most, as
under `sudo`, the program gets 0: there is no core file, but where the system hands cores to a program
that program is told of a crash, and what it keeps is its own decision.

At the end `cgroup.kill` reaches every process in the group, also those that have left the
session. `clear` answers `AIOS_OK` only when the first process has been collected, the group is
empty and the kernel has removed it.

| Needed | Otherwise |
|---|---|
| Linux 5.14 with `clone3`, cgroup v2, a delegated group with the memory and pids controllers | `aios_processes_create` is `AIOS_REFUSED` |
| not the superuser, or `AIOS_PROCESSES_AS_ROOT` | `AIOS_REFUSED` |

`AIOS_CONTAIN_NONE` does without groups (and without `clone3`, which filters of containers often do not allow), for tests and for where that is acceptable. Then no limit
is enforced on memory, none is reported (the ceiling is *unknown* in a snapshot, not the one that
was asked for), and a descendant that has left the session is not found again.

**It is not a sandbox.** The program has the rights of the user who starts it: it can read that
user's files, use the network and signal that user's other processes. It could also write to its own control
group; a limit above its reservation is noticed at the next measurement and is the end of the
workload. Isolation against hostile programs needs another user or namespaces, and is not here.

## What can be seen

`aios_workload_get_snapshot` copies the state of one moment and hands out no pointers. The
[diagnostics socket](runtime-configuration.md) has the same as `workloads`, at most twelve of them and never
more than 16 KiB with everything else, `aiosctl workloads` prints it, and System Properties has a
row for each under Runtime. What nobody has measured is `null`, "unknown" or "not known", never
zero. There is no history: the numbers are of now, the last output is a ring of fixed size, and
of what is over there is one cause until it is retired.

## Limits of this design

- The processor time of a workload that holds a lane is counted by the lane. The sampler, which
  sees only the whole host, has it among the load of others, so the FMS takes it off again: as
  much as the latest measurement of the workloads found, at most what their lanes stand for,
  and only while that measurement is recent. A workload that computes without a lane is load
  like any other. (Up to R10R it was counted twice.)
- Without a control group (`AIOS_CONTAIN_NONE`) only the anonymous memory of the first process
  is drawn on its reservation. Pages of files belong to all that map them and are still
  available; counted at each process they would be there many times.
- The table is scanned: a step is proportional to the number of workloads. The usual capacity
  is 8, the most 1024.
- Numbers of memory are as old as the interval between two measurements (100 ms unless set).
- Two supervisors know nothing of each other's workloads. Two instances of the runtime never did.
- Only Linux has an adapter. The portable part is tested everywhere with a scripted one.

## Evidence

| Claim | Test | Where |
|---|---|---|
| states, stale handles, conservation, entitlement, faults at every step | `workload`, `workload_stress`, `workload_faults` | everywhere, no process |
| frames | `link` | everywhere |
| starting, ending, pipes, descriptors, nothing left | `process`, `process_cycles` | Linux, real processes |
| limits of memory, processes and processor time; freezing; killing a whole group | `process_contained` | only with a delegated group; otherwise *skipped* |
| the same without such a host | `make workload-vm KERNEL=…` ([qualification/workloads](../qualification/workloads)) | a real kernel in a virtual machine |
| `aios-run --delegate` | `qualification/workloads/systemd_vm.py` | a real systemd in a virtual machine |

`benchmarks/workloads.c` measures; results are in the [receipt](../qualification/r9_workloads_receipt.json).
