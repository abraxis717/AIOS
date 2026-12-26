/* Worker pool. The pool lock is a leaf: no other lock, allocation, clock read or
 * callback happens under it. The authority decides whether a run may start;
 * open_lanes only decides whether waking a worker to ask is worthwhile. */
#include "internal.h"
#include <stdatomic.h>
#include <string.h>

#define NONE UINT32_MAX
#define MAX_TASKS (UINT32_C(1)<<24)

typedef struct {uint32_t head,tail;} list;
typedef struct {
    aios_task task;
    uint64_t serial;                /* 0 while free */
    uint64_t order;                 /* position in the ready queue */
    atomic_uint cancel;             /* written under the lock, read by callbacks */
    uint32_t state,attempt,resumed;
    uint32_t ended,outcome;int32_t code;    /* told by aios_pool_finish while it was running */
    uint32_t next,prev;             /* ready queue, or free list */
    uint32_t after,before;          /* ordered tasks of the same context */
} slot;
typedef struct {uint32_t last,unfinished;} stream;    /* one per registry slot */

/* Scratch belongs to an execution lane, not to a context or a worker. Whoever
 * holds the lane's ticket takes the buffer out of its place and puts it back
 * before retiring the ticket; reclamation takes it the same way. So a buffer is
 * with exactly one of them, and the usual case needs no lock.
 *
 * From the heap a buffer is a header followed by the caller-visible block. The
 * header keeps the block on a vector boundary: max_align_t is only 8 bytes on
 * arm64 macOS, less than the allocator provides and vector types need. From an
 * arena the header is separate, and part of the pool's metadata. */
#define SCRATCH_ALIGN 16
typedef struct {void *address;aios_reservation held;aios_block block;} buffer_header;
typedef union buffer {
    buffer_header h;
    max_align_t align;
    unsigned char pad[(sizeof(buffer_header)+SCRATCH_ALIGN-1)/SCRATCH_ALIGN*SCRATCH_ALIGN];
} buffer;
_Static_assert(sizeof(buffer)%SCRATCH_ALIGN==0,"scratch follows the header");
typedef _Atomic(buffer*) place;

struct aios_pool {
    aios_platform platform;
    aios_thread_ops ops;
    aios_pool_config config;
    aios_authority *authority;
    aios_registry *registry;
    aios_ledger *ledger;
    aios_memory *memory;            /* scratch comes from its arena, if any */
    aios_reservation metadata;
    void *mutex,*work,*finished;    /* work: workers. finished: waiters */
    _Atomic(aios_pool_lock) take;   /* how the mutex is taken; never NULL */
    slot *slots;stream *streams;void **threads;
    place *scratch;                 /* one per lane; NULL: none, or in use */
    buffer *headers;                /* one per lane, for scratch from an arena */
    unsigned char *leaving;         /* under the lock: being freed by a reclaimer */
    uint32_t lanes;
    uint64_t id,next_serial,next_order;
    list ready;
    atomic_uint more;               /* tasks in ready, as a hint without the lock */
    uint32_t capacity,contexts,free_slot,started;
    uint32_t deferrable;            /* unfinished deferrable tasks */
    uint32_t open_lanes;            /* as of the latest publication */
    uint32_t waiters,task_waiters;  /* all, and those waiting for one task */
    /* epoch counts events that may let a refused claim succeed. stalled: a claim
       was refused and no such event has followed. */
    uint64_t epoch;
    int stalled,cancelling,stopping;
    atomic_int closed;              /* written under the lock */
    /* One worker without work may watch the bell instead of sleeping. */
    uint64_t spin_ns;
    int spinning;
    aios_looking looking;
    atomic_uint bell;
    atomic_uint guests;             /* inside aios_pool_execute */
    uint32_t services;              /* completion services on this pool */
    aios_pool_direct_stats direct;
    aios_pool_external_stats external;
    atomic_int broken;              /* a lock or condition failed; terminal */
    aios_pool_stats stats;
};
static atomic_uint_fast64_t next_pool=1;

static int lock(aios_pool *p) {
    aios_pool_lock take=atomic_load_explicit(&p->take,memory_order_relaxed);
    if(take(p->platform.context,p->mutex)==0)return AIOS_OK;
    atomic_store(&p->broken,1);return AIOS_INTERNAL;
}
static int unlock(aios_pool *p,int rc) {
    if(p->platform.mutex_unlock(p->platform.context,p->mutex)==0)return rc;
    atomic_store(&p->broken,1);return AIOS_INTERNAL;
}
static int enter(aios_pool *p) {
    if(!p)return AIOS_INVALID;
    if(atomic_load(&p->broken))return AIOS_INTERNAL;
    return lock(p);
}

/* --- queues; the lock is held ------------------------------------------- */
static void ready_insert(aios_pool *p,uint32_t i,uint32_t prev,uint32_t next) {
    slot *s=&p->slots[i];
    s->prev=prev;s->next=next;
    if(prev==NONE)p->ready.head=i;else p->slots[prev].next=i;
    if(next==NONE)p->ready.tail=i;else p->slots[next].prev=i;
    s->state=AIOS_TASK_STATE_READY;
    if(++p->stats.ready>p->stats.peak_ready)p->stats.peak_ready=p->stats.ready;
    atomic_store_explicit(&p->more,p->stats.ready,memory_order_relaxed);
}
static void ready_append(aios_pool *p,uint32_t i) {
    p->slots[i].order=++p->next_order;
    ready_insert(p,i,p->ready.tail,NONE);
}
/* Back to its old place after a refused claim. Only tasks claimed at the same
   time by other workers can precede it, so the walk is at most that long. */
static void ready_restore(aios_pool *p,uint32_t i) {
    uint32_t prev=NONE,next=p->ready.head;
    while(next!=NONE && p->slots[next].order<p->slots[i].order){prev=next;next=p->slots[next].next;}
    ready_insert(p,i,prev,next);
}
static void ready_remove(aios_pool *p,uint32_t i) {
    slot *s=&p->slots[i];
    if(s->prev==NONE)p->ready.head=s->next;else p->slots[s->prev].next=s->next;
    if(s->next==NONE)p->ready.tail=s->prev;else p->slots[s->next].prev=s->prev;
    p->stats.ready--;
    atomic_store_explicit(&p->more,p->stats.ready,memory_order_relaxed);
}
static int can_claim(const aios_pool *p) {
    return p->ready.head!=NONE && !p->stalled && !p->cancelling &&
           p->stats.running<p->open_lanes;
}
/* Only asked while there is excess, after a contraction. */
static uint32_t idle_scratch(const aios_pool *p) {
    uint32_t n=0;
    for(uint32_t i=0;i<p->lanes;i++)n+=atomic_load_explicit(&p->scratch[i],memory_order_relaxed)!=NULL;
    return n;
}
static int excess_scratch(const aios_pool *p) {
    return p->stats.scratch_total>p->open_lanes;
}
static void ring(aios_pool *p){atomic_fetch_add_explicit(&p->bell,1,memory_order_release);}
/* One worker is enough: each claim wakes the next while more can be claimed. */
static void wake_worker(aios_pool *p) {
    if((p->spinning || p->stats.workers_parked) &&
       (can_claim(p) || (excess_scratch(p) && idle_scratch(p)))) {
        if(p->spinning)ring(p);
        else (void)p->ops.cond_signal(p->ops.context,p->work);
    }
}
/* First time a task may run: now, or after its first resume. */
static void start(aios_pool *p,uint32_t i) {
    slot *s=&p->slots[i];
    if((s->task.flags&AIOS_TASK_PARKED) && !s->resumed) {
        s->state=AIOS_TASK_STATE_DEFERRED;p->stats.deferred++;
        return;
    }
    if(s->task.flags&AIOS_TASK_PARKED)s->resumed=0;
    ready_append(p,i);
}
/* The task leaves the pool. Its successor in an ordered stream becomes ready. */
static void erase(aios_pool *p,uint32_t i,aios_task_outcome outcome) {
    slot *s=&p->slots[i];
    stream *c=&p->streams[s->task.context.slot];
    if(s->task.flags&AIOS_TASK_ORDERED) {
        if(s->before!=NONE)p->slots[s->before].after=s->after;
        if(s->after!=NONE)p->slots[s->after].before=s->before;
        else c->last=s->before;
        if(s->before==NONE && s->after!=NONE &&
           p->slots[s->after].state==AIOS_TASK_STATE_HELD) {
            p->stats.held--;start(p,s->after);
        }
    }
    c->unfinished--;
    if(s->task.flags&AIOS_TASK_DEFERRABLE)p->deferrable--;
    if(outcome==AIOS_TASK_COMPLETED)p->stats.completed++;
    else if(outcome==AIOS_TASK_FAILED)p->stats.failed++;
    else p->stats.cancelled++;
    p->stats.unfinished--;
    s->serial=0;s->state=0;s->next=p->free_slot;p->free_slot=i;
    if(p->task_waiters || (p->waiters && !p->stats.unfinished))
        (void)p->ops.cond_broadcast(p->ops.context,p->finished);
}

/* --- finishing; the lock is not held ------------------------------------ */
static aios_task_id id_of(const aios_pool *p,uint32_t i,uint64_t serial) {
    return (aios_task_id){p->id,serial,i,0};
}
/* The caller owns the task: it is RUNNING here or FINISHING, so its slot cannot
   change under us. */
static void announce(aios_pool *p,uint32_t i,aios_task_outcome outcome,int code) {
    const slot *s=&p->slots[i];
    if(s->task.done)s->task.done(s->task.user,id_of(p,i,s->serial),outcome,code);
}
/* An AIOS_TASK_LATE task hears of its end after the pool has let go of its slot
   and context, so whoever is told may reuse both at once. */
typedef struct {aios_task_done done;void *user;aios_task_id id;} farewell;
static farewell late(const aios_pool *p,uint32_t i) {
    const slot *s=&p->slots[i];
    farewell f={NULL,NULL,{0,0,0,0}};
    if(s->task.flags&AIOS_TASK_LATE)f=(farewell){s->task.done,s->task.user,id_of(p,i,s->serial)};
    return f;
}
/* Finish a task already marked FINISHING. */
static int finish(aios_pool *p,uint32_t i,aios_task_outcome outcome,int code) {
    farewell f=late(p,i);
    if(!f.done)announce(p,i,outcome,code);
    aios_registry_unpin(p->registry,p->slots[i].task.context);
    int rc=lock(p);if(rc!=AIOS_OK)return rc;
    erase(p,i,outcome);
    wake_worker(p);
    rc=unlock(p,AIOS_OK);
    if(rc==AIOS_OK && f.done)f.done(f.user,f.id,outcome,code);
    return rc;
}
static int finish_cancelled(aios_pool *p,uint32_t i){return finish(p,i,AIOS_TASK_CANCELLED,0);}

/* --- scratch ------------------------------------------------------------ */
static void scratch_free(aios_pool *p,buffer *b) {
    if(p->memory){(void)aios_memory_give(p->memory,b->h.block);return;}
    if(p->ledger)(void)aios_ledger_release(p->ledger,&b->h.held);
    AIOS_FREE(b);
}
static buffer *scratch_new(aios_pool *p,uint32_t lane) {
    if(p->memory) {
        buffer *b=&p->headers[lane];
        return aios_memory_take(p->memory,AIOS_MEMORY_LANE_SCRATCH,p->config.scratch_bytes,0,
            AIOS_TAKE_UNENTITLED|AIOS_TAKE_UNDEFINED,&b->h.block,&b->h.address)==AIOS_OK?b:NULL;
    }
    size_t bytes=sizeof(buffer)+p->config.scratch_bytes;
    aios_reservation held;memset(&held,0,sizeof(held));
    if(p->ledger && aios_ledger_take(p->ledger,AIOS_MEMORY_LANE_SCRATCH,bytes,&held)!=AIOS_OK)
        return NULL;
    buffer *b=AIOS_CALLOC(1,bytes);
    if(!b) {
        if(p->ledger)(void)aios_ledger_rollback(p->ledger,&held);
        return NULL;
    }
    if(p->ledger)(void)aios_ledger_commit(p->ledger,&held);
    b->h.held=held;b->h.address=b+1;
    return b;
}
/* Called by the holder of the lane's ticket. */
static buffer *scratch_get(aios_pool *p,uint32_t lane) {
    buffer *b=atomic_exchange(&p->scratch[lane],NULL);
    if(b)return b;
    /* An arena header may still be with a reclaiming thread: it counts the
       buffer out only when it is done with it. */
    if(lock(p)!=AIOS_OK)return NULL;
    int ours=!p->leaving[lane];
    if(unlock(p,AIOS_OK)!=AIOS_OK)return NULL;
    if(ours)b=scratch_new(p,lane);
    if(lock(p)!=AIOS_OK){if(b)scratch_free(p,b);return NULL;}
    if(b){p->stats.scratch_total++;p->stats.scratch_created++;}
    else p->stats.scratch_failures++;
    (void)unlock(p,AIOS_OK);
    return b;
}
static void scratch_put(aios_pool *p,uint32_t lane,buffer *b){if(b)atomic_store(&p->scratch[lane],b);}
/* Frees idle buffers: all, or those beyond the open lanes. The lock is held on
   entry and exit, and released meanwhile. freed counts them. */
static int scratch_trim(aios_pool *p,int all,uint32_t *freed) {
    *freed=0;
    for(uint32_t lane=p->lanes;lane-->0 && (all || excess_scratch(p));) {
        buffer *b=atomic_exchange(&p->scratch[lane],NULL);
        if(!b)continue;
        p->leaving[lane]=1;
        int rc=unlock(p,AIOS_OK);
        scratch_free(p,b);
        if(rc!=AIOS_OK)return rc;
        rc=lock(p);if(rc!=AIOS_OK)return rc;
        p->leaving[lane]=0;(*freed)++;
        p->stats.scratch_total--;p->stats.scratch_reclaimed++;
        p->epoch++;p->stalled=0;     /* a lane may have been waiting for this */
    }
    return AIOS_OK;
}

/* --- workers ------------------------------------------------------------ */
/* The lock is held. The first ready task is this worker's now. */
static uint32_t claim(aios_pool *p) {
    uint32_t i=p->ready.head;
    ready_remove(p,i);
    p->slots[i].state=AIOS_TASK_STATE_RUNNING;
    if(++p->stats.running>p->stats.peak_running)p->stats.peak_running=p->stats.running;
    wake_worker(p);
    return i;
}
/* The lock is held, and i has just ended on a lane that is still this worker's.
   Is there another task for the lane? Then the pool cannot become idle with i, so
   nobody can take the ticket, still outstanding, for a leak. */
static int can_continue(const aios_pool *p) {
    return p->ready.head!=NONE && !p->cancelling && p->stats.running<=p->open_lanes &&
           !excess_scratch(p);
}
/* Runs the claimed task i, and further ones on the same lane while there are any.
   The lock is held on entry and, on AIOS_OK, on exit. */
static int run_claimed(aios_pool *p,uint32_t i) {
    aios_ticket ticket,last;uint64_t lane_generation;
    uint32_t last_operations=0;
    int follows=0;                   /* last is to be exchanged for a new ticket */
again:;
    slot *s=&p->slots[i];
    uint64_t epoch=p->epoch;
    int rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
follow:;
    buffer *b=NULL;
    int granted=follows?
        aios_authority_exchange(p->authority,&last,last_operations,s->task.width,&ticket,&lane_generation):
        aios_authority_acquire_clocked(p->authority,s->task.width,&ticket,&lane_generation);
    if(granted==AIOS_OK && p->config.scratch_bytes && !(b=scratch_get(p,ticket.reserved))) {
        (void)aios_authority_retire_quiet(p->authority,&ticket,0);
        granted=AIOS_NOMEM;
    }
    if(granted!=AIOS_OK) {
        rc=lock(p);if(rc!=AIOS_OK)return rc;
        p->stats.running--;p->stats.claims_refused++;
        if(follows && granted!=AIOS_REFUSED) {
            p->epoch++;p->stalled=0;                       /* the old lane is free */
        } else if(p->epoch==epoch) {
            /* Wait for a publication or a retirement instead of asking again. */
            p->stalled=1;
            if(granted==AIOS_REFUSED)p->open_lanes=0;      /* expired */
        }
        if(!p->cancelling && !atomic_load(&s->cancel)){ready_restore(p,i);return AIOS_OK;}
        s->state=AIOS_TASK_STATE_FINISHING;
        rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
        rc=finish_cancelled(p,i);if(rc!=AIOS_OK)return rc;
        return lock(p);
    }

    aios_lane_view view;memset(&view,0,sizeof(view));
    view.context=s->task.context;view.task=id_of(p,i,s->serial);
    view.ticket_serial=ticket.serial;view.lane_generation=lane_generation;
    view.lane=ticket.reserved;view.width=ticket.width;view.attempt=++s->attempt;
    if(b){view.scratch=b->h.address;view.scratch_bytes=p->config.scratch_bytes;}
    view.control=&s->cancel;
    int code=s->task.run(s->task.user,&view);

    uint32_t operations=view.operations;
    int violation=operations>ticket.width;
    if(violation)operations=ticket.width;
    if(code>AIOS_TASK_SUBMITTED ||
       (code==AIOS_TASK_SUBMITTED && !(s->task.flags&AIOS_TASK_EXTERNAL)) ||
       (code==AIOS_TASK_DEFER && !(s->task.flags&AIOS_TASK_DEFERRABLE))) {
        code=AIOS_INVALID;violation=1;
    }
    int terminal=code<=AIOS_TASK_DONE;
    aios_task_outcome outcome=code==AIOS_TASK_DONE?AIOS_TASK_COMPLETED:AIOS_TASK_FAILED;
    farewell f=late(p,i);
    if(terminal && !f.done)announce(p,i,outcome,code);     /* still on its lane */
    scratch_put(p,ticket.reserved,b);
    int unpinned=terminal && atomic_load_explicit(&p->more,memory_order_relaxed);
    if(unpinned) {
        aios_registry_unpin(p->registry,s->task.context);
        rc=lock(p);if(rc!=AIOS_OK)return rc;
        if(can_continue(p)) {
            p->stats.running--;p->stats.runs++;p->stats.operations+=operations;
            if(violation)p->stats.contract_violations++;
            erase(p,i,outcome);
            i=claim(p);
            last=ticket;last_operations=operations;follows=1;
            if(!f.done)goto again;
            s=&p->slots[i];epoch=p->epoch;
            rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
            f.done(f.user,f.id,outcome,code);
            goto follow;
        }
        rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
    }
    (void)aios_authority_retire_quiet(p->authority,&ticket,operations);
    if(terminal && !unpinned)aios_registry_unpin(p->registry,s->task.context);

    rc=lock(p);if(rc!=AIOS_OK)return rc;
    p->stats.running--;p->stats.runs++;p->stats.operations+=operations;
    if(violation)p->stats.contract_violations++;
    p->epoch++;p->stalled=0;                               /* a lane is free */
    if(terminal) {
        erase(p,i,outcome);
        if(!f.done)return AIOS_OK;
        /* Nobody is woken for the free lane: this worker is back for it at once,
           and handing it over would cost far more than done does. */
        rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
        f.done(f.user,f.id,outcome,code);
        return lock(p);
    }
    int ended=s->ended;
    s->ended=0;
    if(code==AIOS_TASK_SUBMITTED) {
        /* From here on it is over when the other side says so, cancelled or not. */
        p->external.submitted++;
        if(++p->external.outstanding>p->external.peak)p->external.peak=p->external.outstanding;
        if(!ended){s->state=AIOS_TASK_STATE_SUBMITTED;return AIOS_OK;}
        s->state=AIOS_TASK_STATE_FINISHING;p->external.outstanding--;p->external.finished++;
        rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
        rc=finish(p,i,(aios_task_outcome)s->outcome,s->code);if(rc!=AIOS_OK)return rc;
        return lock(p);
    }
    if(p->cancelling || atomic_load(&s->cancel)) {
        s->state=AIOS_TASK_STATE_FINISHING;
        rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
        rc=finish_cancelled(p,i);if(rc!=AIOS_OK)return rc;
        return lock(p);
    }
    if(code==AIOS_TASK_YIELD){p->stats.yields++;ready_append(p,i);}
    else {
        p->stats.deferrals++;
        if(s->resumed){s->resumed=0;ready_append(p,i);}
        else {s->state=AIOS_TASK_STATE_DEFERRED;p->stats.deferred++;}
    }
    return AIOS_OK;
}
int aios_bell_watch(const aios_platform *p,const atomic_uint *b,unsigned old,uint64_t limit) {
    uint64_t begun,now;int heard=0;
    if(p->monotonic_ns(p->context,&begun)!=0)return 0;
    /* Bounded in looks as well, should the clock stand still. */
    for(uint64_t looks=0;!heard && looks<=limit;looks+=16) {
        for(int i=0;i<16 && !heard;i++)heard=atomic_load_explicit(b,memory_order_acquire)!=old;
        if(p->monotonic_ns(p->context,&now)!=0 || now-begun>=limit)break;
    }
    return heard;
}
int aios_looking_due(aios_looking *l){if(!l->skips)return 1;l->skips--;return 0;}
void aios_looking_done(aios_looking *l,int heard) {
    if(heard)l->misses=0;
    else {if(l->misses<7)l->misses++;l->skips=(1u<<l->misses)-2;}
}
/* The lock is held on entry and exit. */
static int spin(aios_pool *p) {
    unsigned bell=atomic_load_explicit(&p->bell,memory_order_relaxed);
    uint64_t limit=p->spin_ns;
    p->spinning=1;p->direct.spins++;
    int rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
    int heard=aios_bell_watch(&p->platform,&p->bell,bell,limit);
    rc=lock(p);if(rc!=AIOS_OK)return rc;
    p->spinning=0;p->direct.spin_hits+=(uint64_t)heard;
    aios_looking_done(&p->looking,heard);
    return AIOS_OK;
}
static void worker(void *argument) {
    aios_pool *p=argument;
    int spent=1;                          /* has had its spin since the last run */
    if(lock(p)!=AIOS_OK)return;
    for(;;) {
        if(excess_scratch(p)) {
            uint32_t freed;
            if(scratch_trim(p,0,&freed)!=AIOS_OK)return;
            if(freed)continue;       /* the rest is in use: its lanes come here later */
        }
        if(can_claim(p)) {
            if(run_claimed(p,claim(p))!=AIOS_OK)return;
            spent=0;
        } else if(p->stopping)break;
        else if(p->spin_ns && !spent && !p->spinning && p->open_lanes && !p->stalled) {
            spent=1;
            if(aios_looking_due(&p->looking) && spin(p)!=AIOS_OK)return;
        } else {
            p->stats.workers_parked++;
            int rc=p->ops.cond_wait(p->ops.context,p->work,p->mutex);
            p->stats.workers_parked--;p->stats.wakeups++;
            if(rc!=0){atomic_store(&p->broken,1);break;}
        }
    }
    (void)unlock(p,AIOS_OK);
}
void aios_pool_notify_locked(aios_pool *p,uint32_t open_lanes) {
    if(lock(p)!=AIOS_OK)return;
    p->open_lanes=open_lanes;p->epoch++;p->stalled=0;
    if(!open_lanes && p->spinning)ring(p);         /* nothing to look for */
    wake_worker(p);
    (void)unlock(p,AIOS_OK);
}

/* --- lifecycle ---------------------------------------------------------- */
static int valid_ops(const aios_thread_ops *o) {
    return o && o->cond_create && o->cond_wait && o->cond_timedwait && o->cond_signal &&
           o->cond_broadcast && o->cond_destroy && o->thread_create && o->thread_join;
}
static void stop_workers(aios_pool *p,int *rc) {
    if(p->started) {
        if(lock(p)!=AIOS_OK){*rc=AIOS_INTERNAL;return;}
        p->stopping=1;ring(p);
        (void)p->ops.cond_broadcast(p->ops.context,p->work);
        if(unlock(p,AIOS_OK)!=AIOS_OK){*rc=AIOS_INTERNAL;return;}
    }
    while(p->started) {
        if(p->ops.thread_join(p->ops.context,p->threads[p->started-1])!=0){*rc=AIOS_INTERNAL;return;}
        p->started--;
    }
}
static void dispose(aios_pool *p) {
    for(uint32_t i=0;p->scratch && i<p->lanes;i++) {
        buffer *b=atomic_exchange(&p->scratch[i],NULL);
        if(b)scratch_free(p,b);
    }
    if(p->metadata.serial)(void)aios_ledger_release(p->ledger,&p->metadata);
    if(p->finished)p->ops.cond_destroy(p->ops.context,p->finished);
    if(p->work)p->ops.cond_destroy(p->ops.context,p->work);
    if(p->mutex)p->platform.mutex_destroy(p->platform.context,p->mutex);
    AIOS_FREE(p->leaving);AIOS_FREE(p->headers);AIOS_FREE(p->scratch);
    AIOS_FREE(p->threads);AIOS_FREE(p->streams);AIOS_FREE(p->slots);AIOS_FREE(p);
}
/* Ledger and registry stay bound while the pool is attached. */
static int attach(aios_pool *p,aios_authority *a) {
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->closing)rc=AIOS_REFUSED;
    else if(a->pool)rc=AIOS_BUSY;
    else if(a->registry!=p->registry || a->ledger!=p->ledger || a->memory!=p->memory)rc=AIOS_BUSY;
    else {a->pool=p;p->open_lanes=aios_authority_open_lanes_locked(a);}
    int u=aios_authority_unlock(a,rc);
    if(u!=AIOS_OK && rc==AIOS_OK)a->pool=NULL;
    return u;
}
static int detach(aios_pool *p) {
    int rc=aios_authority_lock(p->authority);if(rc!=AIOS_OK)return rc;
    if(p->authority->control)rc=AIOS_BUSY;        /* it would keep using the pool */
    else p->authority->pool=NULL;
    return aios_authority_unlock(p->authority,rc);
}
int aios_pool_create(const aios_thread_ops *ops,const aios_pool_config *c,
                     aios_authority *a,aios_pool **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!valid_ops(ops) || !c || !a || !c->workers || !a->platform.monotonic_ns ||
       c->workers>a->capacity || !(c->queue_capacity || c->deferrable_capacity) ||
       c->queue_capacity>MAX_TASKS || c->deferrable_capacity>MAX_TASKS ||
       c->scratch_bytes>SIZE_MAX-sizeof(buffer))return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    aios_registry *r=a->registry;aios_ledger *l=a->ledger;aios_memory *m=a->memory;
    rc=aios_authority_unlock(a,r?AIOS_OK:AIOS_INVALID);
    if(rc!=AIOS_OK)return rc;

    aios_pool *p=AIOS_CALLOC(1,sizeof(*p));if(!p)return AIOS_NOMEM;
    p->platform=a->platform;p->ops=*ops;p->config=*c;
    atomic_init(&p->take,p->platform.mutex_lock);
    p->authority=a;p->registry=r;
    p->capacity=c->queue_capacity+c->deferrable_capacity;p->contexts=r->capacity;
    p->memory=m;p->lanes=a->capacity;
    p->ready=(list){NONE,NONE};
    rc=AIOS_NOMEM;
    if(!(p->slots=AIOS_CALLOC(p->capacity,sizeof(slot))) ||
       !(p->streams=AIOS_CALLOC(p->contexts,sizeof(stream))) ||
       !(p->threads=AIOS_CALLOC(c->workers,sizeof(void*))) ||
       !(p->scratch=AIOS_CALLOC(p->lanes,sizeof(place))) ||
       !(p->leaving=AIOS_CALLOC(p->lanes,1)) ||
       (m && !(p->headers=AIOS_CALLOC(p->lanes,sizeof(buffer)))))goto fail;
    for(uint32_t i=0;i<p->capacity;i++)p->slots[i].next=i+1;
    for(uint32_t i=0;i<p->contexts;i++)p->streams[i].last=NONE;
    for(uint32_t i=0;i<p->lanes;i++)atomic_init(&p->scratch[i],NULL);
    if(l) {
        rc=aios_ledger_take(l,AIOS_MEMORY_RUNTIME_METADATA,
            sizeof(*p)+(uint64_t)p->capacity*sizeof(slot)+(uint64_t)p->contexts*sizeof(stream)+
            (uint64_t)c->workers*sizeof(void*)+
            (uint64_t)p->lanes*(sizeof(place)+1+(m?sizeof(buffer):0)),&p->metadata);
        if(rc!=AIOS_OK)goto fail;
        p->ledger=l;
        (void)aios_ledger_commit(l,&p->metadata);
    }
    p->id=atomic_fetch_add_explicit(&next_pool,1,memory_order_relaxed);
    rc=AIOS_INTERNAL;
    if(p->platform.mutex_create(p->platform.context,&p->mutex)!=0){p->mutex=NULL;goto fail;}
    if(ops->cond_create(ops->context,&p->work)!=0){p->work=NULL;goto fail;}
    if(ops->cond_create(ops->context,&p->finished)!=0){p->finished=NULL;goto fail;}
    rc=attach(p,a);if(rc!=AIOS_OK)goto fail;
    for(;p->started<c->workers;p->started++) {
        if(ops->thread_create(ops->context,worker,p,&p->threads[p->started])!=0) {
            rc=detach(p);
            if(rc==AIOS_OK)stop_workers(p,&rc);
            if(rc!=AIOS_OK)return rc;    /* still reachable by a worker: keep it */
            rc=AIOS_INTERNAL;goto fail;
        }
    }
    *out=p;return AIOS_OK;
fail:
    dispose(p);
    return rc;
}

/* --- application calls -------------------------------------------------- */
static int valid_task(const aios_task *t,uint32_t extra) {
    return t->run && t->width &&
        !(t->flags&~(AIOS_TASK_ORDERED|AIOS_TASK_DEFERRABLE|AIOS_TASK_PARKED|AIOS_TASK_EXTERNAL|extra)) &&
        (!(t->flags&AIOS_TASK_PARKED) || t->flags&AIOS_TASK_DEFERRABLE);
}
/* The lock is held. Takes the seats of all n tasks, or none. */
static int seat(aios_pool *p,const aios_task *t,uint32_t n) {
    uint32_t taken=0;
    int full=0;
    for(;taken<n && !full;taken++) {
        stream *c=&p->streams[t[taken].context.slot];
        int deferrable=(t[taken].flags&AIOS_TASK_DEFERRABLE)!=0;
        full=(deferrable?p->deferrable>=p->config.deferrable_capacity:
              p->stats.unfinished-p->deferrable>=p->config.queue_capacity) ||
             (p->config.context_capacity && c->unfinished>=p->config.context_capacity);
        if(full)break;
        c->unfinished++;p->stats.unfinished++;p->deferrable+=(uint32_t)deferrable;
    }
    if(!full)return AIOS_OK;
    while(taken-->0) {
        p->streams[t[taken].context.slot].unfinished--;p->stats.unfinished--;
        p->deferrable-=(t[taken].flags&AIOS_TASK_DEFERRABLE)!=0;
    }
    return AIOS_BUSY;
}
/* The lock is held and the task has its seat. */
static aios_task_id enqueue(aios_pool *p,const aios_task *t) {
    uint32_t i=p->free_slot;
    slot *s=&p->slots[i];
    stream *c=&p->streams[t->context.slot];
    p->free_slot=s->next;
    s->task=*t;s->serial=++p->next_serial;s->attempt=0;s->resumed=0;s->ended=0;
    atomic_store(&s->cancel,0);
    s->before=s->after=NONE;
    int held=0;
    if(t->flags&AIOS_TASK_ORDERED) {
        s->before=c->last;
        if(c->last!=NONE){p->slots[c->last].after=i;held=1;}
        c->last=i;
    }
    if(held){s->state=AIOS_TASK_STATE_HELD;p->stats.held++;}
    else start(p,i);
    return id_of(p,i,s->serial);
}
int aios_pool_submit_tasks(aios_pool *p,const aios_task *t,uint32_t n,uint32_t extra,aios_task_id *out) {
    if(!n || n>AIOS_POOL_GROUP)return AIOS_INVALID;
    if(out)memset(out,0,n*sizeof(*out));
    if(!p || !t || !out)return AIOS_INVALID;
    for(uint32_t i=0;i<n;i++)if(!valid_task(&t[i],extra))return AIOS_INVALID;
    if(atomic_load(&p->broken))return AIOS_INTERNAL;
    /* Pinned first, so an accepted task always has a resident context. */
    int refusal=aios_registry_pin_tasks(p->registry,t,n);
    int rc=lock(p);
    if(rc==AIOS_OK) {
        p->stats.submitted+=n;
        rc=refusal!=AIOS_OK?refusal:p->closed?AIOS_REFUSED:seat(p,t,n);
        if(rc!=AIOS_OK)p->stats.refused+=n;
        else {
            for(uint32_t i=0;i<n;i++)out[i]=enqueue(p,&t[i]);
            p->stats.accepted+=n;
            if(p->stats.unfinished>p->stats.peak_unfinished)p->stats.peak_unfinished=p->stats.unfinished;
            wake_worker(p);
        }
        int accepted=rc==AIOS_OK;
        rc=unlock(p,rc);
        if(accepted)return rc;
    }
    if(refusal==AIOS_OK)aios_registry_unpin_tasks(p->registry,t,n);
    return rc;
}
int aios_pool_submit(aios_pool *p,const aios_task *t,aios_task_id *out) {
    return aios_pool_submit_tasks(p,t,1,0,out);
}
int aios_pool_submit_group(aios_pool *p,const aios_task *t,uint32_t n,aios_task_id *out) {
    return aios_pool_submit_tasks(p,t,n,0,out);
}

static int execute(aios_pool *p,const aios_task *t,int *code,uint32_t *operations) {
    if(p->closed)return AIOS_REFUSED;
    int rc=aios_registry_pin(p->registry,t->context);if(rc!=AIOS_OK)return rc;
    aios_ticket ticket;uint64_t lane_generation;buffer *b=NULL;
    rc=aios_authority_acquire_clocked(p->authority,t->width,&ticket,&lane_generation);
    if(rc==AIOS_OK && p->config.scratch_bytes && !(b=scratch_get(p,ticket.reserved)))rc=AIOS_NOMEM;
    else if(rc==AIOS_OK) {
        atomic_uint never;atomic_init(&never,0);
        aios_lane_view view;memset(&view,0,sizeof(view));
        view.context=t->context;view.ticket_serial=ticket.serial;view.lane_generation=lane_generation;
        view.lane=ticket.reserved;view.width=ticket.width;view.attempt=1;view.control=&never;
        if(b){view.scratch=b->h.address;view.scratch_bytes=p->config.scratch_bytes;}
        *code=t->run(t->user,&view);
        if(*code>AIOS_TASK_DONE || view.operations>ticket.width)*code=AIOS_INVALID;
        *operations=view.operations>ticket.width?ticket.width:view.operations;
        scratch_put(p,ticket.reserved,b);
    }
    if(rc==AIOS_OK || rc==AIOS_NOMEM)(void)aios_authority_retire_quiet(p->authority,&ticket,*operations);
    aios_registry_unpin(p->registry,t->context);
    return rc;
}
int aios_pool_execute(aios_pool *p,const aios_task *t,int *code) {
    if(code)*code=0;
    if(!p || !t || !code || !t->run || !t->width || t->flags || t->done)return AIOS_INVALID;
    if(atomic_load(&p->broken))return AIOS_INTERNAL;
    atomic_fetch_add(&p->guests,1);              /* destroy waits for us */
    uint32_t operations=0;
    int rc=execute(p,t,code,&operations);
    int u=lock(p);
    if(u==AIOS_OK) {
        if(rc!=AIOS_OK)p->direct.refused++;
        else if(*code)p->direct.failed++;
        else p->direct.executed++;
        p->direct.operations+=operations;
        p->epoch++;p->stalled=0;                 /* a lane is free */
        wake_worker(p);
        u=unlock(p,AIOS_OK);
    }
    atomic_fetch_sub(&p->guests,1);
    return u==AIOS_OK?rc:u;
}
int aios_pool_set_spin(aios_pool *p,uint64_t max_ns) {
    if(max_ns>AIOS_POOL_SPIN_MAX)return AIOS_INVALID;
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    p->spin_ns=max_ns;p->looking=(aios_looking){0,0};
    return unlock(p,AIOS_OK);
}
int aios_pool_set_lock(aios_pool *p,aios_pool_lock take) {
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    atomic_store_explicit(&p->take,take?take:p->platform.mutex_lock,memory_order_relaxed);
    return unlock(p,AIOS_OK);
}
int aios_pool_get_direct_stats(aios_pool *p,aios_pool_direct_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!out)return AIOS_INVALID;
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    *out=p->direct;
    return unlock(p,AIOS_OK);
}
int aios_pool_get_external_stats(aios_pool *p,aios_pool_external_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!out)return AIOS_INVALID;
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    *out=p->external;
    return unlock(p,AIOS_OK);
}
int aios_pool_serve(aios_pool *p,int attach) {
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    if(attach && p->closed)rc=AIOS_REFUSED;
    else if(attach)p->services++;
    else p->services--;
    return unlock(p,rc);
}
aios_authority *aios_pool_authority(const aios_pool *p){return p->authority;}
uint32_t aios_pool_contexts(const aios_pool *p){return p->contexts;}
uint32_t aios_pool_seats(const aios_pool *p){return p->capacity;}
static int resolve(const aios_pool *p,aios_task_id id,uint32_t *out) {
    if(id.pool_id!=p->id || id.slot>=p->capacity || !id.serial || id.reserved ||
       id.serial>p->next_serial)return AIOS_FOREIGN;
    if(p->slots[id.slot].serial!=id.serial)return AIOS_STALE;
    *out=id.slot;return AIOS_OK;
}
int aios_pool_resume(aios_pool *p,aios_task_id id) {
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    uint32_t i;
    rc=resolve(p,id,&i);
    if(rc==AIOS_OK) {
        slot *s=&p->slots[i];
        if(!(s->task.flags&AIOS_TASK_DEFERRABLE))rc=AIOS_INVALID;
        else if(s->state==AIOS_TASK_STATE_FINISHING)rc=AIOS_BUSY;
        else {
            p->stats.resumes++;
            if(s->state==AIOS_TASK_STATE_DEFERRED) {
                p->stats.deferred--;ready_append(p,i);wake_worker(p);
            } else s->resumed=1;
        }
    }
    return unlock(p,rc);
}
/* The lock is held. Takes a task that is not running out of the queues. */
static void begin_cancel(aios_pool *p,uint32_t i) {
    slot *s=&p->slots[i];
    if(s->state==AIOS_TASK_STATE_READY)ready_remove(p,i);
    else if(s->state==AIOS_TASK_STATE_HELD)p->stats.held--;
    else p->stats.deferred--;
    s->state=AIOS_TASK_STATE_FINISHING;
}
int aios_pool_cancel(aios_pool *p,aios_task_id id) {
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=resolve(p,id,&i);
    if(rc!=AIOS_OK)return unlock(p,rc);
    slot *s=&p->slots[i];
    if(s->state==AIOS_TASK_STATE_RUNNING)atomic_store(&s->cancel,1);
    if(s->state==AIOS_TASK_STATE_RUNNING || s->state==AIOS_TASK_STATE_FINISHING ||
       s->state==AIOS_TASK_STATE_SUBMITTED)return unlock(p,AIOS_BUSY);
    begin_cancel(p,i);
    rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
    return finish_cancelled(p,i);
}
int aios_pool_finish_run(aios_pool *p,aios_task_id id,uint32_t attempt,aios_task_outcome outcome,int code) {
    if((unsigned)outcome>AIOS_TASK_CANCELLED)return AIOS_INVALID;
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=resolve(p,id,&i);
    slot *s=&p->slots[i];
    if(rc==AIOS_OK && !(s->task.flags&AIOS_TASK_EXTERNAL))rc=AIOS_INVALID;
    else if(rc==AIOS_OK && attempt && s->attempt!=attempt)rc=AIOS_STALE;
    else if(rc==AIOS_OK && s->state==AIOS_TASK_STATE_RUNNING && !s->ended) {
        s->ended=1;s->outcome=(uint32_t)outcome;s->code=code;
        return unlock(p,AIOS_OK);
    } else if(rc==AIOS_OK && s->state!=AIOS_TASK_STATE_SUBMITTED)rc=AIOS_BUSY;
    if(rc!=AIOS_OK)return unlock(p,rc);
    s->state=AIOS_TASK_STATE_FINISHING;p->external.outstanding--;p->external.finished++;
    rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
    return finish(p,i,outcome,code);
}
int aios_pool_finish(aios_pool *p,aios_task_id id,aios_task_outcome outcome,int code) {
    return aios_pool_finish_run(p,id,0,outcome,code);
}
int aios_pool_task_flags(aios_pool *p,aios_task_id id,uint32_t *flags) {
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=resolve(p,id,&i);
    if(rc==AIOS_OK)*flags=p->slots[i].task.flags;
    return unlock(p,rc);
}
int aios_lane_cancel_requested(const aios_lane_view *v) {
    return v && v->control && atomic_load((atomic_uint*)v->control)!=0;
}
int aios_pool_task_state(aios_pool *p,aios_task_id id,aios_task_state *out) {
    if(!out)return AIOS_INVALID;
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    uint32_t i;
    rc=resolve(p,id,&i);
    if(rc==AIOS_OK)*out=(aios_task_state)p->slots[i].state;
    return unlock(p,rc);
}
/* id NULL waits for every task. */
static int wait_for(aios_pool *p,const aios_task_id *id,uint64_t timeout) {
    uint64_t start=0,now=0;
    if(!p)return AIOS_INVALID;
    int timed=timeout!=AIOS_WAIT_FOREVER;
    if(timed && p->platform.monotonic_ns(p->platform.context,&start)!=0)return AIOS_INTERNAL;
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    uint64_t left=timeout;
    for(;;) {
        uint32_t i;
        if(id) {
            rc=resolve(p,*id,&i);
            if(rc==AIOS_STALE)rc=AIOS_OK;
            else if(rc==AIOS_OK)rc=AIOS_BUSY;
        } else rc=p->stats.unfinished?AIOS_BUSY:AIOS_OK;
        if(rc!=AIOS_BUSY || !left)break;
        p->waiters++;p->task_waiters+=id!=NULL;
        int w=timed?p->ops.cond_timedwait(p->ops.context,p->finished,p->mutex,left):
                    p->ops.cond_wait(p->ops.context,p->finished,p->mutex);
        p->waiters--;p->task_waiters-=id!=NULL;
        if(w<0 || (w>0 && !timed) || atomic_load(&p->broken)){rc=AIOS_INTERNAL;break;}
        if(!timed)continue;
        if(p->platform.monotonic_ns(p->platform.context,&now)!=0){rc=AIOS_INTERNAL;break;}
        uint64_t spent=now>start?now-start:0;
        left=w==1 || spent>=timeout?0:timeout-spent;
    }
    return unlock(p,rc);
}
int aios_pool_wait(aios_pool *p,aios_task_id id,uint64_t timeout){return wait_for(p,&id,timeout);}
int aios_pool_wait_idle(aios_pool *p,uint64_t timeout){return wait_for(p,NULL,timeout);}

int aios_pool_get_stats(aios_pool *p,aios_pool_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!out)return AIOS_INVALID;
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    *out=p->stats;out->workers=p->config.workers;
    out->scratch_idle=idle_scratch(p);
    return unlock(p,AIOS_OK);
}
int aios_pool_trim(aios_pool *p) {
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    uint32_t freed;
    rc=scratch_trim(p,1,&freed);if(rc!=AIOS_OK)return rc;
    wake_worker(p);                      /* a lane may have found its buffer leaving */
    return unlock(p,AIOS_OK);
}
int aios_pool_close(aios_pool *p,aios_pool_close_mode mode) {
    if(mode!=AIOS_POOL_DRAIN && mode!=AIOS_POOL_CANCEL)return AIOS_INVALID;
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    p->closed=1;
    if(mode==AIOS_POOL_CANCEL) {
        p->cancelling=1;
        /* Nothing is accepted or claimed any more, so one pass sees every task:
           a running one ends as cancelled if it defers or yields. */
        for(uint32_t i=0;i<p->capacity;i++) {
            slot *s=&p->slots[i];
            if(!s->serial || s->state==AIOS_TASK_STATE_FINISHING)continue;
            if(s->state==AIOS_TASK_STATE_RUNNING || s->state==AIOS_TASK_STATE_SUBMITTED) {
                atomic_store(&s->cancel,1);continue;
            }
            begin_cancel(p,i);
            rc=unlock(p,AIOS_OK);if(rc!=AIOS_OK)return rc;
            rc=finish_cancelled(p,i);if(rc!=AIOS_OK)return rc;
            rc=lock(p);if(rc!=AIOS_OK)return rc;
        }
    }
    return unlock(p,p->stats.unfinished?AIOS_BUSY:AIOS_OK);
}
int aios_pool_destroy(aios_pool *p) {
    int rc=enter(p);if(rc!=AIOS_OK)return rc;
    rc=!p->closed || p->stats.unfinished || p->waiters || p->services ||
        atomic_load(&p->guests)?AIOS_BUSY:AIOS_OK;
    rc=unlock(p,rc);if(rc!=AIOS_OK)return rc;
    rc=detach(p);if(rc!=AIOS_OK)return rc;
    stop_workers(p,&rc);if(rc!=AIOS_OK)return rc;
    dispose(p);
    return AIOS_OK;
}
