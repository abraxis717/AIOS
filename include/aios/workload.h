/* Managed workloads: programs in processes of their own, admitted, bounded, watched and
 * cleared away under the same entitlement as everything else.
 *
 * A workload is a context of the authority's registry whose private memory is in another
 * address space. Its limit is a reservation in the ledger, and what it uses of that is
 * drawn from the reservation, so nothing is charged twice. While it has requests to answer
 * it occupies one execution lane, by a ticket, like a callback of the pool.
 *
 * Nothing here has a thread or calls the operating system. An adapter does what only the
 * system can (aios/process.h on Linux), and whoever calls aios_workloads_step moves
 * things on. Every table, buffer and attempt is bounded, nothing is written to a file,
 * and nothing is started, repeated or approved that the application did not ask for by
 * name.
 *
 * Losing the entitlement stops admission, starting and new requests. It does not stop the
 * process, and draining, ending and clearing away work without it. */
#ifndef AIOS_WORKLOAD_H
#define AIOS_WORKLOAD_H
#include "aios/api.h"
#include "aios/link.h"
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define AIOS_WORKLOADS_MAX 1024u
#define AIOS_WORKLOAD_LINKS 4u         /* of one workload */
#define AIOS_WORKLOAD_OUTPUTS 2u       /* its diagnostic streams: standard output and error */
#define AIOS_WORKLOAD_NAME 32u

/* REGISTERED -> ADMITTED -> STARTING -> RUNNING -> DRAINING -> STOPPING -> CLEARING -> ENDED | FAILED
 *
 * Each call says from which states it is possible. From any other it is AIOS_INVALID, is
 * counted, and changes nothing. */
typedef enum {
    AIOS_WORKLOAD_NONE = 0,
    AIOS_WORKLOAD_REGISTERED = 1,      /* a place in the table; holds nothing else */
    AIOS_WORKLOAD_ADMITTED = 2,        /* a resident context with its memory reserved */
    AIOS_WORKLOAD_STARTING = 3,        /* there is a process, not ready yet */
    AIOS_WORKLOAD_RUNNING = 4,
    AIOS_WORKLOAD_DRAINING = 5,        /* no new requests; ends when it has answered */
    AIOS_WORKLOAD_STOPPING = 6,        /* killed; its end is not confirmed yet */
    AIOS_WORKLOAD_CLEARING = 7,        /* over; what it held is not all given back yet */
    AIOS_WORKLOAD_ENDED = 8,           /* as it was meant to; holds only its place */
    AIOS_WORKLOAD_FAILED = 9           /* otherwise; holds only its place */
} aios_workload_state;
typedef enum {
    AIOS_CAUSE_NONE = 0,               /* not over */
    AIOS_CAUSE_COMPLETED = 1,          /* exit status 0 */
    AIOS_CAUSE_STOPPED = 2,            /* ended by the signal that asked it to */
    AIOS_CAUSE_TERMINATED = 3,         /* aios_workload_terminate */
    AIOS_CAUSE_EXIT_CODE = 4,          /* an exit status other than 0 */
    AIOS_CAUSE_SIGNAL = 5,             /* a signal nobody here has sent */
    AIOS_CAUSE_MEMORY = 6,             /* killed by the system at its memory limit */
    AIOS_CAUSE_NOT_STARTED = 7,        /* the adapter could not start it */
    AIOS_CAUSE_NOT_READY = 8,          /* not within ready_ns */
    AIOS_CAUSE_OVERDUE = 9,            /* did not end within the time it had for that */
    AIOS_CAUSE_UNKNOWN = 10            /* over, but how was not to be learned */
} aios_workload_cause;

/* --- the adapter ----------------------------------------------------------------
 * Its functions return at once, are called with no AIOS lock held, and one at a time for
 * the same process, except that reads and writes of streams may coincide with each other
 * and with observe and ask. Nothing coincides with clear, and no write to a link with
 * AIOS_ASK_END_INPUT. */
typedef enum {
    AIOS_ASK_END_INPUT = 1,            /* close this side's sending ends */
    AIOS_ASK_STOP = 2,                 /* the system's polite signal */
    AIOS_ASK_KILL = 3,                 /* all processes of the workload; may be repeated */
    AIOS_ASK_FREEZE = 4,               /* no processor time, until AIOS_ASK_THAW */
    AIOS_ASK_THAW = 5
} aios_workload_request;
typedef enum {
    AIOS_PROCESS_PREPARING = 1,        /* not its own program yet */
    AIOS_PROCESS_RUNNING = 2,
    AIOS_PROCESS_OVER = 3              /* its end has been collected */
} aios_process_state;
typedef enum {
    AIOS_END_NONE = 0,
    AIOS_END_EXIT = 1,                 /* code: the exit status */
    AIOS_END_SIGNAL = 2,               /* code: the signal */
    AIOS_END_NOT_STARTED = 3,          /* the program could not be run; code: the system's error */
    AIOS_END_ASKED = 4,                /* by the signal of AIOS_ASK_STOP, after that; code: the signal */
    AIOS_END_UNKNOWN = 5
} aios_process_end;
/* Which of the numbers below are known. The others are zero and mean nothing. */
#define AIOS_WORKLOAD_KNOWS_PID       1u
#define AIOS_WORKLOAD_KNOWS_CEILING   2u   /* read back from the system, which enforces it */
#define AIOS_WORKLOAD_KNOWS_CURRENT   4u
#define AIOS_WORKLOAD_KNOWS_PEAK      8u
#define AIOS_WORKLOAD_KNOWS_CACHED   16u
#define AIOS_WORKLOAD_KNOWS_RESIDENT 32u
#define AIOS_WORKLOAD_KNOWS_TASKS    64u
#define AIOS_WORKLOAD_KNOWS_DECLARED 128u  /* in snapshots only */
typedef struct {
    uint32_t state,end;                /* aios_process_state, aios_process_end */
    int32_t code;
    uint32_t known;
    int64_t pid;
    uint64_t ceiling_bytes;
    uint64_t current_bytes,peak_bytes; /* of all its processes, as the system charges them */
    uint64_t cached_bytes;             /* of current_bytes: file pages the system can take back */
    uint64_t resident_bytes;           /* of its first process alone; where that is all there is to
                                          account by, without the pages it shares */
    uint32_t tasks,memory_kills;
} aios_workload_observation;
typedef struct {
    const char *name;
    uint64_t ceiling_bytes;            /* to be enforced; never more than what is reserved */
    uint32_t tasks;                    /* processes and threads at most; 0: the adapter's default */
    uint32_t links;
    const void *launch;                /* as given to aios_workload_start */
} aios_workload_start_info;
/* More of what the system counts for all its processes together. */
#define AIOS_USAGE_KNOWS_CPU        1u
#define AIOS_USAGE_KNOWS_PARTS      2u   /* anonymous_bytes, shared_bytes, file_bytes, kernel_bytes */
#define AIOS_USAGE_KNOWS_EVENTS     4u
#define AIOS_USAGE_KNOWS_SWAP       8u
#define AIOS_USAGE_KNOWS_STALL     16u
#define AIOS_USAGE_KNOWS_SOFT      32u
typedef struct {
    uint32_t known;
    uint32_t stall_some_x100,stall_full_x100;   /* waiting for memory in the last ten seconds */
    uint32_t reserved;
    uint64_t cpu_ns;
    uint64_t anonymous_bytes,shared_bytes,file_bytes,kernel_bytes;
    uint64_t swap_bytes;
    uint64_t soft_limit_bytes;         /* UINT64_MAX: none */
    uint64_t soft_events,hard_events,oom_events;   /* how often a limit was reached, or not enough */
    uint32_t busy_milli;               /* processors in use between the last two measurements, in
                                          thousandths; filled in by the table */
    uint32_t reserved2;
} aios_workload_usage;
/* Streams: the links from 0, the outputs from AIOS_WORKLOAD_OUTPUT. */
#define AIOS_WORKLOAD_OUTPUT 16u
typedef struct {
    uint32_t size;                     /* sizeof(aios_workload_adapter), as the adapter knows it */
    void *context;
    /* On failure *process is NULL if nothing is left, or names what clear must finish. */
    int (*start)(void *context,const aios_workload_start_info *,void **process);
    /* measure 0: only state, end and code are wanted. Once it is over, memory_kills and what
     * else can still be read are told in any case. */
    int (*observe)(void *context,void *process,int measure,aios_workload_observation *);
    int (*ask)(void *context,void *process,uint32_t request);
    /* As in aios_link_io. */
    int (*read)(void *context,void *process,uint32_t stream,void *to,uint32_t bytes,uint32_t *done);
    int (*write)(void *context,void *process,uint32_t stream,const void *from,uint32_t bytes,uint32_t *done);
    /* AIOS_OK: no process, stream or limit of it is left, and process is no longer valid.
     * AIOS_BUSY: not yet; ask again. */
    int (*clear)(void *context,void *process);
    /* Added after 0.10.0, both optional; an adapter with the size it had before has neither.
     * usage is asked with each measurement. soft_limit: beyond so many bytes the system slows
     * the processes down and takes back what it can, but ends nothing; UINT64_MAX: none. */
    int (*usage)(void *context,void *process,aios_workload_usage *);
    int (*soft_limit)(void *context,void *process,uint64_t bytes);
} aios_workload_adapter;
/* The size without those two. */
#define AIOS_WORKLOAD_ADAPTER_FIRST offsetof(aios_workload_adapter,usage)

/* --- the table ------------------------------------------------------------------ */
typedef struct {
    uint32_t capacity;                 /* workloads registered at once, 1..AIOS_WORKLOADS_MAX */
    uint32_t links;                    /* most links of one, 0..AIOS_WORKLOAD_LINKS */
    uint32_t payload_bytes;            /* of the largest frame on them */
    uint32_t output_bytes;             /* kept of each diagnostic stream, the newest: 256..65536 */
    uint64_t measure_ns;               /* shortest time between two measurements of one */
} aios_workloads_config;
/* 8 workloads, 2 links, whole frames, 4 KiB, 100 ms. */
void aios_workloads_defaults(aios_workloads_config *);
typedef struct aios_workloads aios_workloads;
/* One per authority, which needs a bound registry and a bound ledger. All memory it will ever
 * use is allocated here and charged to the ledger as runtime metadata. The adapter's context
 * outlives it. */
int aios_workloads_create(const aios_platform *,const aios_workloads_config *,
                          const aios_workload_adapter *,aios_authority *,aios_workloads **);
/* AIOS_BUSY while a workload is registered or somebody is looking at one. Before the
 * registry, the ledger and the authority. */
int aios_workloads_destroy(aios_workloads *);

/* --- one workload ---------------------------------------------------------------- */
/* AIOS_STALE once retired, AIOS_FOREIGN if not of this table. A place whose generations are
 * used up is not used again. */
typedef struct {uint32_t slot,generation;uint64_t table_id;} aios_workload;

#define AIOS_READY_AT_ONCE  0u         /* as soon as the program runs */
#define AIOS_READY_LINE     1u         /* when it writes ready_line to its standard output */
#define AIOS_READY_DECLARED 2u         /* aios_workload_declare_ready */
#define AIOS_STOP_BY_INPUT  1u         /* close its input: for programs that end then */
#define AIOS_STOP_BY_SIGNAL 2u
typedef struct {
    const char *name;                  /* 1..AIOS_WORKLOAD_NAME of a-z 0-9 - */
    uint64_t reserve_bytes;            /* the most it may ever use, kept free for it from admission on */
    uint64_t ceiling_bytes;            /* what the system is told to enforce; 0: the same. Not more. */
    uint64_t declared_bytes;           /* what the program says of itself, for information; 0: nothing */
    uint32_t tasks;
    uint32_t links;aios_link_config link[AIOS_WORKLOAD_LINKS];
    uint32_t ready;                    /* AIOS_READY_ */
    const char *ready_line;            /* 1..63 characters, compared as a whole */
    uint64_t ready_ns;                 /* from start; required */
    uint32_t stop;                     /* AIOS_STOP_, one or both */
} aios_workload_spec;
/* All of it is copied. AIOS_BUSY: every place is taken. */
int aios_workload_register(aios_workloads *,const aios_workload_spec *,aios_workload *);

/* From REGISTERED. Residency and reservation together or neither. AIOS_REFUSED: not entitled
 * to one more resident or to that much memory now. */
int aios_workload_admit(aios_workloads *,aios_workload);
/* From ADMITTED. launch is the adapter's and only used during the call. AIOS_REFUSED, and
 * still ADMITTED: the publication has ended or drains. AIOS_BUSY: somebody is at it. A negative
 * answer other than AIOS_INVALID for a wrong state is the adapter's (AIOS_INTERNAL if that gave
 * a positive one): what the start had taken is given back, now or by the next steps, and the
 * workload FAILED. */
int aios_workload_start(aios_workloads *,aios_workload,const void *launch);
/* From STARTING, for AIOS_READY_DECLARED. */
int aios_workload_declare_ready(aios_workloads *,aios_workload);

/* From RUNNING. One request at a time on each link. AIOS_REFUSED: execution is not permitted
 * now. AIOS_BUSY: every execution lane is occupied, or the request before has no answer yet, or
 * that has not been taken. AIOS_LOST: the link has ended.
 * answer_ns: how long the answer may take. If it takes longer the link ends, because a late one
 * could be taken for that of another request. A request that could not even be written by then
 * is given up, and the link goes on. 0: no answer is expected, and the request is over when it
 * is written, for which there is one second. */
int aios_workload_send(aios_workloads *,aios_workload,uint32_t link,const void *payload,uint32_t bytes,
                       uint64_t answer_ns);
/* From RUNNING on, also without entitlement and for a frame left behind by one that is over.
 * AIOS_BUSY: nothing yet. AIOS_EXPIRED, once: the request has been given up. AIOS_NOMEM: *bytes
 * says how much room it needs. AIOS_LOST: nothing more will come. */
int aios_workload_receive(aios_workloads *,aios_workload,uint32_t link,void *payload,uint32_t capacity,
                          uint32_t *bytes);
/* The newest output_bytes of a diagnostic stream, 0 or 1, until the workload is retired. */
int aios_workload_output(aios_workloads *,aios_workload,uint32_t stream,char *text,uint32_t capacity,
                         uint32_t *bytes);

/* From STARTING and RUNNING. No new requests. When those under way are answered or given up,
 * the process is asked to end the way its registration says. After grace_ns (from now) it is
 * killed if escalate is set; otherwise that is left to aios_workload_terminate, and the
 * snapshot says overdue. */
int aios_workload_drain(aios_workloads *,aios_workload,uint64_t grace_ns,int escalate);
/* From STARTING, RUNNING and DRAINING: kill. */
int aios_workload_terminate(aios_workloads *,aios_workload);
/* From STARTING and RUNNING. Asks the system to give the process no processor time, which a
 * revoked entitlement alone does not. Draining thaws it. AIOS_REFUSED: the adapter cannot. */
int aios_workload_freeze(aios_workloads *,aios_workload,int frozen);
/* From REGISTERED, ADMITTED, ENDED and FAILED: gives back what is left, and the place.
 * AIOS_BUSY from the others, or while somebody uses it. */
int aios_workload_retire(aios_workloads *,aios_workload);

/* One round for one, or for all: notices ends and deadlines, moves frames and diagnostics,
 * measures if that is due, clears away. AIOS_BUSY: another thread is at it. *next_ns, which
 * may be NULL: when to come again at the latest, as a duration. 0: a state has changed or an
 * answer has arrived, so look before waiting. UINT64_MAX: nothing to do until something is
 * asked for. */
int aios_workload_step(aios_workloads *,aios_workload,uint64_t *next_ns);
int aios_workloads_step(aios_workloads *,uint64_t *next_ns);

/* --- looking ---------------------------------------------------------------------- */
typedef enum {
    AIOS_CHARGE_NONE = 0,              /* nothing has been reserved */
    AIOS_CHARGE_HELD = 1,              /* reserved, and may be in use */
    AIOS_CHARGE_PENDING = 2,           /* being ended; its end is not confirmed, so all of it still counts */
    AIOS_CHARGE_RETURNED = 3           /* the end is confirmed, and all of it given back */
} aios_workload_charge;
typedef struct {
    uint32_t condition;                /* aios_link_condition */
    uint32_t outstanding;              /* a request without an answer */
    uint32_t arrived;                  /* a frame waits for aios_workload_receive */
    uint32_t reserved;
    uint64_t sent,received,later,expired;
} aios_workload_link_status;
/* All of one moment, except that the measured numbers are of measured_ns. */
typedef struct {
    aios_workload id;aios_drone context;
    char name[AIOS_WORKLOAD_NAME+1];
    uint32_t state,cause,end;int32_t code;
    uint32_t known;                    /* AIOS_WORKLOAD_KNOWS_ */
    int64_t pid;
    /* What the current publication allows, whether or not this workload can use it. */
    uint32_t may_admit,may_dispatch;uint64_t publication;
    uint64_t reserved_bytes;           /* in the ledger, for this one */
    uint64_t drawn_bytes;              /* of these: counted as in use */
    uint64_t ceiling_bytes,current_bytes,peak_bytes,cached_bytes,resident_bytes,declared_bytes;
    uint64_t reclaimed_bytes;          /* given back after a confirmed end */
    uint32_t charge;                   /* aios_workload_charge */
    uint32_t tasks,memory_kills;
    uint32_t frozen,overdue;
    uint32_t outstanding;              /* requests on all links */
    uint32_t links;aios_workload_link_status link[AIOS_WORKLOAD_LINKS];
    uint64_t output_bytes[AIOS_WORKLOAD_OUTPUTS];          /* written by it, dropped ones included */
    uint64_t dropped_bytes[AIOS_WORKLOAD_OUTPUTS],dropped_lines[AIOS_WORKLOAD_OUTPUTS];
    uint64_t now_ns,since_ns;          /* since: when this state began */
    uint64_t measured_ns;              /* 0: never */
} aios_workload_snapshot;
int aios_workload_get_snapshot(aios_workloads *,aios_workload,aios_workload_snapshot *);
/* As of its latest measurement; known 0: never, or the adapter does not tell. */
int aios_workload_get_usage(aios_workloads *,aios_workload,aios_workload_usage *);
/* From STARTING to DRAINING. Not below what cannot be taken back, or its processes are slowed
 * down for nothing. AIOS_REFUSED: the adapter cannot. */
int aios_workload_set_soft_limit(aios_workloads *,aios_workload,uint64_t bytes);
/* The registered ones by place. *count: how many there are, which may be more than capacity. */
int aios_workloads_list(aios_workloads *,aios_workload *,uint32_t capacity,uint32_t *count);
typedef struct {
    uint32_t capacity,registered,active;            /* active: holding a reservation */
    uint32_t exhausted;                             /* places without generations */
    uint64_t reserved_bytes,drawn_bytes;
    uint64_t reclaimed_bytes;                       /* of all that ended */
    uint64_t overhead_bytes;                        /* of the table itself, in the ledger */
    uint64_t bytes_per_workload;                    /* of these, for each place */
    uint64_t registrations,admissions,refusals,starts,ended,failed,retirements;
    uint64_t transitions,invalid_transitions;
    uint64_t requests,answers,abandoned;            /* requests = answers + abandoned + outstanding */
    uint64_t dispatch_refusals;                     /* not permitted, or no execution lane */
    uint64_t kills,adapter_errors;
} aios_workloads_stats;
int aios_workloads_get_stats(aios_workloads *,aios_workloads_stats *);
#ifdef __cplusplus
}
#endif
#endif
