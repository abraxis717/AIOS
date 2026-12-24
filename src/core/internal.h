/* Core-private declarations. Not part of the public ABI. */
#ifndef AIOS_CORE_INTERNAL_H
#define AIOS_CORE_INTERNAL_H
#include "aios/api.h"
#include <stddef.h>
#include <stdlib.h>

/* Allocation boundary. The qualification build redirects these to a
   fault-injecting allocator to exercise every failure path. */
#ifdef AIOS_CALLOC
void *AIOS_CALLOC(size_t count,size_t size);
void AIOS_FREE(void *pointer);
#else
#define AIOS_CALLOC calloc
#define AIOS_FREE free
#endif

struct aios_authority {
    aios_platform platform;
    void *mutex;
    aios_entitlement publication;
    aios_ticket active;
    aios_counters counters;
    uint64_t id,next_serial,last_now;
    int executing,closing;
    /* Set when the platform reports a failed unlock. A failed unlock means
       ownership was not released, so writing this field is still protected.
       A poisoned authority grants nothing further. */
    int poisoned;
    int claimed;          /* an FMS is the sole publisher */
};

/* Lock order: authority, then registry. Never the reverse. */
int aios_authority_lock(aios_authority *);
/* Returns rc, or AIOS_INTERNAL (and poisons) if the unlock fails. */
int aios_authority_unlock(aios_authority *,int rc);
/* Caller holds the authority lock. Orders and applies a well-formed entitlement. */
int aios_authority_apply_locked(aios_authority *,const aios_entitlement *,uint64_t now_ns);
/* Caller holds the lock. Publishes a fail-closed revocation at the latest
   observed time, if anything was ever published. */
int aios_authority_revoke_locked(aios_authority *);

static inline int aios_valid_platform(const aios_platform *p) {
    return p && p->mutex_create && p->mutex_lock && p->mutex_unlock && p->mutex_destroy;
}
#endif
