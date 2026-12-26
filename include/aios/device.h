/* Devices: what a runtime grants on hardware other than processors, and what it
 * keeps safe while that hardware works.
 *
 * An operation is one piece of work on a device. The application submits it to its
 * native queue; the runtime says beforehand whether it may, holds everything it uses
 * until the device is done, and then tells whoever waits. A callback that has
 * submitted something returns at once and no lane is occupied meanwhile:
 *
 *   begin -> the application submits -> submitted -> (the device works) -> over
 *
 * Nothing here decides what to compute, on which device, or in what order. Nothing
 * is ever copied, moved or run elsewhere unless asked for. A runtime that has no
 * aios_devices is not affected by any of this in any way. */
#ifndef AIOS_DEVICE_H
#define AIOS_DEVICE_H
#include "aios/backend.h"
#include "aios/fms.h"
#include "aios/pool.h"
#include "aios/resource.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct aios_devices aios_devices;
/* AIOS_STALE once what they name is over, AIOS_FOREIGN if never issued here. A place
 * whose generations are used up is not used again. */
typedef struct {uint64_t devices_id;uint32_t slot,generation;} aios_device;
typedef struct {uint64_t devices_id;uint32_t slot,generation;} aios_domain;
typedef struct {uint64_t devices_id;uint32_t slot,generation;} aios_queue;
typedef struct {uint64_t devices_id;uint32_t slot,generation;} aios_allocation;
typedef struct {uint64_t devices_id;uint32_t slot,generation;} aios_operation;
typedef struct {uint64_t devices_id;uint32_t slot,generation;} aios_fence;

typedef struct {
    /* How many there may be at once; all memory for them is taken at creation. */
    uint32_t devices;              /* 1..64, the processor included */
    uint32_t queues;               /* 1..4096 */
    uint32_t allocations;          /* handles, 1..2^20 */
    uint32_t operations;           /* waiting or not over, 1..2^20 */
    uint32_t fences;               /* 1..2^20 */
    uint32_t reserved;             /* 0 */
    /* How often the observer asks devices whose adapter neither calls nor can sleep: at
       first after poll_min_ns, then ever less often up to poll_max_ns, and not at all
       while nothing is outstanding. 0: 20 us and 1 ms. */
    uint64_t poll_min_ns,poll_max_ns;
    /* Optional: the entitlement or the state of a device has changed. Called with no lock
       held by whoever caused it; it may call anything but aios_devices_destroy. */
    void (*changed)(void *user,aios_device);
    void *user;
    /* Optional: what the processor is called and the system has, for aios_device_describe
       (aios_host_describe in aios/topology.h). */
    const aios_device_info *host;
} aios_devices_config;
/* 16 devices, 64 queues, 1024 allocations, 256 operations, 256 fences. */
void aios_devices_defaults(aios_devices_config *);
/* One per authority, created after everything it is to work with: the ledger, the memory,
 * the directory, and the pool, if operations are to be begun by callbacks. Destroyed
 * before them. With thread operations one thread observes completions for all
 * devices; it is started with the first adapter. With NULL there is none and
 * aios_devices_step does it. A control service samples the devices with the host; without
 * one, aios_devices_observe does. */
int aios_devices_create(const aios_thread_ops *,const aios_devices_config *,aios_fms *,aios_devices **);
/* AIOS_BUSY while an operation, allocation, queue or fence is left. Waits for callbacks
 * that are being told of the last ends, so never from one of them. */
int aios_devices_destroy(aios_devices *);

/* --- devices ----------------------------------------------------------------- */
/* What the runtime may use of one device. Fail-closed: a device whose limits are zero
 * is known and gets nothing. */
typedef struct {
    uint64_t memory_bytes;         /* most that is allocated here in one of its domains */
    uint64_t reserve_bytes;        /* of what is available there, left to everybody else */
    uint64_t warning_available_bytes,critical_available_bytes;   /* floors; 0: off */
    uint64_t transfer_bytes;       /* in flight at once; 0: not limited */
    uint64_t max_sample_age_ns;    /* required for any entitlement */
    uint64_t interval_ns;          /* shortest time between measurements */
    uint32_t operations;           /* outstanding at once, over all queues */
    uint32_t warning_operations;   /* of these under WARNING; 0: none */
    uint32_t recovery_samples;     /* good samples in a row before it is used (again), at least 1 */
    /* 1: for domains whose available memory the device does not report, memory_bytes alone
       decides. 0: nothing is allocated there. */
    uint32_t unmeasured;
} aios_device_limits;
/* Measured every eighth of a second, trusted for four seconds, used after two good samples;
 * 64 operations, a quarter of them under WARNING, and no memory. */
void aios_device_limits_defaults(aios_device_limits *);

/* Finds the devices of an adapter, each with these limits. The table is copied; what it
 * points to stays until detach. *found (may be NULL): how many. Without any device this
 * is still AIOS_OK. AIOS_BUSY: the name is taken, or no place for all of them; those that
 * found one stay. */
int aios_devices_attach(aios_devices *,const aios_backend *,const aios_device_limits *,uint32_t *found);
/* Looks for new devices, and for those that have come back after a loss: they get a new
 * handle, because nothing of before is on them. *found: how many are new. */
int aios_devices_scan(aios_devices *,uint32_t *found);
/* AIOS_BUSY while something of its devices is left. Their handles are over afterwards. */
int aios_devices_detach(aios_devices *,const char *name);
/* The processor first, as device 0. *count: how many there are, also if more than max. */
int aios_devices_list(aios_devices *,aios_device *out,uint32_t max,uint32_t *count);
/* As described when it was found; nothing is asked. */
int aios_device_describe(aios_devices *,aios_device,aios_device_info *);
int aios_device_set_limits(aios_devices *,aios_device,const aios_device_limits *);
/* For whoever learns it first, from an error of a native call for instance. Everything
 * outstanding on it ends as failed with AIOS_LOST, its allocations say so when used. What
 * operations use is given back as soon as the adapter says that nothing runs there any
 * more, and never before; for one that has no native fence, this call says it. */
int aios_device_report_lost(aios_devices *,aios_device);
/* Forgets a device that is gone. AIOS_BUSY while a queue or an allocation is left,
 * AIOS_REFUSED if it is not gone. */
int aios_device_remove(aios_devices *,aios_device);

/* A publication for one device, made by the FMS alone, ordered and expiring like that of
 * the authority. */
typedef struct {
    uint64_t generation,published_ns,expires_ns;
    uint64_t memory_bytes[AIOS_DEVICE_DOMAINS];   /* may be held in each domain, altogether */
    uint64_t transfer_bytes;                      /* in flight at once; UINT64_MAX: not limited */
    uint32_t operations;                          /* outstanding at once */
    uint32_t permitted,drain,reserved;
} aios_device_entitlement;
/* The decision of the FMS for one device: sample (NULL: none to be had, revokes) and what
 * is known about its use here give a publication. published may be NULL. For those who
 * bring samples of their own; aios_devices_observe does the same with the adapter's. */
int aios_fms_tick_device(aios_devices *,aios_device,const aios_device_sample *sample,uint64_t now_ns,
                         aios_device_entitlement *published);
/* Measures and publishes for every device that is due. Called by the control service. */
int aios_devices_observe(aios_devices *);

typedef struct {
    aios_device_entitlement entitlement;
    aios_device_sample sample;     /* the latest, with the times it was given */
    uint32_t state,health;         /* now, as far as known */
    uint32_t pressure;             /* classified, UNKNOWN if nothing was measured */
    uint32_t reason;               /* aios_fms_reason */
    uint32_t live;                 /* the entitlement grants something and has not expired */
    uint32_t queues,outstanding,waiting;
    uint64_t transfer_bytes;       /* in flight */
    uint64_t begun,submitted,completed,failed,lost;
    uint64_t evaluations,contractions,recoveries,sample_failures;
    uint64_t reclaimed_bytes;      /* scratch freed for want of memory */
    uint64_t shortfall_bytes;      /* held beyond the budget; for the application to free */
} aios_device_status;
/* For the processor, the publication and the use of the authority's lanes. */
int aios_device_get_status(aios_devices *,aios_device,aios_device_status *);

/* Domain index of the device, as in its description. */
int aios_device_domain(aios_devices *,aios_device,uint32_t index,aios_domain *);
typedef struct {
    aios_domain_info info;
    uint32_t coupled;              /* the system's memory: charged to the ledger of the host, not here again */
    uint32_t devices;              /* that use it */
    /* How far available_bytes can be trusted: AIOS_KNOWN_AVAILABLE in known, else 0. */
    uint32_t known,allocations;    /* allocations: pieces of memory, however many handles */
    uint64_t available_bytes;      /* in the latest sample */
    uint64_t budget_bytes;         /* the least of its devices' entitlements */
    uint64_t reserved_bytes;       /* being allocated at this moment */
    uint64_t committed_bytes;      /* allocated by the runtime */
    uint64_t registered_bytes;     /* adopted: somebody else's, outside the budget */
    uint64_t shared_bytes,private_bytes,scratch_bytes;    /* committed = their sum */
    uint64_t in_flight_bytes;      /* used by operations that are not over, adopted ones too */
    uint64_t reclaimable_bytes;    /* scratch that is not in use */
    uint64_t peak_bytes;           /* most ever reserved and committed */
} aios_domain_status;
int aios_domain_get_status(aios_devices *,aios_domain,aios_domain_status *);

/* --- queues ------------------------------------------------------------------ */
#define AIOS_QUEUE_ORDERED 1u      /* what was submitted first is done first */
typedef struct {
    aios_device device;
    uint32_t engine;               /* index in its description */
    uint32_t capacity;             /* operations outstanding at once, at least 1 */
    uint32_t flags;
    uint32_t reserved;             /* 0 */
} aios_queue_spec;
/* Made by the adapter. AIOS_REFUSED: it makes none, or no more. */
int aios_queue_create(aios_devices *,const aios_queue_spec *,aios_queue *);
/* A native queue of the application's: never destroyed here, and it outlives this. */
int aios_queue_adopt(aios_devices *,const aios_queue_spec *,aios_native,aios_queue *);
/* Takes no new operation from the first call on, and lets those that wait hear of it.
 * AIOS_BUSY while one is outstanding: call again. */
int aios_queue_destroy(aios_devices *,aios_queue);
typedef struct {
    aios_device device;
    aios_native native;
    uint32_t engine,capacity,flags,kinds;
    uint32_t outstanding,waiting;
    uint32_t adopted,lost,closing;
    uint64_t begun,submitted,over;
} aios_queue_info;
int aios_queue_describe(aios_devices *,aios_queue,aios_queue_info *);

/* --- memory ------------------------------------------------------------------ */
typedef enum {
    AIOS_ALLOCATION_PRIVATE = 1,   /* one handle, any use */
    AIOS_ALLOCATION_SHARED = 2,    /* any number of handles; read only from the second one on */
    /* Contents are worth nothing between operations: while none uses it, the runtime may
       free it when the device is short of memory, and the handle is AIOS_STALE from then
       on. Whoever wants it makes another. */
    AIOS_ALLOCATION_SCRATCH = 3
} aios_allocation_purpose;
typedef struct {
    aios_domain domain;
    /* bytes are rounded up to the alignment, which is at least that of the domain (0). */
    uint64_t bytes,alignment;
    uint32_t purpose;
    uint32_t reserved;             /* 0 */
    aios_drone owner;              /* generation 0: the application. A context gives its handles back when it ends */
    aios_queue queue;              /* of scratch: usable on this queue only. generation 0: on any */
    /* Whose adapter makes it, and who can use it. generation 0: the first that has the domain,
       which leaves no choice unless one memory is seen through two adapters. */
    aios_device device;
} aios_allocation_spec;
/* AIOS_REFUSED: no budget, no entitlement, or the domain is only there for reference.
 * AIOS_NOMEM: within the budget, but the device had none. In a coupled domain it also
 * takes room in the budget of the host, once. */
int aios_allocation_create(aios_devices *,const aios_allocation_spec *,aios_allocation *);
/* Memory that somebody else has allocated on the device. Not in the budget, because it
 * could not be given back; counted as registered. release (may be NULL: borrowed) is
 * called once, with no lock held, when the last handle is gone and no operation uses it:
 * never earlier, also after the loss of the device. */
typedef struct {
    aios_native memory;
    void *host;                    /* where the host reaches it, or NULL */
    void (*release)(void *user,aios_native memory,uint64_t bytes);
    void *user;
} aios_foreign_memory;
int aios_allocation_adopt(aios_devices *,const aios_allocation_spec *,const aios_foreign_memory *,aios_allocation *);
/* Another handle to the same memory, for with (NULL: the application). holder is whom the
 * first one belongs to. AIOS_BUSY: an operation that writes to it is not over. */
int aios_allocation_share(aios_devices *,const aios_drone *holder,aios_allocation,const aios_drone *with,
                          aios_allocation *);
/* Gives one handle back. The memory goes with the last handle; if an operation still uses
 * it, when that is over. */
int aios_allocation_release(aios_devices *,const aios_drone *holder,aios_allocation);
/* What the native interface calls it. It stays valid as long as the handle. */
int aios_allocation_native(aios_devices *,aios_allocation,aios_native *);
/* Where the host reaches it. AIOS_REFUSED: nowhere; copy it. */
int aios_allocation_host(aios_devices *,aios_allocation,void **);
typedef struct {
    aios_domain domain;aios_device device;
    aios_drone owner;
    uint64_t bytes;
    uint32_t purpose,handles,pins; /* pins: by operations that are not over */
    uint32_t adopted,lost,reserved;
} aios_allocation_info;
int aios_allocation_describe(aios_devices *,aios_allocation,aios_allocation_info *);

/* --- fences ------------------------------------------------------------------ */
/* Says once that something is over, and how. An operation ends one, or the application
 * does (signal), or a native fence that has been imported. */
int aios_fence_create(aios_devices *,aios_fence *);
/* owned: free it through the adapter once it is over. AIOS_REFUSED: the adapter cannot ask. */
int aios_fence_import(aios_devices *,aios_device,aios_native,int owned,aios_fence *);
/* AIOS_REFUSED: it is over already, or somebody else's to end. */
int aios_fence_signal(aios_devices *,aios_fence,int32_t code);
typedef struct {uint32_t outcome;int32_t code;} aios_fence_result;       /* aios_task_outcome */
/* AIOS_BUSY: not over. */
int aios_fence_query(aios_devices *,aios_fence,aios_fence_result *);
/* Needs the thread operations. AIOS_BUSY: not within the time. */
int aios_fence_wait(aios_devices *,aios_fence,uint64_t timeout_ns,aios_fence_result *);
/* For a running callback whose task is deferrable. AIOS_OK: over, go on. AIOS_BUSY: return
 * AIOS_TASK_DEFER, and it is resumed once the fence is over. No lane is held meanwhile.
 * AIOS_OVERFLOW: as many tasks wait for fences as there may be operations. */
int aios_fence_await(aios_devices *,aios_fence,const aios_lane_view *);
/* AIOS_BUSY: not over, and somebody waits for it or an operation or a native fence is
 * still to end it; or the device is lost and has not let go of the native fence. */
int aios_fence_release(aios_devices *,aios_fence);

/* --- operations -------------------------------------------------------------- */
#define AIOS_ACCESS_READ  1u
#define AIOS_ACCESS_WRITE 2u
typedef struct {aios_allocation allocation;uint32_t access,reserved;} aios_allocation_use;
#define AIOS_OPERATION_USES 8      /* of each kind */

typedef enum {AIOS_OPERATION_COMPUTE=1,AIOS_OPERATION_TRANSFER=2} aios_operation_kind;
/* With lane: if there is no room now, keep a place in the line of this queue, first come
 * first served, and resume the task when it is its turn. */
#define AIOS_OPERATION_WAIT 1u
typedef struct aios_operation_result aios_operation_result;
typedef struct {
    aios_queue queue;
    aios_drone context;            /* on whose behalf; generation 0: the application's */
    uint32_t kind,flags;
    uint64_t transfer_bytes;       /* moved between memories, for the limit on what is in flight */
    /* After this long the end is told as failed with AIOS_EXPIRED. The device goes on, and
       everything it uses stays held until it is done. 0: no limit. */
    uint64_t timeout_ns;
    /* All of it is held until the device is done: memory on devices, and on the host's
       side references to shared resources and private blocks. */
    const aios_allocation_use *uses;
    const aios_reference *references;
    const aios_block *blocks;
    uint32_t use_count,reference_count,block_count,reserved;
    /* The callback that submits. If its task has AIOS_TASK_EXTERNAL, returning
       AIOS_TASK_SUBMITTED makes the end of the operation the end of the task, with the
       same outcome. NULL: none. */
    const aios_lane_view *lane;
    aios_fence fence;              /* created before, to be ended by this. generation 0: none */
    /* Optional: called once at the end, with no lock held, after everything held has been
       given back. */
    void (*done)(void *user,const aios_operation_result *);
    void *user;
} aios_operation_spec;
struct aios_operation_result {
    aios_operation operation;
    aios_drone context;
    uint32_t outcome;              /* aios_task_outcome */
    int32_t code;                  /* of a failure: of the submission, the device, AIOS_LOST or AIOS_EXPIRED */
    uint32_t outstanding;          /* 1: told before the device was done, and that is still to come */
    uint32_t reserved;
    uint64_t begun_ns,submitted_ns,over_ns;      /* 0: did not happen */
};
/* May this start now? AIOS_OK: yes; submit it, and call exactly one of submitted and
 * withdraw. AIOS_BUSY: no room in the queue or the device; with AIOS_OPERATION_WAIT, return
 * AIOS_TASK_DEFER and begin again in the next run. AIOS_REFUSED: the device is not
 * entitled (with AIOS_OPERATION_WAIT that is AIOS_BUSY as well), the queue is closing, or
 * a use is not allowed. AIOS_LOST: the device or something used is gone. AIOS_OVERFLOW:
 * no record is left to keep a place with; return AIOS_TASK_YIELD instead of waiting.
 * No native call is made here, and no telemetry read. Do not return these answers from
 * a callback as they are: AIOS_REFUSED and AIOS_BUSY have the numbers of AIOS_TASK_DEFER
 * and AIOS_TASK_YIELD. */
int aios_operation_begin(aios_devices *,const aios_operation_spec *,aios_operation *);
/* It has been submitted, and fence says when it is done. owned: free the fence through the
 * adapter afterwards. NULL: there is none, and aios_operation_complete will be called.
 * The callback that submitted may return now; the work is only beginning. */
int aios_operation_submitted(aios_devices *,aios_operation,const aios_native *fence,int owned);
/* It was not submitted, and nothing on the device refers to it. Ends as failed with code,
 * or cancelled for code 0. The task is not ended: the callback returns what it likes. */
int aios_operation_withdraw(aios_devices *,aios_operation,int32_t code);
/* For work without a native fence: the device is done (code 0) or has failed. Safe from
 * the threads of a driver. A second time: AIOS_STALE. */
int aios_operation_complete(aios_devices *,aios_operation,int32_t code);
/* For what has not been begun yet, cancel the task. This asks the device to drop the work,
 * if it can; the end is told when it comes, as cancelled if the work was dropped. With
 * at_once the end is told now, as cancelled, and whatever it uses stays held until the
 * device is done. AIOS_OK: told. AIOS_BUSY: still to come. AIOS_STALE: over. */
int aios_operation_cancel(aios_devices *,aios_operation,int at_once);

/* One end of a transfer: memory on a device, or of the host (address). */
typedef struct {aios_allocation allocation;void *address;uint64_t offset;} aios_transfer_end;
typedef struct {aios_transfer_end from,to;uint64_t bytes;} aios_transfer;
typedef enum {
    AIOS_TRANSFER_TO_DEVICE = 1, AIOS_TRANSFER_FROM_DEVICE = 2,
    AIOS_TRANSFER_BETWEEN_DEVICES = 3,      /* only where the adapter says that the pair can */
    AIOS_TRANSFER_WITHIN = 4                /* one device */
} aios_transfer_direction;
#define AIOS_TRANSFERS 8
/* Begins an operation, has the adapter copy, and reports it as submitted. The direction is
 * stated so that no copy happens where none was meant: AIOS_INVALID if it is not that of
 * every transfer, or if the two ends overlap. The memory of the ends is held in addition to
 * spec.uses, which may be empty; that of the host is the caller's to keep, or named in
 * spec.references and spec.blocks. kind and transfer_bytes are filled in here. Answers as
 * begin, or what the adapter said; then nothing was copied, and neither done nor the fence
 * hears of it. */
int aios_operation_transfer(aios_devices *,const aios_operation_spec *,aios_transfer_direction,
                            const aios_transfer *,uint32_t n,aios_operation *);

typedef enum {
    AIOS_OPERATION_SUBMITTING = 1, /* begun */
    AIOS_OPERATION_OUTSTANDING = 2,/* on the device */
    AIOS_OPERATION_DETACHED = 3    /* its end has been told, the device is not done */
} aios_operation_state;
typedef struct {
    aios_queue queue;aios_drone context;
    uint32_t state,kind;
    uint64_t transfer_bytes,begun_ns,submitted_ns;
} aios_operation_info;
int aios_operation_describe(aios_devices *,aios_operation,aios_operation_info *);

/* --- observing ---------------------------------------------------------------- */
/* Without a thread of its own: asks once about everything outstanding and tells what is
 * over. *over (may be NULL): how many. */
int aios_devices_step(aios_devices *,uint32_t *over);
typedef struct {
    /* begun = withdrawn + submitted + submitting;
       submitted = completed + failed + lost + outstanding (on the device).
       What the device has dropped after a cancellation is among the failed. */
    uint64_t begun,withdrawn,submitted,completed,failed,lost;
    uint64_t expired,cancelled;    /* ends told before the device was done */
    uint64_t refused,waits,grants,forsaken;      /* forsaken: a place kept for a task that was over */
    uint64_t duplicates;           /* ends reported a second time, dropped */
    uint64_t rounds,queries,sleeps,rings;        /* of the observer */
    uint64_t allocated,freed,adopted,returned;   /* pieces of memory */
    uint64_t handles_given,handles_released;
    uint64_t fences_created,fences_released,queues_created,queues_destroyed;
    uint64_t devices_found,devices_lost;
    uint32_t outstanding,submitting,waiting,granted;
    uint32_t peak_outstanding,peak_waiting;
    uint32_t devices,queues,allocations,handles,fences,threads;
} aios_devices_stats;
int aios_devices_get_stats(aios_devices *,aios_devices_stats *);
#ifdef __cplusplus
}
#endif
#endif
