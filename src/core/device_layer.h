/* What the parts of the device layer share. One lock guards all of it; no function of
 * an adapter and no callback is ever called while it is held. */
#ifndef AIOS_CORE_DEVICE_LAYER_H
#define AIOS_CORE_DEVICE_LAYER_H
#include "internal.h"
#include <string.h>

#define NONE UINT32_MAX
#define MAX_DEVICES 64u
#define AIOS_OPERATION_PINS (AIOS_OPERATION_USES+2*AIOS_TRANSFERS)

/* The first member of everything a handle names. */
typedef struct {uint32_t generation,used,next;} aios_place;
typedef struct {void *rows;size_t stride;uint32_t capacity,free,count;} aios_table;
int aios_table_create(aios_table *,uint32_t capacity,size_t stride);
uint32_t aios_table_take(aios_table *);                    /* zeroed; NONE: full */
void aios_table_give(aios_table *,uint32_t);
int aios_table_find(const aios_table *,uint32_t slot,uint32_t generation);
#define ROW(d,type,table,i) ((type*)(d)->table.rows+(i))
#define DEVICE(d,i) ROW(d,aios_dev,devices,i)
#define DOMAIN(d,i) ROW(d,aios_dom,domains,i)
#define QUEUE(d,i) ROW(d,aios_que,queues,i)
#define STORAGE(d,i) ROW(d,aios_sto,storages,i)
#define HANDLE(d,i) ROW(d,aios_han,handles,i)
#define OPERATION(d,i) ROW(d,aios_ope,operations,i)
#define FENCE(d,i) ROW(d,aios_fen,fences,i)
/* Whether handle h names something in this table. */
#define FIND(d,h,table) ((h).devices_id!=(d)->id?AIOS_FOREIGN:aios_table_find(&(d)->table,(h).slot,(h).generation))
#define NAME(d,type,i,row) ((type){(d)->id,(i),(row)->at.generation})

typedef struct {
    aios_devices *owner;
    int present;
    aios_backend ops;char name[16];
    aios_device_limits limits;             /* for devices found later */
    uint32_t users;                        /* native calls under way */
    uint64_t rang;                         /* how often it has called */
    int sleepless;                         /* its fence_wait does not work */
    uint32_t count,devices;                /* said, and in the table */
    uint32_t slot[MAX_DEVICES];            /* latest place of each; NONE: not described yet */
} aios_ada;
/* One piece of hardware, through however many adapters it is seen. */
typedef struct {
    uint32_t users;uint8_t identity[16];int known;
    uint32_t outstanding;uint64_t transfer;
} aios_bod;
typedef struct {
    aios_place at;
    uint32_t adapter,index,body;           /* adapter NONE: the processor */
    aios_device_info info;aios_device_limits limits;
    uint32_t domain[AIOS_DEVICE_DOMAINS];
    uint32_t state,health;
    /* What the FMS knows about it. level: 0 nothing, 1 reduced, 2 as much as allowed. */
    aios_device_entitlement entitlement;aios_device_sample sample;
    uint32_t level,good,reason,pressure;
    uint64_t newest,epoch,due,shortfall;
    /* Least held in each domain since the latest publication and since the one before:
       at least so much of it is missing in a measurement made meanwhile. */
    uint64_t low[2][AIOS_DEVICE_DOMAINS];
    int changed,asked;
    uint32_t queues,storages,outstanding,waiting;
    uint64_t transfer;
    aios_device_status count;              /* its counters only */
    uint64_t peers_asked,peers;            /* by device slot */
} aios_dev;
typedef struct {
    aios_place at;
    aios_domain_info info;
    uint32_t body,ordinal,coupled,lost;
    uint64_t devices;                      /* by slot */
    aios_domain_status now;                /* its byte counts */
} aios_dom;
typedef struct {
    aios_place at;
    uint32_t device;aios_native native;
    uint32_t engine,capacity,flags,kinds;
    uint32_t adopted,closing;
    uint32_t occupied,waiting;             /* occupied: granted, begun, on the device */
    uint32_t line,line_end;                /* those that wait */
    uint32_t first,last;                   /* on the device, as submitted */
    uint64_t begun,submitted,over;
} aios_que;
/* A piece of memory; handles name it. */
typedef struct {
    aios_place at;
    uint32_t device,domain;
    aios_native memory;void *host;
    uint64_t bytes;
    uint32_t purpose,handles,pins,writers;
    aios_queue queue;                      /* generation 0: any */
    uint32_t adopted,dying,next;
    void (*release)(void *,aios_native,uint64_t);void *user;
    aios_reservation charged;
} aios_sto;
typedef struct {aios_place at;uint32_t storage;aios_drone owner;} aios_han;

enum {OP_WAITING=1,OP_GRANTED=2,OP_SUBMITTING=3,OP_OUTSTANDING=4,OP_DETACHED=5};
typedef struct {
    aios_place at;
    uint32_t state,kind,device,queue;
    uint32_t before,after;                 /* in the line or on the queue */
    uint32_t left,right;                   /* among the granted, or the active */
    aios_drone context;
    uint64_t bytes,deadline;               /* deadline 0: none */
    struct {uint32_t storage,write;} pin[AIOS_OPERATION_PINS];
    aios_reference reference[AIOS_OPERATION_USES];
    aios_block block[AIOS_OPERATION_USES];
    uint32_t pins,references,blocks;
    aios_task_id task;uint32_t attempt;    /* serial 0: none */
    aios_fence fence;                      /* generation 0: none */
    void (*done)(void *,const aios_operation_result *);void *user;
    aios_native native;int has_native,owned;
    uint32_t cancel;                       /* 1: asked for, 2: at once */
    int early;int32_t code;                /* completed before it was reported as submitted */
    int cancelled;                         /* the adapter has been asked */
    int touched;                           /* somebody is ending it already */
    uint64_t rang;                         /* of the adapter, when this began */
    uint64_t asked;                        /* in this round of the observer */
    uint64_t begun_ns,submitted_ns;
} aios_ope;
typedef struct {
    aios_place at;
    uint32_t over,attached;                /* attached: an operation or a native fence ends it */
    aios_fence_result result;
    uint32_t waits;                        /* tasks */
    uint32_t device;aios_native native;int imported,owned;
    uint32_t left,right;uint64_t asked;    /* among the imported that are not over */
} aios_fen;
typedef struct {aios_task_id task;uint32_t next;} aios_wai;

struct aios_devices {
    aios_platform platform;aios_thread_ops ops;int threaded;
    aios_devices_config config;
    aios_authority *authority;aios_fms *fms;aios_registry *registry;aios_ledger *ledger;
    aios_memory *memory;aios_directory *directory;aios_pool *pool;
    aios_reservation metadata;
    uint64_t id;
    void *mutex,*wake,*over,*thread;       /* wake: the observer. over: whoever waits for an end */
    aios_ada *adapters;aios_bod *bodies;
    aios_table devices,domains,queues,storages,handles,operations,fences;
    aios_wai *waits;uint32_t free_wait;
    uint32_t *place_of;                    /* by task slot: its operation in a line or granted */
    uint32_t granted,active,active_end,imported;             /* lists */
    uint32_t dying;                        /* storage to be freed */
    uint32_t new_storages,new_queues;      /* that adapters are making at this moment */
    uint32_t changes;                      /* devices whose change has not been told */
    uint32_t turn;                         /* the queue served last */
    uint32_t natives;                      /* active with a native fence, and imported */
    uint32_t timed;                        /* active with a deadline */
    uint32_t busy;                         /* threads outside the lock that still need this */
    uint32_t sleepers;                     /* on over */
    int changing,observing;                /* attach, scan, detach; observe */
    int stepping,again,stopping,asleep;    /* the observer or whoever steps */
    int fresh;                             /* something new to look at */
    uint64_t round;
    aios_devices_stats stats;
};

int aios_devices_lock(aios_devices *);
int aios_devices_unlock(aios_devices *,int rc);
/* Unlocks, then frees what has to be freed and tells of changes. */
int aios_devices_finish(aios_devices *,int rc);
uint64_t aios_devices_now(const aios_devices *);
/* With the lock held, from here on. */
int aios_devices_find_device(const aios_devices *,aios_device,aios_dev **);
void aios_devices_wake(aios_devices *);
void aios_devices_change(aios_devices *,aios_dev *);
/* A thread leaves the lock to call an adapter, and is back. */
aios_ada *aios_devices_out(aios_devices *,uint32_t adapter);
void aios_devices_back(aios_devices *,aios_ada *);
void aios_devices_idle(aios_devices *);
/* The device is gone: no entitlement, and the observer ends what is on it. */
void aios_devices_lose(aios_devices *,uint32_t device);
/* Evaluates and publishes. base: held in each domain when the sample was begun, or NULL. */
void aios_devices_tick(aios_devices *,uint32_t device,const aios_device_sample *,uint64_t now,const uint64_t *base);
/* Marks idle scratch of the domains of a device for being freed. */
uint64_t aios_devices_reclaim(aios_devices *,uint32_t device,uint64_t bytes);
uint64_t aios_devices_budget(const aios_devices *,const aios_dom *,uint64_t now);
void aios_storage_unpin(aios_devices *,uint32_t storage,int write);
int aios_devices_bury(aios_devices *);
/* Grants places to those that wait, as far as there is room now. */
void aios_devices_serve(aios_devices *,uint32_t body);
void aios_devices_check_granted(aios_devices *);
void aios_queue_dismiss(aios_devices *,uint32_t queue);
/* Ends a fence and lets those that wait for it go on. */
void aios_fence_end(aios_devices *,uint32_t fence,uint32_t outcome,int32_t code);
/* Without the lock: the work of operation i is over on the device. */
int aios_operation_over(aios_devices *,uint32_t i,uint32_t outcome,int32_t code);
/* Tells the end of what the device still has, and keeps the rest. The lock is given up. */
int aios_operation_detach(aios_devices *,uint32_t i,uint32_t outcome,int32_t code);
void aios_devices_observer(void *);
#endif
