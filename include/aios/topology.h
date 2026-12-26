/* The processors of the machine as the operating system describes them, and where the
 * threads and the memory of a runtime may go. Optional: without it, or by default, the
 * system decides, which is usually best.
 *
 * Nothing is derived from the number of logical processors. What the system does not
 * report is unknown, and says so. */
#ifndef AIOS_TOPOLOGY_H
#define AIOS_TOPOLOGY_H
#include "aios/backend.h"
#include "aios/memory.h"
#include "aios/pool.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct aios_topology aios_topology;
#define AIOS_TOPOLOGY_PROCESSORS 4096       /* a machine with more is described up to here */
#define AIOS_TOPOLOGY_NODES 64
#define AIOS_TOPOLOGY_CLASSES 8
#define AIOS_TOPOLOGY_NONE UINT32_MAX       /* not reported */

/* For reading recorded files instead of the system's (Linux). */
typedef struct {
    const char *system_root;       /* NULL: /sys/devices */
    const char *signal_root;       /* NULL: /proc */
    const char *group_root;        /* NULL: /sys/fs/cgroup */
} aios_topology_config;
/* Read once; it does not follow later changes. NULL: this system. */
int aios_topology_create(const aios_topology_config *,aios_topology **);
int aios_topology_destroy(aios_topology *);

/* What the system reported; a bit that is not set: the numbers are 0 and mean nothing. */
#define AIOS_TOPOLOGY_CORES    1u  /* which logical processors share a core */
#define AIOS_TOPOLOGY_PACKAGES 2u
#define AIOS_TOPOLOGY_MEMORY   4u  /* nodes, their processors and their memory */
#define AIOS_TOPOLOGY_KINDS    8u  /* processors of different capability */
#define AIOS_TOPOLOGY_ALLOWED 16u  /* which processors this process may use */
#define AIOS_TOPOLOGY_LISTED  32u  /* each processor by itself: aios_topology_processor works */
typedef struct {
    char name[64];                 /* of the processor; empty if not reported */
    uint32_t known;
    uint32_t present,online;       /* logical processors */
    /* Those that this process may use: online, in its set of processors and in its
       affinity. Without AIOS_TOPOLOGY_ALLOWED the online ones. */
    uint32_t allowed;
    uint32_t cores,allowed_cores;  /* physical; of those online, and with a processor that is allowed */
    uint32_t packages,nodes,classes;
    uint32_t smt;                  /* aios_support: a core has several logical processors online */
    /* Processor time that the control groups of this process may use, in cores; 0: not
       limited. Not a number of processors: 1.5 may be spread over all of them. */
    double quota_cores;
    uint64_t total_bytes;          /* memory of the system; 0: not reported */
} aios_topology_info;
int aios_topology_describe(const aios_topology *,aios_topology_info *);

typedef struct {
    uint32_t id;                   /* the system's number */
    uint32_t core,package,node,processor_class;  /* counted from 0, or AIOS_TOPOLOGY_NONE */
    uint32_t allowed;
} aios_processor;
/* The online ones, 0 to online-1, in the order of their numbers. */
int aios_topology_processor(const aios_topology *,uint32_t index,aios_processor *);

typedef struct {
    uint32_t id;                   /* the system's number */
    uint32_t processors,allowed;   /* online; 0: memory only */
    uint32_t reserved;
    uint64_t total_bytes;
    uint64_t free_bytes;           /* when it was read; what could be reclaimed is not in it */
} aios_topology_node;
int aios_topology_get_node(const aios_topology *,uint32_t index,aios_topology_node *);

typedef struct {
    char name[16];                 /* the system's word for it, or empty */
    uint32_t capacity;             /* relative to 1024 for the most capable; 0: not reported */
    uint32_t processors,cores;     /* cores: 0 if not known */
} aios_processor_class;
/* The most capable first. */
int aios_topology_get_class(const aios_topology *,uint32_t index,aios_processor_class *);

/* The same in the form of aios_devices_config.host. */
int aios_topology_device(const aios_topology *,aios_device_info *);

/* --- placement ----------------------------------------------------------------
 * Which processors the lanes of a pool may run on. A set, never a priority: the
 * system still schedules within it, together with everything else that runs there.
 * Whether it helps depends on the machine and the work: docs/topology.md has what
 * was measured. */
typedef enum {
    AIOS_PLACE_SYSTEM = 0,         /* the system decides. Nothing is changed */
    AIOS_PLACE_PROCESSORS = 1,     /* all lanes on all allowed processors but the reserved ones */
    AIOS_PLACE_CORES = 2,          /* every lane on a core of its own, the most capable first */
    AIOS_PLACE_NODE = 3            /* all lanes on one node, and memory preferably there */
} aios_placement_policy;
typedef struct {
    uint32_t policy;               /* aios_placement_policy */
    /* Allowed logical processors that no lane uses, for a desktop or other programs. Whole
       cores, so it may be more; of the least capable class first, then the lowest numbers,
       where systems do most of their own work. At least one core is left for lanes. */
    uint32_t reserved_processors;
    uint32_t node;                 /* for AIOS_PLACE_NODE; AIOS_TOPOLOGY_NONE: the one with the most allowed
                                      processors, of these the one with the most free memory */
    uint32_t reserved;             /* 0 */
} aios_placement_config;
void aios_placement_defaults(aios_placement_config *);

typedef struct aios_placement aios_placement;
/* Decides for so many lanes; changes nothing yet. AIOS_REFUSED: this system does not say
 * enough, or does not let a program choose. What cannot be had as asked is had as far as
 * possible, and aios_placement_describe tells what became of it: with fewer cores than
 * lanes, or cores that are not known, AIOS_PLACE_CORES becomes AIOS_PLACE_PROCESSORS. */
int aios_placement_create(const aios_topology *,const aios_placement_config *,uint32_t lanes,aios_placement **);
/* After everything that uses its operations. */
int aios_placement_destroy(aios_placement *);
/* The base operations, but each thread that is created with them is placed as the next
 * lane before its entry runs. For aios_pool_create, and for nothing else. The caller's own
 * threads are never touched. A thread that the system does not place runs where it is. */
int aios_placement_threads(aios_placement *,const aios_thread_ops *base,aios_thread_ops *out);
/* The base operations, but memory is preferably taken from the chosen node; from another
 * one if that has none. The same as base unless the policy is AIOS_PLACE_NODE. */
int aios_placement_memory(aios_placement *,const aios_memory_ops *base,aios_memory_ops *out);
typedef struct {
    uint32_t policy;               /* what it became */
    uint32_t lanes,processors;     /* processors: that some lane may use */
    uint32_t reserved_processors;  /* left out */
    uint32_t node;                 /* the system's number, or AIOS_TOPOLOGY_NONE */
    uint32_t placed,refused;       /* threads so far */
    uint32_t bound;                /* 1: the system has accepted the preference for the memory */
} aios_placement_info;
int aios_placement_describe(const aios_placement *,aios_placement_info *);
/* The system's numbers of the processors of a lane. *count: how many, also if more than max. */
int aios_placement_lane(const aios_placement *,uint32_t lane,uint32_t *ids,uint32_t max,uint32_t *count);
#ifdef __cplusplus
}
#endif
#endif
