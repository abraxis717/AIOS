# S1A — baseline and contract audit

Base: `4858d91506811ce10172074beee559a53f5ec074`. The S0 receipt
(`qualification/local_receipt.json`) is unchanged; its source hashes matched the
base tree when the audit started. `tests/test_substrate.c` is also unchanged and
is kept as the source-compatibility witness.

## Findings (all reproduced on the base commit, all fixed)

| ID | Defect on base | Effect | Regression test |
|----|----------------|--------|-----------------|
| A1 | Memory quotients narrowed to 32 bits before clamping | Resident and lane ceilings wrap on large hosts or small units | `test_governor: test_wide_quotients` |
| A2 | The sample high-water mark advanced only for healthy samples | A NORMAL reading older than an observed CRITICAL one could grant | `test_replay_after_pressure` |
| A3 | `target > active_lanes` required to permit | Full utilisation was published as a revocation | `test_full_utilisation` |
| A4 | Publications rejected when `now` was older than any acquirer's `now` | **Fail-open:** a revocation could be dropped and the old grant stayed live | `test_authority: test_revocation_is_never_dropped_for_time` |
| A5 | `acquire` returned early without clearing `*out` | A rejected call left the previous ticket in the output | `test_expiry_and_clamp` |
| A6 | Over-reported operations returned `AIOS_FOREIGN` | A genuine ticket looked foreign; now `AIOS_INVALID`, still outstanding | `test_ticket_rejection` |
| A7 | Another registry's handle returned `AIOS_STALE` | Foreign and retired were indistinguishable | `test_registry: test_identity` |
| A8 | Failed `evaluate` left `*out` untouched | A caller ignoring the error could republish an old grant | `test_rollback_and_errors` |
| A9 | Generation exhaustion returned `AIOS_INVALID` | Now `AIOS_OVERFLOW` | `test_rollback_and_errors` |

Also hardened:

- Entitlement tail padding was published uninitialised (`={0}` initialiser).
- A failed `mutex_unlock` could leave a granted ticket or admitted drone that the
  caller was told had failed. The grant is now rolled back, and the authority is
  poisoned (no further grants).
- Retiring the active ticket could fail with `AIOS_OVERFLOW` on a diagnostic
  counter. Diagnostic counters now saturate.
- `ATOMIC_VAR_INIT` (removed in C23) is no longer used.

## Behaviour changes a caller could observe

A3, A6, A7 and A9 change a published result. No signature or struct layout
changed (`AIOS_ABI_VERSION` stays 1).

## Contract areas checked with no defect found

Exclusive tickets, batch clamping, retirement after revocation and after close,
close/destroy ordering, allocation-failure cleanup (now tested per allocation,
in `test_fault_injection`, which S1A introduced as `test_alloc`),
and mutex-creation failure cleanup.

## Known limits left as designed

- A stale `now` on `acquire` returns `AIOS_STALE`. An absurdly large `now` from a
  caller therefore denies later acquisitions (fail-closed).
- Tickets and drone handles are integrity checks, not a security boundary.
- Ticket and registry identity counters are 64-bit and process-local.
