/* Free-space management of one arena, by offset. Core-private.
 *
 * Segregated fit: free ranges are kept in bins by size, eight per power of two,
 * and neighbours are merged at once. All bookkeeping is outside the arena, so
 * nothing written there can damage it. No locking. */
#ifndef AIOS_CORE_EXTENT_H
#define AIOS_CORE_EXTENT_H
#include <stdint.h>

#define EXTENT_NONE UINT32_MAX
#define EXTENT_GRANULE UINT64_C(64)
#define EXTENT_MAX_CAPACITY (UINT64_C(1)<<46)
#define EXTENT_BINS 320
typedef struct {
    uint64_t offset,size;
    uint32_t left,right;           /* neighbours in the arena */
    uint32_t next,prev;            /* bin list, or list of unused nodes */
    uint8_t used;
    uint8_t dirty;                 /* 0: every byte is known to be zero */
} aios_extent;
typedef struct {
    aios_extent *node;
    uint32_t spare;                /* unused nodes */
    uint32_t bin[EXTENT_BINS];
    uint64_t map[(EXTENT_BINS+63)/64];
    uint64_t free_bytes,dirty_bytes;   /* dirty_bytes: size of dirty free extents */
    uint32_t free_count;
} aios_extents;

/* Nodes needed for at most blocks simultaneous allocations and one claimed free
   extent: free extents are never neighbours, so there is at most one more of
   them than of everything else. */
#define EXTENT_NODES(blocks) (2*(blocks)+3)
/* capacity is a nonzero multiple of the granule, all of it zero. */
void aios_extents_init(aios_extents *,aios_extent *nodes,uint32_t count,uint64_t capacity);
/* size: a multiple of the granule. alignment: a power of two >= the granule.
   Returns the node, or EXTENT_NONE only if no free extent can hold the block.
   The node's dirty flag tells whether it needs zeroing. */
uint32_t aios_extents_take(aios_extents *,uint64_t size,uint64_t alignment);
/* Returns the node of the merged free extent. */
uint32_t aios_extents_give(aios_extents *,uint32_t node,int dirty);
/* Claims a free extent as a whole. */
void aios_extents_claim(aios_extents *,uint32_t node);
uint64_t aios_extents_largest(const aios_extents *);
#endif
