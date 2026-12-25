/* Control service: keeps the entitlement current and coordinates what follows
 * from a change of it, away from the execution path.
 *
 * One cycle: take a sample, let the FMS decide and publish, then follow the
 * contraction through: running work reaches the end of its callback and retires
 * its ticket, workers free scratch and park, free arena pages go back to the
 * host, and the application is asked for more if memory is still short.
 *
 * The service decides nothing about entitlement. It never interrupts a callback
 * and never frees anything a context, reference or ticket still owns. */
#ifndef AIOS_CONTROL_H
#define AIOS_CONTROL_H
#include "aios/fms.h"
#include "aios/pool.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Same contract as aios_host_sampler_sample: AIOS_OK with a sample, AIOS_BUSY if
 * there is no new measurement yet, anything else if telemetry is lost. Must
 * return in bounded time: shutdown waits for it. */
typedef int (*aios_sample_source)(void *source,aios_resource_sample *);

typedef enum {
    AIOS_RECLAIM_WARNING = 1,      /* execution continues, reduced or for now */
    AIOS_RECLAIM_CRITICAL = 2,     /* execution is revoked for lack of memory */
    AIOS_RECLAIM_EXHAUSTED = 3     /* the host is well; the arena or the budget is full */
} aios_reclaim_cause;
typedef struct {
    uint64_t sequence;             /* 1, 2, ... */
    uint64_t bytes;                /* missing to the warning floor; 0 if unknown */
    uint32_t cause;                /* aios_reclaim_cause */
    uint32_t lanes;                /* ceiling now in force */
} aios_reclaim_request;

typedef struct {
    /* Time between samples. Keep it well below the validity of a sample. Between
       samples the service only watches a contraction complete. */
    uint64_t interval_ns;
    aios_sample_source sample;void *source;
    /* Optional. Asks the owners to free or retire what they can spare, at most
       once per sample. Called by the servicing thread with no AIOS lock held; it
       may call anything except aios_control_destroy and aios_control_step. */
    void (*reclaim)(void *user,const aios_reclaim_request *);
    void *user;
} aios_control_config;

typedef struct aios_control aios_control;
/* One service per authority, created after its FMS, arena and pool, and destroyed
 * before them. With thread operations it runs on a thread of its own. With NULL
 * it has none and does exactly what aios_control_step asks for. */
int aios_control_create(const aios_thread_ops *,const aios_control_config *,
                        aios_fms *,aios_control **);
/* One full cycle on the calling thread. AIOS_BUSY: a cycle is in progress.
 * AIOS_INVALID: the service has its own thread. */
int aios_control_step(aios_control *);
/* Sample now rather than at the end of the interval, for instance after the host
 * announced pressure or the first context was admitted. Requests while one is pending
 * merge. If the source has no new measurement yet, it is asked again a few times at a
 * quarter of the interval. */
int aios_control_poke(aios_control *);

typedef enum {
    AIOS_CONTROL_IDLE = 0,         /* nothing published yet */
    AIOS_CONTROL_STEADY = 1,       /* the full entitlement is in force */
    AIOS_CONTROL_CONTRACTING = 2,  /* lowered; work or scratch still in flight */
    AIOS_CONTROL_CONTRACTED = 3,   /* lowered, and everything above it given back */
    AIOS_CONTROL_RECOVERING = 4    /* healthy again, hysteresis not yet satisfied */
} aios_control_phase;
/* count, latest and largest. */
typedef struct {uint64_t count,last_ns,max_ns;} aios_control_latency;
typedef struct {
    uint64_t cycles;
    /* What the source returned. samples = published + duplicates + out_of_order. */
    uint64_t samples,duplicates,out_of_order;
    uint64_t waiting;              /* no new measurement yet */
    uint64_t failures;             /* telemetry lost: revoked */
    /* Of the published ones: not fresh, or already too old. */
    uint64_t invalid,pending,stale;
    uint64_t publications,publication_errors;
    uint64_t expirations;          /* revoked because nothing newer arrived in time */
    uint64_t contractions,recoveries;       /* lower and higher lane ceilings */
    uint64_t requests,exhaustions;          /* sent to the owners; of these, EXHAUSTED */
    uint64_t trimmed_bytes;                 /* arena pages given back to the host */
    aios_control_latency sampling;          /* in the source */
    aios_control_latency publishing;        /* in the FMS */
    aios_control_latency reaction;          /* time of the sample -> lower ceiling */
    aios_control_latency draining;          /* lower ceiling -> no lane above it */
    aios_control_latency reclaiming;        /* lower ceiling -> scratch and pages back */
    uint32_t phase,lanes;
} aios_control_stats;
int aios_control_get_stats(aios_control *,aios_control_stats *);

/* For whoever did not create the service: a component that shares the runtime, or an
 * application whose runtime aios_instance_open has made. Being told replaces asking
 * the host, or the authority again and again.
 *
 * reclaim: as in aios_control_config, after that one. changed: the publication just
 * made differs from the one before in the number of lanes or in whether contexts and
 * memory are granted at all; the first publication after aios_control_listen is
 * always reported. A listener is told of the latest state, not of every one.
 *
 * Both are optional but not both absent, are called by the servicing thread, one
 * listener after another, with no AIOS lock held, and should return soon: the next
 * sample waits for them. They may call anything but aios_control_destroy and
 * aios_control_step. */
typedef struct {
    void (*reclaim)(void *user,const aios_reclaim_request *);
    void (*changed)(void *user,const aios_entitlement *);
    void *user;
} aios_control_listener_config;
typedef struct aios_control_listener aios_control_listener;
#define AIOS_CONTROL_LISTENERS 64      /* at once; more are AIOS_REFUSED */
int aios_control_listen(aios_control *,const aios_control_listener_config *,aios_control_listener **);
/* AIOS_OK: it is not running and will not be called again. AIOS_BUSY: it is being
 * called at this moment, perhaps by the caller itself; call again. */
int aios_control_unlisten(aios_control_listener *);

/* How the service spends the time between samples. Zero or NULL turns each part
 * off, and all of them are off after aios_control_create. */
typedef struct {
    /* While nothing executes and nothing is contracted, samples are only this
       frequent. Longer than interval_ns, well below the validity of a sample. */
    uint64_t idle_interval_ns;
    /* Once no block of the arena has been allocated for this long, its free pages
       go back to the host, if there are at least trim_bytes of them. */
    uint64_t trim_after_ns,trim_bytes;
    /* A cheap question between samples, asked by the servicing thread (not in
       aios_control_step): has something become worse than the latest sample said?
       1: sample now. 0: no. *next_ns: when to ask again at the latest. Anything
       else: it cannot be told, which is no evidence of health; a sample is taken
       and the question asked again after the interval. */
    int (*look)(void *source,uint64_t *next_ns);
    void *source;
} aios_control_pace;
/* Takes effect at once. NULL: everything off. */
int aios_control_set_pace(aios_control *,const aios_control_pace *);
typedef struct {
    uint64_t looks,alarms;                  /* questions, and those answered with 1 */
    uint64_t blind;                         /* those that could not be answered */
    uint64_t stretched;                     /* intervals prolonged for lack of work */
    uint64_t idle_trims,idle_trimmed_bytes; /* pages given back for lack of work */
    aios_control_latency looking;           /* in look */
} aios_control_pace_stats;
int aios_control_get_pace_stats(aios_control *,aios_control_pace_stats *);
/* Stops and joins the thread. Publishes nothing: the grant in force lasts until
 * it expires, so accepted work may still drain. AIOS_BUSY while a listener is left. */
int aios_control_destroy(aios_control *);
#ifdef __cplusplus
}
#endif
#endif
