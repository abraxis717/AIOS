/* Fences, and the observer: one place where all devices are watched, however many
 * operations are outstanding. It sleeps while nothing is, in the driver if one device
 * offers that, and otherwise looks ever less often. */
#include "device_layer.h"

#define BATCH 32
#define NATIVE_WAIT 16

/* --- fences -------------------------------------------------------------------- */
static int enter(aios_devices *d){return d?aios_devices_lock(d):AIOS_INVALID;}
void aios_fence_end(aios_devices *d,uint32_t i,uint32_t outcome,int32_t code) {
    aios_fen *f=FENCE(d,i);
    if(f->over)return;
    f->over=1;f->attached=0;f->result=(aios_fence_result){outcome,code};
    for(uint32_t w=f->waits;w!=NONE;) {
        aios_wai *x=&d->waits[w];
        uint32_t next=x->next;
        (void)aios_pool_resume(d->pool,x->task);       /* or it is over, and does not mind */
        x->next=d->free_wait;d->free_wait=w;
        w=next;
    }
    f->waits=NONE;
    if(d->sleepers)(void)d->ops.cond_broadcast(d->ops.context,d->over);
}
static int make(aios_devices *d,uint32_t *i,aios_fence *out) {
    *i=aios_table_take(&d->fences);
    if(*i==NONE)return AIOS_BUSY;
    aios_fen *f=FENCE(d,*i);
    f->waits=NONE;d->stats.fences_created++;
    *out=NAME(d,aios_fence,*i,f);
    return AIOS_OK;
}
int aios_fence_create(aios_devices *d,aios_fence *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!out)return AIOS_INVALID;
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    uint32_t i;
    return aios_devices_unlock(d,make(d,&i,out));
}
int aios_fence_import(aios_devices *d,aios_device h,aios_native native,int owned,aios_fence *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!out)return AIOS_INVALID;
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    aios_dev *v=NULL;uint32_t i=NONE;
    rc=aios_devices_find_device(d,h,&v);
    if(rc==AIOS_OK && v->adapter==NONE)rc=AIOS_INVALID;
    if(rc==AIOS_OK && v->state==AIOS_DEVICE_GONE)rc=AIOS_LOST;
    if(rc==AIOS_OK && !d->adapters[v->adapter].ops.fence_query)rc=AIOS_REFUSED;
    if(rc==AIOS_OK)rc=make(d,&i,out);
    if(rc==AIOS_OK) {
        aios_fen *f=FENCE(d,i);
        f->attached=1;f->imported=1;f->device=h.slot;f->native=native;f->owned=owned;
        f->left=NONE;f->right=d->imported;
        if(d->imported!=NONE)FENCE(d,d->imported)->left=i;
        d->imported=i;d->natives++;
        d->fresh=1;aios_devices_wake(d);
    }
    return aios_devices_unlock(d,rc);
}
int aios_fence_signal(aios_devices *d,aios_fence h,int32_t code) {
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    rc=FIND(d,h,fences);
    if(rc==AIOS_OK && (FENCE(d,h.slot)->over || FENCE(d,h.slot)->attached))rc=AIOS_REFUSED;
    if(rc==AIOS_OK)aios_fence_end(d,h.slot,code?AIOS_TASK_FAILED:AIOS_TASK_COMPLETED,code);
    return aios_devices_unlock(d,rc);
}
int aios_fence_query(aios_devices *d,aios_fence h,aios_fence_result *out) {
    if(out)memset(out,0,sizeof(*out));
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    rc=FIND(d,h,fences);
    if(rc==AIOS_OK && !FENCE(d,h.slot)->over)rc=AIOS_BUSY;
    if(rc==AIOS_OK && out)*out=FENCE(d,h.slot)->result;
    return aios_devices_unlock(d,rc);
}
int aios_fence_wait(aios_devices *d,aios_fence h,uint64_t timeout,aios_fence_result *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !d->threaded)return AIOS_INVALID;
    int timed=timeout!=AIOS_WAIT_FOREVER;
    uint64_t start=aios_devices_now(d),left=timeout;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    for(;;) {
        rc=FIND(d,h,fences);
        if(rc!=AIOS_OK)break;
        if(FENCE(d,h.slot)->over){if(out)*out=FENCE(d,h.slot)->result;break;}
        rc=AIOS_BUSY;
        if(!left)break;
        d->sleepers++;
        int w=timed?d->ops.cond_timedwait(d->ops.context,d->over,d->mutex,left):
                    d->ops.cond_wait(d->ops.context,d->over,d->mutex);
        d->sleepers--;
        if(w<0 || (w>0 && !timed)){rc=AIOS_INTERNAL;break;}
        if(!timed)continue;
        uint64_t now=aios_devices_now(d),spent=now>start?now-start:0;
        left=w==1 || spent>=timeout?0:timeout-spent;
    }
    return aios_devices_unlock(d,rc);
}
int aios_fence_await(aios_devices *d,aios_fence h,const aios_lane_view *lane) {
    if(!d || !lane || !d->pool)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    uint32_t flags=0;
    rc=FIND(d,h,fences);
    if(rc!=AIOS_OK || FENCE(d,h.slot)->over)return aios_devices_unlock(d,rc);
    rc=aios_pool_task_flags(d->pool,lane->task,&flags);
    if(rc==AIOS_OK && !(flags&AIOS_TASK_DEFERRABLE))rc=AIOS_INVALID;
    if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    aios_fen *f=FENCE(d,h.slot);
    uint32_t w=f->waits;
    while(w!=NONE && (d->waits[w].task.slot!=lane->task.slot || d->waits[w].task.serial!=lane->task.serial))w=d->waits[w].next;
    if(w==NONE) {
        w=d->free_wait;
        if(w==NONE)return aios_devices_unlock(d,AIOS_OVERFLOW);
        d->free_wait=d->waits[w].next;
        d->waits[w]=(aios_wai){lane->task,f->waits};f->waits=w;
    }
    return aios_devices_unlock(d,AIOS_BUSY);
}
int aios_fence_release(aios_devices *d,aios_fence h) {
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    rc=FIND(d,h,fences);
    if(rc==AIOS_OK && (FENCE(d,h.slot)->imported ||
       (!FENCE(d,h.slot)->over && (FENCE(d,h.slot)->attached || FENCE(d,h.slot)->waits!=NONE))))rc=AIOS_BUSY;
    if(rc==AIOS_OK) {
        aios_table_give(&d->fences,h.slot);d->stats.fences_released++;
        if(d->sleepers)(void)d->ops.cond_broadcast(d->ops.context,d->over);
    }
    return aios_devices_unlock(d,rc);
}

/* --- looking at what is outstanding ---------------------------------------------- */
typedef struct {
    uint32_t i;int imported;
    uint32_t device,index;aios_ada *adapter;
    aios_native fence,queue;
    int lost,native,owned,cancel,answer;
} candidate;
static int head_of_queue(const aios_devices *d,const aios_ope *o) {
    return !(QUEUE(d,o->queue)->flags&AIOS_QUEUE_ORDERED) || o->before==NONE;
}
/* The lock is held. What has not been asked about in this round, and what cannot be asked
   any more because its device is gone. */
static uint32_t gather(aios_devices *d,candidate *c) {
    uint32_t n=0;
    for(uint32_t i=d->active;i!=NONE && n<BATCH;i=OPERATION(d,i)->right) {
        aios_ope *o=OPERATION(d,i);
        const aios_dev *v=DEVICE(d,o->device);
        int lost=v->state==AIOS_DEVICE_GONE,cancel=o->cancel && !o->cancelled && o->has_native;
        if(o->touched || o->asked==d->round || !(lost || cancel || (o->has_native && head_of_queue(d,o))))continue;
        o->asked=d->round;
        if(cancel)o->cancelled=1;
        c[n++]=(candidate){i,0,o->device,v->index,aios_devices_out(d,v->adapter),o->native,
            QUEUE(d,o->queue)->native,lost,o->has_native,o->owned,cancel && !lost,AIOS_BUSY};
    }
    for(uint32_t i=d->imported;i!=NONE && n<BATCH;i=FENCE(d,i)->right) {
        aios_fen *f=FENCE(d,i);
        const aios_dev *v=DEVICE(d,f->device);
        if(f->asked==d->round)continue;
        f->asked=d->round;
        c[n++]=(candidate){i,1,f->device,v->index,aios_devices_out(d,v->adapter),f->native,{{0,0}},
            v->state==AIOS_DEVICE_GONE,1,f->owned,0,AIOS_BUSY};
    }
    d->stats.queries+=n;
    return n;
}
static void ask(candidate *c) {
    const aios_backend *b=&c->adapter->ops;
    if(c->cancel && b->cancel)(void)b->cancel(b->context,c->index,c->queue,c->fence);
    /* A device may be given up while it still works, by a report or a measurement. Only the
       adapter knows whether what it uses can be touched again. */
    c->answer=c->native?b->fence_query(b->context,c->index,c->fence):AIOS_LOST;
    if(c->lost && c->answer!=AIOS_BUSY)c->answer=AIOS_LOST;
    if(c->answer!=AIOS_BUSY && c->native && c->owned && b->fence_free)b->fence_free(b->context,c->index,c->fence);
}
/* The device is lost, but not done: whoever waits hears of it now, and nothing is given back. */
static int give_up(aios_devices *d,uint32_t i,int imported,uint32_t *told) {
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    if(imported){*told+=!FENCE(d,i)->over;aios_fence_end(d,i,AIOS_TASK_FAILED,AIOS_LOST);}
    else if(OPERATION(d,i)->state==OP_OUTSTANDING && !OPERATION(d,i)->touched) {
        (*told)++;
        return aios_operation_detach(d,i,AIOS_TASK_FAILED,AIOS_LOST);
    }
    return aios_devices_finish(d,AIOS_OK);
}
static int imported_over(aios_devices *d,uint32_t i,uint32_t outcome,int32_t code) {
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_fen *f=FENCE(d,i);
    f->imported=0;
    if(f->left!=NONE)FENCE(d,f->left)->right=f->right;else d->imported=f->right;
    if(f->right!=NONE)FENCE(d,f->right)->left=f->left;
    d->natives--;
    aios_fence_end(d,i,outcome,code);
    return aios_devices_finish(d,AIOS_OK);
}
/* The lock is held on entry and on exit. Tells the end of what has run out of time. */
static int expire(aios_devices *d,uint32_t *over) {
    uint64_t now=aios_devices_now(d);
    for(uint32_t i=d->active;d->timed && i!=NONE;) {
        const aios_ope *o=OPERATION(d,i);
        if(!o->deadline || o->state!=OP_OUTSTANDING || o->touched || now<o->deadline){i=o->right;continue;}
        int rc=aios_operation_detach(d,i,AIOS_TASK_FAILED,AIOS_EXPIRED);if(rc!=AIOS_OK)return rc;
        (*over)++;
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        i=d->active;
    }
    return AIOS_OK;
}
/* The same. Only one thread is ever here. */
static int look(aios_devices *d,uint32_t *over) {
    d->round++;d->stats.rounds++;
    int rc=expire(d,over);if(rc!=AIOS_OK)return rc;
    aios_devices_check_granted(d);
    for(;;) {
        candidate c[BATCH];
        uint32_t n=gather(d,c);
        if(!n)return AIOS_OK;
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        for(uint32_t k=0;k<n;k++)ask(&c[k]);
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        for(uint32_t k=0;k<n;k++) {
            aios_devices_back(d,c[k].adapter);
            if(c[k].answer==AIOS_LOST)aios_devices_lose(d,c[k].device);
        }
        rc=aios_devices_finish(d,AIOS_OK);
        for(uint32_t k=0;k<n && rc==AIOS_OK;k++) {
            if(c[k].answer==AIOS_BUSY) {
                if(c[k].lost)rc=give_up(d,c[k].i,c[k].imported,over);
                continue;
            }
            uint32_t outcome=c[k].answer==AIOS_OK?AIOS_TASK_COMPLETED:c[k].answer==AIOS_REFUSED?AIOS_TASK_CANCELLED:AIOS_TASK_FAILED;
            int32_t code=outcome==AIOS_TASK_FAILED?c[k].answer:0;
            rc=c[k].imported?imported_over(d,c[k].i,outcome,code):aios_operation_over(d,c[k].i,outcome,code);
            (*over)++;
        }
        if(rc==AIOS_OK)rc=aios_devices_lock(d);
        if(rc!=AIOS_OK)return rc;
    }
}
int aios_devices_step(aios_devices *d,uint32_t *over) {
    uint32_t n=0;
    if(over)*over=0;
    if(!d || d->threaded)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    if(d->stepping)return aios_devices_unlock(d,AIOS_BUSY);
    d->stepping=1;
    /* A second time if the first has found out that a device is gone: that ends the rest. */
    for(int pass=0;pass<2 && (!pass || d->again);pass++) {
        d->again=d->fresh=0;
        rc=look(d,&n);if(rc!=AIOS_OK)return rc;
    }
    d->stepping=0;
    rc=aios_devices_finish(d,AIOS_OK);
    if(over)*over=n;
    return rc;
}

/* --- the thread -------------------------------------------------------------------- */
/* The lock is held. Whether everything that must be asked about is on one device. */
typedef struct {
    int polled,told,several;               /* fences to ask about, fences the driver tells of */
    uint32_t device,n;aios_native fence[NATIVE_WAIT];
    uint64_t deadline;
} outlook;
static void consider(const aios_devices *d,outlook *w,uint32_t device,aios_native fence) {
    if(d->adapters[DEVICE(d,device)->adapter].ops.notify){w->told=1;return;}
    if(w->polled && w->device!=device)w->several=1;
    w->polled=1;w->device=device;
    if(w->n<NATIVE_WAIT)w->fence[w->n++]=fence;
}
static outlook survey(const aios_devices *d) {
    outlook w;memset(&w,0,sizeof(w));w.deadline=UINT64_MAX;
    for(uint32_t i=d->active;i!=NONE;i=OPERATION(d,i)->right) {
        const aios_ope *o=OPERATION(d,i);
        if(o->deadline && o->state==OP_OUTSTANDING && o->deadline<w.deadline)w.deadline=o->deadline;
        if(o->has_native && head_of_queue(d,o))consider(d,&w,o->device,o->native);
    }
    for(uint32_t i=d->imported;i!=NONE;i=FENCE(d,i)->right)consider(d,&w,FENCE(d,i)->device,FENCE(d,i)->native);
    return w;
}
static uint64_t least(uint64_t a,uint64_t b){return a<b?a:b;}
/* The lock is held on entry and on exit. */
static int rest(aios_devices *d,uint64_t *step) {
    outlook w=survey(d);
    uint64_t now=aios_devices_now(d),most=d->config.poll_max_ns,limit=UINT64_MAX;
    if(w.told)limit=64*most;               /* it calls; this is for a call that was lost */
    if(d->granted!=NONE && d->stats.waiting)limit=least(limit,16*most);
    if(w.deadline!=UINT64_MAX)limit=least(limit,w.deadline>now?w.deadline-now:1);
    aios_ada *a=w.polled?&d->adapters[DEVICE(d,w.device)->adapter]:NULL;
    if(a && !w.several && a->ops.fence_wait && !a->sleepless) {
        uint32_t index=DEVICE(d,w.device)->index;
        uint64_t slice=least(limit,most);
        (void)aios_devices_out(d,DEVICE(d,w.device)->adapter);
        d->stats.sleeps++;
        int rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        int slept=a->ops.fence_wait(a->ops.context,index,w.fence,w.n,slice);
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        if(slept!=AIOS_OK && slept!=AIOS_BUSY)a->sleepless=1;
        aios_devices_back(d,a);
        return AIOS_OK;
    }
    if(w.polled)limit=least(limit,*step);
    d->asleep=1;d->stats.sleeps++;
    int rc=limit==UINT64_MAX?d->ops.cond_wait(d->ops.context,d->wake,d->mutex):
        d->ops.cond_timedwait(d->ops.context,d->wake,d->mutex,limit);
    d->asleep=0;
    if(rc==1 && w.polled && *step<most)*step=least(*step*2,most);
    return rc<0 || (rc && limit==UINT64_MAX)?AIOS_INTERNAL:AIOS_OK;
}
void aios_devices_observer(void *argument) {
    aios_devices *d=argument;
    uint64_t step=d->config.poll_min_ns;
    if(aios_devices_lock(d)!=AIOS_OK)return;
    while(!d->stopping) {
        uint32_t over=0;
        if(d->fresh)step=d->config.poll_min_ns;
        d->fresh=d->again=0;
        if((d->active!=NONE || d->imported!=NONE || d->granted!=NONE) && look(d,&over)!=AIOS_OK)return;
        if(over)step=d->config.poll_min_ns;
        if(d->stopping || d->again)continue;
        if(rest(d,&step)!=AIOS_OK)return;
    }
    (void)aios_devices_unlock(d,AIOS_OK);
}
