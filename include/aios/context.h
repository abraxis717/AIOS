/* Context lifecycle across every service attached to one authority.
 *
 * A context is opaque application state plus what the runtime keeps for it: its
 * residency, a private memory budget, blocks, shared references, ports. Admission and
 * retirement treat these as one unit. Nothing here is ever done by the runtime
 * on its own: pressure stops growth and execution, it does not evict. */
#ifndef AIOS_CONTEXT_H
#define AIOS_CONTEXT_H
#include "aios/api.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t private_bytes;        /* reserved now; 0: no private memory */
} aios_context_config;
/* Residency and budget together or neither, at the platform clock. AIOS_REFUSED:
 * not entitled to one more resident, or no room for the budget. While no lane is
 * granted, it asks the control service, if there is one, for a new sample. */
int aios_context_admit(aios_authority *,const aios_context_config *,aios_drone *);
/* Ends the context: destroys its channels and publications, frees its private
 * blocks, budget, references and the resources it owns (those stay readable for
 * others until released), then its residency. Messages it sent stay with their
 * channels. AIOS_BUSY, with nothing changed, while it is marked busy, has
 * unfinished tasks or a reservation of its own in the ledger, one of its
 * blocks or references is pinned, or a notify of its ports is running. Works
 * without entitlement. A budget granted by another thread meanwhile also gives
 * AIOS_BUSY: call again. */
int aios_context_retire(aios_authority *,aios_drone);

typedef struct {
    uint64_t private_limit_bytes,private_used_bytes;
    uint32_t blocks,references;    /* references held and resources owned */
} aios_context_status;
int aios_context_get_status(aios_authority *,aios_drone,aios_context_status *);

/* One pointer of the application's, kept with the context so that whoever has the
 * handle, a callback for example, finds the state it stands for. NULL after
 * admission. The runtime never follows it and does nothing with it at retirement:
 * ask for it before, to free what is behind it afterwards. AIOS_STALE once the
 * context is retired, so an old handle cannot reach the state of a new one. */
int aios_context_set_state(aios_authority *,aios_drone,void *state);
int aios_context_get_state(aios_authority *,aios_drone,void **state);
#ifdef __cplusplus
}
#endif
#endif
