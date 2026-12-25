/* The memory authority: owners, budgets and accounts on top of one arena.
 * Lock order: authority, registry, memory, ledger. The lock is never held while
 * memory is cleared, discarded or protected. */
#include "internal.h"
#include "extent.h"
#include <stdatomic.h>
#include <string.h>

#define NONE EXTENT_NONE
#define MAX_BLOCKS (UINT32_C(1)<<22)

typedef struct {                   /* of the extent with the same index */
    uint64_t serial,requested;     /* serial 0: not a block */
    aios_drone owner;
    aios_reservation held;         /* its own reservation, unless private */
    uint32_t cls,pins;
    uint32_t next,prev;            /* blocks of the same context */
} block;
typedef struct {                   /* one per registry slot */
    aios_drone who;                /* generation 0: no budget */
    aios_reservation budget;
    uint64_t used;
    uint32_t first,count;
    uint32_t pins;                 /* over all its blocks */
    int closing;                   /* being retired: no new block or pin */
} account;
struct aios_memory {
    aios_platform platform;void *mutex;
    aios_memory_ops ops;
    aios_authority *authority;aios_registry *registry;aios_ledger *ledger;
    aios_reservation metadata;
    unsigned char *base;size_t region;
    uint64_t id,next_serial;
    uint64_t growth_until;         /* private blocks may be allocated before then */
    uint32_t contexts,granted,nodes;
    int trimming;
    aios_extents space;
    aios_extent *extents;block *blocks;account *accounts;
    aios_memory_stats stats;
};
static atomic_uint_fast64_t next_memory=1;

static int lock(aios_memory *m) {
    return m->platform.mutex_lock(m->platform.context,m->mutex)==0?AIOS_OK:AIOS_INTERNAL;
}
static int unlock(aios_memory *m,int rc) {
    return m->platform.mutex_unlock(m->platform.context,m->mutex)==0?rc:AIOS_INTERNAL;
}
static int same(aios_drone a,aios_drone b) {
    return a.slot==b.slot && a.generation==b.generation && a.registry_id==b.registry_id;
}
/* 0 if the size does not fit any arena. */
static uint64_t block_size(uint64_t bytes,uint64_t unit) {
    return !bytes || bytes>EXTENT_MAX_CAPACITY?0:(bytes+unit-1)/unit*unit;
}

/* --- blocks; the lock is held ------------------------------------------- */
static int resolve(const aios_memory *m,aios_block b,uint32_t *out) {
    if(b.memory_id!=m->id || !b.serial || b.serial>m->next_serial || b.reserved ||
       b.slot>=m->nodes)return AIOS_FOREIGN;
    if(m->blocks[b.slot].serial!=b.serial)return AIOS_STALE;
    *out=b.slot;return AIOS_OK;
}
static account *account_of(const aios_memory *m,aios_drone d) {
    account *c=d.slot<m->contexts?&m->accounts[d.slot]:NULL;
    return c && c->who.generation && same(c->who,d)?c:NULL;
}
static int carve(aios_memory *m,uint32_t cls,uint64_t requested,uint64_t size,uint64_t alignment,
                 uint32_t *out) {
    aios_memory_stats *s=&m->stats;
    if(s->blocks>=s->max_blocks){s->refused_blocks++;return AIOS_BUSY;}
    if(m->next_serial==UINT64_MAX)return AIOS_OVERFLOW;
    uint32_t i=aios_extents_take(&m->space,size,alignment);
    if(i==NONE){s->refused_space++;return AIOS_REFUSED;}
    block *b=&m->blocks[i];
    memset(b,0,sizeof(*b));
    b->serial=++m->next_serial;b->requested=requested;b->cls=cls;b->next=b->prev=NONE;
    s->allocations++;s->allocated_bytes+=size;s->requested_bytes+=requested;
    if(s->allocated_bytes>s->peak_allocated_bytes)s->peak_allocated_bytes=s->allocated_bytes;
    if(++s->blocks>s->peak_blocks)s->peak_blocks=s->blocks;
    *out=i;return AIOS_OK;
}
static void uncarve(aios_memory *m,uint32_t i,int dirty) {
    m->stats.releases++;m->stats.blocks--;
    m->stats.allocated_bytes-=m->extents[i].size;m->stats.requested_bytes-=m->blocks[i].requested;
    m->blocks[i].serial=0;
    (void)aios_extents_give(&m->space,i,dirty);
}
static int drop_private(aios_memory *m,account *c,uint32_t i) {
    block *b=&m->blocks[i];
    int rc=aios_ledger_undraw(m->ledger,&c->budget,m->extents[i].size);
    if(rc!=AIOS_OK)return rc;
    if(b->prev!=NONE)m->blocks[b->prev].next=b->next;else c->first=b->next;
    if(b->next!=NONE)m->blocks[b->next].prev=b->prev;
    c->used-=m->extents[i].size;c->count--;
    uncarve(m,i,1);
    return AIOS_OK;
}

/* Committed memory is made resident at once, so that the next host sample sees it
   and the FMS does not hand the same memory out twice. The lock is not held. */
static void prepare(const aios_memory *m,unsigned char *p,uint64_t size,int dirty,int undefined) {
    if(dirty){if(!undefined)memset(p,0,(size_t)size);return;}
    volatile unsigned char *v=p;
    uint64_t unit=m->ops.granularity;
    for(uint64_t at=0;at<size;at+=unit-((uintptr_t)(p+at)&(unit-1)))v[at]=0;
}

/* --- private memory ------------------------------------------------------ */
int aios_memory_grant(aios_memory *m,aios_drone d,uint64_t bytes) {
    if(!m || !d.generation)return AIOS_INVALID;
    bytes=block_size(bytes,EXTENT_GRANULE);
    if(!bytes)return AIOS_INVALID;
    /* The reservation holds the context resident; a stranger fails here. */
    aios_reservation r;
    int rc=aios_ledger_reserve_clocked(m->ledger,AIOS_MEMORY_PRIVATE_CONTEXT,&d,bytes,&r);
    if(rc!=AIOS_OK)return rc;
    rc=lock(m);
    if(rc==AIOS_OK) {
        account *c=&m->accounts[d.slot];
        if(c->who.generation)rc=AIOS_BUSY;
        else {
            memset(c,0,sizeof(*c));
            c->who=d;c->budget=r;c->first=NONE;m->granted++;
        }
        rc=unlock(m,rc);
    }
    if(rc!=AIOS_OK)(void)aios_ledger_rollback(m->ledger,&r);
    return rc;
}
int aios_memory_allocate(aios_memory *m,aios_drone owner,size_t bytes,size_t alignment,
                         aios_block *out,void **address) {
    if(out)memset(out,0,sizeof(*out));
    if(address)*address=NULL;
    if(!m || !out || !address || !owner.generation || !bytes || (alignment&(alignment-1)) ||
       alignment>m->ops.granularity)return AIOS_INVALID;
    if(alignment<EXTENT_GRANULE)alignment=EXTENT_GRANULE;
    uint64_t size=block_size(bytes,EXTENT_GRANULE),now=0;
    if(m->platform.monotonic_ns(m->platform.context,&now)!=0)return AIOS_INTERNAL;
    int rc=lock(m);if(rc!=AIOS_OK)return rc;
    account *c=account_of(m,owner);
    uint32_t i=NONE;
    if(!c)rc=AIOS_FOREIGN;
    else if(c->closing)rc=AIOS_BUSY;
    else if(now>=m->growth_until){m->stats.refused_entitlement++;rc=AIOS_REFUSED;}
    else if(!size || size>c->budget.bytes-c->used){m->stats.refused_budget++;rc=AIOS_REFUSED;}
    else rc=carve(m,AIOS_MEMORY_PRIVATE_CONTEXT,bytes,size,alignment,&i);
    if(rc==AIOS_OK) {
        rc=aios_ledger_draw(m->ledger,&c->budget,size);
        if(rc!=AIOS_OK)uncarve(m,i,m->extents[i].dirty);
        else {
            block *b=&m->blocks[i];
            b->owner=owner;b->next=c->first;
            if(c->first!=NONE)m->blocks[c->first].prev=i;
            c->first=i;c->count++;c->used+=size;
        }
    }
    if(rc!=AIOS_OK)return unlock(m,rc);
    *out=(aios_block){m->id,m->blocks[i].serial,i,0};
    unsigned char *p=m->base+m->extents[i].offset;
    int dirty=m->extents[i].dirty;
    rc=unlock(m,AIOS_OK);
    if(rc!=AIOS_OK){memset(out,0,sizeof(*out));return rc;}
    prepare(m,p,size,dirty,0);
    *address=p;
    return AIOS_OK;
}
int aios_memory_free(aios_memory *m,aios_drone owner,aios_block id) {
    if(!m)return AIOS_INVALID;
    int rc=lock(m);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=resolve(m,id,&i);
    if(rc==AIOS_OK) {
        account *c=account_of(m,owner);
        if(!c || !same(m->blocks[i].owner,owner))rc=AIOS_FOREIGN;
        else if(m->blocks[i].pins)rc=AIOS_BUSY;
        else rc=drop_private(m,c,i);
    }
    return unlock(m,rc);
}
static int pin(aios_memory *m,aios_block id,int up) {
    if(!m)return AIOS_INVALID;
    int rc=lock(m);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=resolve(m,id,&i);
    if(rc==AIOS_OK) {
        block *b=&m->blocks[i];
        account *c=account_of(m,b->owner);
        if(!c)rc=AIOS_FOREIGN;               /* the runtime's own */
        else if(up && c->closing)rc=AIOS_BUSY;
        else if(up?c->pins==UINT32_MAX:!b->pins)rc=up?AIOS_OVERFLOW:AIOS_INVALID;
        else if(up){b->pins++;c->pins++;}
        else {b->pins--;c->pins--;}
    }
    return unlock(m,rc);
}
int aios_memory_pin(aios_memory *m,aios_block b){return pin(m,b,1);}
int aios_memory_unpin(aios_memory *m,aios_block b){return pin(m,b,0);}

int aios_memory_context_close(aios_memory *m,aios_drone d,int closing) {
    int rc=lock(m);if(rc!=AIOS_OK)return rc;
    account *c=account_of(m,d);
    if(c && closing && c->pins)rc=AIOS_BUSY;
    else if(c)c->closing=closing;
    return unlock(m,rc);
}
int aios_memory_context_drop(aios_memory *m,aios_drone d) {
    int rc=lock(m);if(rc!=AIOS_OK)return rc;
    account *c=account_of(m,d);
    if(!c)return unlock(m,AIOS_OK);
    while(rc==AIOS_OK && c->first!=NONE)rc=drop_private(m,c,c->first);
    aios_reservation budget=c->budget;
    if(rc==AIOS_OK){memset(c,0,sizeof(*c));m->granted--;}
    rc=unlock(m,rc);
    return rc==AIOS_OK?aios_ledger_rollback(m->ledger,&budget):rc;
}

/* --- memory of the runtime's own services -------------------------------- */
int aios_memory_take(aios_memory *m,uint32_t cls,size_t bytes,size_t alignment,int flags,
                     aios_block *out,void **address) {
    memset(out,0,sizeof(*out));*address=NULL;
    uint64_t unit=flags&AIOS_TAKE_WHOLE_PAGES?m->ops.granularity:EXTENT_GRANULE;
    uint64_t size=block_size(bytes,unit);
    if(alignment<unit)alignment=(size_t)unit;
    if(!size || (alignment&(alignment-1)) || alignment>m->ops.granularity)return AIOS_INVALID;
    aios_reservation r;
    int rc=flags&AIOS_TAKE_UNENTITLED?aios_ledger_take(m->ledger,cls,size,&r):
        aios_ledger_reserve_clocked(m->ledger,cls,NULL,size,&r);
    if(rc!=AIOS_OK) {
        if(lock(m)==AIOS_OK) {
            if(rc==AIOS_REFUSED)m->stats.refused_budget++;
            (void)unlock(m,AIOS_OK);
        }
        return rc;
    }
    uint32_t i=NONE;unsigned char *p=NULL;int dirty=0;
    rc=lock(m);
    if(rc==AIOS_OK) {
        rc=carve(m,cls,bytes,size,alignment,&i);
        if(rc==AIOS_OK) {
            m->blocks[i].held=r;
            *out=(aios_block){m->id,m->blocks[i].serial,i,0};
            p=m->base+m->extents[i].offset;dirty=m->extents[i].dirty;
        }
        rc=unlock(m,rc);
    }
    if(rc!=AIOS_OK) {
        (void)aios_ledger_rollback(m->ledger,&r);
        memset(out,0,sizeof(*out));
        return rc;
    }
    (void)aios_ledger_commit(m->ledger,&r);
    prepare(m,p,size,dirty,flags&AIOS_TAKE_UNDEFINED);
    *address=p;
    return AIOS_OK;
}
int aios_memory_give(aios_memory *m,aios_block id) {
    int rc=lock(m);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;aios_reservation r;memset(&r,0,sizeof(r));
    rc=resolve(m,id,&i);
    if(rc==AIOS_OK && m->blocks[i].pins)rc=AIOS_BUSY;
    if(rc==AIOS_OK){r=m->blocks[i].held;uncarve(m,i,1);}
    rc=unlock(m,rc);
    return rc==AIOS_OK?aios_ledger_release(m->ledger,&r):rc;
}
int aios_memory_can_protect(const aios_memory *m){return m->ops.protect!=NULL;}
int aios_memory_protect(aios_memory *m,void *address,uint64_t bytes,int read_only) {
    return m->ops.protect(m->ops.context,address,
        (size_t)block_size(bytes,m->ops.granularity),read_only)==0?AIOS_OK:AIOS_INTERNAL;
}
void aios_memory_notify_locked(aios_memory *m,uint64_t growth_until) {
    if(lock(m)!=AIOS_OK)return;
    m->growth_until=growth_until;
    (void)unlock(m,AIOS_OK);
}
aios_ledger *aios_memory_ledger(const aios_memory *m){return m->ledger;}
aios_authority *aios_memory_authority(const aios_memory *m){return m->authority;}

/* --- reclamation and reporting ------------------------------------------- */
int aios_memory_trim(aios_memory *m,uint64_t *discarded) {
    if(discarded)*discarded=0;
    if(!m)return AIOS_INVALID;
    if(!m->ops.discard)return AIOS_OK;
    int rc=lock(m);if(rc!=AIOS_OK)return rc;
    if(m->trimming)return unlock(m,AIOS_BUSY);
    m->trimming=1;m->stats.trims++;
    uint64_t unit=m->ops.granularity,total=0;
    /* The extent at offset 0 always has index 0: merging keeps the left node. */
    for(uint32_t i=0;i!=NONE;i=m->extents[i].right) {
        const aios_extent *e=&m->extents[i];
        if(e->used || !e->dirty)continue;
        uint64_t from=(e->offset+unit-1)/unit*unit,to=(e->offset+e->size)/unit*unit;
        if(from>=to)continue;                      /* less than one page */
        /* Claimed, the range is nobody else's while the lock is released. */
        aios_extents_claim(&m->space,i);
        unsigned char *start=m->base+e->offset;
        uint64_t size=e->size,head=from-e->offset,middle=to-from;
        rc=unlock(m,AIOS_OK);if(rc!=AIOS_OK)return rc;
        int kept=m->ops.discard(m->ops.context,start+head,(size_t)middle)!=0;
        if(!kept) {
            memset(start,0,(size_t)head);
            memset(start+head+middle,0,(size_t)(size-head-middle));
            total+=middle;
        }
        rc=lock(m);if(rc!=AIOS_OK)return rc;
        i=aios_extents_give(&m->space,i,kept);
        if(kept)break;                             /* the host declined */
        m->stats.discarded_bytes+=middle;
    }
    m->trimming=0;
    if(discarded)*discarded=total;
    return unlock(m,AIOS_OK);
}
int aios_memory_describe(aios_memory *m,aios_block id,aios_block_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!m || !out)return AIOS_INVALID;
    int rc=lock(m);if(rc!=AIOS_OK)return rc;
    uint32_t i=0;
    rc=resolve(m,id,&i);
    if(rc==AIOS_OK) {
        const block *b=&m->blocks[i];
        *out=(aios_block_info){b->owner,b->requested,m->extents[i].size,m->extents[i].offset,b->cls,b->pins};
    }
    return unlock(m,rc);
}
int aios_memory_get_account(aios_memory *m,aios_drone d,aios_memory_account *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!m || !out || !d.generation)return AIOS_INVALID;
    int rc=lock(m);if(rc!=AIOS_OK)return rc;
    const account *c=account_of(m,d);
    if(c)*out=(aios_memory_account){c->budget.bytes,c->used,c->count,1};
    return unlock(m,AIOS_OK);
}
static uint32_t permille(uint64_t part,uint64_t whole) {
    return whole?(uint32_t)((double)part*1000.0/(double)whole):0;
}
int aios_memory_get_stats(aios_memory *m,aios_memory_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!m || !out)return AIOS_INVALID;
    int rc=lock(m);if(rc!=AIOS_OK)return rc;
    *out=m->stats;
    out->capacity_bytes=m->region;
    out->free_bytes=m->space.free_bytes;out->retained_bytes=m->space.dirty_bytes;
    out->largest_free_bytes=aios_extents_largest(&m->space,&out->free_ranges);
    out->internal_permille=permille(out->allocated_bytes-out->requested_bytes,out->allocated_bytes);
    out->external_permille=permille(out->free_bytes-out->largest_free_bytes,out->free_bytes);
    return unlock(m,AIOS_OK);
}

/* --- lifecycle ------------------------------------------------------------ */
static void dispose(aios_memory *m) {
    if(m->metadata.serial)(void)aios_ledger_release(m->ledger,&m->metadata);
    if(m->base)m->ops.release(m->ops.context,m->base,m->region);
    if(m->mutex)m->platform.mutex_destroy(m->platform.context,m->mutex);
    AIOS_FREE(m->accounts);AIOS_FREE(m->blocks);AIOS_FREE(m->extents);AIOS_FREE(m);
}
int aios_memory_create(const aios_memory_ops *ops,const aios_memory_config *c,
                       aios_authority *a,aios_memory **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!ops || !ops->acquire || !ops->release || ops->granularity<EXTENT_GRANULE ||
       (ops->granularity&(ops->granularity-1)) || !c || !c->arena_bytes || c->reserved ||
       !c->max_blocks || c->max_blocks>MAX_BLOCKS || !a || !a->platform.monotonic_ns)return AIOS_INVALID;
    uint64_t region=block_size(c->arena_bytes,ops->granularity);
    if(!region || region>EXTENT_MAX_CAPACITY || region>SIZE_MAX)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    aios_registry *r=a->registry;aios_ledger *l=a->ledger;
    rc=aios_authority_unlock(a,r && l?AIOS_OK:AIOS_INVALID);
    if(rc!=AIOS_OK)return rc;

    aios_memory *m=AIOS_CALLOC(1,sizeof(*m));if(!m)return AIOS_NOMEM;
    m->platform=a->platform;m->ops=*ops;m->authority=a;m->registry=r;m->ledger=l;
    m->contexts=r->capacity;m->stats.max_blocks=c->max_blocks;
    uint32_t nodes=m->nodes=aios_extents_nodes(c->max_blocks,region);
    rc=AIOS_NOMEM;
    if(!(m->extents=AIOS_CALLOC(nodes,sizeof(aios_extent))) ||
       !(m->blocks=AIOS_CALLOC(nodes,sizeof(block))) ||
       !(m->accounts=AIOS_CALLOC(m->contexts,sizeof(account))))goto fail;
    uint64_t own=sizeof(*m)+(uint64_t)nodes*(sizeof(aios_extent)+sizeof(block))+
        (uint64_t)m->contexts*sizeof(account)+aios_authority_footprint(a)+
        aios_registry_footprint(r)+aios_ledger_footprint(l);
    rc=aios_ledger_take(l,AIOS_MEMORY_RUNTIME_METADATA,own,&m->metadata);
    if(rc!=AIOS_OK)goto fail;
    (void)aios_ledger_commit(l,&m->metadata);
    rc=AIOS_INTERNAL;
    if(m->platform.mutex_create(m->platform.context,&m->mutex)!=0){m->mutex=NULL;goto fail;}
    rc=AIOS_NOMEM;
    m->region=(size_t)region;
    m->base=ops->acquire(ops->context,m->region);
    if(!m->base)goto fail;
    rc=AIOS_INTERNAL;
    if((uintptr_t)m->base&(ops->granularity-1))goto fail;
    aios_extents_init(&m->space,m->extents,c->max_blocks,region);
    m->id=atomic_fetch_add_explicit(&next_memory,1,memory_order_relaxed);

    rc=aios_authority_lock(a);if(rc!=AIOS_OK)goto fail;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->closing)rc=AIOS_REFUSED;
    else if(a->memory || a->pool || a->registry!=r || a->ledger!=l)rc=AIOS_BUSY;
    else {a->memory=m;m->growth_until=aios_authority_growth_locked(a);}
    int attached=rc==AIOS_OK;
    rc=aios_authority_unlock(a,rc);
    if(rc!=AIOS_OK){if(attached)a->memory=NULL;goto fail;}
    *out=m;return AIOS_OK;
fail:
    dispose(m);
    return rc;
}
int aios_memory_destroy(aios_memory *m) {
    if(!m)return AIOS_INVALID;
    aios_authority *a=m->authority;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    rc=a->pool || a->directory || a->control || a->devices?AIOS_BUSY:AIOS_OK;
    if(rc==AIOS_OK)rc=lock(m);
    if(rc==AIOS_OK) {
        rc=unlock(m,m->stats.blocks || m->granted || m->trimming?AIOS_BUSY:AIOS_OK);
        if(rc==AIOS_OK)a->memory=NULL;
    }
    rc=aios_authority_unlock(a,rc);
    if(rc!=AIOS_OK)return rc;
    dispose(m);
    return AIOS_OK;
}
