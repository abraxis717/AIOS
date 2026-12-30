/* The rig with workloads: processes that exist only as a few numbers, and do what the
   test says. Nothing here is an operating system. */
#ifndef AIOS_TEST_WORKLOAD_RIG_H
#define AIOS_TEST_WORKLOAD_RIG_H
#include "aios/workload.h"
#include "test_rig.h"

#define SCRIPTED 1100u
/* What a scripted process will do; given to aios_workload_start. */
typedef struct {
    int start;                          /* the answer of start, if not AIOS_OK */
    int leaves_something;               /* a failing start leaves something to clear */
    uint32_t slow_start;                /* observations before it is its own program */
    uint32_t exit_after;                /* observations before it ends by itself; 0: never */
    int32_t code;
    int ignores_input,ignores_stop;     /* these do not end it */
    uint32_t dies_slowly;               /* observations after a kill */
    uint32_t clears_slowly;             /* AIOS_BUSY that often */
    const char *says;                   /* on standard output, once it runs */
    uint64_t current,cached,peak,resident;uint32_t known;
    uint64_t ceiling;                   /* reported instead of the one asked for */
    int echo;                           /* answers every frame with itself */
    int cannot_freeze;
    uint32_t cpu_milli;                 /* uses so many thousandths of a processor, by the clock of the rig */
    int no_soft_limit;
} script;
typedef struct {
    atomic_flag at;                     /* streams coincide with the rest, as the interface says */
    script is;
    uint64_t soft;
    int used,over,killed,frozen,input_over,stop_seen,said;
    uint32_t observed,cleared,ended_at;
    aios_workload_start_info info;
    /* One frame on its way in each direction of every link. */
    unsigned char to[AIOS_WORKLOAD_LINKS][AIOS_LINK_FRAME_MAX],from[AIOS_WORKLOAD_LINKS][AIOS_LINK_FRAME_MAX];
    uint32_t to_bytes[AIOS_WORKLOAD_LINKS],from_bytes[AIOS_WORKLOAD_LINKS],taken[AIOS_WORKLOAD_LINKS];
    int hung_up[AIOS_WORKLOAD_LINKS],full[AIOS_WORKLOAD_LINKS];
} scripted;
typedef struct {
    rig g;
    aios_workloads *t;
    aios_workload_adapter adapter;
    scripted process[SCRIPTED];
    atomic_uint started,cleared,alive,peak,asked[8];
    atomic_int fail_observe,fail_ask;   /* the next n of them */
    atomic_flag guard;
} workloads_rig;
typedef struct {
    rig_config base;
    aios_workloads_config table;        /* capacity 0: the defaults with 8 */
    int no_table;
} workloads_rig_config;
void rig_workloads_open(workloads_rig *,const workloads_rig_config *);
void rig_workloads_shut(workloads_rig *);
void rig_adapter(workloads_rig *);
aios_workload_spec rig_spec(void);      /* "w", 1 MiB, 1 link, ready at once, 1 s, by input */
aios_workload rig_registered(workloads_rig *,const aios_workload_spec *);
/* ... admitted, started, and stepped until it is running. */
aios_workload rig_running(workloads_rig *,const aios_workload_spec *,const script *);
aios_workload_snapshot rig_look(workloads_rig *,aios_workload);
aios_workloads_stats rig_table(workloads_rig *);        /* checked for consistency, also with the ledger */
/* The scripted process of a workload that has one. */
scripted *rig_process(workloads_rig *,aios_workload);
void rig_until(workloads_rig *,aios_workload,uint32_t state);
#endif
