/* Free-space management of one arena, by offset. Core-private.
 *
 * Segregated fit: free ranges are kept in bins by size, eight per power of two,
 * and neighbours are merged at once. All bookkeeping is outside the arena, so
 * nothing written there can damage it. No locking.
 *
 * Small blocks live in zones, aligned ranges set apart for them. Otherwise a few
 * small blocks that stay would, spread over the arena, leave no room for a large
 * one. A zone has bins of its own, begins with the first block that needs it and
 * is ordinary space again when its last block goes; the last zone stays until its
 * space is needed. Nothing is refused because of a zone: whoever finds no room
 * elsewhere is served from them, too. */
#ifndef AIOS_CORE_EXTENT_H
#define AIOS_CORE_EXTENT_H
#include <stdint.h>

#define EXTENT_NONE UINT32_MAX
#define EXTENT_GRANULE UINT64_C(64)
#define EXTENT_MAX_CAPACITY (UINT64_C(1)<<46)
#define EXTENT_BINS 320
#define EXTENT_ZONE UINT64_C(65536)
#define EXTENT_SMALL UINT64_C(2048)     /* the largest block that asks for a zone */
typedef struct {
    uint64_t offset,size;
    uint32_t left,right;           /* neighbours in the arena */
    uint32_t next,prev;            /* bin list, or list of unused nodes */
    uint8_t used;
    uint8_t dirty;                 /* 0: every byte is known to be zero */
    uint8_t zoned;                 /* part of a zone */
} aios_extent;
typedef struct {uint32_t first[EXTENT_BINS];uint64_t map[(EXTENT_BINS+63)/64];} aios_extent_bins;
typedef struct {
    aios_extent *node;
    uint32_t spare;                /* unused nodes */
    aios_extent_bins bins[2];      /* ordinary space, zones */
    uint64_t free_bytes,dirty_bytes;   /* dirty_bytes: size of dirty free extents */
    uint32_t free_count;
    uint32_t zones,max_zones;
} aios_extents;

/* Zones an arena may have. None in one so small that a zone is a large part of it. */
uint32_t aios_extents_zones(uint32_t blocks,uint64_t capacity);
/* Nodes needed for at most blocks simultaneous allocations and one claimed free
   extent. Free neighbours are merged unless the edge of a zone is between them, so
   there is one more free extent than of everything else, and two more per zone. */
uint32_t aios_extents_nodes(uint32_t blocks,uint64_t capacity);
/* nodes: as many as aios_extents_nodes says. capacity is a nonzero multiple of the
   granule, all of it zero. */
void aios_extents_init(aios_extents *,aios_extent *nodes,uint32_t blocks,uint64_t capacity);
/* size: a multiple of the granule. alignment: a power of two >= the granule.
   Returns the node, or EXTENT_NONE only if no free extent can hold the block.
   The node's dirty flag tells whether it needs zeroing. */
uint32_t aios_extents_take(aios_extents *,uint64_t size,uint64_t alignment);
/* Returns the node of the merged free extent. */
uint32_t aios_extents_give(aios_extents *,uint32_t node,int dirty);
/* Claims a free extent as a whole. */
void aios_extents_claim(aios_extents *,uint32_t node);
/* The largest free range and their number, whatever zones end in them. Looks at the
   largest ordinary extents and at every free one in a zone. */
uint64_t aios_extents_largest(const aios_extents *,uint32_t *ranges);
#endif
