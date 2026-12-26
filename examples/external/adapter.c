/* An adapter in one file: it makes a device out of a thread of this computer, with memory
 * that is the system's. Of little use, and a pattern for real ones, which call a driver where
 * this one has a list and a memcpy. docs/device-adapters.md goes through it.
 *
 * Built as a library of its own, it is found by programs that have never heard of it:
 *
 *   ./devices ./libaios-spare.so */
#define _POSIX_C_SOURCE 200809L
#include <aios/api.h>
#include <aios/backend.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define JOBS 256
#define COPIES 8
/* What a fence names. A place is free again when the runtime has given the fence back. */
typedef struct {aios_backend_copy copy[COPIES];uint32_t n;enum {FREE,WAITING,DONE} state;} job;
typedef struct {
    pthread_mutex_t lock;pthread_cond_t work,quiet;pthread_t thread;
    job jobs[JOBS];uint32_t line[JOBS],first,waiting;       /* in the order of submission */
    uint32_t queues,allocations,fences;
    void (*ring)(void *);void *bell;int ringing,stop;
} spare;

static void *at(const aios_copy_end *e){return (char*)(e->host?e->host:(void*)(uintptr_t)e->memory.word[0])+e->offset;}
static void *device(void *user) {
    spare *s=user;
    (void)pthread_mutex_lock(&s->lock);
    for(;;) {
        while(!s->waiting && !s->stop)(void)pthread_cond_wait(&s->work,&s->lock);
        if(!s->waiting)break;
        job *j=&s->jobs[s->line[s->first]];
        (void)pthread_mutex_unlock(&s->lock);
        for(uint32_t i=0;i<j->n;i++)memcpy(at(&j->copy[i].to),at(&j->copy[i].from),j->copy[i].bytes);
        (void)pthread_mutex_lock(&s->lock);
        s->first=(s->first+1)%JOBS;s->waiting--;j->state=DONE;
        /* Tell, without the lock, and so that notify can wait for the end of it. */
        void (*const ring)(void *)=s->ring;void *const bell=s->bell;s->ringing=1;
        (void)pthread_mutex_unlock(&s->lock);
        if(ring)ring(bell);
        (void)pthread_mutex_lock(&s->lock);
        s->ringing=0;(void)pthread_cond_broadcast(&s->quiet);
    }
    (void)pthread_mutex_unlock(&s->lock);
    return NULL;
}
/* --- what the runtime asks -------------------------------------------------------------- */
static int count(void *c,uint32_t *n){(void)c;*n=1;return AIOS_OK;}
static int describe(void *c,uint32_t i,aios_device_info *out) {
    (void)c;(void)i;memset(out,0,sizeof(*out));
    (void)snprintf(out->name,sizeof(out->name),"A spare thread");
    out->device_class=AIOS_DEVICE_VIRTUAL;out->unified=AIOS_SUPPORT_YES;
    out->peer_transfers=out->cancellation=AIOS_SUPPORT_NO;out->synchronization=AIOS_SYNC_QUERY|AIOS_SYNC_NOTIFY;
    out->domains=out->engines=1;
    /* UNIFIED: the runtime charges it to the memory of the host, not to a second account. */
    out->domain[0]=(aios_domain_info){.kind=AIOS_DOMAIN_UNIFIED,.known=AIOS_KNOWN_ALIGNMENT,.alignment=64,.host_access=AIOS_SUPPORT_YES};
    out->engine[0]=(aios_engine_info){AIOS_QUEUE_TRANSFER,0};
    return AIOS_OK;
}
static int sample(void *c,uint32_t i,aios_device_sample *out) {
    (void)c;(void)i;memset(out,0,sizeof(*out));             /* what is not known stays 0, and is said not to be known */
    out->state=AIOS_DEVICE_AVAILABLE;out->health=AIOS_HEALTH_GOOD;out->epoch=1;
    const long pages=sysconf(_SC_AVPHYS_PAGES),page=sysconf(_SC_PAGESIZE);
    if(pages>0 && page>0){out->available_bytes[0]=(uint64_t)pages*(uint64_t)page;out->available_known=1;}
    return AIOS_OK;
}
static int allocate(void *c,uint32_t i,uint32_t domain,uint64_t bytes,uint64_t alignment,aios_native *out,void **host) {
    spare *s=c;void *p;(void)i;(void)domain;
    if(posix_memalign(&p,alignment<64?64:(size_t)alignment,(size_t)bytes)!=0)return AIOS_NOMEM;
    *out=(aios_native){{(uintptr_t)p,0}};*host=p;
    (void)pthread_mutex_lock(&s->lock);s->allocations++;(void)pthread_mutex_unlock(&s->lock);
    return AIOS_OK;
}
static void release(void *c,uint32_t i,uint32_t domain,aios_native m,uint64_t bytes) {
    spare *s=c;(void)i;(void)domain;(void)bytes;free((void*)(uintptr_t)m.word[0]);
    (void)pthread_mutex_lock(&s->lock);s->allocations--;(void)pthread_mutex_unlock(&s->lock);
}
static int queue_create(void *c,uint32_t i,uint32_t engine,aios_native *out) {
    spare *s=c;(void)i;(void)engine;
    (void)pthread_mutex_lock(&s->lock);*out=(aios_native){{++s->queues,0}};(void)pthread_mutex_unlock(&s->lock);
    return AIOS_OK;
}
static void queue_destroy(void *c,uint32_t i,aios_native q) {
    spare *s=c;(void)i;(void)q;
    (void)pthread_mutex_lock(&s->lock);s->queues--;(void)pthread_mutex_unlock(&s->lock);
}
static int copy(void *c,uint32_t i,aios_native q,const aios_backend_copy *what,uint32_t n,aios_native *fence) {
    spare *s=c;(void)i;(void)q;uint32_t k=0;
    if(n>COPIES)return AIOS_INVALID;
    (void)pthread_mutex_lock(&s->lock);
    while(k<JOBS && s->jobs[k].state!=FREE)k++;
    if(k<JOBS) {
        job *j=&s->jobs[k];
        memcpy(j->copy,what,n*sizeof(*what));j->n=n;j->state=WAITING;
        s->line[(s->first+s->waiting++)%JOBS]=k;s->fences++;
        *fence=(aios_native){{k,0}};(void)pthread_cond_signal(&s->work);
    }
    (void)pthread_mutex_unlock(&s->lock);
    return k<JOBS?AIOS_OK:AIOS_BUSY;                        /* submitted entirely, or not at all */
}
static int fence_query(void *c,uint32_t i,aios_native fence) {
    spare *s=c;(void)i;
    (void)pthread_mutex_lock(&s->lock);const int done=s->jobs[fence.word[0]].state==DONE;(void)pthread_mutex_unlock(&s->lock);
    return done?AIOS_OK:AIOS_BUSY;
}
static void fence_free(void *c,uint32_t i,aios_native fence) {
    spare *s=c;(void)i;
    (void)pthread_mutex_lock(&s->lock);s->jobs[fence.word[0]].state=FREE;s->fences--;(void)pthread_mutex_unlock(&s->lock);
}
static int notify(void *c,void (*ring)(void *),void *bell) {
    spare *s=c;
    (void)pthread_mutex_lock(&s->lock);
    s->ring=ring;s->bell=bell;
    while(!ring && s->ringing)(void)pthread_cond_wait(&s->quiet,&s->lock);
    (void)pthread_mutex_unlock(&s->lock);
    return AIOS_OK;
}
/* --- the entry ----------------------------------------------------------------------------- */
static int open_spare(const char *options,void **adapter,aios_backend *table,char *why,size_t size) {
    if(options && *options){if(why && size)(void)snprintf(why,size,"it has no options");return AIOS_INVALID;}
    spare *s=calloc(1,sizeof(*s));if(!s)return AIOS_NOMEM;
    (void)pthread_mutex_init(&s->lock,NULL);(void)pthread_cond_init(&s->work,NULL);(void)pthread_cond_init(&s->quiet,NULL);
    if(pthread_create(&s->thread,NULL,device,s)!=0){free(s);if(why && size)(void)snprintf(why,size,"no thread");return AIOS_REFUSED;}
    *adapter=s;
    *table=(aios_backend){.size=sizeof(*table),.version=AIOS_BACKEND_VERSION,.name="spare",.context=s,.count=count,.describe=describe,
        .sample=sample,.allocate=allocate,.free=release,.queue_create=queue_create,.queue_destroy=queue_destroy,.copy=copy,
        .fence_query=fence_query,.fence_free=fence_free,.notify=notify};
    return AIOS_OK;
}
static int close_spare(void *adapter) {
    spare *s=adapter;
    (void)pthread_mutex_lock(&s->lock);
    const int used=s->queues || s->allocations || s->fences;if(!used)s->stop=1;
    (void)pthread_cond_signal(&s->work);(void)pthread_mutex_unlock(&s->lock);
    if(used)return AIOS_BUSY;
    (void)pthread_join(s->thread,NULL);
    (void)pthread_cond_destroy(&s->quiet);(void)pthread_cond_destroy(&s->work);(void)pthread_mutex_destroy(&s->lock);free(s);
    return AIOS_OK;
}
extern const aios_backend_library aios_backend_library_1;
const aios_backend_library aios_backend_library_1={sizeof(aios_backend_library),AIOS_BACKEND_VERSION,"spare",open_spare,close_spare};
