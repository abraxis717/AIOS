# Autonomous governance

`aios/control.h`. One service per runtime, on a thread of its own, or without a
thread, one `aios_control_step` at a time. It samples, hands the sample to the
FMS, and follows the consequences through. The FMS alone decides the entitlement.

```c
aios_control_config c = {
    .interval_ns = 100000000,            /* well below the sample validity */
    .sample = aios_host_source, .source = sampler,
    .reclaim = give_back, .user = app,   /* optional */
};
aios_control_create(&threads, &c, fms, &control);   /* after arena and pool */
```

## Responses

| Observation | Entitlement (FMS) | Service |
|-------------|-------------------|---------|
| Normal | Granted, or counting towards recovery | Nothing |
| Warning | Strict policy: revoked. Graduated: one lane fewer per step of sample time | Frees idle arena pages, asks the owners |
| Critical, or less memory than the reserve | Revoked | The same; the request says CRITICAL |
| CPU used by others | Fewer lanes, or none | Nothing to reclaim but the scratch of closed lanes. No request |
| Not fresh, still measuring, too old on arrival | Revoked | Counted by kind. No request: it says nothing about memory |
| Telemetry lost | Revoked | Counted |
| No new measurement yet | Unchanged until it expires, then revoked | Counted |
| The same or an older measurement | Unchanged, not extended | Ignored and counted |
| Arena or ledger refused an allocation on a healthy host | Unchanged | Frees idle scratch, asks the owners (EXHAUSTED) |

Repeating a measurement never contracts further, and graduated steps are paced by
sample time, so sampling faster does not contract faster. Recovery needs
`recovery_samples` consecutive healthy samples; it takes at least that many
intervals.

## Order of a contraction

1. The lower ceiling is published; no new ticket is granted above it.
2. Running callbacks finish. Nothing interrupts them.
3. Their tickets are retired.
4. Workers free scratch of closed lanes and park. No worker polls.
5. If memory is short, free arena pages go back to the host.
6. If memory is short, the owners are asked, once per new sample. What to free or
   retire is their decision; blocks, references and contexts are never touched.

Between samples the service looks at an unfinished contraction at growing
intervals, at most seven times. `draining` and `reclaiming` in the statistics
measure steps 3 and 5 from the publication. Recovery reuses the same workers,
queue, contexts and memory.

## Lifetime

Create after FMS, arena and pool; destroy before them (they answer `AIOS_BUSY`
until then). Destroying stops sampling but publishes nothing, so accepted work
may drain until the grant expires. To drain under changing conditions, close and
wait for the pool first. The `reclaim` callback runs on the service's thread with
no lock held; it may free, retire, submit and cancel, and should return quickly
because no sample is taken meanwhile. The sample source must return in bounded
time.

## Live evidence

`test_live_governance.c` runs the service against the live host. Helper processes
keep all but one processor busy, then hold memory (at most an eighth of what is
available) while the FMS floors sit just below the starting value. It passes only
if lanes fall and return, requests arrive and are met, freed memory leaves the
process, nothing runs at zero entitlement and every context finishes intact.

The severity in the memory arm comes from FMS floors applied to real
`MemAvailable` readings. A WARNING or CRITICAL from the kernel's own memory PSI
needs real reclaim stalls, which would mean exhausting the host or creating
privileged cgroups. It is **BLOCKED**, covered only by recorded files
(`test_host_linux.c`). The test prints the PSI lines it saw.
