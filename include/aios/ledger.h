/* Resource ledger: explicit ownership of the memory a runtime knows about.
 *
 * Every allocation is accounted by what it is, not by a per-context estimate,
 * and moves through a transaction:
 *
 *   reserve -> commit -> release        the allocation succeeded, later freed
 *   reserve -> rollback                 the allocation failed or was abandoned
 *
 * The ledger does not allocate, free or measure memory for the application. It
 * accounts what it is told, bounds it, and gives the FMS real numbers. It is
 * not a physical memory fence. */
#ifndef AIOS_LEDGER_H
#define AIOS_LEDGER_H
#include "aios/api.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AIOS_MEMORY_SHARED_IMMUTABLE = 0,  /* read-only assets used by any context */
    AIOS_MEMORY_PRIVATE_CONTEXT = 1,   /* mutable state of one context */
    AIOS_MEMORY_LANE_SCRATCH = 2,      /* reusable, owned by an execution lane */
    AIOS_MEMORY_RUNTIME_METADATA = 3,  /* bookkeeping of the runtime itself */
    AIOS_MEMORY_COMMUNICATION = 4,     /* message storage */
    AIOS_MEMORY_DEVICE = 5,            /* system memory used through a device: unified, or pinned */
    AIOS_MEMORY_COMPRESSED = 6         /* session state kept compressed, and room to work on it */
} aios_memory_class;
/* Width of the arrays in aios_ledger_usage, fixed by the ABI. Classes added
 * later are reported by aios_ledger_get_class only. */
#define AIOS_MEMORY_CLASSES 4
#define AIOS_MEMORY_CLASS_COUNT 7
#define AIOS_MEMORY_ALL 255            /* every class together */

/* Opaque. Pass it back unaltered. */
typedef struct {
    uint64_t ledger_id,serial,bytes;
    uint32_t slot,memory_class;
} aios_reservation;

typedef struct {
    uint64_t reserved[AIOS_MEMORY_CLASSES];   /* promised, not yet allocated */
    uint64_t committed[AIOS_MEMORY_CLASSES];  /* allocated */
    uint64_t limit_bytes;                     /* fixed at creation */
    uint64_t budget_bytes;                    /* latest FMS budget, 0 if none */
    /* reservations = commits + rollbacks + currently reserved;
       commits = releases + currently committed. */
    uint64_t reservations,commits,rollbacks,releases,refusals,invalid_transitions;
    uint64_t peak_bytes;                      /* reserved and committed together */
    uint32_t outstanding,capacity;
} aios_ledger_usage;

typedef struct aios_ledger aios_ledger;
/* capacity (1..2^24) bounds simultaneous reservations; limit_bytes bounds their sum. */
int aios_ledger_create(const aios_platform *,uint32_t capacity,uint64_t limit_bytes,
                       aios_ledger **);
/* Ties an empty ledger to one authority for the ledger's lifetime. Bind before
 * creating an FMS. Afterwards the FMS accounts from the ledger, and reserve
 * needs a current, non-draining publication with room in the FMS budget. */
int aios_ledger_bind(aios_ledger *,aios_authority *);
/* owner names the context of a PRIVATE_CONTEXT reservation and must be NULL for
 * every other class. If the authority has a bound registry the context must be
 * resident there, and cannot be retired until the reservation is finished.
 * now_ns is ignored while unbound. AIOS_REFUSED: no room, or not entitled.
 * AIOS_BUSY: every slot is in use. */
int aios_ledger_reserve(aios_ledger *,aios_memory_class,const aios_drone *owner,
                        uint64_t bytes,uint64_t now_ns,aios_reservation *);
/* Never blocked by revocation, expiry or close. AIOS_FOREIGN: not issued here.
 * AIOS_STALE: already finished. AIOS_INVALID: wrong state (commit or rollback
 * needs a reserved entry, release a committed one). */
int aios_ledger_commit(aios_ledger *,const aios_reservation *);
int aios_ledger_rollback(aios_ledger *,const aios_reservation *);
int aios_ledger_release(aios_ledger *,const aios_reservation *);
int aios_ledger_get_usage(aios_ledger *,aios_ledger_usage *);
/* One class (or AIOS_MEMORY_ALL). Peaks are independent of each other. */
typedef struct {uint64_t reserved,committed,peak_reserved,peak_committed;} aios_ledger_class;
int aios_ledger_get_class(aios_ledger *,unsigned memory_class,aios_ledger_class *);
/* Bytes reserved and committed for one context. Scans the ledger. */
int aios_ledger_context_bytes(aios_ledger *,aios_drone,uint64_t *reserved,uint64_t *committed);
/* AIOS_BUSY while anything is outstanding, or an FMS or pool is attached. */
int aios_ledger_destroy(aios_ledger *);
#ifdef __cplusplus
}
#endif
#endif
