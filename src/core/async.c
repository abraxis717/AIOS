/* Completion service. Lock order: async, registry, pool. The lock is held while a
 * task is handed to the pool, so a completion cannot overtake its submission;
 * the pool completes with no lock held. */
#include "internal.h"
#include <stdatomic.h>
#include <string.h>

#define NONE UINT32_MAX
#define MAX_REQUESTS (UINT32_C(1)<<20)
#define EDGES AIOS_REQUEST_AFTER

/* EARLY: finished, but an ordered request before it has not been told of yet. The
   pool starts the next ordered task before it calls done for the last one. */
typedef enum {FREE=0,PENDING=1,EARLY=2,READY=3} state;
/* "Record waits for prerequisite", in the list of the prerequisite. An edge is
   named by record * EDGES + position and belongs to the waiting record. */
typedef struct {uint32_t prerequisite,next,prev;} edge;
typedef struct {
    aios_async *owner;
    uint64_t serial;
    uint32_t state,next,prev;      /* free list or ready queue */
    aios_drone context;
    aios_task_run run;void *user;
    uint32_t flags,max_attempts;
    aios_task_id task;
    uint32_t waits_for,waiters;    /* prerequisites left; first edge to this record */
    int early;                     /* resumed while waiting */
    atomic_int ending;             /* one of many being cancelled: does not start any more */
    uint32_t before,after;         /* ordered requests of the context, undelivered */
    edge edges[EDGES];
    uint32_t outcome;int32_t code;
} record;
struct aios_async {
    aios_platform platform;aios_thread_ops ops;
    void *mutex,*arrived;
    aios_async_config config;
    aios_pool *pool;aios_ledger *ledger;aios_reservation metadata;
    uint64_t id,next_serial;
    record *records;
    uint32_t *last;                /* last ordered request, by context slot */
    uint32_t free,head,tail;       /* ready queue, oldest first */
    uint32_t takers,watchers;      /* asleep, for any or for one */
    uint64_t spin_ns;int spinning; /* somebody looks before it sleeps */
    aios_looking looking;atomic_uint bell;
    uint32_t telling;              /* inside notify */
    int closed;
    aios_async_stats stats;
};
static atomic_uint_fast64_t next_async=1;

static int lock(aios_async *s) {
    return s->platform.mutex_lock(s->platform.context,s->mutex)==0?AIOS_OK:AIOS_INTERNAL;
}
static int unlock(aios_async *s,int rc) {
    return s->platform.mutex_unlock(s->platform.context,s->mutex)==0?rc:AIOS_INTERNAL;
}
static int enter(aios_async *s){return s?lock(s):AIOS_INVALID;}

/* --- with the lock held --------------------------------------------------- */
static int resolve(const aios_async *s,aios_request q,uint32_t *out) {
    if(q.async_id!=s->id || q.slot>=s->config.capacity || !q.serial || q.reserved ||
       q.serial>s->next_serial)return AIOS_FOREIGN;
    if(s->records[q.slot].serial!=q.serial)return AIOS_STALE;
    *out=q.slot;return AIOS_OK;
}
static edge *edge_of(aios_async *s,uint32_t e){return &s->records[e/EDGES].edges[e%EDGES];}
static void unlink(aios_async *s,uint32_t e) {
    edge *x=edge_of(s,e);
    if(x->prerequisite==NONE)return;
    if(x->prev!=NONE)edge_of(s,x->prev)->next=x->next;
    else s->records[x->prerequisite].waiters=x->next;
    if(x->next!=NONE)edge_of(s,x->next)->prev=x->prev;
    x->prerequisite=NONE;
}
static void link(aios_async *s,uint32_t e,uint32_t prerequisite) {
    edge *x=edge_of(s,e);
    x->prerequisite=prerequisite;x->prev=NONE;x->next=s->records[prerequisite].waiters;
    if(x->next!=NONE)edge_of(s,x->next)->prev=e;
    s->records[prerequisite].waiters=e;
}
/* Request i has completed: whoever waited only for it may start. */
static void release_waiters(aios_async *s,uint32_t i) {
    uint32_t e;
    while((e=s->records[i].waiters)!=NONE) {
        record *w=&s->records[e/EDGES];
        unlink(s,e);
        if(--w->waits_for)continue;
        s->stats.waiting--;
        /* Refused only if it is being cancelled. */
        (void)aios_pool_resume(s->pool,w->task);
        if(w->early)(void)aios_pool_resume(s->pool,w->task);
    }
}
static void take(aios_async *s,uint32_t i,aios_completion *out) {
    record *q=&s->records[i];
    if(q->prev==NONE)s->head=q->next;else s->records[q->prev].next=q->next;
    if(q->next==NONE)s->tail=q->prev;else s->records[q->next].prev=q->prev;
    *out=(aios_completion){{s->id,q->serial,i,0},q->context,q->user,q->outcome,q->code};
    q->serial=0;q->state=FREE;q->user=NULL;
    q->next=s->free;s->free=i;
    s->stats.ready--;s->stats.taken++;
}

static void leave_order(aios_async *s,uint32_t i) {
    record *q=&s->records[i];
    if(q->before!=NONE)s->records[q->before].after=q->after;
    if(q->after!=NONE)s->records[q->after].before=q->before;
    else s->last[q->context.slot]=q->before;
    q->before=q->after=NONE;
}
/* Request i becomes ready to be taken. */
static void deliver(aios_async *s,uint32_t i) {
    record *q=&s->records[i];
    q->state=READY;q->next=NONE;q->prev=s->tail;
    if(s->tail==NONE)s->head=i;else s->records[s->tail].next=i;
    s->tail=i;
    if(q->outcome==AIOS_TASK_COMPLETED)s->stats.completed++;
    else if(q->outcome==AIOS_TASK_FAILED)s->stats.failed++;
    else s->stats.cancelled++;
    s->stats.pending--;
    if(++s->stats.ready>s->stats.peak_ready)s->stats.peak_ready=s->stats.ready;
    release_waiters(s,i);
}

/* --- on the pool's side; no lock held ------------------------------------- */
static int run(void *argument,aios_lane_view *lane) {
    record *q=argument;                      /* but for ending, not written while it runs */
    if(atomic_load_explicit(&q->ending,memory_order_relaxed)) {
        /* What it waited for was cancelled a moment before it: its turn, but not to run. */
        (void)aios_pool_cancel(q->owner->pool,lane->task);
        return AIOS_TASK_YIELD;
    }
    int code=q->run(q->user,lane);
    if(code==AIOS_TASK_DEFER && !(q->flags&AIOS_TASK_DEFERRABLE))return AIOS_INVALID;
    if((code==AIOS_TASK_DEFER || code==AIOS_TASK_YIELD) &&
       q->max_attempts && lane->attempt>=q->max_attempts)return AIOS_OVERFLOW;
    return code;
}
static void done(void *argument,aios_task_id id,aios_task_outcome outcome,int code) {
    record *q=argument;
    aios_async *s=q->owner;
    if(lock(s)!=AIOS_OK)return;
    if(q->state!=PENDING || q->task.serial!=id.serial) {
        s->stats.duplicates++;(void)unlock(s,AIOS_OK);
        return;
    }
    uint32_t i=(uint32_t)(q-s->records);
    if(q->waits_for) {                       /* cancelled before it could start */
        for(uint32_t k=0;k<EDGES;k++)unlink(s,i*EDGES+k);
        q->waits_for=0;s->stats.waiting--;
    }
    q->outcome=(uint32_t)outcome;q->code=code;
    uint32_t before=s->stats.ready;
    if(q->before!=NONE && outcome!=AIOS_TASK_CANCELLED)q->state=EARLY;
    else {
        /* Whoever finished ahead of i follows it. */
        while(i!=NONE) {
            uint32_t next=s->records[i].before==NONE?s->records[i].after:NONE;
            if(s->records[i].flags&AIOS_TASK_ORDERED)leave_order(s,i);
            deliver(s,i);
            i=next!=NONE && s->records[next].state==EARLY?next:NONE;
        }
    }
    uint32_t arrived=s->stats.ready-before;
    if(arrived && s->spinning)atomic_fetch_add_explicit(&s->bell,1,memory_order_release);
    if(arrived && (arrived>1 || s->watchers || (s->closed && !s->stats.pending)))
        (void)s->ops.cond_broadcast(s->ops.context,s->arrived);
    else if(arrived && s->takers)(void)s->ops.cond_signal(s->ops.context,s->arrived);
    int tell=s->config.notify && arrived && !before;
    if(tell){s->telling++;s->stats.notifications++;}
    if(unlock(s,AIOS_OK)!=AIOS_OK || !tell)return;
    s->config.notify(s->config.user);
    if(lock(s)!=AIOS_OK)return;
    if(--s->telling==0 && s->closed)(void)s->ops.cond_broadcast(s->ops.context,s->arrived);
    (void)unlock(s,AIOS_OK);
}

/* --- submission ------------------------------------------------------------ */
static int valid(const aios_request_spec *q,uint32_t after) {
    return q->run && q->width && q->after_count<=after &&
        !(q->flags&~(AIOS_TASK_ORDERED|AIOS_TASK_DEFERRABLE|AIOS_TASK_EXTERNAL));
}
/* The lock is held. Links record i to those of its prerequisites still pending. */
static int await(aios_async *s,uint32_t i,const aios_request_spec *q) {
    record *w=&s->records[i];
    for(uint32_t k=0;k<q->after_count;k++) {
        uint32_t p=0;
        int rc=resolve(s,q->after[k],&p);
        if(rc==AIOS_FOREIGN)return AIOS_FOREIGN;
        if(rc==AIOS_OK && s->records[p].state!=READY){link(s,i*EDGES+k,p);w->waits_for++;}
    }
    return AIOS_OK;
}
static int submit(aios_async *s,const aios_request_spec *q,uint32_t n,aios_request *out) {
    aios_task t[AIOS_POOL_GROUP];aios_task_id id[AIOS_POOL_GROUP];uint32_t at[AIOS_POOL_GROUP];
    int rc=lock(s);if(rc!=AIOS_OK)return rc;
    s->stats.submitted+=n;
    uint32_t got=0;
    if(s->closed)rc=AIOS_REFUSED;
    else if(n>s->config.capacity-s->stats.pending-s->stats.ready)rc=AIOS_BUSY;
    for(;rc==AIOS_OK && got<n;got++) {
        uint32_t i=s->free;
        record *w=&s->records[i];
        s->free=w->next;at[got]=i;
        w->context=q[got].context;w->run=q[got].run;w->user=q[got].user;
        w->flags=q[got].flags;w->max_attempts=q[got].max_attempts;
        w->waits_for=0;w->waiters=NONE;w->early=0;
        atomic_store_explicit(&w->ending,0,memory_order_relaxed);
        memset(&t[got],0,sizeof(t[got]));
        rc=await(s,i,&q[got]);
        t[got].context=w->context;t[got].run=run;t[got].done=done;t[got].user=w;
        t[got].width=q[got].width;
        t[got].flags=w->flags|AIOS_TASK_LATE|(w->waits_for?AIOS_TASK_DEFERRABLE|AIOS_TASK_PARKED:0);
    }
    if(rc==AIOS_OK)rc=aios_pool_submit_tasks(s->pool,t,n,AIOS_TASK_LATE,id);
    if(rc!=AIOS_OK) {
        while(got-->0) {
            for(uint32_t k=0;k<EDGES;k++)unlink(s,at[got]*EDGES+k);
            s->records[at[got]].user=NULL;
            s->records[at[got]].next=s->free;s->free=at[got];
        }
        s->stats.refused+=n;
        return unlock(s,rc);
    }
    for(uint32_t k=0;k<n;k++) {
        record *w=&s->records[at[k]];
        w->task=id[k];w->state=PENDING;w->serial=++s->next_serial;
        w->before=w->after=NONE;
        if(w->flags&AIOS_TASK_ORDERED) {
            uint32_t *last=&s->last[w->context.slot];
            w->before=*last;
            if(*last!=NONE)s->records[*last].after=at[k];
            *last=at[k];
        }
        s->stats.waiting+=w->waits_for!=0;
        out[k]=(aios_request){s->id,w->serial,at[k],0};
    }
    s->stats.accepted+=n;s->stats.pending+=n;
    if(s->stats.pending>s->stats.peak_pending)s->stats.peak_pending=s->stats.pending;
    return unlock(s,AIOS_OK);
}
int aios_async_submit(aios_async *s,const aios_request_spec *q,aios_request *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!s || !q || !out || !valid(q,EDGES))return AIOS_INVALID;
    return submit(s,q,1,out);
}
int aios_async_submit_group(aios_async *s,const aios_request_spec *q,uint32_t n,aios_request *out) {
    if(!n || n>AIOS_POOL_GROUP)return AIOS_INVALID;
    if(out)memset(out,0,n*sizeof(*out));
    if(!s || !q || !out)return AIOS_INVALID;
    for(uint32_t i=0;i<n;i++)if(!valid(&q[i],0))return AIOS_INVALID;
    return submit(s,q,n,out);
}
int aios_async_resume(aios_async *s,aios_request q) {
    int rc=enter(s);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=resolve(s,q,&i);
    if(rc==AIOS_OK) {
        record *w=&s->records[i];
        if(!(w->flags&AIOS_TASK_DEFERRABLE))rc=AIOS_INVALID;
        else if(w->state==READY)rc=AIOS_REFUSED;
        else if(w->waits_for)w->early=1;
        else rc=aios_pool_resume(s->pool,w->task);
        /* The pool is done with it; the completion is on its way. */
        if(rc==AIOS_STALE)rc=AIOS_REFUSED;
    }
    return unlock(s,rc);
}
int aios_async_cancel(aios_async *s,aios_request q) {
    int rc=enter(s);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;aios_task_id task;memset(&task,0,sizeof(task));
    rc=resolve(s,q,&i);
    if(rc==AIOS_OK) {
        if(s->records[i].state==READY)rc=AIOS_REFUSED;
        else task=s->records[i].task;
    }
    rc=unlock(s,rc);if(rc!=AIOS_OK)return rc;
    rc=aios_pool_cancel(s->pool,task);         /* completes it on this thread */
    return rc==AIOS_STALE?AIOS_REFUSED:rc;
}

/* Of context d, or of anybody. */
static int concerns(const record *q,const aios_drone *d) {
    return q->state!=FREE && (!d || (q->context.slot==d->slot && q->context.generation==d->generation &&
        q->context.registry_id==d->registry_id));
}
/* The lock is held, and released around each cancellation. The end of one request can be
   what another one waits for, so all are marked before the first one ends. */
static int cancel_all(aios_async *s,const aios_drone *d) {
    for(uint32_t i=0;i<s->config.capacity;i++)
        if(concerns(&s->records[i],d))atomic_store_explicit(&s->records[i].ending,1,memory_order_relaxed);
    for(uint32_t i=0;i<s->config.capacity;i++) {
        if(s->records[i].state!=PENDING || !concerns(&s->records[i],d))continue;
        aios_task_id task=s->records[i].task;
        int rc=unlock(s,AIOS_OK);if(rc!=AIOS_OK)return rc;
        rc=aios_pool_cancel(s->pool,task);
        if(rc==AIOS_INTERNAL)return rc;
        rc=lock(s);if(rc!=AIOS_OK)return rc;
    }
    return AIOS_OK;
}
int aios_async_end_context(aios_async *s,aios_drone d,aios_pool_close_mode mode,uint32_t *left) {
    if(left)*left=0;
    if(mode!=AIOS_POOL_DRAIN && mode!=AIOS_POOL_CANCEL)return AIOS_INVALID;
    int rc=enter(s);if(rc!=AIOS_OK)return rc;
    if(mode==AIOS_POOL_CANCEL){rc=cancel_all(s,&d);if(rc!=AIOS_OK)return rc;}
    uint32_t n=0;
    for(uint32_t i=0;i<s->config.capacity;i++)n+=concerns(&s->records[i],&d)!=0;
    if(left)*left=n;
    return unlock(s,n?AIOS_BUSY:AIOS_OK);
}

/* --- taking ---------------------------------------------------------------- */
typedef struct {uint64_t timeout,start,left;int timed,looked;} deadline;
static int begin(aios_async *s,uint64_t timeout,deadline *d) {
    *d=(deadline){timeout,0,timeout,timeout && timeout!=AIOS_WAIT_FOREVER,0};
    return d->timed && s->platform.monotonic_ns(s->platform.context,&d->start)!=0?AIOS_INTERNAL:AIOS_OK;
}
/* The lock is held. AIOS_OK: look again. */
static int pause(aios_async *s,uint32_t *count,deadline *d) {
    if(!d->left)return AIOS_BUSY;
    int w=0;
    if(s->spin_ns && !s->spinning && !d->looked && aios_looking_due(&s->looking)) {
        /* What is about to arrive need not be slept for, nor wake anybody. */
        unsigned bell=atomic_load_explicit(&s->bell,memory_order_relaxed);
        uint64_t limit=s->spin_ns<d->left?s->spin_ns:d->left;
        s->spinning=1;
        int rc=unlock(s,AIOS_OK);if(rc!=AIOS_OK)return rc;
        int heard=aios_bell_watch(&s->platform,&s->bell,bell,limit);
        rc=lock(s);if(rc!=AIOS_OK)return rc;
        s->spinning=0;d->looked=1;
        aios_looking_done(&s->looking,heard);
    } else {
        (*count)++;
        w=d->timed?s->ops.cond_timedwait(s->ops.context,s->arrived,s->mutex,d->left):
                   s->ops.cond_wait(s->ops.context,s->arrived,s->mutex);
        (*count)--;
    }
    if(w<0 || (w>0 && !d->timed))return AIOS_INTERNAL;
    if(d->timed) {
        uint64_t now;
        if(s->platform.monotonic_ns(s->platform.context,&now)!=0)return AIOS_INTERNAL;
        uint64_t spent=now>d->start?now-d->start:0;
        d->left=w==1 || spent>=d->timeout?0:d->timeout-spent;
    }
    return AIOS_OK;
}
int aios_async_take(aios_async *s,aios_completion *out,uint32_t max,uint64_t timeout,uint32_t *count) {
    if(count)*count=0;
    if(!s || !out || !max || !count)return AIOS_INVALID;
    deadline d;
    int rc=begin(s,timeout,&d);if(rc!=AIOS_OK)return rc;
    rc=lock(s);if(rc!=AIOS_OK)return rc;
    while(s->head==NONE && rc==AIOS_OK)
        rc=s->closed && !s->stats.pending?AIOS_REFUSED:pause(s,&s->takers,&d);
    if(rc==AIOS_OK)while(*count<max && s->head!=NONE)take(s,s->head,&out[(*count)++]);
    return unlock(s,rc);
}
int aios_async_wait(aios_async *s,aios_request q,uint64_t timeout,aios_completion *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!s || !out)return AIOS_INVALID;
    deadline d;
    int rc=begin(s,timeout,&d);if(rc!=AIOS_OK)return rc;
    rc=lock(s);if(rc!=AIOS_OK)return rc;
    for(;;) {
        uint32_t i=0;
        rc=resolve(s,q,&i);
        if(rc==AIOS_OK && s->records[i].state==READY){take(s,i,out);break;}
        if(rc==AIOS_OK)rc=pause(s,&s->watchers,&d);
        if(rc!=AIOS_OK)break;
    }
    return unlock(s,rc);
}
int aios_async_get_stats(aios_async *s,aios_async_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!out)return AIOS_INVALID;
    int rc=enter(s);if(rc!=AIOS_OK)return rc;
    *out=s->stats;out->capacity=s->config.capacity;
    return unlock(s,AIOS_OK);
}

/* --- lifecycle ------------------------------------------------------------- */
static void dispose(aios_async *s) {
    if(s->metadata.serial)(void)aios_ledger_release(s->ledger,&s->metadata);
    if(s->arrived)s->ops.cond_destroy(s->ops.context,s->arrived);
    if(s->mutex)s->platform.mutex_destroy(s->platform.context,s->mutex);
    AIOS_FREE(s->last);AIOS_FREE(s->records);AIOS_FREE(s);
}
int aios_async_create(const aios_thread_ops *ops,const aios_async_config *c,aios_pool *p,aios_async **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!ops || !ops->cond_create || !ops->cond_wait || !ops->cond_timedwait || !ops->cond_signal ||
       !ops->cond_broadcast || !ops->cond_destroy || !c || !c->capacity || c->capacity>MAX_REQUESTS ||
       c->reserved || !p)return AIOS_INVALID;
    aios_authority *a=aios_pool_authority(p);
    aios_async *s=AIOS_CALLOC(1,sizeof(*s));if(!s)return AIOS_NOMEM;
    s->platform=a->platform;s->ops=*ops;s->config=*c;s->pool=p;s->head=s->tail=NONE;
    int rc=AIOS_NOMEM;
    if(!(s->records=AIOS_CALLOC(c->capacity,sizeof(record))))goto fail;
    for(uint32_t i=0;i<c->capacity;i++) {
        record *q=&s->records[i];
        q->owner=s;q->next=i+1;q->waiters=NONE;
        for(uint32_t k=0;k<EDGES;k++)q->edges[k].prerequisite=NONE;
    }
    const uint32_t contexts=aios_pool_contexts(p);
    if(!(s->last=AIOS_CALLOC(contexts,sizeof(*s->last))))goto fail;
    for(uint32_t i=0;i<contexts;i++)s->last[i]=NONE;
    if(a->ledger) {                    /* bound for as long as the pool exists */
        rc=aios_ledger_take(a->ledger,AIOS_MEMORY_RUNTIME_METADATA,
            sizeof(*s)+(uint64_t)c->capacity*sizeof(record)+(uint64_t)contexts*sizeof(*s->last),
            &s->metadata);
        if(rc!=AIOS_OK)goto fail;
        s->ledger=a->ledger;
        (void)aios_ledger_commit(s->ledger,&s->metadata);
    }
    rc=AIOS_INTERNAL;
    if(s->platform.mutex_create(s->platform.context,&s->mutex)!=0){s->mutex=NULL;goto fail;}
    if(ops->cond_create(ops->context,&s->arrived)!=0){s->arrived=NULL;goto fail;}
    s->id=atomic_fetch_add_explicit(&next_async,1,memory_order_relaxed);
    rc=aios_pool_serve(p,1);if(rc!=AIOS_OK)goto fail;
    *out=s;return AIOS_OK;
fail:
    dispose(s);
    return rc;
}
int aios_async_set_spin(aios_async *s,uint64_t max_ns) {
    if(max_ns>AIOS_POOL_SPIN_MAX)return AIOS_INVALID;
    int rc=enter(s);if(rc!=AIOS_OK)return rc;
    s->spin_ns=max_ns;s->looking=(aios_looking){0,0};
    return unlock(s,AIOS_OK);
}
int aios_async_close(aios_async *s,aios_pool_close_mode mode) {
    if(mode!=AIOS_POOL_DRAIN && mode!=AIOS_POOL_CANCEL)return AIOS_INVALID;
    int rc=enter(s);if(rc!=AIOS_OK)return rc;
    s->closed=1;
    (void)s->ops.cond_broadcast(s->ops.context,s->arrived);
    /* Nothing is added any more, so this meets every request. */
    if(mode==AIOS_POOL_CANCEL){rc=cancel_all(s,NULL);if(rc!=AIOS_OK)return rc;}
    return unlock(s,s->stats.pending || s->stats.ready?AIOS_BUSY:AIOS_OK);
}
int aios_async_destroy(aios_async *s) {
    int rc=enter(s);if(rc!=AIOS_OK)return rc;
    if(!s->closed || s->stats.pending || s->stats.ready || s->takers || s->watchers || s->spinning)rc=AIOS_BUSY;
    /* The last completion may have been taken before the call that announced it returned. */
    while(rc==AIOS_OK && s->telling)
        if(s->ops.cond_wait(s->ops.context,s->arrived,s->mutex)!=0)rc=AIOS_INTERNAL;
    rc=unlock(s,rc);
    if(rc!=AIOS_OK)return rc;
    rc=aios_pool_serve(s->pool,0);if(rc!=AIOS_OK)return rc;
    dispose(s);
    return AIOS_OK;
}
