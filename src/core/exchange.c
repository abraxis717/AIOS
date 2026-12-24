/* Channels and publications. The exchange's lock guards which ports exist and who
 * owns them, a lock of its own the contents of each port. Order: exchange, port,
 * directory. References move while the port is locked, so a message and what it
 * carries change hands together; they are released, and memory is freed, without
 * any lock. */
#include "internal.h"
#include <stdatomic.h>
#include <string.h>

#ifndef AIOS_EXCHANGE_GENERATION_LIMIT
#define AIOS_EXCHANGE_GENERATION_LIMIT UINT32_MAX
#endif
#ifndef AIOS_EXCHANGE_SEQUENCE_LIMIT
#define AIOS_EXCHANGE_SEQUENCE_LIMIT UINT64_MAX
#endif
#define NONE UINT32_MAX
#define MAX_PORTS 65536u
#define MAX_MESSAGES 65536u
#define ALIGN 16u

/* One message, or one version (sequence and reference only). */
typedef struct {
    uint64_t sequence,tag,expires;
    aios_drone sender;
    aios_reference reference;
    size_t bytes;
} envelope;
typedef struct {
    uint32_t generation,kind;           /* kind 0: free */
    int closed,closing;                 /* closing: its owner is being retired */
    uint32_t telling;                   /* threads inside notify */
    aios_drone owner;
    aios_port_notify notify;void *user;
    envelope *queue;                    /* ring; NULL for a publication */
    envelope versions[AIOS_PUBLICATION_RETAIN_MAX];
    unsigned char *payload;size_t stride;
    aios_block storage;uint64_t storage_bytes;
    uint32_t capacity,head,count,peak,message_bytes,rights;
    uint64_t latest,accepted,delivered,discarded,expired,refused,notifications;
    uint32_t next,prev;                 /* under the exchange's lock: free, or same owner */
} port;
typedef struct {uint32_t first,count;} account;      /* one per registry slot */
struct aios_exchange {
    aios_platform platform;void *mutex;
    aios_authority *authority;aios_registry *registry;aios_memory *memory;aios_directory *directory;
    aios_reservation metadata;
    uint64_t id;
    uint32_t capacity,contexts,free_port;
    port *ports;account *accounts;
    /* One per port, apart from it: they are read without a lock, and never change
       while the exchange exists. */
    void **locks;
    aios_exchange_stats gone;           /* destroyed ports; counts of ports */
};
static atomic_uint_fast64_t next_exchange=1;

static int take_mutex(const aios_exchange *x,void *m) {
    return x->platform.mutex_lock(x->platform.context,m)==0?AIOS_OK:AIOS_INTERNAL;
}
static int drop_mutex(const aios_exchange *x,void *m,int rc) {
    return x->platform.mutex_unlock(x->platform.context,m)==0?rc:AIOS_INTERNAL;
}
static int lock_port(const aios_exchange *x,const port *p){return take_mutex(x,x->locks[p-x->ports]);}
static int unlock_port(const aios_exchange *x,const port *p,int rc){return drop_mutex(x,x->locks[p-x->ports],rc);}
static int same(aios_drone a,aios_drone b) {
    return a.slot==b.slot && a.generation==b.generation && a.registry_id==b.registry_id;
}
static const aios_drone nobody;
static int may_act(const port *p,const aios_drone *who){return !who || same(p->owner,*who);}

/* Locks the port if the handle is good. kind 0: any. */
static int open_port(aios_exchange *x,aios_port id,uint32_t kind,port **out) {
    if(!x)return AIOS_INVALID;
    if(id.exchange_id!=x->id || id.slot>=x->capacity || !id.generation)return AIOS_FOREIGN;
    port *p=&x->ports[id.slot];
    int rc=lock_port(x,p);if(rc!=AIOS_OK)return rc;
    if(id.generation>p->generation)rc=AIOS_FOREIGN;
    else if(!p->kind || id.generation!=p->generation)rc=AIOS_STALE;
    else if(kind && p->kind!=kind)rc=AIOS_FOREIGN;
    else if(p->closing)rc=AIOS_BUSY;
    if(rc!=AIOS_OK)return unlock_port(x,p,rc);
    *out=p;return AIOS_OK;
}
/* Unlocks, and reports events if there are any. */
static int close_port(aios_exchange *x,aios_port id,port *p,int rc,uint32_t events) {
    if(!events || !p->notify)return unlock_port(x,p,rc);
    aios_port_notify notify=p->notify;void *user=p->user;
    p->telling++;p->notifications++;
    int u=unlock_port(x,p,AIOS_OK);if(u!=AIOS_OK)return u;
    notify(user,id,events);
    u=lock_port(x,p);if(u!=AIOS_OK)return u;
    p->telling--;
    return unlock_port(x,p,rc);
}
static envelope *at(port *p,uint32_t i) {
    return &(p->queue?p->queue:p->versions)[(p->head+i)%p->capacity];
}
static void pop(port *p){p->head=(p->head+1)%p->capacity;p->count--;}
static void push(port *p,envelope e) {
    *at(p,p->count)=e;p->latest=e.sequence;p->accepted++;
    if(++p->count>p->peak)p->peak=p->count;
}
/* No lock is held. */
static int let_go(aios_exchange *x,aios_reference r) {
    return r.serial?aios_reference_release(x->directory,NULL,r):AIOS_OK;
}

/* --- creation and destruction ---------------------------------------------- */
/* What to free once no lock is held. */
typedef struct {
    aios_block storage;envelope *queue;
    envelope versions[AIOS_PUBLICATION_RETAIN_MAX];
    uint32_t capacity,head,count;
} remains;
/* The exchange's and the port's lock are held. */
static void erase(aios_exchange *x,uint32_t i,remains *left) {
    port *p=&x->ports[i];
    left->storage=p->storage;left->queue=p->queue;
    memcpy(left->versions,p->versions,sizeof(left->versions));
    left->capacity=p->capacity;left->head=p->head;left->count=p->count;
    p->discarded+=p->count;
    aios_exchange_stats *g=&x->gone;
    if(p->kind==AIOS_PORT_CHANNEL) {
        g->messages_accepted+=p->accepted;g->messages_delivered+=p->delivered;
        g->messages_discarded+=p->discarded;g->messages_expired+=p->expired;
        g->messages_refused+=p->refused;
    } else {
        g->versions_published+=p->accepted;g->versions_discarded+=p->discarded;
        g->versions_read+=p->delivered;
    }
    g->notifications+=p->notifications;g->ports--;g->ports_destroyed++;
    if(p->owner.generation) {
        account *c=&x->accounts[p->owner.slot];
        if(p->prev!=NONE)x->ports[p->prev].next=p->next;else c->first=p->next;
        if(p->next!=NONE)x->ports[p->next].prev=p->prev;
        c->count--;
        aios_registry_unhold(x->registry,p->owner);
    }
    uint32_t generation=p->generation;
    memset(p,0,sizeof(*p));p->generation=generation;
    if(generation<AIOS_EXCHANGE_GENERATION_LIMIT){p->next=x->free_port;x->free_port=i;}
}
static int bury(aios_exchange *x,const remains *left) {
    int rc=AIOS_OK;
    const envelope *e=left->queue?left->queue:left->versions;
    for(uint32_t i=0;i<left->count;i++) {
        int r=let_go(x,e[(left->head+i)%left->capacity].reference);
        if(rc==AIOS_OK)rc=r;
    }
    if(left->storage.serial) {
        int r=aios_memory_give(x->memory,left->storage);
        if(rc==AIOS_OK)rc=r;
    }
    return rc;
}
/* Puts a complete port into a free slot. */
static int install(aios_exchange *x,port fresh,aios_port *out) {
    int rc=take_mutex(x,x->mutex);if(rc!=AIOS_OK)return rc;
    uint32_t i=x->free_port;
    if(i==NONE)rc=AIOS_BUSY;
    else if(fresh.owner.generation)rc=aios_registry_hold(x->registry,fresh.owner);
    if(rc==AIOS_OK) {
        port *p=&x->ports[i];
        /* An old handle may be looking at the slot. */
        rc=lock_port(x,p);
        if(rc!=AIOS_OK){if(fresh.owner.generation)aios_registry_unhold(x->registry,fresh.owner);}
        else {
            x->free_port=p->next;
            fresh.generation=p->generation+1;
            fresh.next=fresh.prev=NONE;
            if(fresh.owner.generation) {
                account *c=&x->accounts[fresh.owner.slot];
                if(c->count++){fresh.next=c->first;x->ports[c->first].prev=i;}
                c->first=i;
            }
            *p=fresh;
            *out=(aios_port){x->id,i,fresh.generation};
            x->gone.ports_created++;
            if(++x->gone.ports>x->gone.peak_ports)x->gone.peak_ports=x->gone.ports;
            rc=unlock_port(x,p,AIOS_OK);
        }
    }
    return drop_mutex(x,x->mutex,rc);
}
int aios_channel_create(aios_exchange *x,const aios_channel_config *c,aios_port *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!x || !c || !out || !c->capacity || c->capacity>MAX_MESSAGES ||
       c->message_bytes>AIOS_MESSAGE_INLINE_MAX)return AIOS_INVALID;
    port p;memset(&p,0,sizeof(p));
    p.kind=AIOS_PORT_CHANNEL;p.owner=c->owner;p.notify=c->notify;p.user=c->user;
    p.capacity=c->capacity;p.message_bytes=c->message_bytes;
    p.stride=((size_t)c->message_bytes+ALIGN-1)/ALIGN*ALIGN;
    size_t head=((size_t)c->capacity*sizeof(envelope)+ALIGN-1)/ALIGN*ALIGN;
    p.storage_bytes=head+c->capacity*p.stride;
    void *at_=NULL;
    int rc=aios_memory_take(x->memory,AIOS_MEMORY_COMMUNICATION,(size_t)p.storage_bytes,0,0,&p.storage,&at_);
    if(rc!=AIOS_OK)return rc;
    p.queue=at_;p.payload=(unsigned char*)at_+head;
    rc=install(x,p,out);
    if(rc!=AIOS_OK)(void)aios_memory_give(x->memory,p.storage);
    return rc;
}
int aios_publication_create(aios_exchange *x,const aios_publication_config *c,aios_port *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!x || !c || !out || !c->retain || c->retain>AIOS_PUBLICATION_RETAIN_MAX ||
       !(c->rights&AIOS_RIGHT_READ) || (c->rights&~(AIOS_RIGHT_READ|AIOS_RIGHT_SHARE)))return AIOS_INVALID;
    port p;memset(&p,0,sizeof(p));
    p.kind=AIOS_PORT_PUBLICATION;p.owner=c->owner;p.notify=c->notify;p.user=c->user;
    p.capacity=c->retain;p.rights=c->rights;
    return install(x,p,out);
}
int aios_port_close(aios_exchange *x,const aios_drone *caller,aios_port id) {
    port *p;
    int rc=open_port(x,id,0,&p);if(rc!=AIOS_OK)return rc;
    if(!may_act(p,caller))return close_port(x,id,p,AIOS_FOREIGN,0);
    int first=!p->closed;
    p->closed=1;
    return close_port(x,id,p,AIOS_OK,first?AIOS_PORT_CLOSED:0);
}
int aios_port_destroy(aios_exchange *x,const aios_drone *caller,aios_port id) {
    if(!x)return AIOS_INVALID;
    remains left;memset(&left,0,sizeof(left));
    int rc=take_mutex(x,x->mutex);if(rc!=AIOS_OK)return rc;
    port *p;
    rc=open_port(x,id,0,&p);
    if(rc==AIOS_OK) {
        if(!may_act(p,caller))rc=AIOS_FOREIGN;
        else if(p->telling)rc=AIOS_BUSY;
        else erase(x,id.slot,&left);
        rc=unlock_port(x,p,rc);
    }
    rc=drop_mutex(x,x->mutex,rc);
    int b=bury(x,&left);
    return rc==AIOS_OK?b:rc;
}

/* --- channels --------------------------------------------------------------- */
/* The port is locked. The head message is too old to be delivered. */
static int outdated(aios_exchange *x,port *p,int *rc) {
    uint64_t now;
    if(!p->count || !at(p,0)->expires)return 0;
    if(!x->platform.monotonic_ns || x->platform.monotonic_ns(x->platform.context,&now)!=0) {
        *rc=AIOS_INTERNAL;return 0;
    }
    return now>at(p,0)->expires;
}
/* Removes it, unlocks, and lets go of what it carried. */
static int expire(aios_exchange *x,port *p) {
    aios_reference r=at(p,0)->reference;
    pop(p);p->expired++;
    int rc=unlock_port(x,p,AIOS_OK);
    return rc==AIOS_OK?let_go(x,r):rc;
}
int aios_channel_send(aios_exchange *x,aios_port id,const aios_drone *sender,
                      const aios_message_spec *m,uint64_t *sequence) {
    if(sequence)*sequence=0;
    if(!x || !m || (m->bytes && !m->data) || m->reserved || (sender && !sender->generation))return AIOS_INVALID;
    /* With a reference the directory checks the sender. */
    if(sender && !m->reference) {
        int rc=aios_registry_check(x->registry,*sender);if(rc!=AIOS_OK)return rc;
    }
    for(;;) {
        port *p;
        int rc=open_port(x,id,AIOS_PORT_CHANNEL,&p);if(rc!=AIOS_OK)return rc;
        envelope e;memset(&e,0,sizeof(e));
        if(p->closed)rc=AIOS_REFUSED;
        else if(m->bytes>p->message_bytes)rc=AIOS_INVALID;
        else if(p->count==p->capacity) {
            if(outdated(x,p,&rc)) {
                rc=expire(x,p);if(rc!=AIOS_OK)return rc;
                continue;
            }
            if(rc==AIOS_OK){rc=AIOS_BUSY;p->refused++;}
        } else if(p->latest==AIOS_EXCHANGE_SEQUENCE_LIMIT)rc=AIOS_OVERFLOW;
        else if(m->reference)
            rc=aios_directory_move(x->directory,sender,*m->reference,NULL,m->rights,1,&e.reference);
        if(rc!=AIOS_OK)return close_port(x,id,p,rc,0);
        e.sequence=p->latest+1;e.tag=m->tag;e.expires=m->expires_ns;
        e.sender=sender?*sender:nobody;e.bytes=m->bytes;
        if(m->bytes)memcpy(p->payload+((p->head+p->count)%p->capacity)*p->stride,m->data,m->bytes);
        push(p,e);
        if(sequence)*sequence=e.sequence;
        return close_port(x,id,p,AIOS_OK,p->count==1?AIOS_PORT_READABLE:0);
    }
}
int aios_channel_receive(aios_exchange *x,aios_port id,const aios_drone *receiver,
                         void *buffer,size_t capacity,aios_message *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!x || !out || (capacity && !buffer) || (receiver && !receiver->generation))return AIOS_INVALID;
    for(;;) {
        port *p;
        int rc=open_port(x,id,AIOS_PORT_CHANNEL,&p);if(rc!=AIOS_OK)return rc;
        if(p->owner.generation || !receiver)rc=may_act(p,receiver)?AIOS_OK:AIOS_FOREIGN;
        else rc=aios_registry_check(x->registry,*receiver);
        if(rc==AIOS_OK && !p->count)rc=p->closed?AIOS_REFUSED:AIOS_BUSY;
        if(rc==AIOS_OK && outdated(x,p,&rc)) {
            rc=expire(x,p);if(rc!=AIOS_OK)return rc;
            continue;
        }
        if(rc!=AIOS_OK)return close_port(x,id,p,rc,0);
        const envelope *e=at(p,0);
        aios_reference r;memset(&r,0,sizeof(r));
        if(e->bytes>capacity){out->bytes=e->bytes;return close_port(x,id,p,AIOS_OVERFLOW,0);}
        if(e->reference.serial) {
            rc=aios_directory_move(x->directory,NULL,e->reference,receiver,e->reference.rights,0,&r);
            if(rc!=AIOS_OK)return close_port(x,id,p,rc,0);
        }
        *out=(aios_message){e->sequence,e->tag,e->sender,e->bytes,r};
        if(e->bytes)memcpy(buffer,p->payload+p->head*p->stride,e->bytes);
        pop(p);p->delivered++;
        return close_port(x,id,p,AIOS_OK,p->count+1==p->capacity && !p->closed?AIOS_PORT_WRITABLE:0);
    }
}

/* --- publications ----------------------------------------------------------- */
int aios_publication_publish(aios_exchange *x,aios_port id,const aios_drone *publisher,
                             aios_reference r,uint64_t *version) {
    if(version)*version=0;
    if(!x || (publisher && !publisher->generation))return AIOS_INVALID;
    port *p;
    int rc=open_port(x,id,AIOS_PORT_PUBLICATION,&p);if(rc!=AIOS_OK)return rc;
    envelope e,old;memset(&e,0,sizeof(e));memset(&old,0,sizeof(old));
    if(!may_act(p,publisher))rc=AIOS_FOREIGN;
    else if(p->closed)rc=AIOS_REFUSED;
    else if(p->latest==AIOS_EXCHANGE_SEQUENCE_LIMIT)rc=AIOS_OVERFLOW;
    else rc=aios_directory_move(x->directory,publisher,r,NULL,r.rights,1,&e.reference);
    if(rc!=AIOS_OK)return close_port(x,id,p,rc,0);
    if(p->count==p->capacity){old=*at(p,0);pop(p);p->discarded++;}
    e.sequence=p->latest+1;
    push(p,e);
    if(version)*version=e.sequence;
    rc=close_port(x,id,p,AIOS_OK,AIOS_PORT_READABLE);
    int b=let_go(x,old.reference);
    return rc==AIOS_OK?b:rc;
}
/* exact 0: the latest, if newer than than. */
static int acquire(aios_exchange *x,aios_port id,const aios_drone *reader,uint64_t than,uint64_t exact,
                   aios_reference *out,uint64_t *version) {
    port *p;
    int rc=open_port(x,id,AIOS_PORT_PUBLICATION,&p);if(rc!=AIOS_OK)return rc;
    uint64_t wanted=exact?exact:p->latest;
    if(exact?exact>p->latest:p->latest<=than)rc=p->closed?AIOS_REFUSED:AIOS_BUSY;
    else if(p->latest-wanted>=p->count)rc=AIOS_STALE;
    else rc=aios_reference_share(x->directory,NULL,
        at(p,p->count-1-(uint32_t)(p->latest-wanted))->reference,reader,p->rights,out);
    if(rc==AIOS_OK){p->delivered++;if(version)*version=wanted;}
    return close_port(x,id,p,rc,0);
}
int aios_publication_acquire(aios_exchange *x,aios_port id,const aios_drone *reader,uint64_t newer_than,
                             aios_reference *out,uint64_t *version) {
    if(out)memset(out,0,sizeof(*out));
    if(version)*version=0;
    if(!x || !out || (reader && !reader->generation))return AIOS_INVALID;
    return acquire(x,id,reader,newer_than,0,out,version);
}
int aios_publication_acquire_version(aios_exchange *x,aios_port id,const aios_drone *reader,
                                     uint64_t version,aios_reference *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!x || !out || !version || (reader && !reader->generation))return AIOS_INVALID;
    return acquire(x,id,reader,0,version,out,NULL);
}

/* --- retirement of a context ------------------------------------------------ */
int aios_exchange_context_close(aios_exchange *x,aios_drone who,int closing) {
    int rc=take_mutex(x,x->mutex);if(rc!=AIOS_OK)return rc;
    const account *c=&x->accounts[who.slot];
    uint32_t i=c->count && same(x->ports[c->first].owner,who)?c->first:NONE,stop=NONE;
    for(uint32_t first=i;i!=stop && rc!=AIOS_INTERNAL;) {
        port *p=&x->ports[i];
        int u=lock_port(x,p);if(u!=AIOS_OK){rc=u;break;}
        int refuse=closing && p->telling;
        if(!refuse)p->closing=closing;
        u=unlock_port(x,p,AIOS_OK);if(u!=AIOS_OK){rc=u;break;}
        if(refuse){rc=AIOS_BUSY;closing=0;stop=i;i=first;}     /* undo those before it */
        else i=p->next;
    }
    return drop_mutex(x,x->mutex,rc);
}
int aios_exchange_context_drop(aios_exchange *x,aios_drone who) {
    for(;;) {
        remains left;memset(&left,0,sizeof(left));
        int rc=take_mutex(x,x->mutex);if(rc!=AIOS_OK)return rc;
        const account *c=&x->accounts[who.slot];
        int more=c->count && same(x->ports[c->first].owner,who);
        if(more) {
            uint32_t i=c->first;
            rc=lock_port(x,&x->ports[i]);
            if(rc==AIOS_OK) {
                erase(x,i,&left);
                rc=unlock_port(x,&x->ports[i],AIOS_OK);
            }
        }
        rc=drop_mutex(x,x->mutex,rc);
        int b=bury(x,&left);
        if(rc!=AIOS_OK || b!=AIOS_OK || !more)return rc==AIOS_OK?b:rc;
    }
}

/* --- observation and lifecycle ----------------------------------------------- */
static void describe(const port *p,aios_port_info *out) {
    *out=(aios_port_info){p->accepted,p->delivered,p->discarded,p->expired,p->refused,p->latest,
        p->storage_bytes,p->owner,p->kind,(uint32_t)p->closed,p->count,p->peak,p->capacity,0};
}
int aios_port_describe(aios_exchange *x,aios_port id,aios_port_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!x || !out)return AIOS_INVALID;
    port *p;
    int rc=open_port(x,id,0,&p);if(rc!=AIOS_OK)return rc;
    describe(p,out);
    return close_port(x,id,p,AIOS_OK,0);
}
int aios_exchange_get_stats(aios_exchange *x,aios_exchange_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!x || !out)return AIOS_INVALID;
    int rc=take_mutex(x,x->mutex);if(rc!=AIOS_OK)return rc;
    aios_exchange_stats s=x->gone;
    for(uint32_t i=0,seen=0;i<x->capacity && seen<x->gone.ports;i++) {
        port *p=&x->ports[i];
        rc=lock_port(x,p);if(rc!=AIOS_OK)break;
        aios_port_info v;describe(p,&v);
        s.notifications+=p->notifications;
        rc=unlock_port(x,p,AIOS_OK);if(rc!=AIOS_OK)break;
        seen+=v.kind!=0;s.storage_bytes+=v.storage_bytes;
        if(v.kind==AIOS_PORT_CHANNEL) {
            s.messages_accepted+=v.accepted;s.messages_delivered+=v.delivered;
            s.messages_discarded+=v.discarded;s.messages_expired+=v.expired;
            s.messages_refused+=v.refused;s.messages_queued+=v.queued;
        } else {
            s.versions_published+=v.accepted;s.versions_discarded+=v.discarded;
            s.versions_read+=v.delivered;s.versions_retained+=v.queued;
        }
    }
    if(rc==AIOS_OK)*out=s;
    return drop_mutex(x,x->mutex,rc);
}
static void dispose(aios_exchange *x) {
    if(x->metadata.serial)(void)aios_ledger_release(aios_memory_ledger(x->memory),&x->metadata);
    for(uint32_t i=0;x->locks && i<x->capacity;i++)
        if(x->locks[i])x->platform.mutex_destroy(x->platform.context,x->locks[i]);
    if(x->mutex)x->platform.mutex_destroy(x->platform.context,x->mutex);
    AIOS_FREE(x->locks);AIOS_FREE(x->accounts);AIOS_FREE(x->ports);AIOS_FREE(x);
}
int aios_exchange_create(aios_directory *d,const aios_exchange_config *c,aios_exchange **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!d || !c || !c->ports || c->ports>MAX_PORTS || c->reserved)return AIOS_INVALID;
    aios_memory *m=aios_directory_memory(d);
    aios_authority *a=aios_memory_authority(m);
    aios_exchange *x=AIOS_CALLOC(1,sizeof(*x));if(!x)return AIOS_NOMEM;
    x->platform=a->platform;x->authority=a;x->registry=a->registry;x->memory=m;x->directory=d;
    x->capacity=c->ports;x->contexts=a->registry->capacity;
    int rc=AIOS_NOMEM;
    if(!(x->ports=AIOS_CALLOC(c->ports,sizeof(port))) ||
       !(x->accounts=AIOS_CALLOC(x->contexts,sizeof(account))) ||
       !(x->locks=AIOS_CALLOC(c->ports,sizeof(void*))))goto fail;
    rc=aios_ledger_take(aios_memory_ledger(m),AIOS_MEMORY_RUNTIME_METADATA,
        sizeof(*x)+(uint64_t)c->ports*(sizeof(port)+sizeof(void*))+(uint64_t)x->contexts*sizeof(account),&x->metadata);
    if(rc!=AIOS_OK)goto fail;
    (void)aios_ledger_commit(aios_memory_ledger(m),&x->metadata);
    rc=AIOS_INTERNAL;
    if(x->platform.mutex_create(x->platform.context,&x->mutex)!=0){x->mutex=NULL;goto fail;}
    for(uint32_t i=0;i<c->ports;i++) {
        if(x->platform.mutex_create(x->platform.context,&x->locks[i])!=0){x->locks[i]=NULL;goto fail;}
        x->ports[i].next=i+1<c->ports?i+1:NONE;
    }
    x->id=atomic_fetch_add_explicit(&next_exchange,1,memory_order_relaxed);
    rc=aios_authority_lock(a);if(rc!=AIOS_OK)goto fail;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->closing)rc=AIOS_REFUSED;
    else if(a->exchange)rc=AIOS_BUSY;
    else a->exchange=x;
    int attached=rc==AIOS_OK;
    rc=aios_authority_unlock(a,rc);
    if(rc!=AIOS_OK){if(attached)a->exchange=NULL;goto fail;}
    *out=x;return AIOS_OK;
fail:
    dispose(x);
    return rc;
}
int aios_exchange_destroy(aios_exchange *x) {
    if(!x)return AIOS_INVALID;
    int rc=take_mutex(x,x->mutex);if(rc!=AIOS_OK)return rc;
    rc=drop_mutex(x,x->mutex,x->gone.ports?AIOS_BUSY:AIOS_OK);if(rc!=AIOS_OK)return rc;
    rc=aios_authority_lock(x->authority);if(rc!=AIOS_OK)return rc;
    x->authority->exchange=NULL;
    rc=aios_authority_unlock(x->authority,AIOS_OK);if(rc!=AIOS_OK)return rc;
    dispose(x);
    return AIOS_OK;
}
