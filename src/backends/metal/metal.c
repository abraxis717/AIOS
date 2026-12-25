/* The Metal adapter, without a word of Objective-C: what it asks of Metal is in
 * metal_calls.h. The lock is never held while Metal or the runtime is called. */
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#include "aios/backends/metal.h"
#include "../library.h"
#include "metal_calls.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MOST_DEVICES 64
#define LAST_CALLS_NS UINT64_C(1000000000)
typedef struct {
    void *handle;
    metal_facts facts;
    aios_device_info info;
    atomic_uint broken,queues,allocations,submissions;
} device;
struct aios_metal {
    const metal_calls *metal;
    uint32_t count,commands;
    uint64_t page;
    pthread_mutex_t lock;
    pthread_cond_t quiet;                  /* fewer calls are to come, or none is running */
    uint32_t expected,ringing;             /* calls of ended that are to come, that are inside */
    void (*ring)(void *);void *bell;
    device devices[];
};

/* --- the end of something ------------------------------------------------------ */
/* Called by Metal on a thread of its own. The stage has changed by then. */
static void ended(void *user) {
    aios_metal *m=user;
    (void)pthread_mutex_lock(&m->lock);
    void (*ring)(void *)=m->ring;void *bell=m->bell;
    m->ringing++;
    (void)pthread_mutex_unlock(&m->lock);
    if(ring)ring(bell);
    (void)pthread_mutex_lock(&m->lock);
    m->ringing--;m->expected--;
    (void)pthread_cond_broadcast(&m->quiet);
    (void)pthread_mutex_unlock(&m->lock);
}
static int watch(aios_metal *m,device *v,void *commands,aios_native *fence) {
    if(pthread_mutex_lock(&m->lock)!=0)return AIOS_INTERNAL;
    m->expected++;
    (void)pthread_mutex_unlock(&m->lock);
    m->metal->at_end(commands,ended,m);
    atomic_fetch_add(&v->submissions,1);
    *fence=(aios_native){{(uintptr_t)commands,0}};
    return AIOS_OK;
}
static int notify(void *context,void (*ring)(void *),void *bell) {
    aios_metal *m=context;
    if(pthread_mutex_lock(&m->lock)!=0)return AIOS_INTERNAL;
    m->ring=ring;m->bell=bell;
    while(!ring && m->ringing)(void)pthread_cond_wait(&m->quiet,&m->lock);
    (void)pthread_mutex_unlock(&m->lock);
    return AIOS_OK;
}

/* --- the table of functions ----------------------------------------------------- */
#define M ((aios_metal*)context)
#define DEVICE(n) device *v;if((n)>=M->count)return AIOS_INVALID;v=&M->devices[n]
static void *object(aios_native n){return (void*)(uintptr_t)n.word[0];}
static int count(void *context,uint32_t *n){*n=M->count;return AIOS_OK;}
static int describe(void *context,uint32_t i,aios_device_info *out){DEVICE(i);*out=v->info;return AIOS_OK;}
/* What Metal knows of free memory is what this process has taken itself, which is no
   measurement of the device. So nothing is said about it. */
static int sample(void *context,uint32_t i,aios_device_sample *out) {
    DEVICE(i);
    memset(out,0,sizeof(*out));
    out->pressure=AIOS_PRESSURE_UNKNOWN;out->epoch=1;
    out->state=atomic_load(&v->broken)?AIOS_DEVICE_GONE:AIOS_DEVICE_AVAILABLE;
    out->health=atomic_load(&v->broken)?AIOS_HEALTH_FAILED:AIOS_HEALTH_UNKNOWN;
    return AIOS_OK;
}
static int reachable(const device *v,uint32_t domain){return v->info.domain[domain].host_access==AIOS_SUPPORT_YES;}
/* The most that Metal asks of the place of a buffer in memory it cannot be asked about. */
#define SURE 256
static int allocate(void *context,uint32_t i,uint32_t domain,uint64_t bytes,uint64_t alignment,aios_native *out,void **host) {
    DEVICE(i);
    *out=(aios_native){{0,0}};*host=NULL;
    if(domain>=v->info.domains || !bytes)return AIOS_INVALID;
    if(atomic_load(&v->broken))return AIOS_LOST;
    if(bytes>v->facts.largest_buffer)return AIOS_NOMEM;
    if(!reachable(v,domain) && alignment>SURE)return AIOS_REFUSED;
    void *b=M->metal->buffer(v->handle,bytes,reachable(v,domain),host);
    if(!b)return AIOS_NOMEM;
    if(alignment && *host && (uintptr_t)*host%alignment){M->metal->drop(b);*host=NULL;return AIOS_REFUSED;}
    out->word[0]=(uintptr_t)b;atomic_fetch_add(&v->allocations,1);
    return AIOS_OK;
}
static void release(void *context,uint32_t i,uint32_t domain,aios_native memory,uint64_t bytes) {
    (void)domain;(void)bytes;
    if(i>=M->count)return;
    M->metal->drop(object(memory));atomic_fetch_sub(&M->devices[i].allocations,1);
}
static int queue_create(void *context,uint32_t i,uint32_t engine,aios_native *out) {
    DEVICE(i);
    if(engine)return AIOS_INVALID;
    if(atomic_load(&v->broken))return AIOS_LOST;
    void *q=M->metal->queue(v->handle,M->commands);
    if(!q)return AIOS_NOMEM;
    *out=(aios_native){{(uintptr_t)q,0}};atomic_fetch_add(&v->queues,1);
    return AIOS_OK;
}
static void queue_destroy(void *context,uint32_t i,aios_native queue) {
    if(i>=M->count)return;
    M->metal->drop(object(queue));atomic_fetch_sub(&M->devices[i].queues,1);
}
static int copy(void *context,uint32_t i,aios_native queue,const aios_backend_copy *k,uint32_t n,aios_native *fence) {
    DEVICE(i);
    metal_blit b[AIOS_TRANSFERS];
    if(n>AIOS_TRANSFERS)return AIOS_INVALID;
    if(atomic_load(&v->broken))return AIOS_LOST;
    for(uint32_t j=0;j<n;j++) {
        /* An address is no buffer, and is not made one in secret. */
        if(k[j].from.host || k[j].to.host)return AIOS_REFUSED;
        if(k[j].from.device!=i || k[j].to.device!=i)return AIOS_REFUSED;
        /* macOS copies whole words between buffers. */
        if((k[j].from.offset|k[j].to.offset|k[j].bytes)&3)return AIOS_REFUSED;
    }
    for(uint32_t j=0;j<n;j++)
        b[j]=(metal_blit){object(k[j].from.memory),object(k[j].to.memory),k[j].from.offset,k[j].to.offset,k[j].bytes};
    void *c=M->metal->blits(object(queue),b,n);
    if(!c)return AIOS_NOMEM;
    const int rc=watch(M,v,c,fence);
    if(rc!=AIOS_OK){M->metal->drop(c);return rc;}
    M->metal->commit(c);
    return AIOS_OK;
}
static int fence_query(void *context,uint32_t i,aios_native fence) {
    DEVICE(i);
    int64_t error=0;
    switch(M->metal->stage(object(fence),&error)) {
        case METAL_DONE:return AIOS_OK;
        case METAL_FAILED:break;
        default:return AIOS_BUSY;          /* also on a device that is gone: this one may still run */
    }
    /* Nothing else that this process asks of the device will work either. */
    if(error==METAL_DEVICE_REMOVED || error==METAL_ACCESS_REVOKED){atomic_store(&v->broken,1);return AIOS_LOST;}
    if(error>1000000 || error<-900)error=0;
    return AIOS_METAL_ERROR(error);
}
static void fence_free(void *context,uint32_t i,aios_native fence) {
    if(i>=M->count)return;
    M->metal->drop(object(fence));atomic_fetch_sub(&M->devices[i].submissions,1);
}
#undef DEVICE
#undef M

/* --- the adapter itself ---------------------------------------------------------- */
static void find(aios_metal *m,uint32_t i) {
    device *v=&m->devices[i];aios_device_info *f=&v->info;
    m->metal->facts(v->handle,&v->facts);
    v->facts.name[METAL_NAME-1]=0;
    memcpy(f->name,v->facts.name,sizeof(f->name)-1);
    /* Its registry number is another one after every start, so there is no identity. */
    f->device_class=v->facts.unified?AIOS_DEVICE_INTEGRATED:AIOS_DEVICE_DISCRETE;
    f->unified=v->facts.unified?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO;
    f->peer_transfers=AIOS_SUPPORT_NO;f->cancellation=AIOS_SUPPORT_NO;
    f->synchronization=AIOS_SYNC_QUERY|AIOS_SYNC_NOTIFY;
    f->domain[0].kind=v->facts.unified?AIOS_DOMAIN_UNIFIED:AIOS_DOMAIN_DEVICE;
    f->domain[0].host_access=v->facts.unified?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO;
    if(v->facts.working_set){f->domain[0].total_bytes=v->facts.working_set;f->domain[0].known=AIOS_KNOWN_TOTAL;}
    f->domains=1;
    if(!v->facts.unified){f->domains=2;f->domain[1].kind=AIOS_DOMAIN_PINNED;f->domain[1].host_access=AIOS_SUPPORT_YES;}
    f->engines=1;f->engine[0].kinds=AIOS_QUEUE_COMPUTE|AIOS_QUEUE_TRANSFER;
}
static int condition(pthread_cond_t *c) {
#ifdef __APPLE__
    return pthread_cond_init(c,NULL);
#else
    pthread_condattr_t a;int rc=pthread_condattr_init(&a);
    if(rc==0){rc=pthread_condattr_setclock(&a,CLOCK_MONOTONIC);if(rc==0)rc=pthread_cond_init(c,&a);(void)pthread_condattr_destroy(&a);}
    return rc;
#endif
}
int aios_metal_create(const aios_metal_config *config,aios_metal **out,char *why,size_t size) {
    if(out)*out=NULL;
    if(why && size)*why=0;
    if(!out || (config && config->reserved))return AIOS_INVALID;
    void *found[MOST_DEVICES];
    const uint32_t n=aios_metal_native.find(found,MOST_DEVICES);
    if(!n){if(why && size)(void)snprintf(why,size,"Metal has found no device");return AIOS_REFUSED;}
    aios_metal *m=calloc(1,sizeof(*m)+n*sizeof(m->devices[0]));
    const long page=sysconf(_SC_PAGESIZE);
    int ready=m && page>0 && pthread_mutex_init(&m->lock,NULL)==0;
    if(ready && condition(&m->quiet)!=0){(void)pthread_mutex_destroy(&m->lock);ready=0;}
    if(!ready){for(uint32_t i=0;i<n;i++)aios_metal_native.drop(found[i]);free(m);return AIOS_NOMEM;}
    m->metal=&aios_metal_native;m->count=n;m->page=(uint64_t)page;
    m->commands=config && config->commands?config->commands:1024;
    for(uint32_t i=0;i<n;i++){m->devices[i].handle=found[i];find(m,i);}
    *out=m;return AIOS_OK;
}
/* Metal calls after a fence can already be seen to be over: those calls are waited for. */
static int last_calls(aios_metal *m) {
    struct timespec t;int rc=0;
#ifdef __APPLE__
    t=(struct timespec){(time_t)(LAST_CALLS_NS/1000000000),0};
#else
    if(clock_gettime(CLOCK_MONOTONIC,&t)!=0)return AIOS_INTERNAL;
    t.tv_sec+=(time_t)(LAST_CALLS_NS/1000000000);
#endif
    if(pthread_mutex_lock(&m->lock)!=0)return AIOS_INTERNAL;
    while(m->expected && rc==0)
#ifdef __APPLE__
        rc=pthread_cond_timedwait_relative_np(&m->quiet,&m->lock,&t);
#else
        rc=pthread_cond_timedwait(&m->quiet,&m->lock,&t);
#endif
    const int left=m->expected!=0;
    (void)pthread_mutex_unlock(&m->lock);
    return left?AIOS_BUSY:AIOS_OK;
}
int aios_metal_destroy(aios_metal *m) {
    if(!m)return AIOS_INVALID;
    for(uint32_t i=0;i<m->count;i++) {
        const device *v=&m->devices[i];
        if(atomic_load(&v->queues) || atomic_load(&v->allocations) || atomic_load(&v->submissions))return AIOS_BUSY;
    }
    const int rc=last_calls(m);if(rc!=AIOS_OK)return rc;
    for(uint32_t i=0;i<m->count;i++)m->metal->drop(m->devices[i].handle);
    (void)pthread_cond_destroy(&m->quiet);(void)pthread_mutex_destroy(&m->lock);
    free(m);
    return AIOS_OK;
}
int aios_metal_backend(aios_metal *m,aios_backend *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!m || !out)return AIOS_INVALID;
    /* Not offered: waiting, because Metal's has no time limit, and it calls anyway. */
    *out=(aios_backend){.size=sizeof(*out),.version=AIOS_BACKEND_VERSION,.name="metal",.context=m,.count=count,
        .describe=describe,.sample=sample,.allocate=allocate,.free=release,.queue_create=queue_create,
        .queue_destroy=queue_destroy,.copy=copy,.fence_query=fence_query,.fence_free=fence_free,.notify=notify};
    return AIOS_OK;
}
int aios_metal_describe(aios_metal *m,uint32_t i,aios_metal_device *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!m || i>=m->count || !out)return AIOS_INVALID;
    device *v=&m->devices[i];
    *out=(aios_metal_device){.registry_id=v->facts.registry,.working_set_bytes=v->facts.working_set,
        .allocated_bytes=m->metal->allocated(v->handle),.largest_buffer_bytes=v->facts.largest_buffer,.page_bytes=(uint32_t)m->page,
        .unified=v->facts.unified,.low_power=v->facts.low_power,.removable=v->facts.removable,.headless=v->facts.headless,
        .broken=atomic_load(&v->broken),.queues=atomic_load(&v->queues),.allocations=atomic_load(&v->allocations),
        .submissions=atomic_load(&v->submissions)};
    return AIOS_OK;
}
int aios_metal_handle(aios_metal *m,uint32_t i,void **out) {
    if(out)*out=NULL;
    if(!m || i>=m->count || !out)return AIOS_INVALID;
    *out=m->devices[i].handle;return AIOS_OK;
}
int aios_metal_watch(aios_metal *m,uint32_t i,void *commands,aios_native *fence) {
    int64_t error;
    if(!m || i>=m->count || !commands || !fence)return AIOS_INVALID;
    /* Metal takes nobody's wish to be called after the commit, and ends the process over it. */
    if(!m->metal->of_device(commands,m->devices[i].handle) || m->metal->stage(commands,&error)!=METAL_OPEN)return AIOS_INVALID;
    m->metal->keep(commands);
    const int rc=watch(m,&m->devices[i],commands,fence);
    if(rc!=AIOS_OK)m->metal->drop(commands);
    return rc;
}
typedef struct {aios_metal *of;uint32_t device;} imported;
static void let_go(void *user,aios_native memory,uint64_t bytes) {
    imported *p=user;(void)bytes;
    p->of->metal->drop(object(memory));atomic_fetch_sub(&p->of->devices[p->device].allocations,1);
    free(p);
}
int aios_metal_import_host(aios_metal *m,uint32_t i,void *host,uint64_t bytes,aios_foreign_memory *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!m || i>=m->count || !host || !bytes || !out || (uintptr_t)host%m->page || bytes%m->page)return AIOS_INVALID;
    device *v=&m->devices[i];
    if(atomic_load(&v->broken))return AIOS_LOST;
    if(bytes>v->facts.largest_buffer)return AIOS_NOMEM;
    imported *p=malloc(sizeof(*p));if(!p)return AIOS_NOMEM;
    void *b=m->metal->wrap(v->handle,host,bytes);
    if(!b){free(p);return AIOS_NOMEM;}
    *p=(imported){m,i};atomic_fetch_add(&v->allocations,1);
    *out=(aios_foreign_memory){.memory={{(uintptr_t)b,0}},.host=host,.release=let_go,.user=p};
    return AIOS_OK;
}

/* --- by name ------------------------------------------------------------------------ */
static int library_open(const char *options,void **adapter,aios_backend *table,char *why,size_t size) {
    aios_metal *m=NULL;char copy[8];
    int rc=aios_backend_options(options,NULL,0,NULL,copy,sizeof(copy),why,size);
    if(rc==AIOS_OK)rc=aios_metal_create(NULL,&m,why,size);
    if(rc==AIOS_OK)(void)aios_metal_backend(m,table);
    *adapter=m;return rc;
}
static int library_close(void *adapter){return aios_metal_destroy(adapter);}
AIOS_BACKEND_LIBRARY("metal",library_open,library_close)
