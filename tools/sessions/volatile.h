/* Whether what is written into a directory stays in memory. A name such as /tmp says nothing. */
#ifndef AIOS_SESSIONS_VOLATILE_H
#define AIOS_SESSIONS_VOLATILE_H
typedef struct {
    int known;                         /* the kernel could be asked */
    int memory;                        /* a file system that has no device behind it */
    int swaps_to_disk;                 /* 1: its pages could still be written to a swap device; -1: unknown */
    const char *kind;                  /* "tmpfs", "ramfs", "overlay on tmpfs", ..., "other" */
} storage;
/* memory && !swaps_to_disk is what volatile means. */
storage storage_of(const char *directory,int disk_swaps);   /* disk_swaps: number of areas, -1 unknown */
int storage_volatile(storage);
#endif
