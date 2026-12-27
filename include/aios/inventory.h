/* What the machine is made of, how it is connected, and what of it a program can address.
 *
 * One snapshot is one bounded graph: nodes with one container each, typed relations across,
 * and facts that say where they come from and how certain they are. It is read once and
 * never changes. It describes; it does not register devices, grant, schedule or dispatch:
 * that stays with aios/device.h and the authority.
 *
 * A name for a unit is no way to give it work. Every node says what it can be addressed
 * by, and most units inside a graphics processor can not be addressed at all.
 *
 * The keys of facts, the kinds and their units are listed in docs/inventory.md. */
#ifndef AIOS_INVENTORY_H
#define AIOS_INVENTORY_H
#include "aios/api.h"
#ifdef __cplusplus
extern "C" {
#endif

#define AIOS_INVENTORY_VERSION 1u           /* of the interchange format and of the words in it */
#define AIOS_INVENTORY_NONE UINT32_MAX
#define AIOS_INVENTORY_JSON_MAX (4u<<20)    /* no snapshot is written that is longer */

typedef struct aios_inventory aios_inventory;

/* Budgets, checked before memory is taken. 0: the default, which is also what an engineer
 * may lower or raise up to the largest value. What does not fit is left out and said so:
 * aios_inventory_info.truncated. */
typedef struct {
    uint64_t arena_bytes;          /* the graph with its text; 8 MiB, at most 64 MiB */
    uint32_t nodes,relations,facts;    /* 32768, 65536, 131072 */
    uint32_t response_bytes;       /* one answer of a driver, one file; 1 MiB, at most 4 MiB */
    uint32_t entries;              /* of one directory; 8192 */
    uint32_t retries;              /* of the whole scan, if devices came or went; 2, at most 8 */
    uint64_t deadline_ns;          /* 2 s. Looked at between two reads: a call into the kernel
                                      that does not return is not interrupted */
} aios_inventory_limits;

/* For reading a recorded machine instead of this one (Linux). With a root nothing of this
 * machine gets in: no driver is asked, and what is not recorded is unknown. */
typedef struct {
    const char *root;              /* has sys, proc, cgroup and query as docs/inventory.md says. NULL: this system */
    aios_inventory_limits limits;
    /* Called after each part of the scan, before the next one. May be NULL. */
    void (*after)(void *user,const char *part);
    void *user;
} aios_inventory_config;
int aios_inventory_create(const aios_inventory_config *,aios_inventory **);   /* NULL config: defaults */
int aios_inventory_destroy(aios_inventory *);

/* Parts of a scan that something was left out of. */
#define AIOS_INVENTORY_CUT_PROCESSORS 1u
#define AIOS_INVENTORY_CUT_PCI        2u
#define AIOS_INVENTORY_CUT_GRAPHICS   4u    /* endpoints, connectors, units */
#define AIOS_INVENTORY_CUT_TIME       8u    /* the deadline passed; parts after that are missing */
typedef struct {
    uint32_t version;              /* AIOS_INVENTORY_VERSION */
    uint32_t nodes,relations,facts;
    uint32_t truncated;            /* AIOS_INVENTORY_CUT_*; 0: complete within what the system shows */
    uint32_t restarts;             /* scans thrown away because devices came or went */
    uint32_t changing;             /* 1: they still did in the last one */
    uint32_t recorded;             /* 1: from a root, not from this machine */
    uint64_t bytes,peak_bytes;     /* of the graph; with its work space while it was read */
    uint64_t largest_response;
    uint32_t files,peak_descriptors;
    uint64_t elapsed_ns;
    /* Of everything but the momentary facts. Two snapshots with the same one describe the
       same; a reader that gets a graph in parts compares it. Not a protection. */
    uint64_t fingerprint;
} aios_inventory_info;
int aios_inventory_describe(const aios_inventory *,aios_inventory_info *);

typedef enum {
    AIOS_UNIT_MACHINE = 0,
    AIOS_UNIT_PACKAGE, AIOS_UNIT_DIE, AIOS_UNIT_CORE,
    AIOS_UNIT_PROCESSOR,           /* logical: what a thread runs on */
    AIOS_UNIT_CORE_CLASS, AIOS_UNIT_CACHE,
    AIOS_UNIT_MEMORY_NODE,         /* of the processors (NUMA) */
    AIOS_UNIT_PCI_ROOT, AIOS_UNIT_PCI_FUNCTION,
    AIOS_UNIT_PLATFORM_DEVICE,     /* on no bus that can be enumerated */
    AIOS_UNIT_GPU, AIOS_UNIT_ACCELERATOR,
    AIOS_UNIT_ENDPOINT,            /* what the system offers of a device: card, render, accel */
    AIOS_UNIT_CONNECTOR,
    AIOS_UNIT_MEMORY_REGION,       /* as a device sees it; may be the memory of the machine */
    AIOS_UNIT_ENGINE,
    AIOS_UNIT_TILE, AIOS_UNIT_GT, AIOS_UNIT_SLICE,
    AIOS_UNIT_SUBSLICE,            /* or dual subslice: the label has the driver's word */
    AIOS_UNIT_EU,
    AIOS_UNIT_AGGREGATE,           /* only a number of them is known */
    AIOS_UNIT_KINDS
} aios_unit_kind;
const char *aios_unit_name(uint32_t kind);  /* the word in the format, "gpu"; NULL: no such kind */

typedef enum {
    AIOS_ADDRESS_UNKNOWN = 0,
    AIOS_ADDRESS_INVENTORY,        /* can be named, nothing can be sent to it */
    AIOS_ADDRESS_AFFINITY,         /* a thread can be confined to it */
    AIOS_ADDRESS_DEVICE,           /* work is given to the device as a whole */
    AIOS_ADDRESS_ENGINE,           /* work can be queued to it */
    AIOS_ADDRESS_SUBDEVICE         /* a part that an interface offers as a target of its own */
} aios_addressability;

/* All text belongs to the snapshot and lives as long as it. Numbers of nodes count from 0
 * and mean something in this snapshot only. Keys are the system's own: they are valid for
 * the scope that docs/inventory.md gives, never an identity of a piece of hardware. */
typedef struct {
    uint32_t id,kind,parent;       /* parent: contains it; AIOS_INVENTORY_NONE for the machine */
    uint32_t children,relations,facts;
    uint32_t address;              /* aios_addressability */
    const char *key;               /* "0000:00:02.0", "cpu3", "1/2/7" */
    const char *label;             /* the source's word for the kind, or "" */
    const char *address_by;        /* interface that the claim rests on, or "" */
    const char *restriction;       /* what does not go, or "" */
} aios_unit;
int aios_inventory_unit(const aios_inventory *,uint32_t id,aios_unit *);
/* These four write at most max numbers; *count is how many there are, also if more. */
int aios_inventory_list(const aios_inventory *,uint32_t kind,uint32_t *ids,uint32_t max,uint32_t *count);
int aios_inventory_children(const aios_inventory *,uint32_t id,uint32_t *ids,uint32_t max,uint32_t *count);
/* Everything of a kind that is inside a node, however deep. */
int aios_inventory_inside(const aios_inventory *,uint32_t id,uint32_t kind,uint32_t *ids,uint32_t max,uint32_t *count);
/* By the system's own key; the first one if several have it. AIOS_INVALID: none. */
int aios_inventory_find(const aios_inventory *,uint32_t kind,const char *key,uint32_t *id);

typedef enum {
    AIOS_RELATION_SHARES = 0,          /* processor to a cache */
    AIOS_RELATION_LOCAL,               /* processor or device to its memory node */
    AIOS_RELATION_DISTANCE,            /* memory node to memory node; the value is the firmware's, 10 is itself */
    AIOS_RELATION_CLASS,               /* core to its class */
    AIOS_RELATION_BACKED,              /* memory region to what it is a part of: not to be added */
    AIOS_RELATION_FUNCTION,            /* functions of one device, to the first of them */
    AIOS_RELATION_VIRTUAL,             /* virtual function to the physical one */
    AIOS_RELATION_KINDS
} aios_relation_kind;
const char *aios_relation_name(uint32_t kind);
typedef struct {uint32_t kind,from,to,value;} aios_relation;
/* Those from or to the node. kind: AIOS_INVENTORY_NONE for all. */
int aios_inventory_relations(const aios_inventory *,uint32_t id,uint32_t kind,aios_relation *,uint32_t max,uint32_t *count);

typedef enum {
    AIOS_FACT_REPORTED = 0,        /* the source says so */
    AIOS_FACT_DERIVED,             /* follows from what sources say; the reason says how */
    AIOS_FACT_UNAVAILABLE,         /* the source is not there or says nothing */
    AIOS_FACT_DENIED,              /* the source exists; this process may not read it */
    AIOS_FACT_UNSUPPORTED,         /* the driver or this build has no such question */
    AIOS_FACT_CONTRADICTORY,       /* it does not fit to something else, or is malformed */
    AIOS_FACT_TRUNCATED,           /* a budget ended before it was complete */
    AIOS_FACT_STATES
} aios_fact_state;
typedef enum {
    AIOS_SCOPE_HARDWARE = 0,       /* the same after a restart, unless something is rebuilt */
    AIOS_SCOPE_BOOT,               /* numbers and bindings that the kernel gave */
    AIOS_SCOPE_PROCESS,            /* what this process may see or use */
    AIOS_SCOPE_MOMENT,             /* when it was read; not part of the fingerprint */
    AIOS_SCOPES
} aios_fact_scope;
typedef struct {
    const char *name;              /* "pci.vendor" */
    const char *text;              /* NULL: the value is a number */
    uint64_t value;                /* neither means anything if the state is not REPORTED or DERIVED */
    const char *unit,*source,*reason;  /* or "" */
    uint32_t state,scope;
} aios_fact;
int aios_inventory_fact(const aios_inventory *,uint32_t id,uint32_t index,aios_fact *);   /* 0 to facts-1 */
/* AIOS_INVALID: the node has no fact of that name, which is less than an unavailable one. */
int aios_inventory_get(const aios_inventory *,uint32_t id,const char *name,aios_fact *);

/* The interchange format: UTF-8, keys and nodes in a fixed order, whole numbers only.
 * *length excludes the final 0 and is right even if capacity was too small (AIOS_NOMEM),
 * so buffer may be NULL to ask. AIOS_OVERFLOW: longer than AIOS_INVENTORY_JSON_MAX. */
#define AIOS_INVENTORY_STABLE 1u   /* flags: without momentary facts */
int aios_inventory_json(const aios_inventory *,uint32_t flags,char *buffer,size_t capacity,size_t *length);
/* For people: what is there, what is hidden, what would address it. The same rules. */
int aios_inventory_summary(const aios_inventory *,char *buffer,size_t capacity,size_t *length);

/* --- graphics: which device for what --------------------------------------------
 * Recommendations from one snapshot, and nothing else. Nothing is switched. */
typedef enum {
    AIOS_GRAPHICS_CONTINUE = 0,    /* the device that drives a display now */
    AIOS_GRAPHICS_DISPLAY,         /* could drive one */
    AIOS_GRAPHICS_RENDER,          /* could draw for it, or for another device's display */
    AIOS_GRAPHICS_COMPUTE,
    AIOS_GRAPHICS_ROLES
} aios_graphics_role;
typedef enum {
    AIOS_VERDICT_UNKNOWN = 0,      /* something that decides it could not be read */
    AIOS_VERDICT_EXCLUDED,
    AIOS_VERDICT_ELIGIBLE,         /* provisionally: nothing speaks against it */
    AIOS_VERDICT_WORKING           /* seen working now. No statement about how long */
} aios_graphics_verdict;
typedef struct {
    uint32_t device;               /* node of the GPU or accelerator */
    uint32_t role,verdict;
    uint32_t display;              /* node of the connector for CONTINUE, else AIOS_INVENTORY_NONE */
    uint32_t software;             /* 1: the processor does the work */
    const char *reason;            /* a constant */
} aios_graphics_candidate;
typedef struct {
    /* Of each role: the one candidate that is ahead of all others, or NONE if there is
       none, or several that nothing distinguishes. CONTINUE: only if all displays agree. */
    uint32_t choice[AIOS_GRAPHICS_ROLES];
    uint32_t ties[AIOS_GRAPHICS_ROLES];    /* how many are equally far ahead, if more than one */
    uint32_t displays;             /* active ones */
    uint32_t complete;             /* 0: the snapshot lacks something that could change this */
} aios_graphics_choice;
/* Sorted by role, verdict, then key. Reliability is untested for every one of them. */
int aios_graphics_assess(const aios_inventory *,aios_graphics_choice *,aios_graphics_candidate *,uint32_t max,uint32_t *count);
#ifdef __cplusplus
}
#endif
#endif
