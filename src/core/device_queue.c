/* Queues and operations: who may submit now, and what is held until the device is done. */
#include "device_layer.h"

/* --- lists; the lock is held --------------------------------------------------- */
static void side_add(aios_devices *d,uint32_t *head,uint32_t *end,uint32_t i) {
    aios_ope *o=OPERATION(d,i);
    o->left=end?*end:NONE;o->right=end?NONE:*head;
    if(o->left!=NONE)OPERATION(d,o->left)->right=i;else *head=i;
    if(o->right!=NONE)OPERATION(d,o->right)->left=i;
    if(end)*end=i;
}
static void side_remove(aios_devices *d,uint32_t *head,uint32_t *end,uint32_t i) {
    aios_ope *o=OPERATION(d,i);
    if(o->left!=NONE)OPERATION(d,o->left)->right=o->right;else *head=o->right;
    if(o->right!=NONE)OPERATION(d,o->right)->left=o->left;else if(end)*end=o->left;
}
static void line_add(aios_devices *d,uint32_t *first,uint32_t *last,uint32_t i) {
    aios_ope *o=OPERATION(d,i);
    o->before=*last;o->after=NONE;
    if(*last!=NONE)OPERATION(d,*last)->after=i;else *first=i;
    *last=i;
}
static void line_remove(aios_devices *d,uint32_t *first,uint32_t *last,uint32_t i) {
    aios_ope *o=OPERATION(d,i);
    if(o->before!=NONE)OPERATION(d,o->before)->after=o->after;else *first=o->after;
    if(o->after!=NONE)OPERATION(d,o->after)->before=o->before;else *last=o->before;
}

/* --- places on a queue; the lock is held ---------------------------------------- */
static int entitled(const aios_dev *v,uint64_t now) {
    return v->state==AIOS_DEVICE_AVAILABLE && v->entitlement.permitted && now<v->entitlement.expires_ns;
}
static int room(const aios_devices *d,const aios_que *q,uint64_t bytes,uint64_t now) {
    const aios_dev *v=DEVICE(d,q->device);
    const aios_bod *b=&d->bodies[v->body];
    if(!entitled(v,now) || q->occupied>=q->capacity || b->outstanding>=v->entitlement.operations)return 0;
    /* More than may be in flight altogether goes alone. */
    return !bytes || !b->transfer || (b->transfer<v->entitlement.transfer_bytes &&
        bytes<=v->entitlement.transfer_bytes-b->transfer);
}
static void occupy(aios_devices *d,uint32_t queue,uint64_t bytes) {
    aios_que *q=QUEUE(d,queue);
    aios_dev *v=DEVICE(d,q->device);
    aios_bod *b=&d->bodies[v->body];
    q->occupied++;v->outstanding++;b->outstanding++;v->transfer+=bytes;b->transfer+=bytes;
}
static void vacate(aios_devices *d,uint32_t queue,uint64_t bytes) {
    aios_que *q=QUEUE(d,queue);
    aios_dev *v=DEVICE(d,q->device);
    aios_bod *b=&d->bodies[v->body];
    q->occupied--;v->outstanding--;b->outstanding--;v->transfer-=bytes;b->transfer-=bytes;
}
/* An operation that waits, or whose turn has come but whose task has not, ceases to be. */
static void forget(aios_devices *d,uint32_t i) {
    aios_ope *o=OPERATION(d,i);
    aios_que *q=QUEUE(d,o->queue);
    if(o->state==OP_WAITING) {
        line_remove(d,&q->line,&q->line_end,i);
        q->waiting--;DEVICE(d,o->device)->waiting--;d->stats.waiting--;
    } else {
        side_remove(d,&d->granted,NULL,i);
        vacate(d,o->queue,o->bytes);d->stats.granted--;
    }
    if(d->place_of[o->task.slot]==i)d->place_of[o->task.slot]=NONE;
    aios_table_give(&d->operations,i);
}
static int serve_queue(aios_devices *d,uint32_t queue,uint64_t now) {
    aios_que *q=QUEUE(d,queue);
    while(q->line!=NONE && room(d,q,OPERATION(d,q->line)->bytes,now)) {
        uint32_t i=q->line;
        aios_ope *o=OPERATION(d,i);
        int rc=aios_pool_resume(d->pool,o->task);
        if(rc!=AIOS_OK){forget(d,i);d->stats.forsaken++;continue;}      /* it is over */
        line_remove(d,&q->line,&q->line_end,i);
        q->waiting--;DEVICE(d,o->device)->waiting--;d->stats.waiting--;
        o->state=OP_GRANTED;
        side_add(d,&d->granted,NULL,i);
        occupy(d,queue,o->bytes);
        d->stats.granted++;d->stats.grants++;
        return 1;
    }
    return 0;
}
/* One place at a time to each queue in turn, so that none starves another. */
void aios_devices_serve(aios_devices *d,uint32_t body) {
    if(!d->stats.waiting)return;
    uint64_t now=aios_devices_now(d);
    for(int more=1;more && d->stats.waiting;) {
        more=0;
        for(uint32_t n=0;n<d->queues.capacity;n++) {
            uint32_t at=(d->turn+1+n)%d->queues.capacity;
            const aios_que *q=QUEUE(d,at);
            if(!q->at.used || q->line==NONE || DEVICE(d,q->device)->body!=body)continue;
            if(serve_queue(d,at,now)){d->turn=at;more=1;break;}
        }
    }
}
/* A place is kept for a task that has been told to come. If it is over, or has run and
   wanted something else, the place goes to the next. */
void aios_devices_check_granted(aios_devices *d) {
    for(uint32_t i=d->granted;i!=NONE;) {
        aios_ope *o=OPERATION(d,i);
        uint32_t next=o->right,body=DEVICE(d,o->device)->body;
        aios_task_state state;
        int rc=aios_pool_task_state(d->pool,o->task,&state);
        if(rc!=AIOS_OK || (state!=AIOS_TASK_STATE_READY && state!=AIOS_TASK_STATE_RUNNING)) {
            forget(d,i);d->stats.forsaken++;
            aios_devices_serve(d,body);
        }
        i=next;
    }
}
/* Nothing will be granted here any more: whoever waits is told by its next begin. */
void aios_queue_dismiss(aios_devices *d,uint32_t queue) {
    for(uint32_t i=QUEUE(d,queue)->line;i!=NONE;) {
        aios_ope *o=OPERATION(d,i);
        uint32_t next=o->after;
        (void)aios_pool_resume(d->pool,o->task);
        forget(d,i);
        i=next;
    }
    for(uint32_t i=d->granted;i!=NONE;) {
        uint32_t next=OPERATION(d,i)->right;
        if(OPERATION(d,i)->queue==queue)forget(d,i);
        i=next;
    }
}

/* --- what an operation holds; the lock is held ------------------------------------ */
static int pin_storage(aios_devices *d,aios_ope *o,const aios_que *q,aios_allocation h,uint32_t access,int peer) {
    int rc=FIND(d,h,handles);if(rc!=AIOS_OK)return rc;
    uint32_t i=HANDLE(d,h.slot)->storage;
    aios_sto *s=STORAGE(d,i);
    int write=(access&AIOS_ACCESS_WRITE)!=0;
    if(DEVICE(d,s->device)->state==AIOS_DEVICE_GONE)return AIOS_LOST;
    if(s->device!=q->device && !peer)return AIOS_INVALID;
    if(s->queue.generation && (s->queue.slot!=o->queue || s->queue.generation!=q->at.generation))return AIOS_REFUSED;
    if(write && s->handles>1)return AIOS_REFUSED;          /* shared: nobody writes */
    for(uint32_t k=0;k<o->pins;k++)if(o->pin[k].storage==i) {
        if(write && !o->pin[k].write){o->pin[k].write=1;s->writers++;}
        return AIOS_OK;
    }
    if(!s->pins++) {
        aios_dom *m=DOMAIN(d,s->domain);
        m->now.in_flight_bytes+=s->bytes;
        if(s->purpose==AIOS_ALLOCATION_SCRATCH)m->now.reclaimable_bytes-=s->bytes;
    }
    s->writers+=(uint32_t)write;
    o->pin[o->pins].storage=i;o->pin[o->pins++].write=(uint32_t)write;
    return AIOS_OK;
}
static void unpin(aios_devices *d,aios_ope *o) {
    while(o->pins){o->pins--;aios_storage_unpin(d,o->pin[o->pins].storage,(int)o->pin[o->pins].write);}
    while(o->references)(void)aios_reference_unpin(d->directory,o->reference[--o->references]);
    while(o->blocks)(void)aios_memory_unpin(d->memory,o->block[--o->blocks]);
    if(o->context.generation){aios_registry_unpin(d->registry,o->context);o->context=(aios_drone){0};}
}
static int pin(aios_devices *d,aios_ope *o,const aios_operation_spec *s,const aios_allocation_use *ends,uint32_t n,
               int peer) {
    const aios_que *q=QUEUE(d,o->queue);
    int rc=AIOS_OK;
    if(s->context.generation) {
        rc=d->registry?aios_registry_pin(d->registry,s->context):AIOS_INVALID;
        if(rc==AIOS_OK)o->context=s->context;
    }
    for(uint32_t k=0;rc==AIOS_OK && k<s->use_count;k++)rc=pin_storage(d,o,q,s->uses[k].allocation,s->uses[k].access,0);
    for(uint32_t k=0;rc==AIOS_OK && k<n;k++)rc=pin_storage(d,o,q,ends[k].allocation,ends[k].access,peer);
    for(uint32_t k=0;rc==AIOS_OK && k<s->reference_count;k++) {
        rc=d->directory?aios_reference_pin(d->directory,s->references[k]):AIOS_INVALID;
        if(rc==AIOS_OK)o->reference[o->references++]=s->references[k];
    }
    for(uint32_t k=0;rc==AIOS_OK && k<s->block_count;k++) {
        rc=d->memory?aios_memory_pin(d->memory,s->blocks[k]):AIOS_INVALID;
        if(rc==AIOS_OK)o->block[o->blocks++]=s->blocks[k];
    }
    if(rc!=AIOS_OK)unpin(d,o);
    return rc;
}

/* --- beginning -------------------------------------------------------------------- */
static int valid_spec(const aios_operation_spec *s) {
    if(!s || s->reserved || s->flags&~AIOS_OPERATION_WAIT || (s->flags && !s->lane) ||
       (s->kind!=AIOS_OPERATION_COMPUTE && s->kind!=AIOS_OPERATION_TRANSFER) ||
       s->use_count>AIOS_OPERATION_USES || s->reference_count>AIOS_OPERATION_USES ||
       s->block_count>AIOS_OPERATION_USES || (s->use_count && !s->uses) ||
       (s->reference_count && !s->references) || (s->block_count && !s->blocks))return 0;
    for(uint32_t i=0;i<s->use_count;i++) {
        uint32_t access=s->uses[i].access;
        if(!access || access&~(AIOS_ACCESS_READ|AIOS_ACCESS_WRITE) || s->uses[i].reserved)return 0;
    }
    return 1;
}
/* The lock is held. The control service may be asleep because nothing was going on. */
static void ask_for_evidence(aios_devices *d,aios_dev *v) {
    if(v->asked)return;
    v->asked=1;v->due=0;
    if(aios_authority_lock(d->authority)!=AIOS_OK)return;
    if(d->authority->control)(void)aios_control_poke(d->authority->control);
    (void)aios_authority_unlock(d->authority,AIOS_OK);
}
/* The lock is held. Keeps a place in the line for the task of the lane; at the front for
   one whose turn it was already. */
static int wait_in_line(aios_devices *d,const aios_operation_spec *s,uint32_t queue,int first) {
    uint32_t flags=0;
    int rc=aios_pool_task_flags(d->pool,s->lane->task,&flags);
    if(rc!=AIOS_OK)return rc;
    if(!(flags&AIOS_TASK_DEFERRABLE))return AIOS_INVALID;
    uint32_t i=aios_table_take(&d->operations);
    if(i==NONE)return AIOS_OVERFLOW;
    aios_ope *o=OPERATION(d,i);
    aios_que *q=QUEUE(d,queue);
    o->state=OP_WAITING;o->queue=queue;o->device=q->device;o->bytes=s->transfer_bytes;
    o->task=s->lane->task;
    if(first && q->line!=NONE) {
        o->before=NONE;o->after=q->line;OPERATION(d,q->line)->before=i;q->line=i;
    } else line_add(d,&q->line,&q->line_end,i);
    q->waiting++;DEVICE(d,q->device)->waiting++;
    if(++d->stats.waiting>d->stats.peak_waiting)d->stats.peak_waiting=d->stats.waiting;
    d->stats.waits++;
    d->place_of[s->lane->task.slot]=i;
    /* Somebody may have been granted a place and not come for it. */
    if(d->granted!=NONE)aios_devices_wake(d);
    return AIOS_BUSY;
}
/* ends: memory that is held in addition, on another device too if peer. */
static int begin(aios_devices *d,const aios_operation_spec *s,const aios_allocation_use *ends,uint32_t n,int peer,
                 aios_operation *out) {
    uint64_t now=aios_devices_now(d);
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    uint32_t i=NONE,mine=NONE;
    aios_que *q=NULL;aios_dev *v=NULL;
    int waits=(s->flags&AIOS_OPERATION_WAIT)!=0;
    if(s->lane && !d->pool)rc=AIOS_INVALID;
    if(rc==AIOS_OK)rc=FIND(d,s->queue,queues);
    if(rc==AIOS_OK) {
        q=QUEUE(d,s->queue.slot);v=DEVICE(d,q->device);
        if(v->state==AIOS_DEVICE_GONE)rc=AIOS_LOST;
        else if(q->closing)rc=AIOS_REFUSED;
        else if(!(q->kinds&(s->kind==AIOS_OPERATION_COMPUTE?AIOS_QUEUE_COMPUTE:AIOS_QUEUE_TRANSFER)))rc=AIOS_INVALID;
    }
    /* Has this task a place already? One for something else is of no use to it now. */
    if(s->lane && d->pool && s->lane->task.serial && s->lane->task.slot<aios_pool_seats(d->pool))
        mine=d->place_of[s->lane->task.slot];
    if(mine!=NONE && OPERATION(d,mine)->task.pool_id!=s->lane->task.pool_id)mine=NONE;
    if(mine!=NONE) {
        const aios_ope *o=OPERATION(d,mine);
        int fits=rc==AIOS_OK && o->task.serial==s->lane->task.serial && o->queue==s->queue.slot && o->bytes==s->transfer_bytes;
        if(!fits || (o->state==OP_WAITING && !waits)) {
            uint32_t body=DEVICE(d,o->device)->body;
            if(o->state==OP_GRANTED)d->stats.forsaken++;
            forget(d,mine);mine=NONE;
            aios_devices_serve(d,body);
        }
    }
    if(rc==AIOS_OK && mine!=NONE && OPERATION(d,mine)->state==OP_WAITING && !room(d,q,s->transfer_bytes,now))
        return aios_devices_unlock(d,AIOS_BUSY);              /* resumed by somebody else: still its turn to wait */
    if(rc==AIOS_OK && mine!=NONE && OPERATION(d,mine)->state==OP_WAITING) {
        if(q->line!=mine)return aios_devices_unlock(d,AIOS_BUSY);
        forget(d,mine);mine=NONE;                             /* first in the line, and there is room */
    } else if(rc==AIOS_OK && mine==NONE && (q->line!=NONE || !room(d,q,s->transfer_bytes,now))) {
        int allowed=entitled(v,now);
        if(!allowed && now>=v->entitlement.expires_ns)ask_for_evidence(d,v);
        d->stats.refused+=!waits;
        rc=waits?wait_in_line(d,s,s->queue.slot,0):allowed?AIOS_BUSY:AIOS_REFUSED;
        return aios_devices_finish(d,rc);
    }
    if(rc!=AIOS_OK)return aios_devices_finish(d,rc);

    if(mine!=NONE) {                                          /* the place becomes the operation */
        i=mine;
        side_remove(d,&d->granted,NULL,i);d->stats.granted--;
        d->place_of[s->lane->task.slot]=NONE;
        if(!entitled(v,now)) {                                /* granted, and revoked since */
            vacate(d,s->queue.slot,s->transfer_bytes);
            aios_table_give(&d->operations,i);
            if(now>=v->entitlement.expires_ns)ask_for_evidence(d,v);
            return aios_devices_finish(d,waits?wait_in_line(d,s,s->queue.slot,1):AIOS_REFUSED);
        }
    } else {
        i=aios_table_take(&d->operations);
        if(i==NONE)return aios_devices_finish(d,waits?AIOS_OVERFLOW:AIOS_BUSY);
        occupy(d,s->queue.slot,s->transfer_bytes);
    }
    aios_ope *o=OPERATION(d,i);
    o->state=OP_SUBMITTING;o->kind=s->kind;o->device=q->device;o->queue=s->queue.slot;
    o->bytes=s->transfer_bytes;o->begun_ns=now;
    o->deadline=!s->timeout_ns?0:s->timeout_ns<UINT64_MAX-now?now+s->timeout_ns:UINT64_MAX;
    o->done=s->done;o->user=s->user;
    memset(&o->task,0,sizeof(o->task));
    if(s->lane && s->lane->task.serial){o->task=s->lane->task;o->attempt=s->lane->attempt;}
    o->rang=d->adapters[v->adapter].rang;
    rc=pin(d,o,s,ends,n,peer);
    if(rc==AIOS_OK && s->fence.generation) {
        rc=FIND(d,s->fence,fences);
        if(rc==AIOS_OK && (FENCE(d,s->fence.slot)->over || FENCE(d,s->fence.slot)->attached))rc=AIOS_REFUSED;
        if(rc==AIOS_OK){FENCE(d,s->fence.slot)->attached=1;o->fence=s->fence;}
        else unpin(d,o);
    }
    if(rc!=AIOS_OK) {
        vacate(d,s->queue.slot,s->transfer_bytes);
        aios_table_give(&d->operations,i);
        d->stats.refused++;
        aios_devices_serve(d,v->body);
        return aios_devices_finish(d,rc);
    }
    q->begun++;v->count.begun++;d->stats.begun++;d->stats.submitting++;
    *out=NAME(d,aios_operation,i,o);
    return aios_devices_finish(d,AIOS_OK);
}
int aios_operation_begin(aios_devices *d,const aios_operation_spec *s,aios_operation *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out || !valid_spec(s))return AIOS_INVALID;
    return begin(d,s,NULL,0,0,out);
}

/* --- ending ----------------------------------------------------------------------- */
/* Everybody who is told, after the lock has been given up. */
typedef struct {
    void (*done)(void *,const aios_operation_result *);void *user;
    aios_operation_result result;
    aios_task_id task;uint32_t attempt;
} farewell;
static farewell farewell_of(const aios_devices *d,uint32_t i,uint32_t outcome,int32_t code,uint32_t outstanding) {
    const aios_ope *o=OPERATION(d,i);
    farewell f;memset(&f,0,sizeof(f));
    f.done=o->done;f.user=o->user;f.task=o->task;f.attempt=o->attempt;
    f.result.operation=NAME(d,aios_operation,i,o);f.result.context=o->context;
    f.result.outcome=outcome;f.result.code=code;f.result.outstanding=outstanding;
    f.result.begun_ns=o->begun_ns;f.result.submitted_ns=o->submitted_ns;f.result.over_ns=aios_devices_now(d);
    return f;
}
/* The lock is held on entry and not on exit. */
static int part(aios_devices *d,const farewell *f) {
    d->busy++;
    int rc=aios_devices_finish(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    if(f->done)f->done(f->user,&f->result);
    if(f->task.serial)
        (void)aios_pool_finish_run(d->pool,f->task,f->attempt,(aios_task_outcome)f->result.outcome,f->result.code);
    rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_devices_idle(d);
    return aios_devices_unlock(d,AIOS_OK);
}
/* The lock is held. Out of the lists, everything given back, the place to the next. */
static void close_operation(aios_devices *d,uint32_t i) {
    aios_ope *o=OPERATION(d,i);
    uint32_t body=DEVICE(d,o->device)->body;
    unpin(d,o);
    vacate(d,o->queue,o->bytes);
    QUEUE(d,o->queue)->over++;
    aios_table_give(&d->operations,i);
    aios_devices_serve(d,body);
}
static void leave_device(aios_devices *d,uint32_t i) {
    aios_ope *o=OPERATION(d,i);
    aios_que *q=QUEUE(d,o->queue);
    side_remove(d,&d->active,&d->active_end,i);
    line_remove(d,&q->first,&q->last,i);
    d->natives-=(uint32_t)o->has_native;d->timed-=o->deadline!=0;
    d->stats.outstanding--;
}
static void count_end(aios_devices *d,uint32_t device,uint32_t outcome,int32_t code) {
    aios_device_status *c=&DEVICE(d,device)->count;
    if(outcome==AIOS_TASK_COMPLETED){c->completed++;d->stats.completed++;}
    else if(outcome==AIOS_TASK_FAILED && code==AIOS_LOST){c->lost++;d->stats.lost++;}
    else {c->failed++;d->stats.failed++;}
}
int aios_operation_over(aios_devices *d,uint32_t i,uint32_t outcome,int32_t code) {
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_ope *o=OPERATION(d,i);
    int told=o->state==OP_DETACHED;
    farewell f=farewell_of(d,i,outcome,code,0);
    leave_device(d,i);
    count_end(d,o->device,outcome,code);
    aios_fence fence=o->fence;
    close_operation(d,i);
    if(told)return aios_devices_finish(d,AIOS_OK);
    if(fence.generation)aios_fence_end(d,fence.slot,outcome,code);
    return part(d,&f);
}
int aios_operation_detach(aios_devices *d,uint32_t i,uint32_t outcome,int32_t code) {
    aios_ope *o=OPERATION(d,i);
    farewell f=farewell_of(d,i,outcome,code,1);
    o->state=OP_DETACHED;
    if(o->deadline){o->deadline=0;d->timed--;}
    if(outcome==AIOS_TASK_CANCELLED)d->stats.cancelled++;else if(code==AIOS_EXPIRED)d->stats.expired++;
    if(o->fence.generation)aios_fence_end(d,o->fence.slot,outcome,code);
    o->done=NULL;memset(&o->task,0,sizeof(o->task));memset(&o->fence,0,sizeof(o->fence));
    return part(d,&f);
}
static int find(const aios_devices *d,aios_operation h,aios_ope **out) {
    int rc=FIND(d,h,operations);if(rc!=AIOS_OK)return rc;
    *out=OPERATION(d,h.slot);
    return (*out)->state>=OP_SUBMITTING?AIOS_OK:AIOS_STALE;
}
int aios_operation_submitted(aios_devices *d,aios_operation h,const aios_native *fence,int owned) {
    if(!d)return AIOS_INVALID;
    uint64_t now=aios_devices_now(d);
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_ope *o=NULL;
    rc=find(d,h,&o);
    if(rc==AIOS_OK && o->state!=OP_SUBMITTING)rc=AIOS_STALE;
    if(rc==AIOS_OK && fence && !d->adapters[DEVICE(d,o->device)->adapter].ops.fence_query)rc=AIOS_INVALID;
    if(rc==AIOS_OK && fence && o->early)rc=AIOS_INVALID;      /* one or the other says when it is over */
    if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    aios_que *q=QUEUE(d,o->queue);
    aios_dev *v=DEVICE(d,o->device);
    o->state=OP_OUTSTANDING;o->submitted_ns=now?now:1;
    if(fence){o->native=*fence;o->has_native=1;o->owned=owned;d->natives++;}
    side_add(d,&d->active,&d->active_end,h.slot);
    line_add(d,&q->first,&q->last,h.slot);
    d->timed+=o->deadline!=0;
    q->submitted++;v->count.submitted++;d->stats.submitted++;d->stats.submitting--;
    if(++d->stats.outstanding>d->stats.peak_outstanding)d->stats.peak_outstanding=d->stats.outstanding;
    int lost=v->state==AIOS_DEVICE_GONE;
    if(o->early) {
        int32_t code=o->code;
        o->touched=1;
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        return aios_operation_over(d,h.slot,code?AIOS_TASK_FAILED:AIOS_TASK_COMPLETED,code);
    }
    /* The observer has something to watch. One that is told by the driver is not needed yet,
       unless it has been told since this began, there is a time limit, or the device is gone. */
    const aios_ada *a=&d->adapters[v->adapter];
    if((fence && (!a->ops.notify || a->rang!=o->rang)) || o->deadline || o->cancel || lost) {
        d->fresh=1;aios_devices_wake(d);
    }
    if(o->cancel==2)return aios_operation_detach(d,h.slot,AIOS_TASK_CANCELLED,0);
    return aios_devices_finish(d,AIOS_OK);
}
/* silent: neither the fence nor done hears of it. */
static int withdraw(aios_devices *d,aios_operation h,int32_t code,int silent) {
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_ope *o=NULL;
    rc=find(d,h,&o);
    if(rc==AIOS_OK && (o->state!=OP_SUBMITTING || o->early))rc=AIOS_STALE;
    if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    uint32_t outcome=code?AIOS_TASK_FAILED:AIOS_TASK_CANCELLED;
    farewell f=farewell_of(d,h.slot,outcome,code,0);
    aios_fence fence=o->fence;
    memset(&f.task,0,sizeof(f.task));          /* the callback is still there and answers itself */
    d->stats.withdrawn++;d->stats.submitting--;
    close_operation(d,h.slot);
    if(silent) {
        if(fence.generation)FENCE(d,fence.slot)->attached=0;
        return aios_devices_finish(d,AIOS_OK);
    }
    if(fence.generation)aios_fence_end(d,fence.slot,outcome,code);
    return part(d,&f);
}
int aios_operation_withdraw(aios_devices *d,aios_operation h,int32_t code){return d?withdraw(d,h,code,0):AIOS_INVALID;}
int aios_operation_complete(aios_devices *d,aios_operation h,int32_t code) {
    if(!d)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_ope *o=NULL;
    rc=find(d,h,&o);
    if(rc==AIOS_OK && (o->has_native || o->early))rc=o->early?AIOS_STALE:AIOS_INVALID;
    if(rc==AIOS_STALE)d->stats.duplicates++;
    if(rc==AIOS_OK && o->state==OP_SUBMITTING) {              /* quicker than the report of it */
        o->early=1;o->code=code;
        return aios_devices_unlock(d,AIOS_OK);
    }
    if(rc==AIOS_OK && DEVICE(d,o->device)->state==AIOS_DEVICE_GONE)rc=AIOS_STALE;     /* the observer ends it */
    if(rc==AIOS_OK && o->touched)rc=AIOS_STALE;
    if(rc==AIOS_OK)o->touched=1;                              /* ours to end */
    rc=aios_devices_unlock(d,rc);
    return rc==AIOS_OK?aios_operation_over(d,h.slot,code?AIOS_TASK_FAILED:AIOS_TASK_COMPLETED,code):rc;
}
int aios_operation_cancel(aios_devices *d,aios_operation h,int at_once) {
    if(!d)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_ope *o=NULL;
    rc=find(d,h,&o);
    if(rc==AIOS_OK && o->state==OP_DETACHED)rc=AIOS_STALE;
    if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    /* Whoever asks about the native fence also asks for the end of it, so that it is there. */
    if(!o->cancel && o->state==OP_OUTSTANDING && o->has_native){d->fresh=1;aios_devices_wake(d);}
    o->cancel=at_once?2:o->cancel?o->cancel:1;
    if(at_once && o->state==OP_OUTSTANDING && !o->touched)
        return aios_operation_detach(d,h.slot,AIOS_TASK_CANCELLED,0);
    return aios_devices_finish(d,AIOS_BUSY);
}
int aios_operation_describe(aios_devices *d,aios_operation h,aios_operation_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_ope *o=NULL;
    rc=find(d,h,&o);
    if(rc==AIOS_OK) {
        out->queue=NAME(d,aios_queue,o->queue,QUEUE(d,o->queue));
        out->context=o->context;out->kind=o->kind;out->transfer_bytes=o->bytes;
        out->state=o->state==OP_SUBMITTING?AIOS_OPERATION_SUBMITTING:o->state==OP_OUTSTANDING?
            AIOS_OPERATION_OUTSTANDING:AIOS_OPERATION_DETACHED;
        out->begun_ns=o->begun_ns;out->submitted_ns=o->submitted_ns;
    }
    return aios_devices_unlock(d,rc);
}

/* --- transfers --------------------------------------------------------------------- */
/* The lock is held. 1: the memory of a device, 2: of the host; negative: a status. */
static int side_of(const aios_devices *d,const aios_transfer_end *e,uint64_t bytes,uint32_t *device,aios_copy_end *out) {
    memset(out,0,sizeof(*out));
    if(!e->allocation.generation) {
        if(!e->address)return AIOS_INVALID;
        out->host=e->address;out->offset=e->offset;*device=NONE;
        return 2;
    }
    if(e->address)return AIOS_INVALID;
    int rc=FIND(d,e->allocation,handles);if(rc!=AIOS_OK)return rc;
    const aios_sto *s=STORAGE(d,HANDLE(d,e->allocation.slot)->storage);
    if(e->offset>s->bytes || bytes>s->bytes-e->offset)return AIOS_INVALID;
    const aios_dev *v=DEVICE(d,s->device);
    *device=s->device;
    out->memory=s->memory;out->offset=e->offset;out->device=v->index;
    while(v->domain[out->domain]!=s->domain)out->domain++;
    return DOMAIN(d,s->domain)->info.kind==AIOS_DOMAIN_PINNED?2:1;
}
/* Whether two devices reach each other is asked once and remembered. */
static int ask_peer(aios_devices *d,uint32_t from,uint32_t to) {
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_dev *f=DEVICE(d,from);const aios_dev *t=DEVICE(d,to);
    uint32_t generation=f->at.generation,other=t->at.generation,index=f->index,peer=t->index;
    aios_ada *a=&d->adapters[f->adapter];
    if(f->adapter!=t->adapter || !a->ops.peer)return aios_devices_unlock(d,AIOS_REFUSED);
    if(f->peers_asked>>to&1)return aios_devices_unlock(d,f->peers>>to&1?AIOS_OK:AIOS_REFUSED);
    (void)aios_devices_out(d,f->adapter);
    rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    int yes=a->ops.peer(a->ops.context,index,peer)==AIOS_OK;
    rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_devices_back(d,a);
    if(f->at.used && f->at.generation==generation && t->at.used && t->at.generation==other) {
        f->peers_asked|=UINT64_C(1)<<to;
        f->peers=yes?f->peers|UINT64_C(1)<<to:f->peers&~(UINT64_C(1)<<to);
    }
    return aios_devices_unlock(d,yes?AIOS_OK:AIOS_REFUSED);
}
/* The lock is held. Fills in the copies and checks that every one goes where it was said to. */
static int plan(const aios_devices *d,const aios_operation_spec *s,aios_transfer_direction direction,const aios_transfer *t,
                uint32_t n,aios_backend_copy *copy,uint32_t *from,uint32_t *to,uint64_t *bytes) {
    int rc=FIND(d,s->queue,queues);if(rc!=AIOS_OK)return rc;
    const uint32_t here=QUEUE(d,s->queue.slot)->device;
    for(uint32_t k=0;k<n;k++) {
        uint32_t a=NONE,b=NONE;
        if(!t[k].bytes || t[k].bytes>UINT64_MAX-*bytes)return AIOS_INVALID;
        int x=side_of(d,&t[k].from,t[k].bytes,&a,&copy[k].from);if(x<0)return x;
        int y=side_of(d,&t[k].to,t[k].bytes,&b,&copy[k].to);if(y<0)return y;
        copy[k].bytes=t[k].bytes;*bytes+=t[k].bytes;
        int ok=direction==AIOS_TRANSFER_TO_DEVICE?x==2 && y==1 && b==here && (a==NONE || a==here):
            direction==AIOS_TRANSFER_FROM_DEVICE?x==1 && y==2 && a==here && (b==NONE || b==here):
            direction==AIOS_TRANSFER_WITHIN?x==1 && y==1 && a==here && b==here:
            x==1 && y==1 && a!=b && (a==here || b==here);
        if(!ok || (k && direction==AIOS_TRANSFER_BETWEEN_DEVICES && (a!=*from || b!=*to)))return AIOS_INVALID;
        /* Onto itself: the interfaces leave open what comes out. */
        if(!copy[k].from.host && !copy[k].to.host && copy[k].from.device==copy[k].to.device && copy[k].from.domain==copy[k].to.domain &&
           copy[k].from.memory.word[0]==copy[k].to.memory.word[0] && copy[k].from.memory.word[1]==copy[k].to.memory.word[1] &&
           copy[k].from.offset<copy[k].to.offset+copy[k].bytes && copy[k].to.offset<copy[k].from.offset+copy[k].bytes)return AIOS_INVALID;
        *from=a;*to=b;
    }
    return AIOS_OK;
}
int aios_operation_transfer(aios_devices *d,const aios_operation_spec *spec,aios_transfer_direction direction,
                            const aios_transfer *t,uint32_t n,aios_operation *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out || !spec || !t || !n || n>AIOS_TRANSFERS || direction<AIOS_TRANSFER_TO_DEVICE ||
       direction>AIOS_TRANSFER_WITHIN)return AIOS_INVALID;
    aios_operation_spec s=*spec;
    s.kind=AIOS_OPERATION_TRANSFER;s.transfer_bytes=0;
    if(!valid_spec(&s))return AIOS_INVALID;
    aios_backend_copy copy[AIOS_TRANSFERS];
    aios_allocation_use ends[2*AIOS_TRANSFERS];uint32_t held=0,from=NONE,to=NONE;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    rc=plan(d,&s,direction,t,n,copy,&from,&to,&s.transfer_bytes);
    if(rc==AIOS_OK && !d->adapters[DEVICE(d,QUEUE(d,s.queue.slot)->device)->adapter].ops.copy)rc=AIOS_REFUSED;
    rc=aios_devices_unlock(d,rc);if(rc!=AIOS_OK)return rc;
    int peer=direction==AIOS_TRANSFER_BETWEEN_DEVICES;
    if(peer){rc=ask_peer(d,from,to);if(rc!=AIOS_OK)return rc;}
    for(uint32_t k=0;k<n;k++) {
        if(t[k].from.allocation.generation)ends[held++]=(aios_allocation_use){t[k].from.allocation,AIOS_ACCESS_READ,0};
        if(t[k].to.allocation.generation)ends[held++]=(aios_allocation_use){t[k].to.allocation,AIOS_ACCESS_WRITE,0};
    }
    aios_operation h;
    memset(&h,0,sizeof(h));
    rc=begin(d,&s,ends,held,peer,&h);if(rc!=AIOS_OK)return rc;
    /* What the operation holds cannot change any more, so neither can what was planned. */
    rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    const uint32_t device=QUEUE(d,s.queue.slot)->device,index=DEVICE(d,device)->index;
    aios_native queue=QUEUE(d,s.queue.slot)->native,fence={{0,0}};
    aios_ada *a=aios_devices_out(d,DEVICE(d,device)->adapter);
    rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    int submitted=a->ops.copy(a->ops.context,index,queue,copy,n,&fence);
    rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_devices_back(d,a);
    if(submitted==AIOS_LOST)aios_devices_lose(d,device);
    rc=aios_devices_finish(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    if(submitted!=AIOS_OK) {
        rc=withdraw(d,h,submitted,1);
        return rc==AIOS_OK?submitted:rc;
    }
    *out=h;
    return aios_operation_submitted(d,h,&fence,1);
}

/* --- queues --------------------------------------------------------------------------- */
static int make_queue(aios_devices *d,const aios_queue_spec *s,const aios_native *own,aios_queue *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !s || !out || !s->capacity || s->flags&~AIOS_QUEUE_ORDERED || s->reserved)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_dev *v=NULL;uint32_t i=NONE;
    rc=aios_devices_find_device(d,s->device,&v);
    if(rc==AIOS_OK && (v->adapter==NONE || s->engine>=v->info.engines))rc=AIOS_INVALID;
    if(rc==AIOS_OK && v->state==AIOS_DEVICE_GONE)rc=AIOS_LOST;
    if(rc==AIOS_OK && !own && !d->adapters[v->adapter].ops.queue_create)rc=AIOS_REFUSED;
    if(rc==AIOS_OK && (i=aios_table_take(&d->queues))==NONE)rc=AIOS_BUSY;
    if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    aios_que *q=QUEUE(d,i);
    q->device=s->device.slot;q->engine=s->engine;q->capacity=s->capacity;q->flags=s->flags;
    q->kinds=v->info.engine[s->engine].kinds;q->adopted=own!=NULL;
    q->line=q->line_end=q->first=q->last=NONE;
    v->queues++;
    if(own)q->native=*own;
    else {
        q->closing=1;d->new_queues++;                         /* not there yet */
        uint32_t index=v->index;
        aios_ada *a=aios_devices_out(d,v->adapter);
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        aios_native native={{0,0}};
        int made=a->ops.queue_create(a->ops.context,index,s->engine,&native);
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        aios_devices_back(d,a);
        q->native=native;q->closing=0;d->new_queues--;
        if(made!=AIOS_OK) {
            v->queues--;aios_table_give(&d->queues,i);
            if(made==AIOS_LOST)aios_devices_lose(d,s->device.slot);
            return aios_devices_finish(d,made);
        }
    }
    d->stats.queues_created++;
    *out=NAME(d,aios_queue,i,q);
    return aios_devices_finish(d,AIOS_OK);
}
int aios_queue_create(aios_devices *d,const aios_queue_spec *s,aios_queue *out){return make_queue(d,s,NULL,out);}
int aios_queue_adopt(aios_devices *d,const aios_queue_spec *s,aios_native native,aios_queue *out) {
    return make_queue(d,s,&native,out);
}
int aios_queue_destroy(aios_devices *d,aios_queue h) {
    if(!d)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    rc=FIND(d,h,queues);
    if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    aios_que *q=QUEUE(d,h.slot);
    if(q->closing==2)return aios_devices_unlock(d,AIOS_BUSY); /* somebody else is at it */
    q->closing=1;
    aios_queue_dismiss(d,h.slot);
    if(q->occupied)return aios_devices_finish(d,AIOS_BUSY);
    q->closing=2;
    aios_dev *v=DEVICE(d,q->device);
    if(!q->adopted) {
        aios_native native=q->native;
        uint32_t index=v->index;
        aios_ada *a=aios_devices_out(d,v->adapter);
        rc=aios_devices_finish(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        a->ops.queue_destroy(a->ops.context,index,native);
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        aios_devices_back(d,a);
    }
    v->queues--;d->stats.queues_destroyed++;
    aios_table_give(&d->queues,h.slot);
    return aios_devices_finish(d,AIOS_OK);
}
int aios_queue_describe(aios_devices *d,aios_queue h,aios_queue_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    rc=FIND(d,h,queues);
    if(rc==AIOS_OK) {
        const aios_que *q=QUEUE(d,h.slot);
        out->device=NAME(d,aios_device,q->device,DEVICE(d,q->device));out->native=q->native;
        out->engine=q->engine;out->capacity=q->capacity;out->flags=q->flags;out->kinds=q->kinds;
        out->outstanding=q->occupied;out->waiting=q->waiting;
        out->adopted=q->adopted;out->closing=q->closing!=0;out->lost=DEVICE(d,q->device)->state==AIOS_DEVICE_GONE;
        out->begun=q->begun;out->submitted=q->submitted;out->over=q->over;
    }
    return aios_devices_unlock(d,rc);
}
