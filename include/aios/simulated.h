/* Devices that are not there: an adapter whose devices are described by a test, keep
 * their memory in the memory of the process and take as long as they are told to. They
 * behave as awkwardly as wanted, always in the same way, and keep accounts of their own
 * about what the runtime does to them. It is how applications are tested without
 * hardware, and it is evidence about the runtime, never about a driver or a device.
 *
 * Time is that of the platform. Without threads work is over when it is asked about
 * after its time, or by aios_simulation_advance; with threads there is one for each device,
 * in the place of the hardware. */
#ifndef AIOS_SIMULATED_H
#define AIOS_SIMULATED_H
#include "aios/backend.h"
#include "aios/pool.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct aios_simulation aios_simulation;
typedef struct {
    aios_device_info info;         /* what it says about itself */
    uint64_t operation_ns;         /* how long work takes that does not say */
    uint64_t copy_bytes_per_us;    /* 0: a copy takes operation_ns */
    /* 0: what is on one queue is done one after the other. 1: all of it at once, so that
       the order of the ends is that of the durations. */
    uint32_t unordered,reserved;
} aios_simulated_device;

/* Which optional functions the adapter has. fence_wait and notify need threads or
 * somebody who advances. */
#define AIOS_SIMULATED_WAIT   1u
#define AIOS_SIMULATED_NOTIFY 2u
#define AIOS_SIMULATED_CANCEL 4u
#define AIOS_SIMULATED_PEER   8u
typedef struct {
    const char *name;              /* of the adapter; copied */
    const aios_simulated_device *device;
    uint32_t devices;              /* 1..16 */
    uint32_t allocations,queues,operations;      /* at once, over all devices */
    uint32_t offers,reserved;
    const aios_thread_ops *threads;/* NULL: none */
} aios_simulation_config;
int aios_simulation_create(const aios_platform *,const aios_simulation_config *,aios_simulation **);
/* AIOS_BUSY while an allocation, a queue or a fence is left, or it is attached and calls. */
int aios_simulation_destroy(aios_simulation *);
/* For aios_devices_attach; valid until destroy. */
int aios_simulation_backend(aios_simulation *,aios_backend *);

/* --- its native interface, used by the application as that of a driver would be ----- */
typedef struct {
    /* What is computed, on the thread of the device at the end of its time; a negative
       result ends it in this error. NULL: nothing. */
    int (*run)(void *user,aios_simulation *);
    void *user;
    uint64_t duration_ns;          /* 0: operation_ns of the device */
    const aios_native *uses;       /* memory it touches, at most 16: must be there until the end */
    uint32_t use_count;
    int32_t code;                  /* negative: it ends in this error without having run */
} aios_simulated_work;
int aios_simulation_submit(aios_simulation *,aios_native queue,const aios_simulated_work *,aios_native *fence);
/* For run: where memory of a device really is. NULL: it is not there. */
void *aios_simulation_memory(aios_simulation *,aios_native);

/* --- how it misbehaves ---------------------------------------------------------------- */
typedef enum {
    AIOS_SIMULATED_ALLOCATE = 1, AIOS_SIMULATED_QUEUE = 2,
    AIOS_SIMULATED_SUBMIT = 3,     /* copies too */
    AIOS_SIMULATED_COMPLETE = 4,   /* the work ends in an error */
    AIOS_SIMULATED_SAMPLE = 5, AIOS_SIMULATED_DESCRIBE = 6
} aios_simulated_call;
/* After so many more calls of this kind, so many (UINT32_MAX: all) answer code; for
 * AIOS_SIMULATED_COMPLETE a negative one. */
int aios_simulation_fail(aios_simulation *,uint32_t device,aios_simulated_call,uint32_t after,uint32_t times,
                         int32_t code);
/* The state of a device as its measurements show it. */
typedef struct {
    /* aios_device_state. GONE loses its memory and its work; AVAILABLE after that is the same
       device after a reset. */
    uint32_t state,health,pressure;
    uint32_t unmeasured;           /* bit n: does not say what is available in domain n */
    uint32_t held;                 /* 1: nothing ends, whatever the time */
    uint32_t frozen;               /* 1: goes on giving the measurement of this moment */
    uint64_t others_bytes[AIOS_DEVICE_DOMAINS];  /* used by somebody else */
} aios_simulated_condition;
int aios_simulation_get_condition(aios_simulation *,uint32_t device,aios_simulated_condition *);
int aios_simulation_set_condition(aios_simulation *,uint32_t device,const aios_simulated_condition *);
/* Does what is due by the clock, and calls the runtime if anything was. *over (may be NULL):
 * how much. */
int aios_simulation_advance(aios_simulation *,uint32_t *over);
/* Calls the runtime without any reason. */
int aios_simulation_ring(aios_simulation *);

typedef struct {
    /* submitted = completed + failed + dropped + lost + outstanding */
    uint64_t submitted,completed,failed,dropped,lost;
    uint64_t copies,copied_bytes;
    uint64_t allocated,freed,queues_created,queues_destroyed,fences_freed;
    uint64_t samples,queries,waits,rings,cancels;
    uint64_t bytes;                /* allocated now */
    uint32_t outstanding,allocations,queues,fences;
    /* Memory freed while work used it. 0, or the runtime is wrong. */
    uint64_t premature;
    /* Anything else no driver would forgive: a name used after its end or given back twice,
       a copy beyond the end, a queue destroyed with work on it. The same. */
    uint64_t violations;
} aios_simulation_stats;
int aios_simulation_get_stats(aios_simulation *,aios_simulation_stats *);
#ifdef __cplusplus
}
#endif
#endif
