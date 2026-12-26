/* An adapter without hardware. One lock guards everything; what is computed or copied
 * is done outside it, by whoever stands for the device at that moment. */
#include "internal.h"
#include "aios/simulated.h"
#include <string.h>

#define NONE UINT32_MAX
#define DEVICES 16u
#define USES 16u
#define CALLS 7
enum {FREE=0,WAITING=1,RUNNING=2,OVER=3};

typedef struct {
    aios_simulated_device is;
    aios_simulated_condition now;
    aios_device_sample frozen;
    uint64_t epoch,used[AIOS_DEVICE_DOMAINS];
    struct {uint32_t after,times;int32_t code;} fail[CALLS];
    void *thread;aios_simulation *owner;
} device;
typedef struct {
    uint32_t serial,used,device,domain;
    uint64_t bytes,epoch;
    unsigned char *at;                     /* where it is, in the block taken for it */
    void *block;
    uint32_t users;
} memory;
typedef struct {uint32_t serial,used,device,outstanding;uint64_t free_at,epoch;} queue;
typedef struct {
    uint32_t serial,state,device,queue;
    uint32_t cancelled,forgotten;          /* forgotten: its fence was freed before the end */
    uint64_t end,order;
    int answer;
    int (*run)(void *,aios_simulation *);void *user;int32_t code;
    uint32_t copies,uses;
    aios_backend_copy copy[AIOS_TRANSFERS];
    uint32_t use[USES+2*AIOS_TRANSFERS];   /* memory */
} work;
struct aios_simulation {
    aios_platform platform;aios_thread_ops ops;int threaded,stopping;
    void *mutex,*change,*done;             /* change: for the devices. done: for those who wait */
    char name[16];
    uint32_t devices,offers;
    device *device;memory *memory;queue *queue;work *work;
    uint32_t memories,queues,works,serial;
    uint64_t order;
    void (*ring)(void *);void *bell;uint32_t ringing;
    aios_simulation_stats stats;
};

static int lock(aios_simulation *s) {
    return s->platform.mutex_lock(s->platform.context,s->mutex)==0?AIOS_OK:AIOS_INTERNAL;
}
static int unlock(aios_simulation *s,int rc) {
    return s->platform.mutex_unlock(s->platform.context,s->mutex)==0?rc:AIOS_INTERNAL;
}
static uint64_t clock(const aios_simulation *s) {
    uint64_t t;
    return s->platform.monotonic_ns(s->platform.context,&t)==0?t:0;
}
static uint64_t later(uint64_t t,uint64_t by){return by>UINT64_MAX-t?UINT64_MAX:t+by;}
static uint32_t serial(aios_simulation *s){return ++s->serial?s->serial:++s->serial;}

/* The lock is held. The answer that was ordered for this call, or AIOS_OK. */
static int ordered(device *d,aios_simulated_call call) {
    if(!d->fail[call].times)return AIOS_OK;
    if(d->fail[call].after){d->fail[call].after--;return AIOS_OK;}
    if(d->fail[call].times!=UINT32_MAX)d->fail[call].times--;
    return d->fail[call].code;
}
/* Names are never addresses the host could follow, and a used one is not used again. */
static memory *find_memory(aios_simulation *s,aios_native n) {
    uint32_t i=(uint32_t)n.word[1]-1;
    if(!n.word[1] || i>=s->memories)return NULL;
    memory *m=&s->memory[i];
    return m->used && m->serial==(uint32_t)(n.word[1]>>32)?m:NULL;
}
static queue *find_queue(aios_simulation *s,aios_native n) {
    uint32_t i=(uint32_t)n.word[0]-1;
    if(!n.word[0] || i>=s->queues)return NULL;
    queue *q=&s->queue[i];
    return q->used && q->serial==(uint32_t)n.word[1]?q:NULL;
}
static work *find_work(aios_simulation *s,aios_native n) {
    uint32_t i=(uint32_t)n.word[0]-1;
    if(!n.word[0] || i>=s->works)return NULL;
    work *w=&s->work[i];
    return w->state!=FREE && !w->forgotten && w->serial==(uint32_t)n.word[1]?w:NULL;
}

/* --- describing and measuring ----------------------------------------------- */
static int count(void *context,uint32_t *n){*n=((aios_simulation*)context)->devices;return AIOS_OK;}
static int describe(void *context,uint32_t i,aios_device_info *out) {
    aios_simulation *s=context;
    if(i>=s->devices)return AIOS_INVALID;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    rc=ordered(&s->device[i],AIOS_SIMULATED_DESCRIBE);
    if(rc==AIOS_OK && s->device[i].now.state==AIOS_DEVICE_GONE)rc=AIOS_LOST;
    *out=s->device[i].is.info;
    return unlock(s,rc);
}
static void measure(const device *d,uint64_t now,aios_device_sample *out) {
    memset(out,0,sizeof(*out));
    out->timestamp_ns=now;
    out->state=d->now.state;out->health=d->now.health;out->pressure=d->now.pressure;out->epoch=d->epoch;
    for(uint32_t k=0;k<d->is.info.domains;k++) {
        if(d->now.unmeasured>>k&1)continue;
        uint64_t taken=later(d->used[k],d->now.others_bytes[k]),total=d->is.info.domain[k].total_bytes;
        out->available_known|=1u<<k;
        out->available_bytes[k]=total>taken?total-taken:0;
    }
}
static int sample(void *context,uint32_t i,aios_device_sample *out) {
    aios_simulation *s=context;
    if(i>=s->devices)return AIOS_INVALID;
    uint64_t now=clock(s);
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    device *d=&s->device[i];
    s->stats.samples++;
    rc=ordered(d,AIOS_SIMULATED_SAMPLE);
    if(d->now.frozen)*out=d->frozen;else measure(d,now,out);
    if(rc==AIOS_OK && d->now.state==AIOS_DEVICE_GONE)rc=AIOS_LOST;
    return unlock(s,rc);
}

/* --- memory and queues -------------------------------------------------------- */
static int allocate(void *context,uint32_t i,uint32_t domain,uint64_t bytes,uint64_t alignment,
                    aios_native *out,void **host) {
    aios_simulation *s=context;
    if(i>=s->devices || domain>=s->device[i].is.info.domains || !alignment ||
       bytes>SIZE_MAX-alignment)return AIOS_INVALID;
    device *d=&s->device[i];
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    uint32_t k=0;
    rc=d->now.state==AIOS_DEVICE_GONE?AIOS_LOST:ordered(d,AIOS_SIMULATED_ALLOCATE);
    while(k<s->memories && s->memory[k].used)k++;
    uint64_t total=d->is.info.domain[domain].total_bytes,taken=later(d->used[domain],d->now.others_bytes[domain]);
    if(rc==AIOS_OK && (k==s->memories || taken>total || bytes>total-taken))rc=AIOS_NOMEM;
    if(rc==AIOS_OK){s->memory[k].used=1;d->used[domain]+=bytes;}
    rc=unlock(s,rc);if(rc!=AIOS_OK)return rc;
    unsigned char *block=AIOS_CALLOC(1,(size_t)(bytes+alignment));
    rc=lock(s);if(rc!=AIOS_OK)return rc;
    memory *m=&s->memory[k];
    if(!block){m->used=0;d->used[domain]-=bytes;return unlock(s,AIOS_NOMEM);}
    m->serial=serial(s);m->device=i;m->domain=domain;m->bytes=bytes;m->epoch=d->epoch;m->users=0;
    m->block=block;m->at=block+(size_t)(alignment-1-(uintptr_t)(block+alignment-1)%alignment);
    out->word[0]=UINT64_C(0xD000000000000000)|(uint64_t)i<<48|(uint64_t)k<<32;
    out->word[1]=(uint64_t)m->serial<<32|(k+1);
    *host=d->is.info.domain[domain].host_access==AIOS_SUPPORT_YES?m->at:NULL;
    s->stats.allocated++;s->stats.allocations++;s->stats.bytes+=bytes;
    return unlock(s,AIOS_OK);
}
static void release(void *context,uint32_t i,uint32_t domain,aios_native name,uint64_t bytes) {
    aios_simulation *s=context;
    if(lock(s)!=AIOS_OK)return;
    memory *m=find_memory(s,name);
    void *block=NULL;
    if(!m || m->device!=i || m->domain!=domain || m->bytes!=bytes)s->stats.violations++;
    else {
        if(m->users)s->stats.premature++;
        block=m->block;m->used=0;m->at=NULL;
        s->device[i].used[domain]-=bytes;
        s->stats.freed++;s->stats.allocations--;s->stats.bytes-=bytes;
    }
    (void)unlock(s,AIOS_OK);
    AIOS_FREE(block);
}
static int queue_create(void *context,uint32_t i,uint32_t engine,aios_native *out) {
    aios_simulation *s=context;
    if(i>=s->devices || engine>=s->device[i].is.info.engines)return AIOS_INVALID;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    device *d=&s->device[i];
    uint32_t k=0,same=0;
    rc=d->now.state==AIOS_DEVICE_GONE?AIOS_LOST:ordered(d,AIOS_SIMULATED_QUEUE);
    while(k<s->queues && s->queue[k].used)k++;
    for(uint32_t n=0;n<s->queues;n++)same+=s->queue[n].used && s->queue[n].device==i;
    if(rc==AIOS_OK && (k==s->queues || (d->is.info.engine[engine].queues && same>=d->is.info.engine[engine].queues)))
        rc=AIOS_REFUSED;
    if(rc==AIOS_OK) {
        s->queue[k]=(queue){serial(s),1,i,0,0,d->epoch};
        *out=(aios_native){{k+1,s->queue[k].serial}};
        s->stats.queues_created++;s->stats.queues++;
    }
    return unlock(s,rc);
}
static void queue_destroy(void *context,uint32_t i,aios_native name) {
    aios_simulation *s=context;
    if(lock(s)!=AIOS_OK)return;
    queue *q=find_queue(s,name);
    if(!q || q->device!=i || q->outstanding)s->stats.violations++;
    if(q){q->used=0;s->stats.queues_destroyed++;s->stats.queues--;}
    (void)unlock(s,AIOS_OK);
}

/* --- work ---------------------------------------------------------------------- */
/* The lock is held. The end of w, which is no longer being worked on. */
static void end(aios_simulation *s,work *w,int answer) {
    w->answer=answer;
    s->queue[w->queue].outstanding--;s->stats.outstanding--;
    while(w->uses)s->memory[w->use[--w->uses]].users--;
    if(answer==AIOS_OK)s->stats.completed++;
    else if(answer==AIOS_LOST)s->stats.lost++;
    else if(answer==AIOS_REFUSED)s->stats.dropped++;
    else s->stats.failed++;
    w->state=w->forgotten?FREE:OVER;
}
static int use(aios_simulation *s,work *w,aios_native name) {
    memory *m=find_memory(s,name);
    if(!m){s->stats.violations++;return AIOS_INVALID;}
    if(w->uses==USES+2*AIOS_TRANSFERS)return AIOS_INVALID;
    m->users++;w->use[w->uses++]=(uint32_t)(m-s->memory);
    return AIOS_OK;
}
/* The lock is held. */
static int submit(aios_simulation *s,aios_native on,const aios_simulated_work *what,const aios_backend_copy *copy,
                  uint32_t n,aios_native *fence) {
    uint64_t now=clock(s);
    queue *q=find_queue(s,on);
    if(!q){s->stats.violations++;return AIOS_INVALID;}
    device *d=&s->device[q->device];
    if(d->now.state==AIOS_DEVICE_GONE || q->epoch!=d->epoch)return AIOS_LOST;
    int rc=ordered(d,AIOS_SIMULATED_SUBMIT);if(rc!=AIOS_OK)return rc;
    uint32_t k=0;
    while(k<s->works && s->work[k].state!=FREE)k++;
    if(k==s->works)return AIOS_REFUSED;
    work *w=&s->work[k];
    memset(w,0,sizeof(*w));
    uint64_t bytes=0,duration=d->is.operation_ns;
    for(uint32_t c=0;rc==AIOS_OK && c<n;c++) {
        w->copy[c]=copy[c];bytes+=copy[c].bytes;
        if(!copy[c].from.host)rc=use(s,w,copy[c].from.memory);
        if(rc==AIOS_OK && !copy[c].to.host)rc=use(s,w,copy[c].to.memory);
    }
    for(uint32_t c=0;what && rc==AIOS_OK && c<what->use_count;c++)rc=use(s,w,what->uses[c]);
    if(rc!=AIOS_OK){while(w->uses)s->memory[w->use[--w->uses]].users--;return rc;}
    if(n && d->is.copy_bytes_per_us)duration=bytes*1000/d->is.copy_bytes_per_us+1;
    if(what && what->duration_ns)duration=what->duration_ns;
    uint64_t begin=!d->is.unordered && q->free_at>now?q->free_at:now;
    w->end=later(begin,duration);
    if(w->end>q->free_at)q->free_at=w->end;
    w->serial=serial(s);w->device=q->device;w->queue=(uint32_t)(q-s->queue);w->order=++s->order;w->copies=n;
    if(what){w->run=what->run;w->user=what->user;w->code=what->code;}
    w->state=WAITING;
    *fence=(aios_native){{k+1,w->serial}};
    q->outstanding++;
    s->stats.submitted++;s->stats.outstanding++;s->stats.fences++;s->stats.copies+=n;s->stats.copied_bytes+=bytes;
    if(s->threaded)(void)s->ops.cond_broadcast(s->ops.context,s->change);
    return AIOS_OK;
}
static int copy(void *context,uint32_t i,aios_native on,const aios_backend_copy *c,uint32_t n,aios_native *fence) {
    aios_simulation *s=context;
    if(i>=s->devices || !n || n>AIOS_TRANSFERS)return AIOS_INVALID;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    return unlock(s,submit(s,on,NULL,c,n,fence));
}
int aios_simulation_submit(aios_simulation *s,aios_native on,const aios_simulated_work *w,aios_native *fence) {
    if(!s || !w || !fence || w->use_count>USES || (w->use_count && !w->uses) || w->code>0)return AIOS_INVALID;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    return unlock(s,submit(s,on,w,NULL,0,fence));
}
/* The lock is held. Where one end of a copy is; NULL: nowhere. */
static unsigned char *resolve(aios_simulation *s,const aios_copy_end *e,uint64_t bytes) {
    if(e->host)return (unsigned char*)e->host+e->offset;
    memory *m=find_memory(s,e->memory);
    if(!m || e->offset>m->bytes || bytes>m->bytes-e->offset){s->stats.violations++;return NULL;}
    return m->at+e->offset;
}
/* The lock is held and given up meanwhile. Does what w is about. */
static int perform(aios_simulation *s,work *w) {
    device *d=&s->device[w->device];
    int answer=ordered(d,AIOS_SIMULATED_COMPLETE);
    if(answer==AIOS_OK)answer=w->code;
    w->state=RUNNING;
    if(answer==AIOS_OK && (w->copies || w->run)) {
        unsigned char *from[AIOS_TRANSFERS],*to[AIOS_TRANSFERS];
        for(uint32_t c=0;c<w->copies;c++) {
            from[c]=resolve(s,&w->copy[c].from,w->copy[c].bytes);to[c]=resolve(s,&w->copy[c].to,w->copy[c].bytes);
        }
        int rc=unlock(s,AIOS_OK);if(rc!=AIOS_OK)return rc;
        for(uint32_t c=0;c<w->copies;c++)
            if(from[c] && to[c])memmove(to[c],from[c],(size_t)w->copy[c].bytes);
        if(w->run && (answer=w->run(w->user,s))>0)answer=AIOS_OK;
        rc=lock(s);if(rc!=AIOS_OK)return rc;
    }
    end(s,w,d->now.state==AIOS_DEVICE_GONE || s->queue[w->queue].epoch!=d->epoch?AIOS_LOST:answer);
    return AIOS_OK;
}
/* The lock is held. The next piece of work of a device (NONE: any) that is due, the first
   one on its queue unless it is unordered. *at: when the earliest of them is. */
static work *due(aios_simulation *s,uint32_t i,uint64_t now,uint64_t *at) {
    work *first=NULL;
    *at=UINT64_MAX;
    for(uint32_t k=0;k<s->works;k++) {
        work *w=&s->work[k];
        const device *d=&s->device[w->device];
        if(w->state!=WAITING || (i!=NONE && w->device!=i))continue;
        if(!w->cancelled) {
            if(d->now.held)continue;
            if(w->end<*at)*at=w->end;
            if(w->end>now)continue;
        }
        if(!first || w->end<first->end || (w->end==first->end && w->order<first->order))first=w;
    }
    return first;
}
/* The lock is held and given up meanwhile. Whoever the driver has told about its bell. */
static int tell(aios_simulation *s) {
    if(!s->ring)return AIOS_OK;
    void (*ring)(void *)=s->ring;void *bell=s->bell;
    s->ringing++;s->stats.rings++;
    int rc=unlock(s,AIOS_OK);if(rc!=AIOS_OK)return rc;
    ring(bell);
    rc=lock(s);if(rc!=AIOS_OK)return rc;
    if(!--s->ringing && s->threaded)(void)s->ops.cond_broadcast(s->ops.context,s->done);
    return AIOS_OK;
}
/* The lock is held and given up meanwhile. */
static int advance(aios_simulation *s,uint32_t i,uint32_t *over,uint64_t *at) {
    work *w;
    while((w=due(s,i,clock(s),at))) {
        int rc=AIOS_OK;
        if(w->cancelled)end(s,w,AIOS_REFUSED);else rc=perform(s,w);
        if(rc!=AIOS_OK)return rc;
        (*over)++;
    }
    return AIOS_OK;
}
static void hardware(void *argument) {
    device *d=argument;aios_simulation *s=d->owner;
    if(lock(s)!=AIOS_OK)return;
    while(!s->stopping) {
        uint32_t over=0;uint64_t at;
        if(advance(s,(uint32_t)(d-s->device),&over,&at)!=AIOS_OK)return;
        if(over) {
            (void)s->ops.cond_broadcast(s->ops.context,s->done);
            if(tell(s)!=AIOS_OK)return;
            continue;
        }
        uint64_t now=clock(s);
        int rc=at==UINT64_MAX?s->ops.cond_wait(s->ops.context,s->change,s->mutex):
            at<=now?0:s->ops.cond_timedwait(s->ops.context,s->change,s->mutex,at-now);
        if(rc<0 || (rc && at==UINT64_MAX))return;
    }
    (void)unlock(s,AIOS_OK);
}
int aios_simulation_advance(aios_simulation *s,uint32_t *over) {
    if(over)*over=0;
    if(!s || s->threaded)return AIOS_INVALID;
    uint32_t n=0;uint64_t at;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    rc=advance(s,NONE,&n,&at);
    if(rc==AIOS_OK && n)rc=tell(s);
    if(over)*over=n;
    return rc==AIOS_OK?unlock(s,rc):rc;
}
int aios_simulation_ring(aios_simulation *s) {
    if(!s)return AIOS_INVALID;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    rc=tell(s);
    return rc==AIOS_OK?unlock(s,rc):rc;
}

/* --- fences ----------------------------------------------------------------------- */
static int fence_query(void *context,uint32_t i,aios_native name) {
    aios_simulation *s=context;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    s->stats.queries++;
    work *w=find_work(s,name);
    if(!w || w->device!=i){s->stats.violations++;return unlock(s,AIOS_INVALID);}
    if(!s->threaded && w->state==WAITING) {
        const device *d=&s->device[i];
        /* Those before it on the queue are over as well, since their time was earlier. */
        if(w->cancelled)end(s,w,AIOS_REFUSED);
        else if(!d->now.held && clock(s)>=w->end) {
            uint32_t over=0;uint64_t at;
            rc=advance(s,i,&over,&at);if(rc!=AIOS_OK)return rc;
        }
    }
    return unlock(s,w->state==OVER?w->answer:AIOS_BUSY);
}
static int fence_wait(void *context,uint32_t i,const aios_native *name,uint32_t n,uint64_t timeout) {
    aios_simulation *s=context;
    (void)i;
    uint64_t start=clock(s);
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    s->stats.waits++;
    for(;;) {
        for(uint32_t k=0;k<n;k++) {
            const work *w=find_work(s,name[k]);
            if(!w || w->state==OVER)return unlock(s,AIOS_OK);
        }
        uint64_t now=clock(s),spent=now>start?now-start:0;
        if(spent>=timeout)return unlock(s,AIOS_BUSY);
        rc=s->ops.cond_timedwait(s->ops.context,s->done,s->mutex,timeout-spent);
        if(rc<0)return AIOS_INTERNAL;
        if(rc==1)return unlock(s,AIOS_BUSY);
    }
}
static void fence_free(void *context,uint32_t i,aios_native name) {
    aios_simulation *s=context;
    if(lock(s)!=AIOS_OK)return;
    work *w=find_work(s,name);
    if(!w || w->device!=i)s->stats.violations++;
    else {
        if(w->state==OVER)w->state=FREE;else w->forgotten=1;
        s->stats.fences_freed++;s->stats.fences--;
    }
    (void)unlock(s,AIOS_OK);
}
static int cancel(void *context,uint32_t i,aios_native on,aios_native name) {
    aios_simulation *s=context;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    s->stats.cancels++;
    work *w=find_work(s,name);
    if(!w || w->device!=i || !find_queue(s,on)){s->stats.violations++;return unlock(s,AIOS_INVALID);}
    w->cancelled=1;
    if(s->threaded)(void)s->ops.cond_broadcast(s->ops.context,s->change);
    return unlock(s,AIOS_OK);
}
static int peer(void *context,uint32_t from,uint32_t to) {
    aios_simulation *s=context;
    return from<s->devices && to<s->devices && s->device[from].is.info.peer_transfers==AIOS_SUPPORT_YES &&
        s->device[to].is.info.peer_transfers==AIOS_SUPPORT_YES?AIOS_OK:AIOS_REFUSED;
}
static int notify(void *context,void (*ring)(void *),void *bell) {
    aios_simulation *s=context;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    s->ring=ring;s->bell=bell;
    while(!ring && s->ringing && s->threaded)
        if(s->ops.cond_wait(s->ops.context,s->done,s->mutex)!=0)return AIOS_INTERNAL;
    return unlock(s,AIOS_OK);
}
int aios_simulation_backend(aios_simulation *s,aios_backend *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!s || !out)return AIOS_INVALID;
    *out=(aios_backend){.size=sizeof(*out),.version=AIOS_BACKEND_VERSION,.name=s->name,.context=s,.count=count,
        .describe=describe,.sample=sample,.allocate=allocate,.free=release,.queue_create=queue_create,
        .queue_destroy=queue_destroy,.copy=copy,.fence_query=fence_query,.fence_free=fence_free};
    if(s->offers&AIOS_SIMULATED_WAIT)out->fence_wait=fence_wait;
    if(s->offers&AIOS_SIMULATED_NOTIFY)out->notify=notify;
    if(s->offers&AIOS_SIMULATED_CANCEL)out->cancel=cancel;
    if(s->offers&AIOS_SIMULATED_PEER)out->peer=peer;
    return AIOS_OK;
}

/* --- control ------------------------------------------------------------------------- */
void *aios_simulation_memory(aios_simulation *s,aios_native name) {
    if(!s || lock(s)!=AIOS_OK)return NULL;
    memory *m=find_memory(s,name);
    void *at=m && m->epoch==s->device[m->device].epoch?m->at:NULL;
    if(!m)s->stats.violations++;
    return unlock(s,AIOS_OK)==AIOS_OK?at:NULL;
}
int aios_simulation_fail(aios_simulation *s,uint32_t i,aios_simulated_call call,uint32_t after,uint32_t times,int32_t code) {
    if(!s || i>=s->devices || (unsigned)call<1 || (unsigned)call>=CALLS || !code ||
       (call==AIOS_SIMULATED_COMPLETE && code>0))return AIOS_INVALID;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    s->device[i].fail[call].after=after;s->device[i].fail[call].times=times;s->device[i].fail[call].code=code;
    return unlock(s,AIOS_OK);
}
int aios_simulation_get_condition(aios_simulation *s,uint32_t i,aios_simulated_condition *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!s || !out || i>=s->devices)return AIOS_INVALID;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    *out=s->device[i].now;
    return unlock(s,AIOS_OK);
}
int aios_simulation_set_condition(aios_simulation *s,uint32_t i,const aios_simulated_condition *c) {
    if(!s || !c || i>=s->devices || c->state>AIOS_DEVICE_GONE)return AIOS_INVALID;
    uint64_t now=clock(s);
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    device *d=&s->device[i];
    if(c->state==AIOS_DEVICE_GONE && d->now.state!=AIOS_DEVICE_GONE) {
        d->epoch++;                            /* what comes back is another one */
        for(uint32_t k=0;k<s->works;k++)
            if(s->work[k].state==WAITING && s->work[k].device==i)end(s,&s->work[k],AIOS_LOST);
    }
    if(c->frozen && !d->now.frozen)measure(d,now,&d->frozen);
    d->now=*c;
    if(s->threaded) {
        (void)s->ops.cond_broadcast(s->ops.context,s->change);
        (void)s->ops.cond_broadcast(s->ops.context,s->done);
    }
    return unlock(s,AIOS_OK);
}
int aios_simulation_get_stats(aios_simulation *s,aios_simulation_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!s || !out)return AIOS_INVALID;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    *out=s->stats;
    return unlock(s,AIOS_OK);
}

/* --- lifecycle ------------------------------------------------------------------------- */
/* Threads that run are told to end and waited for. */
static int stop(aios_simulation *s) {
    if(!s->threaded)return AIOS_OK;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    s->stopping=1;
    (void)s->ops.cond_broadcast(s->ops.context,s->change);
    rc=unlock(s,AIOS_OK);if(rc!=AIOS_OK)return rc;
    for(uint32_t i=0;i<s->devices;i++)
        if(s->device[i].thread && s->ops.thread_join(s->ops.context,s->device[i].thread)!=0)return AIOS_INTERNAL;
    return AIOS_OK;
}
static void dispose(aios_simulation *s) {
    if(s->done)s->ops.cond_destroy(s->ops.context,s->done);
    if(s->change)s->ops.cond_destroy(s->ops.context,s->change);
    if(s->mutex)s->platform.mutex_destroy(s->platform.context,s->mutex);
    AIOS_FREE(s->work);AIOS_FREE(s->queue);AIOS_FREE(s->memory);AIOS_FREE(s->device);AIOS_FREE(s);
}
int aios_simulation_create(const aios_platform *p,const aios_simulation_config *c,aios_simulation **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    const aios_thread_ops *t=c?c->threads:NULL;
    if(!p || !p->mutex_create || !p->mutex_destroy || !p->mutex_lock || !p->mutex_unlock || !p->monotonic_ns ||
       !c || !c->name || !c->name[0] || !c->device || !c->devices || c->devices>DEVICES ||
       !c->allocations || c->allocations>UINT32_C(1)<<20 || !c->queues || c->queues>4096 ||
       !c->operations || c->operations>UINT32_C(1)<<16 || c->reserved || c->offers>15 ||
       (c->offers&AIOS_SIMULATED_WAIT && !t) ||
       (t && !(t->cond_create && t->cond_wait && t->cond_timedwait && t->cond_broadcast && t->cond_destroy &&
               t->thread_create && t->thread_join)))return AIOS_INVALID;
    aios_simulation *s=AIOS_CALLOC(1,sizeof(*s));if(!s)return AIOS_NOMEM;
    s->platform=*p;s->devices=c->devices;s->offers=c->offers;
    s->memories=c->allocations;s->queues=c->queues;s->works=c->operations;
    for(size_t i=0;i<15 && c->name[i];i++)s->name[i]=c->name[i];
    int rc=AIOS_NOMEM;
    if(!(s->device=AIOS_CALLOC(s->devices,sizeof(device))) || !(s->memory=AIOS_CALLOC(s->memories,sizeof(memory))) ||
       !(s->queue=AIOS_CALLOC(s->queues,sizeof(queue))) || !(s->work=AIOS_CALLOC(s->works,sizeof(work))))goto fail;
    for(uint32_t i=0;i<s->devices;i++) {
        device *d=&s->device[i];
        d->is=c->device[i];d->epoch=1;d->owner=s;
        d->now.state=AIOS_DEVICE_AVAILABLE;d->now.health=AIOS_HEALTH_GOOD;d->now.pressure=AIOS_PRESSURE_NORMAL;
    }
    rc=AIOS_INTERNAL;
    if(p->mutex_create(p->context,&s->mutex)!=0){s->mutex=NULL;goto fail;}
    if(t) {
        s->ops=*t;
        if(t->cond_create(t->context,&s->change)!=0){s->change=NULL;goto fail;}
        if(t->cond_create(t->context,&s->done)!=0){s->done=NULL;goto fail;}
        s->threaded=1;
        for(uint32_t i=0;i<s->devices;i++)
            if(t->thread_create(t->context,hardware,&s->device[i],&s->device[i].thread)!=0) {
                s->device[i].thread=NULL;
                if(stop(s)!=AIOS_OK)return AIOS_INTERNAL;
                goto fail;
            }
    }
    *out=s;return AIOS_OK;
fail:
    dispose(s);
    return rc;
}
int aios_simulation_destroy(aios_simulation *s) {
    if(!s)return AIOS_INVALID;
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    int busy=s->stats.allocations || s->stats.queues || s->stats.fences || s->ring;
    rc=unlock(s,busy?AIOS_BUSY:AIOS_OK);if(rc!=AIOS_OK)return rc;
    rc=stop(s);if(rc!=AIOS_OK)return rc;
    dispose(s);
    return AIOS_OK;
}
