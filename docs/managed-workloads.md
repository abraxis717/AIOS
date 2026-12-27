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
4. The right to begin work is a ticket, for everybody. A request that a process is working on
   occupies one of the lanes that the FMS allows, like a callback of the pool.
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
        a context of the   │ a reservation    │ a ticket for each request
        registry           │ of the ledger    │ of the authority
                    └──────┴───── FMS publishes ───┘
                                      │
                    adapter: aios/process.h (Linux: clone3, cgroup v2, pidfd, pipes)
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
