/* Processes for managed workloads: the adapter of aios/workload.h for Linux (libaios and
 * aios_host; not in the core, and not on other systems).
 *
 * Each workload gets a control group (cgroup v2) of its own below one that has been delegated
 * to this program. Its limits are written and read back before there is a process, the process
 * is created inside it, and its program runs only after that has been seen. Clearing kills what
 * is left in the group and is done when the kernel has reported it empty and removed it.
 *
 * A program is given an absolute path, its arguments as they are, an environment that is
 * exactly what is listed, /dev/null as input, pipes for its two outputs and links, and no other
 * descriptor. It has a session of its own, no new privileges, no core file, and dies with the
 * thread that started it. No shell, search path, network or file is involved.
 *
 * This bounds and ends programs. It is not a sandbox: a program of the same user can do what
 * that user can, which includes changing its own group. A raised limit is noticed at the next
 * measurement, and then the workload is killed. */
#ifndef AIOS_PROCESS_H
#define AIOS_PROCESS_H
#include "aios/workload.h"
#ifdef __cplusplus
extern "C" {
#endif

#define AIOS_PROCESS_TEXTS 64u         /* most arguments, and most variables */

typedef enum {
    AIOS_CONTAIN_REQUIRED = 0,         /* a control group with every limit, or it does not start */
    AIOS_CONTAIN_NONE = 1              /* no group: no limit is enforced on memory, and none is
                                          reported. What leaves the program's session is not
                                          found again. For tests, and where that is acceptable. */
} aios_containment;
/* The program may run as the superuser. Without it creation is refused to one. */
#define AIOS_PROCESSES_AS_ROOT 1u
typedef struct {
    uint32_t capacity;                 /* processes at once, 1..AIOS_WORKLOADS_MAX */
    uint32_t containment;
    const char *group;                 /* absolute path of the delegated group; no process may be
                                          in it itself. NULL without containment. */
    uint32_t tasks;                    /* for workloads that do not say; 0: 32 */
    uint32_t flags,reserved[2];
} aios_processes_config;

/* Its ends of the links are O_NONBLOCK. Those of AIOS always are. */
#define AIOS_LAUNCH_NONBLOCKING 1u
/* It goes on when the thread that started it ends. Otherwise the kernel kills it then. */
#define AIOS_LAUNCH_OUTLIVES_THREAD 2u
/* What to run: given to aios_workload_start, which reads it during the call only. */
typedef struct {
    const char *program;               /* absolute path */
    const char *const *arguments;      /* from the name on, ends with NULL */
    const char *const *environment;    /* "NAME=value", ends with NULL; NULL: empty */
    uint32_t links;                    /* as registered */
    struct {int32_t input,output;} link[AIOS_WORKLOAD_LINKS];   /* its descriptors, 3..63, all different */
    uint32_t cpu_milli;                /* 1000: the time of one processor. 0: no limit */
    uint32_t descriptors;              /* most it may have open; 0: 64 */
    uint64_t file_bytes;               /* largest file it may write; 0: none */
    uint64_t address_bytes;            /* of address space; 0: no limit */
    uint32_t flags,reserved;
} aios_launch;

/* Where a start has failed. Together with the system's error in the statistics. */
typedef enum {
    AIOS_LAUNCH_ARGUMENTS = 1,
    AIOS_LAUNCH_CAPACITY = 2,
    AIOS_LAUNCH_GROUP = 3,             /* making the control group */
    AIOS_LAUNCH_LIMITS = 4,            /* writing its limits, or reading them back */
    AIOS_LAUNCH_PIPES = 5,
    AIOS_LAUNCH_CREATE = 6,            /* the process */
    AIOS_LAUNCH_PLACEMENT = 7,         /* it is not where it should be */
    AIOS_LAUNCH_SESSION = 8,           /* from here on in the new process */
    AIOS_LAUNCH_DESCRIPTORS = 9,
    AIOS_LAUNCH_RESOURCES = 10,
    AIOS_LAUNCH_PRIVILEGES = 11,
    AIOS_LAUNCH_EXECUTE = 12
} aios_launch_step;

typedef struct aios_processes aios_processes;
/* AIOS_REFUSED: the superuser without AIOS_PROCESSES_AS_ROOT, or containment is required and
 * this group cannot give it (not cgroup v2, not delegated, no memory or pids controller, a
 * kernel older than 5.14). Enables these controllers for the groups below that one, and
 * changes nothing else there or anywhere. */
int aios_processes_create(const aios_processes_config *,aios_processes **);
/* The adapter for aios_workloads_create, as it was first: usage and soft_limit are not in it, and
 * nothing beyond AIOS_WORKLOAD_ADAPTER_FIRST is written. Programs exist that have no more room. */
int aios_processes_adapter(aios_processes *,aios_workload_adapter *);
/* With all that the caller has room for. size: sizeof(aios_workload_adapter), or
 * AIOS_WORKLOAD_ADAPTER_FIRST. AIOS_INVALID: neither, and nothing is written. */
int aios_processes_adapter_sized(aios_processes *,aios_workload_adapter *,uint32_t size);
/* Until something new has happened to any of them (output, an answer, room to write, an end)
 * or the time is over. AIOS_BUSY: nothing has. For the time that aios_workloads_step gives. */
int aios_processes_wait(aios_processes *,uint64_t timeout_ns);
/* A descriptor that is readable while such news are waiting, for a loop of the application's.
 * aios_processes_wait with 0 then takes them. */
int aios_processes_descriptor(const aios_processes *);
typedef struct {
    uint32_t capacity,held;            /* places, and those in use */
    uint32_t children,peak_children;   /* created and not yet collected */
    uint32_t groups,reserved;          /* control groups that exist */
    uint32_t descriptors,peak_descriptors;   /* open in this program for all of them */
    uint64_t started,collected,cleared,failed;
    uint32_t failed_step;int32_t failed_error;   /* the last that failed: aios_launch_step, errno */
    uint64_t bytes;                    /* allocated once, by creation */
} aios_processes_stats;
int aios_processes_get_stats(aios_processes *,aios_processes_stats *);
/* AIOS_BUSY while a process has not been cleared away. After the table. */
int aios_processes_destroy(aios_processes *);

#ifdef __cplusplus
}
#endif
#endif
