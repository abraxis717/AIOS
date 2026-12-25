/* The adapter's side of devices: a table of functions through which the runtime
 * finds devices, measures them, and has them allocate, copy and report completion.
 * An application that uses devices reads aios/device.h instead.
 *
 * An adapter translates between this table and one native interface. It decides
 * nothing: which operation may run is the runtime's business, which one makes sense
 * the application's. It links nothing into the runtime: AIOS never needs an adapter,
 * and an adapter that finds no driver says so and leaves the rest working. */
#ifndef AIOS_BACKEND_H
#define AIOS_BACKEND_H
#include "aios/api.h"
#ifdef __cplusplus
extern "C" {
#endif

/* What the native interface uses to name something: a pointer, a number, or two of
 * them. Never an address the host may follow; aios_allocation_host gives that. */
typedef struct {uint64_t word[2];} aios_native;

/* Three answers, because a driver that does not say is not one that says no. */
typedef enum {AIOS_SUPPORT_UNKNOWN=0,AIOS_SUPPORT_NO=1,AIOS_SUPPORT_YES=2} aios_support;

typedef enum {
    AIOS_DEVICE_CPU = 1,
    AIOS_DEVICE_DISCRETE = 2,      /* memory of its own */
    AIOS_DEVICE_INTEGRATED = 3,    /* uses the system's memory */
    AIOS_DEVICE_VIRTUAL = 4,       /* a real interface implemented in software or by a hypervisor */
    AIOS_DEVICE_SIMULATED = 5      /* aios/simulated.h: for tests, computes nothing by itself */
} aios_device_class;

typedef enum {
    AIOS_DOMAIN_HOST = 1,          /* the system's memory, for reference; nothing is allocated in it here */
    AIOS_DOMAIN_DEVICE = 2,        /* memory of the device */
    AIOS_DOMAIN_UNIFIED = 3,       /* the system's memory, allocated through the device */
    AIOS_DOMAIN_PINNED = 4         /* the system's memory, held in place for transfers */
} aios_domain_kind;

/* Which numbers were really reported. A bit that is not set: the number is 0 and
 * means nothing. */
#define AIOS_KNOWN_IDENTITY   1u
#define AIOS_KNOWN_VENDOR     2u
#define AIOS_KNOWN_TOTAL      4u
#define AIOS_KNOWN_AVAILABLE  8u
#define AIOS_KNOWN_LOAD      16u
#define AIOS_KNOWN_ALIGNMENT 32u
typedef struct {
    uint32_t kind,known;           /* TOTAL, ALIGNMENT */
    uint64_t total_bytes;
    uint64_t alignment;            /* least one of an allocation */
    uint32_t host_access;          /* aios_support: aios_allocation_host works */
    uint32_t reserved;
} aios_domain_info;

#define AIOS_QUEUE_COMPUTE  1u
#define AIOS_QUEUE_TRANSFER 2u
typedef struct {
    uint32_t kinds;                /* what its queues accept */
    uint32_t queues;               /* most native queues at once; 0: not said */
} aios_engine_info;

/* How completion can be told. */
#define AIOS_SYNC_QUERY    1u      /* asking whether a fence is done, without waiting */
#define AIOS_SYNC_WAIT     2u      /* sleeping until it is */
#define AIOS_SYNC_NOTIFY   4u      /* the driver calls when something is done */
#define AIOS_SYNC_TIMELINE 8u      /* counters rather than single fences, natively */

#define AIOS_DEVICE_DOMAINS 4
#define AIOS_DEVICE_ENGINES 8
typedef struct {
    char name[64];                 /* as the driver calls it */
    char backend[16];              /* filled in by the runtime */
    /* The same for the same piece of hardware in every process, after a restart, and
       through every adapter: its UUID, if the interface has one. */
    uint8_t identity[16];
    uint32_t device_class,known;   /* IDENTITY, VENDOR */
    uint32_t vendor_id,product_id; /* as on the PCI bus */
    /* aios_support, all of these */
    uint32_t unified;              /* the host and the device use the same memory */
    uint32_t peer_transfers;       /* to some other device; which one is asked per pair */
    uint32_t cancellation;         /* of work that has been submitted */
    uint32_t synchronization;      /* AIOS_SYNC_ */
    uint32_t domains,engines;
    aios_domain_info domain[AIOS_DEVICE_DOMAINS];
    aios_engine_info engine[AIOS_DEVICE_ENGINES];
} aios_device_info;

typedef enum {
    AIOS_DEVICE_STATE_UNKNOWN = 0,
    AIOS_DEVICE_AVAILABLE = 1,
    AIOS_DEVICE_UNAVAILABLE = 2,   /* there, but not usable now: permission, another owner */
    AIOS_DEVICE_GONE = 3           /* removed, or reset: what was on it is lost */
} aios_device_state;
typedef enum {
    AIOS_HEALTH_UNKNOWN = 0, AIOS_HEALTH_GOOD = 1, AIOS_HEALTH_DEGRADED = 2, AIOS_HEALTH_FAILED = 3
} aios_device_health;
typedef struct {
    /* 0: the runtime puts the time at which it asked, and the validity of the limits. */
    uint64_t timestamp_ns,valid_until_ns;
    uint64_t available_bytes[AIOS_DEVICE_DOMAINS];
    uint32_t available_known;      /* bit n: domain n was measured */
    uint32_t state,health;
    uint32_t pressure;             /* aios_pressure; UNKNOWN: this device has no such signal */
    uint32_t known;                /* LOAD */
    uint32_t load_permille;        /* time during which something ran on it, by anybody */
    /* Changes when the device has been reset: what was on it is lost, although it is
       there. 0: cannot be told. */
    uint64_t epoch;
} aios_device_sample;

/* One end of a copy. Exactly one of the two: memory of a device, or of the host. */
typedef struct {
    aios_native memory;
    void *host;                    /* NULL: memory is meant */
    uint64_t offset;               /* into either */
    uint32_t device,domain;        /* where memory is, as the adapter numbers them */
} aios_copy_end;
typedef struct {aios_copy_end from,to;uint64_t bytes;} aios_backend_copy;

/* Every function may be called from any thread, several at a time, with no lock of
 * the runtime held, and answers in bounded time. NULL means: not offered. A device is
 * named by its index, 0 to count-1, which the adapter keeps for as long as it lives.
 * Answers: AIOS_OK, AIOS_LOST if the device is gone, anything else for a failure. */
#define AIOS_BACKEND_VERSION 1
typedef struct {
    uint32_t size,version;         /* sizeof(aios_backend), AIOS_BACKEND_VERSION */
    const char *name;              /* 1..15 of a-z 0-9 -; unique in one aios_devices */
    void *context;
    /* Required. count may look for devices anew and may grow. */
    int (*count)(void *context,uint32_t *devices);
    int (*describe)(void *context,uint32_t device,aios_device_info *);
    int (*sample)(void *context,uint32_t device,aios_device_sample *);
    /* Memory. *host: where the host reaches it, or NULL. free is called only when no
       operation uses it any more, also for a device that is gone. */
    int (*allocate)(void *context,uint32_t device,uint32_t domain,uint64_t bytes,uint64_t alignment,
                    aios_native *,void **host);
    void (*free)(void *context,uint32_t device,uint32_t domain,aios_native,uint64_t bytes);
    /* Queues made by the adapter. An application may bring its own instead. */
    int (*queue_create)(void *context,uint32_t device,uint32_t engine,aios_native *);
    void (*queue_destroy)(void *context,uint32_t device,aios_native);
    /* Submits n copies as one piece of work and gives the fence that ends it. */
    int (*copy)(void *context,uint32_t device,aios_native queue,const aios_backend_copy *,uint32_t n,
                aios_native *fence);
    /* May device from reach the memory of device to? AIOS_OK or AIOS_REFUSED. */
    int (*peer)(void *context,uint32_t from,uint32_t to);
    /* AIOS_OK: done. AIOS_BUSY: not yet. AIOS_REFUSED: dropped, after cancel. AIOS_LOST: the
       device is gone and will not touch anything again. Anything else: it ended in an error.
       Required if there are fences; does not wait. */
    int (*fence_query)(void *context,uint32_t device,aios_native fence);
    /* Sleeps until one of them is done or the time is over; AIOS_OK or AIOS_BUSY. All of
       one device. */
    int (*fence_wait)(void *context,uint32_t device,const aios_native *fences,uint32_t n,uint64_t timeout_ns);
    void (*fence_free)(void *context,uint32_t device,aios_native fence);
    /* Asks the device to drop submitted work. AIOS_OK: its fence will come soon. */
    int (*cancel)(void *context,uint32_t device,aios_native queue,aios_native fence);
    /* Has the adapter call ring(bell) after anything has completed, from any thread, once
       or several times, late or together: it says "look", not what. NULL ends it, and
       ring is not running when this returns. */
    int (*notify)(void *context,void (*ring)(void *bell),void *bell);
} aios_backend;

/* What the library of an adapter exports as aios_backend_library_1, so that a program can
 * use it by name without having been built for it: libaios-cuda, libaios-vulkan,
 * libaios-metal and those of others. */
typedef struct {
    uint32_t size,version;         /* sizeof(aios_backend_library), AIOS_BACKEND_VERSION */
    const char *name;              /* that of its table */
    /* options: NULL, or "key" and "key=value" with commas between, as the adapter documents
       them; AIOS_INVALID for one it does not know. AIOS_REFUSED: it works, but there is
       nothing here for it. why: a line for a human, at most size bytes. */
    int (*open)(const char *options,void **adapter,aios_backend *,char *why,size_t size);
    int (*close)(void *adapter);   /* AIOS_BUSY while something of it is left */
} aios_backend_library;

/* Loads libaios-<name>.so.1 from where the system looks for libraries, or the file that
 * name is if there is a / in it, and opens it. AIOS_REFUSED: no such library, it is none
 * of this version, or it found nothing. The library stays in the process. why may be
 * NULL. */
typedef struct aios_backend_loaded aios_backend_loaded;
int aios_backend_load(const char *name,const char *options,aios_backend_loaded **,char *why,size_t size);
/* The table for aios_devices_attach, and what the functions of the library's own header
 * take. Either may be NULL. */
int aios_backend_get(const aios_backend_loaded *,aios_backend *,void **adapter);
/* A function of the library's own header, for programs that are not linked to it: a copy of
 * the pointer, in the way of dlsym. NULL: it has none of that name. */
void *aios_backend_symbol(const aios_backend_loaded *,const char *name);
int aios_backend_unload(aios_backend_loaded *);
#ifdef __cplusplus
}
#endif
#endif
