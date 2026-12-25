/* Asynchronous requests with completions, on top of an existing pool.
 *
 *   submit -> (parked) -> runs in the pool -> completed -> taken
 *
 * A service holds a fixed number of requests. A request occupies its place from
 * submission until its completion is taken, so a slow consumer meets
 * backpressure at submission and nothing accumulates. Each accepted request has
 * exactly one completion: success, failure or cancellation.
 *
 * It has no threads and no entitlement of its own. */
#ifndef AIOS_ASYNC_H
#define AIOS_ASYNC_H
#include "aios/pool.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct aios_async aios_async;
/* AIOS_STALE once its completion was taken, AIOS_FOREIGN if never issued here. */
typedef struct {uint64_t async_id,serial;uint32_t slot,reserved;} aios_request;

typedef struct {
    uint32_t capacity;             /* requests not yet taken, 1..2^20 */
    uint32_t reserved;             /* 0 */
    /* Optional: called when a completion arrives and none was waiting to be taken,
       so an event loop can be told. Runs on the completing thread with no AIOS
       lock held; it may call anything but waits, close and destroy. */
    void (*notify)(void *user);
    void *user;
} aios_async_config;
/* Several services may share a pool; each has its own completions. The thread
 * operations supply the condition variable for waits. */
int aios_async_create(const aios_thread_ops *,const aios_async_config *,
                      aios_pool *,aios_async **);

#define AIOS_REQUEST_AFTER 4
typedef struct {
    aios_drone context;
    aios_task_run run;             /* the contract of aios_task_run */
    /* Handed over by a successful submission and back by the completion. */
    void *user;
    uint32_t width;
    uint32_t flags;                /* AIOS_TASK_ORDERED, _DEFERRABLE, _EXTERNAL */
    /* Runs allowed for a request that defers or yields; when they are used up it
       fails with AIOS_OVERFLOW. 0: no limit. */
    uint32_t max_attempts;
    uint32_t after_count;
    /* Starts only when these requests of the same service have completed, whatever
       their outcome. One that is already complete or taken counts as such. While
       waiting it takes one of the pool's deferrable places. */
    aios_request after[AIOS_REQUEST_AFTER];
} aios_request_spec;
/* Never blocks. AIOS_BUSY: every place is taken, here or in the pool. AIOS_REFUSED:
 * closed. On any refusal user remains the caller's. */
int aios_async_submit(aios_async *,const aios_request_spec *,aios_request *);
/* All n (1..AIOS_POOL_GROUP) or none; specs must have no after. */
int aios_async_submit_group(aios_async *,const aios_request_spec *,uint32_t n,aios_request *);
/* Continues a deferred request; as aios_pool_resume. Given while the request
 * still waits for others, it is remembered for its first defer. */
int aios_async_resume(aios_async *,aios_request);
/* AIOS_OK: it had not started this run and is now completed as CANCELLED.
 * AIOS_BUSY: it is running and has been asked to stop. AIOS_REFUSED: it had
 * already completed. The completion must be taken in every case. */
int aios_async_cancel(aios_async *,aios_request);

/* What one context still has in this service. AIOS_POOL_CANCEL: cancels its requests
 * as aios_async_cancel does, each of them, and none that waited for another one of them
 * starts because of it; AIOS_POOL_DRAIN: only counts. *left (may be
 * NULL): those not completed or not taken yet. AIOS_OK: none, so that nothing here
 * stands in the way of aios_context_retire. AIOS_BUSY: take their completions and
 * call again. It does not keep others from submitting for the context meanwhile.
 * Looks at every place of the service, so it is for the end of a context. */
int aios_async_end_context(aios_async *,aios_drone,aios_pool_close_mode,uint32_t *left);

typedef struct {
    aios_request request;
    aios_drone context;
    void *user;
    uint32_t outcome;              /* aios_task_outcome */
    int32_t code;                  /* as given to aios_task_done */
} aios_completion;
/* Takes up to max completions, in the order they arrived, waiting up to timeout_ns for the
 * first one (0: not at all). When a completion can be taken, the pool has already
 * released the request's place, lane and context.
 * Completions of ordered requests of one context arrive in their order, except
 * that a cancelled one does not wait for those before it.
 * AIOS_BUSY: none came. AIOS_REFUSED: closed, and none will ever come. */
int aios_async_take(aios_async *,aios_completion *,uint32_t max,uint64_t timeout_ns,
                    uint32_t *count);
/* Waits for one request and takes its completion. AIOS_STALE: somebody else did. */
int aios_async_wait(aios_async *,aios_request,uint64_t timeout_ns,aios_completion *);

/* As aios_pool_set_spin, for the other end: take and wait look for up to max_ns for a
 * completion before they sleep, one caller at a time. That spares a worker waking the
 * application after every short callback, and the application being woken. 0, the
 * default, turns it off; the largest value is AIOS_POOL_SPIN_MAX. */
int aios_async_set_spin(aios_async *,uint64_t max_ns);

typedef struct {
    /* submitted = accepted + refused; accepted = completed + failed + cancelled +
       pending; completed + failed + cancelled = taken + ready. */
    uint64_t submitted,accepted,refused,completed,failed,cancelled,taken;
    uint64_t notifications;
    uint64_t duplicates;           /* second completions, dropped; always 0 */
    uint32_t pending;              /* accepted, not completed */
    uint32_t waiting;              /* of these, for other requests */
    uint32_t ready;                /* completed, not taken */
    uint32_t capacity,peak_pending,peak_ready;
} aios_async_stats;
int aios_async_get_stats(aios_async *,aios_async_stats *);

/* Stops submission. CANCEL also cancels everything that is not running, none of which
 * starts any more, and asks the rest to stop. AIOS_BUSY while requests are pending or completions untaken. */
int aios_async_close(aios_async *,aios_pool_close_mode);
/* Before the pool. AIOS_BUSY unless closed, with every completion taken. Waits for a
 * notify that has not returned yet. */
int aios_async_destroy(aios_async *);
#ifdef __cplusplus
}
#endif
#endif
