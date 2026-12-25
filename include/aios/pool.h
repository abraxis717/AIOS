/* Worker pool: bounded, reusable execution of application callbacks.
 *
 * A fixed set of worker threads runs tasks submitted for resident contexts.
 * Every run holds one C/RS ticket, so the current entitlement decides how many
 * run at once; the pool has no entitlement of its own. Contexts, workers, lanes
 * and batch width are independent numbers.
 *
 * The pool executes ready work. It knows nothing about dependencies between
 * tasks: an application either submits a task when it is ready, or lets it
 * defer and resumes it. */
#ifndef AIOS_POOL_H
#define AIOS_POOL_H
#include "aios/api.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Threads and condition variables, supplied by a platform adapter. Conditions
 * must work with the mutexes of the authority's aios_platform. All return 0 on
 * success; cond_timedwait returns 1 on timeout. Copied by value at creation. */
typedef struct {
    void *context;
    int (*cond_create)(void *,void **);
    int (*cond_wait)(void *,void *cond,void *mutex);
    int (*cond_timedwait)(void *,void *cond,void *mutex,uint64_t relative_ns);
    int (*cond_signal)(void *,void *cond);
    int (*cond_broadcast)(void *,void *cond);
    void (*cond_destroy)(void *,void *cond);
    int (*thread_create)(void *,void (*entry)(void *),void *argument,void **thread);
    int (*thread_join)(void *,void *thread);      /* also releases the handle */
} aios_thread_ops;
int aios_posix_threads(aios_thread_ops *out);     /* optional adapter */
/* For aios_pool_set_lock: tries for up to half a microsecond before it sleeps. */
int aios_posix_lock_briefly(void *platform_context,void *mutex);

typedef struct aios_pool aios_pool;
/* AIOS_STALE once the task has finished, AIOS_FOREIGN if never issued here. */
typedef struct {uint64_t pool_id,serial;uint32_t slot,reserved;} aios_task_id;

/* What a running callback may use. Valid only until the callback returns. */
typedef struct {
    aios_drone context;
    aios_task_id task;
    uint64_t ticket_serial,lane_generation;
    uint32_t lane;                 /* lane index, exclusive during the run */
    uint32_t width;                /* granted: at most the requested width */
    uint32_t attempt;              /* 1 on the first run of the task */
    uint32_t operations;           /* out: operations performed, <= width */
    void *scratch;                 /* undefined contents; 64-byte aligned from an arena,
                                      else as the allocator, at most 16 */
    size_t scratch_bytes;
    const void *control;           /* private */
} aios_lane_view;

/* Return values of a callback. A negative value finishes the task as FAILED
 * with that code. Any other value, or DEFER from a task that is not
 * deferrable, finishes it as FAILED with AIOS_INVALID. */
#define AIOS_TASK_DONE  0
#define AIOS_TASK_DEFER 1          /* park until aios_pool_resume */
#define AIOS_TASK_YIELD 2          /* run again after the work already queued */
/* From an AIOS_TASK_EXTERNAL task: the work goes on somewhere else, on a device for
 * instance. The lane is free at once, and the task ends when aios_pool_finish says so,
 * without another run. */
#define AIOS_TASK_SUBMITTED 3

/* Callback contract
 * - run and done are called with no AIOS lock held. They may call submit,
 *   resume, cancel, close, get_stats and the ledger, but never wait, wait_idle
 *   or destroy on their own pool, and must not retire their own ticket.
 * - run must return in bounded time. It is never interrupted: revocation,
 *   expiry and cancellation take effect when it returns. A long callback should
 *   poll aios_lane_cancel_requested and yield.
 * - user and everything it points to belong to the application and must stay
 *   valid until done has returned. The pool never reads, copies or frees it.
 * - Two tasks of one context may run at the same time unless both are ORDERED.
 * - done is called exactly once per accepted task: by the worker for finished
 *   tasks, by the cancelling thread or a worker for cancelled ones. The task's
 *   identity is still live and its context still pinned during the call. */
typedef int (*aios_task_run)(void *user,aios_lane_view *lane);
typedef enum {
    AIOS_TASK_COMPLETED = 0, AIOS_TASK_FAILED = 1, AIOS_TASK_CANCELLED = 2
} aios_task_outcome;
typedef void (*aios_task_done)(void *user,aios_task_id,aios_task_outcome,int code);

/* Ordered tasks of one context run one at a time in submission order; a
 * deferred or yielding one holds back only the later ordered tasks of that
 * same context. */
#define AIOS_TASK_ORDERED    1u
#define AIOS_TASK_DEFERRABLE 2u    /* may return AIOS_TASK_DEFER */
#define AIOS_TASK_PARKED     4u    /* with DEFERRABLE: does not start before its first resume */
#define AIOS_TASK_EXTERNAL   8u    /* may return AIOS_TASK_SUBMITTED */
typedef struct {
    aios_drone context;            /* resident in the authority's registry */
    aios_task_run run;
    aios_task_done done;           /* may be NULL */
    void *user;
    uint32_t width;                /* requested batch width, >= 1 */
    uint32_t flags;
} aios_task;

typedef struct {
    uint32_t workers;              /* threads, 1..lane capacity of the authority */
    /* Each at most 2^24; at least one must be nonzero. */
    uint32_t queue_capacity;       /* unfinished tasks that are not deferrable */
    uint32_t deferrable_capacity;  /* unfinished deferrable tasks; may be 0 */
    uint32_t context_capacity;     /* unfinished tasks of one context; 0: no limit */
    size_t scratch_bytes;          /* per lane; 0: none */
} aios_pool_config;

/* The authority needs a bound registry and a platform clock. One pool per
 * authority. All threads and bookkeeping are created here; nothing is created
 * per task. A bound ledger accounts the pool's metadata and scratch. With an
 * aios_memory attached to the authority, scratch comes from its arena. */
int aios_pool_create(const aios_thread_ops *,const aios_pool_config *,
                     aios_authority *,aios_pool **);
/* Accepted regardless of entitlement; it runs once entitled. AIOS_BUSY is
 * backpressure (a capacity above is full), AIOS_REFUSED means closed. The
 * context cannot be retired until its tasks have finished. */
int aios_pool_submit(aios_pool *,const aios_task *,aios_task_id *);
/* Accepts all n tasks (1..AIOS_POOL_GROUP) in their order, or none. One lock
 * round and at most one wakeup for the whole group. */
#define AIOS_POOL_GROUP 64
int aios_pool_submit_group(aios_pool *,const aios_task *,uint32_t n,aios_task_id *ids);
/* Runs the callback once, on the calling thread, before returning: no queue and
 * no wakeup, but the same ticket, lane scratch and accounting. Not for ordered or
 * deferrable tasks or ones with a done callback. AIOS_OK: it ran, and *code is
 * its result (DEFER and YIELD count as AIOS_INVALID). AIOS_BUSY: every permitted
 * lane is in use. AIOS_REFUSED: not entitled, or closed. AIOS_NOMEM: no scratch,
 * also when capacity is withdrawn at that very moment. It did not run. */
int aios_pool_execute(aios_pool *,const aios_task *,int *code);
/* A worker that runs out of work looks for more for up to max_ns before it
 * sleeps, which spares a submission the cost of waking it. At most one worker
 * does so, once after each run, and none while no lane is open. 0, the default,
 * turns it off; the largest value is AIOS_POOL_SPIN_MAX. */
#define AIOS_POOL_SPIN_MAX UINT64_C(1000000)
int aios_pool_set_spin(aios_pool *,uint64_t max_ns);
/* How the pool takes its one mutex, which submitters and workers share and hold
 * for less than a microsecond. It gets the context and a mutex of the authority's
 * aios_platform, returns 0 with the mutex held, and must not call the pool. NULL,
 * the default, stands for that platform's mutex_lock. */
typedef int (*aios_pool_lock)(void *platform_context,void *mutex);
int aios_pool_set_lock(aios_pool *,aios_pool_lock);
typedef struct {
    uint64_t executed,failed,refused,operations;  /* aios_pool_execute only */
    uint64_t spins,spin_hits;                     /* attempts, and those that found work */
} aios_pool_direct_stats;
int aios_pool_get_direct_stats(aios_pool *,aios_pool_direct_stats *);
/* Makes a deferred task ready. While the task is queued or running, one resume
 * is remembered and consumed by its next defer. AIOS_INVALID: not deferrable.
 * AIOS_BUSY: it is being cancelled. */
int aios_pool_resume(aios_pool *,aios_task_id);
/* AIOS_OK: the task had not started this run; it is finished as CANCELLED when
 * the call returns. AIOS_BUSY: it is running or already being cancelled; if
 * running, it is asked to stop and is finished as CANCELLED if it defers,
 * yields or is refused its lane instead of completing. */
int aios_pool_cancel(aios_pool *,aios_task_id);
int aios_lane_cancel_requested(const aios_lane_view *);
/* Ends a task that has returned AIOS_TASK_SUBMITTED, on the calling thread: done has been
 * called when this returns. While the callback is still running, the end is remembered for
 * this run and takes effect if it returns AIOS_TASK_SUBMITTED. Nothing else ends such a
 * task: cancelling it, or closing the pool, answers AIOS_BUSY until whoever does the work
 * has said that it is over. AIOS_INVALID: not an external task, or an outcome that does
 * not exist. AIOS_BUSY: not handed over, or ended already. */
int aios_pool_finish(aios_pool *,aios_task_id,aios_task_outcome,int code);
typedef struct {
    uint64_t submitted,finished;   /* submitted = finished + outstanding */
    uint32_t outstanding,peak;
} aios_pool_external_stats;
int aios_pool_get_external_stats(aios_pool *,aios_pool_external_stats *);

typedef enum {
    AIOS_TASK_STATE_READY = 1,     /* queued, waiting for a lane */
    AIOS_TASK_STATE_HELD = 2,      /* waiting for an earlier ordered task */
    AIOS_TASK_STATE_RUNNING = 3,   /* or a worker is asking for its lane */
    AIOS_TASK_STATE_DEFERRED = 4,  /* waiting for a resume */
    AIOS_TASK_STATE_FINISHING = 5, /* being cancelled */
    AIOS_TASK_STATE_SUBMITTED = 6  /* waiting for aios_pool_finish */
} aios_task_state;
int aios_pool_task_state(aios_pool *,aios_task_id,aios_task_state *);

#define AIOS_WAIT_FOREVER UINT64_MAX
/* Wait until the task, or every task, has finished. AIOS_BUSY on timeout. While
 * execution is prohibited queued tasks do not finish. */
int aios_pool_wait(aios_pool *,aios_task_id,uint64_t timeout_ns);
int aios_pool_wait_idle(aios_pool *,uint64_t timeout_ns);

typedef struct {
    /* submitted = accepted + refused;
       accepted = completed + failed + cancelled + unfinished. */
    uint64_t submitted,accepted,refused,completed,failed,cancelled;
    uint64_t runs,operations,deferrals,yields,resumes;
    uint64_t claims_refused;       /* a worker found the entitlement gone */
    uint64_t contract_violations;  /* bad return value or operation count */
    uint64_t scratch_created,scratch_reclaimed,scratch_failures;
    uint64_t wakeups;              /* times a parked worker woke up */
    uint32_t workers,workers_parked;
    /* running includes a worker still asking for its lane; if refused, the task
       goes back to its place in the queue. */
    uint32_t unfinished,ready,held,deferred,running;
    uint32_t peak_unfinished,peak_ready,peak_running;
    uint32_t scratch_total,scratch_idle;
} aios_pool_stats;
int aios_pool_get_stats(aios_pool *,aios_pool_stats *);

/* Frees scratch no lane is using. Happens by itself when a publication lowers
 * the lane ceiling, or a worker finds the entitlement expired. */
int aios_pool_trim(aios_pool *);

typedef enum {
    AIOS_POOL_DRAIN = 0,           /* finish accepted work, as entitled */
    AIOS_POOL_CANCEL = 1           /* cancel everything that is not running */
} aios_pool_close_mode;
/* Stops submission at once; may be repeated to go from DRAIN to CANCEL. Returns
 * AIOS_BUSY while tasks are unfinished. */
int aios_pool_close(aios_pool *,aios_pool_close_mode);
/* Needs close, no unfinished task and no completion service (AIOS_BUSY
 * otherwise). Joins every worker.
 * Never race it with other calls. Destroy order: control service, pool, FMS,
 * directory, memory, ledger and registry, authority. */
int aios_pool_destroy(aios_pool *);
#ifdef __cplusplus
}
#endif
#endif
