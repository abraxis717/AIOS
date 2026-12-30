/* Physical memory, accounted once.
 *
 * Three different things are often called "memory used", and are kept apart here:
 *
 *   reserved    promised by the ledger, not allocated yet
 *   committed   allocated, as the ledger was told
 *   observed    what the operating system reports about pages
 *
 * Each figure says where it comes from and how far it may be off. What nobody could
 * measure is AIOS_FIGURE_UNKNOWN, not zero. Address space is never a figure. Shared
 * pages count once, file pages that the system can take back count as reclaimable, and
 * compressed memory counts with the pages it occupies: it is not free. */
#ifndef AIOS_PHYSICAL_H
#define AIOS_PHYSICAL_H
#include "aios/api.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AIOS_FIGURE_UNKNOWN = 0,
    AIOS_FIGURE_MEASURED = 1,          /* a counter of the system, as read */
    AIOS_FIGURE_DERIVED = 2,           /* calculated from such counters */
    AIOS_FIGURE_ESTIMATED = 3,         /* by the system or here, from what is usual */
    AIOS_FIGURE_DECLARED = 4,          /* configured, or told by the application */
    AIOS_FIGURE_ACCOUNTED = 5          /* from the ledger */
} aios_figure_source;
typedef struct {
    uint64_t bytes;
    uint64_t uncertainty;              /* the true value is not further away than this */
    uint32_t source,reserved;
} aios_figure;

typedef enum {
    /* the machine */
    AIOS_PHYSICAL_INSTALLED = 0,       /* memory modules, as far as the system lists them */
    AIOS_PHYSICAL_USABLE = 1,          /* what the kernel manages */
    AIOS_PHYSICAL_FREE = 2,
    AIOS_PHYSICAL_AVAILABLE = 3,       /* could be allocated without swapping (the kernel's estimate) */
    /* who occupies it; these do not overlap */
    AIOS_PHYSICAL_KERNEL = 4,          /* what the kernel cannot give back */
    AIOS_PHYSICAL_ANONYMOUS = 5,       /* of all programs, each page once */
    AIOS_PHYSICAL_SHARED = 6,          /* shared memory and tmpfs, each page once */
    AIOS_PHYSICAL_FILE = 7,            /* page cache backed by files */
    AIOS_PHYSICAL_COMPRESSED = 8,      /* pages that hold compressed memory (zram, zswap) */
    /* parts of the above */
    AIOS_PHYSICAL_RECLAIMABLE = 9,     /* file pages and kernel caches that can be taken back */
    AIOS_PHYSICAL_COMPRESSED_CONTENT = 10,   /* what those pages stand for when expanded */
    AIOS_PHYSICAL_GPU_SHARED = 11,     /* system memory in use by graphics, where the driver tells */
    /* elsewhere */
    AIOS_PHYSICAL_GPU_DEDICATED = 12,  /* installed on the graphics device */
    AIOS_PHYSICAL_GPU_DEDICATED_USED = 13,
    AIOS_PHYSICAL_SWAP_DISK = 14,      /* size of swap that writes to a device or file */
    AIOS_PHYSICAL_SWAP_DISK_USED = 15,
    AIOS_PHYSICAL_SWAP_RAM = 16,       /* size of swap that stays in memory (zram) */
    AIOS_PHYSICAL_SWAP_RAM_USED = 17,
    /* what is managed here; filled in by the FMS */
    AIOS_PHYSICAL_RESERVED = 18,       /* ledger: promised and not allocated */
    AIOS_PHYSICAL_COMMITTED = 19,      /* ledger: allocated */
    AIOS_PHYSICAL_WORKLOADS = 20,      /* observed: charged to the groups of managed workloads,
                                          without what the system can take back */
    AIOS_PHYSICAL_UNMANAGED = 21,      /* in use by programs that are not managed here */
    AIOS_PHYSICAL_PROTECTED = 22,      /* kept free for emergencies */
    AIOS_PHYSICAL_HEADROOM = 23,       /* available, less reserved, less protected */
    AIOS_PHYSICAL_FIGURES = 24
} aios_physical_figure;

#define AIOS_PHYSICAL_ROOM 32          /* figures added later need no new structure */
typedef struct {
    uint32_t size;                     /* sizeof(aios_physical) */
    uint32_t disk_swaps,ram_swaps;     /* swap areas in use */
    uint32_t swap_known;               /* 0: nobody could read them */
    uint64_t timestamp_ns;
    /* Share of the last ten seconds in which some, or all, tasks waited for memory, in
       hundredths of a percent. */
    uint32_t stall_some_x100,stall_full_x100,stall_known,reserved;
    aios_figure at[AIOS_PHYSICAL_ROOM];
} aios_physical;

/* An empty one: everything unknown. */
void aios_physical_init(aios_physical *);
/* Sets one figure. */
void aios_physical_set(aios_physical *,aios_physical_figure,aios_figure_source,uint64_t bytes,
                       uint64_t uncertainty);
/* 1 and the bytes, or 0 if it is unknown. bytes may be NULL. */
int aios_physical_get(const aios_physical *,aios_physical_figure,uint64_t *bytes);
/* Calculates UNMANAGED and HEADROOM from the others, as far as those are known. */
void aios_physical_derive(aios_physical *);
/* AIOS_OK if the figures can be true together: no part exceeds the whole, and what
 * occupies memory adds up to no more than is usable, within the uncertainty stated.
 * AIOS_INVALID and the first figure that cannot be, otherwise. */
int aios_physical_check(const aios_physical *,uint32_t *which);
const char *aios_physical_name(uint32_t figure);
const char *aios_figure_source_name(uint32_t source);
#ifdef __cplusplus
}
#endif
#endif
