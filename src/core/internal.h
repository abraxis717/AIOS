/* Core-private declarations. Not part of the public ABI. */
#ifndef AIOS_CORE_INTERNAL_H
#define AIOS_CORE_INTERNAL_H
#include "aios/api.h"
#include "aios/ledger.h"
#include "aios/pool.h"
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

typedef struct {uint32_t generation,pins;int resident,busy;} aios_registry_entry;
struct aios_registry {
    aios_platform platform;void *mutex;aios_registry_entry *entries;
    uint32_t capacity,count;uint64_t identity;
    aios_admission_counters counters;
    aios_authority *authority;    /* set once by bind; NULL if unbound */
};

/* One execution lane. active.serial is 0 while the lane is free. */
typedef struct {aios_ticket active;uint64_t generation;uint32_t next_free;} aios_lane_slot;

struct aios_authority {
    aios_platform platform;
    void *mutex;
    aios_entitlement publication;
    aios_counters counters;
    uint64_t id,next_serial,last_now;
    uint32_t executing;           /* lanes with an outstanding ticket */
    uint32_t peak;                /* most lanes ever outstanding at once */
    uint32_t capacity;            /* lane slots; fixed at creation */
    uint32_t free_lane;           /* free-list head; capacity when empty */
    int closing;
    /* Set when the platform reports a failed unlock. A failed unlock means
       ownership was not released, so writing this field is still protected.
       A poisoned authority grants nothing further. */
    int poisoned;
    int claimed;          /* an FMS is the sole publisher */
    aios_registry *registry;      /* the one registry admitting under this */
    uint64_t last_admission_ns;
    aios_ledger *ledger;          /* the one ledger accounted by the FMS */
    aios_pool *pool;              /* notified of every capacity change */
    aios_lane_slot lanes[];
};

/* Lock order: authority, registry, ledger, pool. The pool lock is a leaf: nothing
   else is ever locked, allocated or called back while holding it. */
int aios_authority_lock(aios_authority *);
/* Returns rc, or AIOS_INTERNAL (and poisons) if the unlock fails. */
int aios_authority_unlock(aios_authority *,int rc);
/* Caller holds the authority lock. Orders and applies a well-formed entitlement. */
int aios_authority_apply_locked(aios_authority *,const aios_entitlement *,uint64_t now_ns);
/* Caller holds the lock. Publishes a fail-closed revocation at the latest
   observed time, if anything was ever published. */
int aios_authority_revoke_locked(aios_authority *);

/* Pinned drones cannot be retired. AIOS_STALE or AIOS_FOREIGN if not resident. */
int aios_registry_pin(aios_registry *,aios_drone);
void aios_registry_unpin(aios_registry *,aios_drone);

/* Acquire at the platform clock, read under the lock so that racing callers
   cannot present their times out of order. */
int aios_authority_acquire_clocked(aios_authority *,uint32_t requested,aios_ticket *,
                                   uint64_t *lane_generation);
/* Retire on behalf of the attached pool, which wakes its own workers. */
int aios_authority_retire_quiet(aios_authority *,const aios_ticket *,uint32_t operations);
/* Caller holds the authority lock. Lanes the publication allows; ignores expiry. */
uint32_t aios_authority_open_lanes_locked(const aios_authority *);
/* Caller holds the authority lock. Capacity may have changed. */
void aios_pool_notify_locked(aios_pool *,uint32_t open_lanes);

/* Reserve for the runtime itself: bounded by the ledger limit only. */
int aios_ledger_take(aios_ledger *,uint32_t memory_class,uint64_t bytes,aios_reservation *);
/* Usage, and the bytes still held that were committed since the latest settled
   publication: the sample behind the next one may predate them. */
int aios_ledger_observe(aios_ledger *,aios_ledger_usage *,uint64_t *fresh);
/* The publication based on the latest observation succeeded: the most bytes the
   ledger may hold under it. The authority lock keeps the two calls paired. */
int aios_ledger_settle(aios_ledger *,uint64_t budget);

/* Largest accepted lane capacity. */
#define AIOS_LANE_CAPACITY_LIMIT 4096u

int aios_registry_lock(aios_registry *);
int aios_registry_unlock(aios_registry *,int rc);
/* Caller holds the registry lock. AIOS_OK or AIOS_REFUSED; counts the outcome. */
int aios_registry_insert_locked(aios_registry *,uint32_t resident_limit,aios_drone *);
/* Undo an insert whose caller is about to report failure. */
void aios_registry_rollback_locked(aios_registry *,aios_drone);

/* Publication failure injection, for the same build. Under the public API a
   publication cannot fail after evaluation; this proves the ordering anyway. */
#ifdef AIOS_PUBLISH_FAULT
int AIOS_PUBLISH_FAULT(void);
#else
#define AIOS_PUBLISH_FAULT() 0
#endif

static inline int aios_valid_platform(const aios_platform *p) {
    return p && p->mutex_create && p->mutex_lock && p->mutex_unlock && p->mutex_destroy;
}
#endif
