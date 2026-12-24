/* Shared resource directory. Memory is allocated, protected and freed without its
 * lock. */
#include "internal.h"
#include <stdatomic.h>
#include <string.h>

#ifndef AIOS_RESOURCE_GENERATION_LIMIT
#define AIOS_RESOURCE_GENERATION_LIMIT UINT32_MAX
#endif
#define NONE UINT32_MAX
#define MAX_RESOURCES (UINT32_C(1)<<20)
#define MAX_REFERENCES (UINT32_C(1)<<24)
#define ALL_RIGHTS (AIOS_RIGHT_READ|AIOS_RIGHT_SHARE)
#define SEALING 4u                      /* internal state: its pages are changing */

typedef struct {
    uint32_t generation,state;          /* state 0: free */
    uint32_t flags,rights,references,next_free;
    uint64_t type;
    aios_drone owner;
    aios_block memory;void *data;size_t bytes;
} resource;
typedef struct {
    uint64_t serial;                    /* 0: free */
    aios_drone holder;                  /* generation 0: the application */
    uint32_t resource,rights,pins;
    uint32_t next,prev;                 /* of the same holder; or free list */
} reference;
/* One per registry slot. The context is held resident while count > 0. */
typedef struct {
    aios_drone who;
    uint32_t first,count;
    uint32_t busy;                      /* pins of its references, seals in progress */
    int closing;                        /* being retired: nothing new */
} account;
struct aios_directory {
    aios_platform platform;void *mutex;
    aios_authority *authority;aios_registry *registry;aios_memory *memory;
    aios_reservation metadata;
    uint64_t id,next_serial;
    uint32_t max_resources,max_references,contexts,free_resource,free_reference;
    resource *resources;reference *references;account *accounts;
    aios_directory_stats stats;
};
static atomic_uint_fast64_t next_directory=1;

static int lock(aios_directory *d) {
    return d->platform.mutex_lock(d->platform.context,d->mutex)==0?AIOS_OK:AIOS_INTERNAL;
}
static int unlock(aios_directory *d,int rc) {
    return d->platform.mutex_unlock(d->platform.context,d->mutex)==0?rc:AIOS_INTERNAL;
}
static int same(aios_drone a,aios_drone b) {
    return a.slot==b.slot && a.generation==b.generation && a.registry_id==b.registry_id;
}
static const aios_drone nobody;
static aios_drone identity(const aios_drone *d){return d?*d:nobody;}

/* --- with the lock held --------------------------------------------------- */
static int find_resource(const aios_directory *d,aios_resource id,resource **out) {
    if(id.directory_id!=d->id || id.slot>=d->max_resources || !id.generation ||
       id.generation>d->resources[id.slot].generation)return AIOS_FOREIGN;
    resource *r=&d->resources[id.slot];
    if(!r->state || r->generation!=id.generation)return AIOS_STALE;
    *out=r;return AIOS_OK;
}
static int find_reference(const aios_directory *d,aios_reference id,uint32_t *out) {
    if(id.directory_id!=d->id || id.slot>=d->max_references || !id.serial ||
       id.serial>d->next_serial)return AIOS_FOREIGN;
    if(d->references[id.slot].serial!=id.serial)return AIOS_STALE;
    *out=id.slot;return AIOS_OK;
}
static int permitted(const resource *r,const aios_drone *caller){return !caller || same(r->owner,*caller);}
/* Counts something of d, holding it resident for the first. */
static int attach(aios_directory *d,aios_drone who) {
    if(!who.generation)return AIOS_OK;
    account *c=who.slot<d->contexts?&d->accounts[who.slot]:NULL;
    if(!c || !c->count || !same(c->who,who)) {
        int rc=aios_registry_hold(d->registry,who);
        if(rc!=AIOS_OK)return rc;
        *c=(account){who,NONE,0,0,0};
    } else if(c->closing)return AIOS_BUSY;
    c->count++;
    return AIOS_OK;
}
static void detach(aios_directory *d,aios_drone who) {
    if(!who.generation)return;
    if(!--d->accounts[who.slot].count)aios_registry_unhold(d->registry,who);
}
/* The references of a holder form a list. */
static void link(aios_directory *d,uint32_t i) {
    reference *f=&d->references[i];
    f->next=f->prev=NONE;
    if(!f->holder.generation)return;
    account *c=&d->accounts[f->holder.slot];
    f->next=c->first;c->first=i;
    if(f->next!=NONE)d->references[f->next].prev=i;
}
static void unlink(aios_directory *d,uint32_t i) {
    const reference *f=&d->references[i];
    if(!f->holder.generation)return;
    if(f->prev!=NONE)d->references[f->prev].next=f->next;
    else d->accounts[f->holder.slot].first=f->next;
    if(f->next!=NONE)d->references[f->next].prev=f->prev;
}
static int add_reference(aios_directory *d,uint32_t slot,aios_drone holder,uint32_t rights,
                         aios_reference *out) {
    if(d->free_reference==d->max_references)return AIOS_BUSY;
    if(d->next_serial==UINT64_MAX)return AIOS_OVERFLOW;
    int rc=attach(d,holder);if(rc!=AIOS_OK)return rc;
    uint32_t i=d->free_reference;
    reference *f=&d->references[i];
    d->free_reference=f->next;
    *f=(reference){++d->next_serial,holder,slot,rights,0,NONE,NONE};
    link(d,i);
    d->resources[slot].references++;
    d->stats.acquired++;
    if(++d->stats.references>d->stats.peak_references)d->stats.peak_references=d->stats.references;
    *out=(aios_reference){d->id,f->serial,i,rights};
    return AIOS_OK;
}
/* What is left of a resource that has just ceased to exist. */
typedef struct {aios_block memory;void *data;size_t bytes;int writable;} remains;
static int over(const resource *r) {
    return !r->references && (r->state==AIOS_RESOURCE_RETIRING ||
        (r->state==AIOS_RESOURCE_SEALED && r->flags&AIOS_RESOURCE_TRANSIENT));
}
static void erase_resource(aios_directory *d,resource *r,remains *left) {
    *left=(remains){r->memory,r->data,r->bytes,!(r->flags&AIOS_RESOURCE_PROTECT)};
    detach(d,r->owner);
    d->stats.destroyed++;d->stats.resources--;d->stats.resource_bytes-=r->bytes;
    uint32_t generation=r->generation;
    memset(r,0,sizeof(*r));r->generation=generation;
    if(generation<AIOS_RESOURCE_GENERATION_LIMIT) {
        r->next_free=d->free_resource;d->free_resource=(uint32_t)(r-d->resources);
    }
}
static void remove_reference(aios_directory *d,uint32_t i,remains *left) {
    reference *f=&d->references[i];
    unlink(d,i);
    resource *r=&d->resources[f->resource];
    r->references--;
    detach(d,f->holder);
    f->serial=0;f->next=d->free_reference;d->free_reference=i;
    d->stats.references--;d->stats.released++;
    if(over(r))erase_resource(d,r,left);
}
/* The lock is not held. */
static int bury(aios_directory *d,const remains *left) {
    if(!left->memory.serial)return AIOS_OK;
    /* Pages that cannot be made writable again must not be handed out. */
    if(!left->writable && aios_memory_protect(d->memory,left->data,left->bytes,0)!=AIOS_OK)
        return AIOS_INTERNAL;
    return aios_memory_give(d->memory,left->memory);
}

/* --- resources ------------------------------------------------------------ */
int aios_resource_create(aios_directory *d,const aios_resource_spec *s,
                         aios_resource *out,void **writable) {
    if(out)memset(out,0,sizeof(*out));
    if(writable)*writable=NULL;
    if(!d || !s || !out || !writable || (s->public_rights&~ALL_RIGHTS) ||
       (s->flags&~(AIOS_RESOURCE_PROTECT|AIOS_RESOURCE_TRANSIENT)) ||
       ((s->flags&AIOS_RESOURCE_TRANSIENT) && s->public_rights) ||
       ((s->flags&AIOS_RESOURCE_PROTECT) && !aios_memory_can_protect(d->memory)))return AIOS_INVALID;
    aios_block b;void *p;
    int rc=aios_memory_take(d->memory,AIOS_MEMORY_SHARED_IMMUTABLE,s->bytes,s->alignment,
        s->flags&AIOS_RESOURCE_PROTECT?AIOS_TAKE_WHOLE_PAGES:0,&b,&p);
    if(rc!=AIOS_OK)return rc;
    rc=lock(d);
    if(rc==AIOS_OK) {
        if(d->free_resource==d->max_resources)rc=AIOS_BUSY;
        else rc=attach(d,s->owner);
        if(rc==AIOS_OK) {
            uint32_t i=d->free_resource;
            resource *r=&d->resources[i];
            d->free_resource=r->next_free;
            uint32_t generation=r->generation+1;
            *r=(resource){generation,AIOS_RESOURCE_BUILDING,s->flags,s->public_rights,0,0,
                          s->type,s->owner,b,p,s->bytes};
            d->stats.created++;d->stats.resource_bytes+=s->bytes;
            if(++d->stats.resources>d->stats.peak_resources)d->stats.peak_resources=d->stats.resources;
            *out=(aios_resource){d->id,i,generation};*writable=p;
        } else d->stats.refusals++;
        rc=unlock(d,rc);
    }
    if(rc!=AIOS_OK && !out->generation)(void)aios_memory_give(d->memory,b);
    return rc;
}
int aios_resource_seal(aios_directory *d,const aios_drone *caller,aios_resource id,
                       aios_reference *first) {
    if(first)memset(first,0,sizeof(*first));
    if(!d)return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    resource *r=NULL;
    rc=find_resource(d,id,&r);
    if(rc==AIOS_OK) {
        if(!permitted(r,caller))rc=AIOS_FOREIGN;
        else if(r->state!=AIOS_RESOURCE_BUILDING)rc=AIOS_INVALID;
        else if((r->flags&AIOS_RESOURCE_TRANSIENT) && !first)rc=AIOS_INVALID;
    }
    account *c=rc==AIOS_OK && r->owner.generation?&d->accounts[r->owner.slot]:NULL;
    if(c && c->closing)rc=AIOS_BUSY;
    if(rc==AIOS_OK && first)rc=add_reference(d,id.slot,r->owner,ALL_RIGHTS,first);
    if(rc!=AIOS_OK)return unlock(d,rc);
    if(r->flags&AIOS_RESOURCE_PROTECT) {
        /* Neither the resource nor its owner can be retired in this state. */
        r->state=SEALING;if(c)c->busy++;
        void *p=r->data;size_t n=r->bytes;
        rc=unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        int changed=aios_memory_protect(d->memory,p,n,1);
        if(changed!=AIOS_OK)(void)aios_memory_protect(d->memory,p,n,0);
        rc=lock(d);if(rc!=AIOS_OK)return rc;
        if(c)c->busy--;
        if(changed!=AIOS_OK) {
            remains none;
            if(first){remove_reference(d,first->slot,&none);memset(first,0,sizeof(*first));}
            r->state=AIOS_RESOURCE_BUILDING;
            return unlock(d,changed);
        }
    }
    r->state=AIOS_RESOURCE_SEALED;
    return unlock(d,AIOS_OK);
}
int aios_resource_acquire(aios_directory *d,aios_resource id,const aios_drone *holder,
                          uint32_t rights,aios_reference *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out || !(rights&AIOS_RIGHT_READ) || (rights&~ALL_RIGHTS) ||
       (holder && !holder->generation))return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    resource *r=NULL;
    rc=find_resource(d,id,&r);
    if(rc==AIOS_OK) {
        if(r->state==AIOS_RESOURCE_RETIRING || r->flags&AIOS_RESOURCE_TRANSIENT)rc=AIOS_REFUSED;
        else if(r->state!=AIOS_RESOURCE_SEALED)rc=AIOS_BUSY;
        else if(!permitted(r,holder) && (rights&~r->rights))rc=AIOS_REFUSED;
        else rc=add_reference(d,id.slot,identity(holder),rights,out);
    }
    if(rc!=AIOS_OK)d->stats.refusals++;
    return unlock(d,rc);
}
int aios_resource_retire(aios_directory *d,const aios_drone *caller,aios_resource id) {
    if(!d)return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    remains left;memset(&left,0,sizeof(left));
    resource *r=NULL;
    rc=find_resource(d,id,&r);
    if(rc==AIOS_OK) {
        if(!permitted(r,caller))rc=AIOS_FOREIGN;
        else if(r->state==SEALING)rc=AIOS_BUSY;
        else {
            r->state=AIOS_RESOURCE_RETIRING;
            if(over(r))erase_resource(d,r,&left);else rc=AIOS_BUSY;
        }
    }
    rc=unlock(d,rc);
    int b=bury(d,&left);
    return b==AIOS_OK?rc:b;
}
int aios_resource_transfer(aios_directory *d,const aios_drone *caller,aios_resource id,
                           const aios_drone *owner) {
    if(!d || (owner && !owner->generation))return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    resource *r=NULL;
    rc=find_resource(d,id,&r);
    if(rc==AIOS_OK) {
        const account *c=r->owner.generation?&d->accounts[r->owner.slot]:NULL;
        if(!permitted(r,caller))rc=AIOS_FOREIGN;
        else if(r->state==AIOS_RESOURCE_RETIRING)rc=AIOS_REFUSED;
        else if(r->state==SEALING || (c && c->closing))rc=AIOS_BUSY;
        else rc=attach(d,identity(owner));
        if(rc==AIOS_OK){detach(d,r->owner);r->owner=identity(owner);}
    }
    return unlock(d,rc);
}
static aios_resource_info info(const resource *r) {
    return (aios_resource_info){r->type,r->bytes,r->owner,
        r->state==SEALING?(uint32_t)AIOS_RESOURCE_BUILDING:r->state,r->flags,r->rights,r->references};
}
int aios_resource_describe(aios_directory *d,aios_resource id,aios_resource_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out)return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    resource *r=NULL;
    rc=find_resource(d,id,&r);
    if(rc==AIOS_OK)*out=info(r);
    return unlock(d,rc);
}
int aios_reference_describe(aios_directory *d,aios_reference id,aios_resource *which,aios_resource_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(which)memset(which,0,sizeof(*which));
    if(!d || !out || !which)return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=find_reference(d,id,&i);
    if(rc==AIOS_OK) {
        uint32_t slot=d->references[i].resource;
        *which=(aios_resource){d->id,slot,d->resources[slot].generation};
        *out=info(&d->resources[slot]);
    }
    return unlock(d,rc);
}

/* --- references ----------------------------------------------------------- */
static int find_held(const aios_directory *d,const aios_drone *holder,aios_reference id,uint32_t *i) {
    int rc=find_reference(d,id,i);
    return rc==AIOS_OK && !same(d->references[*i].holder,identity(holder))?AIOS_FOREIGN:rc;
}
int aios_reference_release(aios_directory *d,const aios_drone *holder,aios_reference id) {
    if(!d)return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    remains left;memset(&left,0,sizeof(left));
    uint32_t i=0;
    rc=find_held(d,holder,id,&i);
    if(rc==AIOS_OK && d->references[i].pins)rc=AIOS_BUSY;
    if(rc==AIOS_OK)remove_reference(d,i,&left);
    rc=unlock(d,rc);
    int b=bury(d,&left);
    return b==AIOS_OK?rc:b;
}
int aios_reference_share(aios_directory *d,const aios_drone *holder,aios_reference id,
                         const aios_drone *receiver,uint32_t rights,aios_reference *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out || !(rights&AIOS_RIGHT_READ) || (rights&~ALL_RIGHTS) ||
       (receiver && !receiver->generation))return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=find_held(d,holder,id,&i);
    if(rc==AIOS_OK) {
        const reference *f=&d->references[i];
        if(!(f->rights&AIOS_RIGHT_SHARE))rc=AIOS_REFUSED;
        else rc=add_reference(d,f->resource,identity(receiver),rights&f->rights,out);
        if(rc!=AIOS_OK)d->stats.refusals++;
    }
    return unlock(d,rc);
}
int aios_directory_move(aios_directory *d,const aios_drone *from,aios_reference id,const aios_drone *to,
                        uint32_t rights,int passing,aios_reference *out) {
    memset(out,0,sizeof(*out));
    if(!(rights&AIOS_RIGHT_READ) || (rights&~ALL_RIGHTS) || (to && !to->generation))return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=find_held(d,from,id,&i);
    if(rc==AIOS_OK) {
        reference *f=&d->references[i];
        const account *c=f->holder.generation?&d->accounts[f->holder.slot]:NULL;
        if(f->pins || (c && c->closing))rc=AIOS_BUSY;
        else if(passing && !(f->rights&AIOS_RIGHT_SHARE))rc=AIOS_REFUSED;
        else if(d->next_serial==UINT64_MAX)rc=AIOS_OVERFLOW;
        else rc=attach(d,identity(to));
        if(rc==AIOS_OK) {
            unlink(d,i);detach(d,f->holder);
            f->serial=++d->next_serial;f->holder=identity(to);f->rights&=rights;
            link(d,i);
            *out=(aios_reference){d->id,f->serial,i,f->rights};
        } else d->stats.refusals++;
    }
    return unlock(d,rc);
}
int aios_reference_transfer(aios_directory *d,const aios_drone *holder,aios_reference id,
                            const aios_drone *receiver,uint32_t rights,aios_reference *out) {
    if(out)memset(out,0,sizeof(*out));
    return d && out?aios_directory_move(d,holder,id,receiver,rights,1,out):AIOS_INVALID;
}
aios_memory *aios_directory_memory(const aios_directory *d){return d->memory;}
int aios_reference_data(aios_directory *d,aios_reference id,const void **data,size_t *bytes) {
    if(data)*data=NULL;
    if(bytes)*bytes=0;
    if(!d || !data || !bytes)return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=find_reference(d,id,&i);
    if(rc==AIOS_OK) {
        const resource *r=&d->resources[d->references[i].resource];
        *data=r->data;*bytes=r->bytes;
    }
    return unlock(d,rc);
}
static int pin(aios_directory *d,aios_reference id,int up) {
    if(!d)return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=find_reference(d,id,&i);
    if(rc==AIOS_OK) {
        reference *f=&d->references[i];
        account *c=f->holder.generation?&d->accounts[f->holder.slot]:NULL;
        if(up && c && c->closing)rc=AIOS_BUSY;
        else if(up?d->stats.pins==UINT32_MAX:!f->pins)rc=up?AIOS_OVERFLOW:AIOS_INVALID;
        else {
            uint32_t by=up?1u:UINT32_MAX;        /* one more, or one less */
            f->pins+=by;d->stats.pins+=by;if(c)c->busy+=by;
        }
    }
    return unlock(d,rc);
}
int aios_reference_pin(aios_directory *d,aios_reference id){return pin(d,id,1);}
int aios_reference_unpin(aios_directory *d,aios_reference id){return pin(d,id,0);}

/* --- retirement of a context ----------------------------------------------- */
int aios_directory_context_close(aios_directory *d,aios_drone who,int closing) {
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    account *c=&d->accounts[who.slot];
    if(c->count && same(c->who,who)) {
        if(closing && c->busy)rc=AIOS_BUSY;
        else c->closing=closing;
    }
    return unlock(d,rc);
}
int aios_directory_context_drop(aios_directory *d,aios_drone who) {
    uint32_t next=0;
    for(;;) {
        remains left;memset(&left,0,sizeof(left));
        int rc=lock(d);if(rc!=AIOS_OK)return rc;
        const account *c=&d->accounts[who.slot];
        int more=c->count && same(c->who,who);
        if(more && c->first!=NONE)remove_reference(d,c->first,&left);
        else if(more) {
            /* What remains are resources it owns. Others may still read them. */
            for(;next<d->max_resources && !left.memory.serial;next++) {
                resource *r=&d->resources[next];
                if(!r->state || !same(r->owner,who))continue;
                r->state=AIOS_RESOURCE_RETIRING;
                if(over(r))erase_resource(d,r,&left);
                else {detach(d,who);r->owner=nobody;}
            }
            more=left.memory.serial!=0;
        }
        rc=unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        rc=bury(d,&left);if(rc!=AIOS_OK)return rc;
        if(!more)return AIOS_OK;
    }
}
int aios_directory_context_count(aios_directory *d,aios_drone who,uint32_t *out) {
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    const account *c=&d->accounts[who.slot];
    *out=c->count && same(c->who,who)?c->count:0;
    return unlock(d,AIOS_OK);
}

/* --- lifecycle ------------------------------------------------------------- */
int aios_directory_get_stats(aios_directory *d,aios_directory_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out)return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    *out=d->stats;
    return unlock(d,AIOS_OK);
}
static void dispose(aios_directory *d) {
    if(d->metadata.serial)(void)aios_ledger_release(aios_memory_ledger(d->memory),&d->metadata);
    if(d->mutex)d->platform.mutex_destroy(d->platform.context,d->mutex);
    AIOS_FREE(d->accounts);AIOS_FREE(d->references);AIOS_FREE(d->resources);AIOS_FREE(d);
}
int aios_directory_create(aios_memory *m,const aios_directory_config *c,aios_directory **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!m || !c || !c->resources || c->resources>MAX_RESOURCES || !c->references ||
       c->references>MAX_REFERENCES)return AIOS_INVALID;
    aios_authority *a=aios_memory_authority(m);
    aios_directory *d=AIOS_CALLOC(1,sizeof(*d));if(!d)return AIOS_NOMEM;
    d->platform=a->platform;d->authority=a;d->registry=a->registry;d->memory=m;
    d->max_resources=c->resources;d->max_references=c->references;d->contexts=a->registry->capacity;
    int rc=AIOS_NOMEM;
    if(!(d->resources=AIOS_CALLOC(c->resources,sizeof(resource))) ||
       !(d->references=AIOS_CALLOC(c->references,sizeof(reference))) ||
       !(d->accounts=AIOS_CALLOC(d->contexts,sizeof(account))))goto fail;
    for(uint32_t i=0;i<c->resources;i++)d->resources[i].next_free=i+1;
    for(uint32_t i=0;i<c->references;i++)d->references[i].next=i+1;
    rc=aios_ledger_take(aios_memory_ledger(m),AIOS_MEMORY_RUNTIME_METADATA,
        sizeof(*d)+(uint64_t)c->resources*sizeof(resource)+(uint64_t)c->references*sizeof(reference)+
        (uint64_t)d->contexts*sizeof(account),&d->metadata);
    if(rc!=AIOS_OK)goto fail;
    (void)aios_ledger_commit(aios_memory_ledger(m),&d->metadata);
    rc=AIOS_INTERNAL;
    if(d->platform.mutex_create(d->platform.context,&d->mutex)!=0){d->mutex=NULL;goto fail;}
    d->id=atomic_fetch_add_explicit(&next_directory,1,memory_order_relaxed);
    rc=aios_authority_lock(a);if(rc!=AIOS_OK)goto fail;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->closing)rc=AIOS_REFUSED;
    else if(a->directory)rc=AIOS_BUSY;
    else a->directory=d;
    int attached=rc==AIOS_OK;
    rc=aios_authority_unlock(a,rc);
    if(rc!=AIOS_OK){if(attached)a->directory=NULL;goto fail;}
    *out=d;return AIOS_OK;
fail:
    dispose(d);
    return rc;
}
int aios_directory_destroy(aios_directory *d) {
    if(!d)return AIOS_INVALID;
    int rc=lock(d);if(rc!=AIOS_OK)return rc;
    rc=unlock(d,d->stats.resources || d->stats.references?AIOS_BUSY:AIOS_OK);
    if(rc!=AIOS_OK)return rc;
    rc=aios_authority_lock(d->authority);if(rc!=AIOS_OK)return rc;
    int needed=d->authority->exchange!=NULL;
    if(!needed)d->authority->directory=NULL;
    rc=aios_authority_unlock(d->authority,needed?AIOS_BUSY:AIOS_OK);if(rc!=AIOS_OK)return rc;
    dispose(d);
    return AIOS_OK;
}
