/* Core-private declarations. Not part of the public ABI. */
#ifndef AIOS_CORE_INTERNAL_H
#define AIOS_CORE_INTERNAL_H
#include <stdatomic.h>
#include "aios/api.h"
#include "aios/async.h"
#include "aios/control.h"
#include "aios/device.h"
#include "aios/exchange.h"
#include "aios/ledger.h"
#include "aios/memory.h"
#include "aios/pool.h"
#include "aios/resource.h"
#include "aios/session.h"
#include "aios/workload.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* Allocation boundary. The qualification build redirects these to a
   fault-injecting allocator to exercise every failure path. */
#ifdef AIOS_CALLOC
void *AIOS_CALLOC(size_t count,size_t size);
void AIOS_FREE(void *pointer);
#else
#define AIOS_CALLOC calloc
#define AIOS_FREE free
#endif

/* pins: work and memory the application must finish itself. holds: what runtime
   services keep for the context and aios_context_retire gives back. */
typedef struct {uint32_t generation,pins,holds;int resident,busy,retiring;void *state;} aios_registry_entry;
struct aios_registry {
    aios_platform platform;void *mutex;aios_registry_entry *entries;
    uint32_t capacity,count;uint64_t identity;
    uint32_t low;                 /* no slot below this one can be admitted to */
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
    aios_memory *memory;          /* told when growth is permitted, and until when */
    aios_directory *directory;
    aios_exchange *exchange;
    aios_control *control;
    aios_devices *devices;        /* NULL unless there are any */
    uint32_t visitors;            /* using devices at this moment */
    aios_workloads *workloads;    /* NULL unless there are any */
    uint32_t onlookers;           /* using workloads at this moment */
    aios_sessions *sessions;      /* NULL unless there are any */
    uint32_t spectators;          /* using sessions at this moment */
    atomic_uint lane_milli;       /* processors a lane stands for, in thousandths; set by the FMS */
    /* Told by the table of workloads, read by the FMS. Processor time of workloads that hold
       a lane, in thousandths of a processor; what all of them use of memory; when. */
    atomic_uint_fast64_t managed_milli,managed_bytes,managed_at;
    aios_lane_slot lanes[];
};

/* Lock order: sessions, async, workloads, devices, exchange, port, directory, authority, registry,
   memory, ledger, pool. That of the control service comes after the authority's and is, like the
   pool's, a leaf: nothing else is ever locked, allocated or called back while
   holding it. No lock is held across an application callback
   or a memory operation of the host. The clock is read under the authority's lock
   and, for a message with a time limit, the port's. */
int aios_authority_lock(aios_authority *);
/* Returns rc, or AIOS_INTERNAL (and poisons) if the unlock fails. */
int aios_authority_unlock(aios_authority *,int rc);
/* Caller holds the authority lock. Orders and applies a well-formed entitlement. */
int aios_authority_apply_locked(aios_authority *,const aios_entitlement *,uint64_t now_ns);
/* Caller holds the lock. Publishes a fail-closed revocation at the latest
   observed time, if anything was ever published. */
int aios_authority_revoke_locked(aios_authority *);

/* Caller holds the authority lock. Advances the latest observed time to the
   caller's time (AIOS_STALE if older), or to the platform clock for NULL. */
int aios_authority_time_locked(aios_authority *,const uint64_t *supplied,uint64_t *now);
/* Caller holds the authority lock. Until when memory may grow; 0: not at all. */
uint64_t aios_authority_growth_locked(const aios_authority *);

/* The devices of an authority, or NULL. What is returned stays until it is left. */
aios_devices *aios_devices_visit(aios_authority *);
void aios_devices_leave(aios_authority *);
/* Part of aios_context_retire, for a context at which nothing is pinned any more. */
int aios_devices_context_drop(aios_devices *,aios_drone);
/* Operations on devices that are not over. */
uint32_t aios_devices_outstanding(aios_devices *);

/* Places for things with a handle: a slot and how often it has been used. */
#define AIOS_TABLE_NONE UINT32_MAX
/* The first member of everything a handle names. */
typedef struct {uint32_t generation,used,next;} aios_place;
typedef struct {void *rows;size_t stride;uint32_t capacity,free,count;} aios_table;
int aios_table_create(aios_table *,uint32_t capacity,size_t stride);
uint32_t aios_table_take(aios_table *);                    /* zeroed; AIOS_TABLE_NONE: full */
void aios_table_give(aios_table *,uint32_t);
int aios_table_find(const aios_table *,uint32_t slot,uint32_t generation);
/* Places that are empty and stay so. */
uint32_t aios_table_exhausted(const aios_table *);

/* The workloads of an authority, or NULL. What is returned stays until it is left. */
aios_workloads *aios_workloads_visit(aios_authority *);
void aios_workloads_leave(aios_authority *);

/* The same for its sessions. */
aios_sessions *aios_sessions_visit(aios_authority *);
void aios_sessions_leave(aios_authority *);

/* The authority an FMS governs. */
aios_authority *aios_fms_authority(const aios_fms *);

/* Pinned drones cannot be retired. AIOS_STALE or AIOS_FOREIGN if not resident,
   AIOS_BUSY if being retired. */
int aios_registry_pin(aios_registry *,aios_drone);
void aios_registry_unpin(aios_registry *,aios_drone);
/* The contexts of n tasks, all or none. */
int aios_registry_pin_tasks(aios_registry *,const aios_task *,uint32_t n);
void aios_registry_unpin_tasks(aios_registry *,const aios_task *,uint32_t n);
int aios_registry_hold(aios_registry *,aios_drone);
void aios_registry_unhold(aios_registry *,aios_drone);
/* The same answer, changing nothing. */
int aios_registry_check(aios_registry *,aios_drone);
/* The application's pointer: stores *set if given, reports what is there then. */
int aios_registry_state(aios_registry *,aios_drone,void *const *set,void **get);
/* AIOS_BUSY while pinned or busy. Afterwards nothing can pin or hold the drone
   until end_retire, which retires it (needs no holds left) or lets it stay. */
int aios_registry_begin_retire(aios_registry *,aios_drone);
int aios_registry_end_retire(aios_registry *,aios_drone,int retire);
/* Admission at the platform clock. */
int aios_registry_admit_clocked(aios_registry *,aios_drone *);

/* Bytes of bookkeeping behind an object. */
uint64_t aios_authority_footprint(const aios_authority *);
uint64_t aios_registry_footprint(const aios_registry *);
uint64_t aios_ledger_footprint(const aios_ledger *);

/* Acquire at the platform clock, read under the lock so that racing callers
   cannot present their times out of order. */
int aios_authority_acquire_clocked(aios_authority *,uint32_t requested,aios_ticket *,
                                   uint64_t *lane_generation);
/* Retire on behalf of the attached pool, which wakes its own workers. */
int aios_authority_retire_quiet(aios_authority *,const aios_ticket *,uint32_t operations);
/* retire_quiet, then acquire_clocked, under one lock. The old ticket is gone
   whatever the answer, which is that of the acquisition. */
int aios_authority_exchange(aios_authority *,const aios_ticket *old,uint32_t operations,
                            uint32_t requested,aios_ticket *,uint64_t *lane_generation);
/* Caller holds the authority lock. Lanes the publication allows; ignores expiry. */
uint32_t aios_authority_open_lanes_locked(const aios_authority *);
/* Looks before it sleeps, for a thread that has run out of work: watches the bell without
   any lock for up to limit nanoseconds. 1: it rang. misses and skips are kept under the lock
   of whoever uses this: after the first look in vain in a row the next is still tried, then
   every third, seventh, up to one in 127, so that waiting for what comes too rarely costs
   next to nothing. */
typedef struct {uint32_t misses,skips;} aios_looking;
int aios_bell_watch(const aios_platform *,const atomic_uint *bell,unsigned old,uint64_t limit);
int aios_looking_due(aios_looking *);
void aios_looking_done(aios_looking *,int heard);
/* Caller holds the authority lock. Capacity may have changed. */
void aios_pool_notify_locked(aios_pool *,uint32_t open_lanes);

/* Reserve for the runtime itself: bounded by the ledger limit only. */
int aios_ledger_take(aios_ledger *,uint32_t memory_class,uint64_t bytes,aios_reservation *);
/* aios_ledger_reserve at the platform clock. An owner is held, not pinned. */
int aios_ledger_reserve_clocked(aios_ledger *,uint32_t memory_class,const aios_drone *owner,
                                uint64_t bytes,aios_reservation *);
/* Use part of a reservation as committed memory, and give it back. A reservation
   in partial use can be neither committed nor rolled back. */
int aios_ledger_draw(aios_ledger *,const aios_reservation *,uint64_t bytes);
int aios_ledger_undraw(aios_ledger *,const aios_reservation *,uint64_t bytes);
/* A committed reservation keeps only so many bytes; *r says so afterwards. */
int aios_ledger_shrink(aios_ledger *,aios_reservation *r,uint64_t bytes);
/* Usage by class and in total, and the bytes still held that were committed
   since the latest settled publication: the sample behind the next one may
   predate them. */
int aios_ledger_observe(aios_ledger *,aios_ledger_class held[AIOS_MEMORY_CLASS_COUNT+1],uint64_t *fresh);
/* The publication based on the latest observation succeeded: the most bytes the
   ledger may hold under it. The authority lock keeps the two calls paired. */
int aios_ledger_settle(aios_ledger *,uint64_t budget);

/* Memory for the runtime's own services. Charged to the ledger as a block of its
   own; by default only under a publication with room, and zeroed. */
#define AIOS_TAKE_WHOLE_PAGES 1    /* aligned and rounded to the adapter's unit */
#define AIOS_TAKE_UNENTITLED  2    /* bounded by the ledger limit only */
#define AIOS_TAKE_UNDEFINED   4    /* not zeroed */
int aios_memory_take(aios_memory *,uint32_t memory_class,size_t bytes,size_t alignment,int flags,
                     aios_block *,void **address);
int aios_memory_give(aios_memory *,aios_block);
int aios_memory_can_protect(const aios_memory *);
/* The range must have been taken as whole pages. */
int aios_memory_protect(aios_memory *,void *address,uint64_t bytes,int read_only);
/* Caller holds the authority lock. */
void aios_memory_notify_locked(aios_memory *,uint64_t growth_until);
aios_ledger *aios_memory_ledger(const aios_memory *);
aios_authority *aios_memory_authority(const aios_memory *);

/* Parts of aios_context_retire. close(1): AIOS_BUSY if something is pinned, else
   refuses new blocks, references and pins until close(0) or drop. */
int aios_memory_context_close(aios_memory *,aios_drone,int closing);
int aios_memory_context_drop(aios_memory *,aios_drone);
int aios_directory_context_close(aios_directory *,aios_drone,int closing);
int aios_directory_context_drop(aios_directory *,aios_drone);
int aios_directory_context_count(aios_directory *,aios_drone,uint32_t *);
int aios_exchange_context_close(aios_exchange *,aios_drone,int closing);
int aios_exchange_context_drop(aios_exchange *,aios_drone);

/* aios_reference_transfer; passing 0: without asking for AIOS_RIGHT_SHARE. */
int aios_directory_move(aios_directory *,const aios_drone *from,aios_reference,const aios_drone *to,
                        uint32_t rights,int passing,aios_reference *);
aios_memory *aios_directory_memory(const aios_directory *);

/* Task flag of the runtime's own services: done is called after the slot and the
   context have been released, and by nobody holding a ticket. */
#define AIOS_TASK_LATE 0x100u
int aios_pool_submit_tasks(aios_pool *,const aios_task *,uint32_t n,uint32_t extra_flags,aios_task_id *);
/* A service on the pool keeps it from being destroyed. */
int aios_pool_serve(aios_pool *,int attach);
aios_authority *aios_pool_authority(const aios_pool *);
uint32_t aios_pool_contexts(const aios_pool *);
/* Task slots: aios_task_id.slot is below this. */
uint32_t aios_pool_seats(const aios_pool *);
/* aios_pool_finish for one run only: AIOS_STALE if the task has run again since. */
int aios_pool_finish_run(aios_pool *,aios_task_id,uint32_t attempt,aios_task_outcome,int code);
int aios_pool_task_flags(aios_pool *,aios_task_id,uint32_t *flags);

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

/* Not memcmp: of a comparison with 0 some compilers make a call of bcmp, which not every C library has. */
static inline int aios_same_bytes(const void *a,const void *b,uint64_t n) {
    const unsigned char *p=a,*q=b;uint64_t v,w;
    for(;n>=8;n-=8,p+=8,q+=8){memcpy(&v,p,8);memcpy(&w,q,8);if(v!=w)return 0;}
    while(n--)if(*p++!=*q++)return 0;
    return 1;
}
static inline int aios_valid_platform(const aios_platform *p) {
    return p && p->mutex_create && p->mutex_lock && p->mutex_unlock && p->mutex_destroy;
}
#endif
