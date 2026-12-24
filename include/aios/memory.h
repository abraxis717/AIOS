/* Runtime memory: a bounded arena in which every block has an owner, a size, an
 * alignment, an accounting class and a handle that cannot be confused with a
 * later block.
 *
 * What is enforced: memory obtained here never exceeds the arena, the budget
 * its context reserved, or what the ledger and the FMS allow. What is not: the
 * application's own allocations, thread stacks and everything else in the
 * process or on the host. */
#ifndef AIOS_MEMORY_H
#define AIOS_MEMORY_H
#include "aios/ledger.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Backing memory, supplied by a platform adapter. Copied by value at creation. */
typedef struct {
    void *context;
    size_t granularity;            /* power of two, >= 64: alignment of acquire,
                                      unit of discard and protect */
    void *(*acquire)(void *,size_t bytes);          /* zeroed; NULL on failure */
    void (*release)(void *,void *base,size_t bytes);
    /* Optional (NULL). Gives the physical memory of a range back while keeping
       its addresses; the range must read as zero afterwards. 0 on success. */
    int (*discard)(void *,void *start,size_t bytes);
    /* Optional (NULL). read_only 1: writes to the range fault. 0 on success. */
    int (*protect)(void *,void *start,size_t bytes,int read_only);
} aios_memory_ops;
int aios_posix_memory(aios_memory_ops *out);        /* optional adapter */

typedef struct aios_memory aios_memory;
/* AIOS_STALE once freed, AIOS_FOREIGN if never issued here. */
typedef struct {uint64_t memory_id,serial;uint32_t slot,reserved;} aios_block;

#define AIOS_MEMORY_GRANULE 64     /* block sizes and offsets are multiples */
typedef struct {
    uint64_t arena_bytes;          /* hard capacity; rounded up to the granularity */
    uint32_t max_blocks;           /* simultaneous blocks, 1..2^22 */
    uint32_t reserved;             /* 0 */
} aios_memory_config;
/* The authority needs a bound registry, a bound ledger and a platform clock, and
 * no pool yet. The arena's address range is obtained here, once. The runtime's
 * own bookkeeping, including that of the authority, registry and ledger, is
 * charged to the ledger as AIOS_MEMORY_RUNTIME_METADATA. */
int aios_memory_create(const aios_memory_ops *,const aios_memory_config *,
                       aios_authority *,aios_memory **);

/* Reserves the private budget of a resident context, once per residence. Needs a
 * current, non-draining publication with room. aios_context_admit does this
 * together with admission. The budget is returned by aios_context_retire. */
int aios_memory_grant(aios_memory *,aios_drone,uint64_t bytes);
/* A zeroed private block inside the context's budget. Its pages are resident when
 * this returns, so that host samples agree with the ledger. alignment is 0 or a power
 * of two up to the granularity; the result is at least 64-byte aligned, so two
 * blocks never share a cache line. The budget is charged for the size rounded up
 * to AIOS_MEMORY_GRANULE.
 * AIOS_REFUSED: over budget, no free range large enough, or growth is currently
 * prohibited (a draining, expired or missing publication). AIOS_BUSY: max_blocks
 * reached. A refusal changes nothing. */
int aios_memory_allocate(aios_memory *,aios_drone owner,size_t bytes,size_t alignment,
                         aios_block *,void **address);
/* Never prevented by revocation or expiry. AIOS_FOREIGN: the block belongs to
 * another context. AIOS_BUSY: pinned. */
int aios_memory_free(aios_memory *,aios_drone owner,aios_block);
/* A pinned private block cannot be freed and its context cannot be retired, for
 * example while a callback on another thread uses it. Pins nest. AIOS_BUSY: the
 * context is being retired. */
int aios_memory_pin(aios_memory *,aios_block);
int aios_memory_unpin(aios_memory *,aios_block);

typedef struct {
    aios_drone owner;              /* generation 0: the runtime itself */
    uint64_t requested_bytes,block_bytes,offset;
    uint32_t memory_class,pins;
} aios_block_info;
int aios_memory_describe(aios_memory *,aios_block,aios_block_info *);
typedef struct {uint64_t limit_bytes,used_bytes;uint32_t blocks,granted;} aios_memory_account;
int aios_memory_get_account(aios_memory *,aios_drone,aios_memory_account *);

/* Returns the physical memory of free ranges to the host, if the adapter can.
 * Contents of allocated blocks are never touched. While it works on a range,
 * that range is not available for allocation. discarded may be NULL. AIOS_BUSY:
 * another thread is doing it. */
int aios_memory_trim(aios_memory *,uint64_t *discarded);

typedef struct {
    uint64_t capacity_bytes,free_bytes,largest_free_bytes;
    uint64_t allocated_bytes,requested_bytes;
    uint64_t peak_allocated_bytes;
    /* Free ranges that may still occupy physical memory. An upper bound: a range
       merged from used and never used parts counts as a whole. */
    uint64_t retained_bytes;
    uint64_t allocations,releases;
    /* Refusals by cause. */
    uint64_t refused_entitlement,refused_budget,refused_space,refused_blocks;
    uint64_t trims,discarded_bytes;
    uint32_t blocks,peak_blocks,max_blocks,free_ranges;
    /* Internal fragmentation: allocated - requested, lost to rounding.
       External fragmentation: free - largest_free, unusable for one block of
       that size. In thousandths of allocated and of free bytes. */
    uint32_t internal_permille,external_permille;
} aios_memory_stats;
int aios_memory_get_stats(aios_memory *,aios_memory_stats *);
/* AIOS_BUSY while a block or a budget is outstanding, or a pool, directory or
 * control service is attached. */
int aios_memory_destroy(aios_memory *);
#ifdef __cplusplus
}
#endif
#endif
