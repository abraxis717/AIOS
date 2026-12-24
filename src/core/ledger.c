/* Transactional resource accounting. Lock order: authority, registry, ledger. */
#include "internal.h"
#include <stdatomic.h>
#include <string.h>

#define MAX_RESERVATIONS (UINT32_C(1)<<24)
enum {FREE=0,RESERVED=1,COMMITTED=2};
typedef struct {
    uint64_t serial,bytes;aios_drone owner;
    uint64_t round;                    /* observation round it was committed in */
    aios_registry *pinned;             /* registry holding a pin for owner */
    uint32_t cls,state,next_free;
} slot;
struct aios_ledger {
    aios_platform platform;void *mutex;
    aios_authority *authority;         /* set once by bind */
    uint64_t id,next_serial;
    /* Committed bytes a sample may not show yet: those of rounds after settled.
       Each publication attempt observes, which ends a round; success settles
       every round it observed. */
    uint64_t round,settled,fresh_bytes,fresh_observed;
    uint32_t free_slot;
    aios_ledger_usage usage;
    slot slots[];
};
static atomic_uint_fast64_t next_ledger=1;

static int lock(aios_ledger *l){
    return l->platform.mutex_lock(l->platform.context,l->mutex)==0?AIOS_OK:AIOS_INTERNAL;
}
static int unlock(aios_ledger *l,int rc){
    return l->platform.mutex_unlock(l->platform.context,l->mutex)==0?rc:AIOS_INTERNAL;
}
static void bump(uint64_t *c){if(*c<UINT64_MAX)(*c)++;}
static uint64_t sum(const uint64_t *v){return v[0]+v[1]+v[2]+v[3];}
/* Cannot overflow: every reservation is checked against limit_bytes. */
static uint64_t total(const aios_ledger *l){return sum(l->usage.reserved)+sum(l->usage.committed);}

int aios_ledger_create(const aios_platform *p,uint32_t capacity,uint64_t limit,aios_ledger **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!aios_valid_platform(p) || !capacity || capacity>MAX_RESERVATIONS || !limit)return AIOS_INVALID;
    aios_ledger *l=AIOS_CALLOC(1,sizeof(*l)+capacity*sizeof(slot));if(!l)return AIOS_NOMEM;
    uint64_t id=atomic_fetch_add_explicit(&next_ledger,1,memory_order_relaxed);
    if(!id || id==UINT64_MAX){AIOS_FREE(l);return AIOS_OVERFLOW;}
    l->platform=*p;l->id=id;l->round=1;l->usage.capacity=capacity;l->usage.limit_bytes=limit;
    for(uint32_t i=0;i<capacity;i++)l->slots[i].next_free=i+1;
    if(p->mutex_create(p->context,&l->mutex)!=0){AIOS_FREE(l);return AIOS_INTERNAL;}
    *out=l;return AIOS_OK;
}
int aios_ledger_bind(aios_ledger *l,aios_authority *a) {
    if(!l || !a)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->closing)rc=AIOS_REFUSED;
    else if(a->ledger || a->claimed || a->pool)rc=AIOS_BUSY;
    else {
        rc=lock(l);
        if(rc==AIOS_OK) {
            if(l->authority || l->usage.outstanding)rc=AIOS_BUSY;
            else {l->authority=a;a->ledger=l;}
            rc=unlock(l,rc);
        }
    }
    return aios_authority_unlock(a,rc);
}
static void erase(aios_ledger *l,slot *s,uint64_t *account) {
    *account-=s->bytes;
    s->state=FREE;s->next_free=l->free_slot;l->free_slot=(uint32_t)(s-l->slots);
    l->usage.outstanding--;
}
static int take_locked(aios_ledger *l,uint64_t ceiling,uint32_t cls,const aios_drone *owner,
                       aios_registry *pinned,uint64_t bytes,aios_reservation *out) {
    aios_ledger_usage *u=&l->usage;
    uint64_t used=total(l);
    if(ceiling>u->limit_bytes)ceiling=u->limit_bytes;
    int rc=AIOS_OK;
    if(l->free_slot==u->capacity)rc=AIOS_BUSY;
    else if(used>ceiling || bytes>ceiling-used)rc=AIOS_REFUSED;
    else if(l->next_serial==UINT64_MAX)rc=AIOS_OVERFLOW;
    if(rc!=AIOS_OK){bump(&u->refusals);return rc;}
    slot *s=&l->slots[l->free_slot];
    uint32_t index=l->free_slot;
    l->free_slot=s->next_free;
    s->serial=++l->next_serial;s->bytes=bytes;s->cls=cls;s->state=RESERVED;
    s->owner=owner?*owner:(aios_drone){0};s->pinned=pinned;
    u->reserved[cls]+=bytes;u->outstanding++;u->reservations++;
    if(used+bytes>u->peak_bytes)u->peak_bytes=used+bytes;
    *out=(aios_reservation){l->id,s->serial,bytes,index,cls};
    return AIOS_OK;
}
/* Lock held around take_locked; an unlock failure undoes the reservation. */
static int take(aios_ledger *l,uint64_t ceiling,uint32_t cls,const aios_drone *owner,
                aios_registry *pinned,uint64_t bytes,aios_reservation *out) {
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    rc=take_locked(l,ceiling,cls,owner,pinned,bytes,out);
    int u=unlock(l,AIOS_OK);
    if(u==AIOS_OK)return rc;
    if(rc==AIOS_OK) {
        erase(l,&l->slots[out->slot],&l->usage.reserved[cls]);l->usage.reservations--;
    }
    memset(out,0,sizeof(*out));
    return u;
}
int aios_ledger_take(aios_ledger *l,uint32_t cls,uint64_t bytes,aios_reservation *out) {
    memset(out,0,sizeof(*out));
    return take(l,UINT64_MAX,cls,NULL,NULL,bytes,out);
}
int aios_ledger_reserve(aios_ledger *l,aios_memory_class cls,const aios_drone *owner,
                        uint64_t bytes,uint64_t now,aios_reservation *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!l || !out || !bytes || (unsigned)cls>=AIOS_MEMORY_CLASSES ||
       (cls==AIOS_MEMORY_PRIVATE_CONTEXT)!=(owner && owner->generation))return AIOS_INVALID;
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    aios_authority *a=l->authority;              /* permanent once set */
    rc=unlock(l,AIOS_OK);if(rc!=AIOS_OK)return rc;
    if(!a)return take(l,UINT64_MAX,(uint32_t)cls,owner,NULL,bytes,out);

    /* The publication cannot change until the reservation is in the ledger. */
    rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(now<a->last_now)rc=AIOS_STALE;
    else {
        a->last_now=now;
        const aios_entitlement *p=&a->publication;
        int live=!a->closing && p->generation && !p->drain && now<p->expires_ns;
        uint64_t ceiling=!live?0:a->claimed?l->usage.budget_bytes:UINT64_MAX;
        /* Private memory keeps its context from being retired. */
        aios_registry *r=owner?a->registry:NULL;
        if(r)rc=aios_registry_pin(r,*owner);
        if(rc==AIOS_OK)rc=take(l,ceiling,(uint32_t)cls,owner,r,bytes,out);
        else r=NULL;
        if(rc!=AIOS_OK && r)aios_registry_unpin(r,*owner);
    }
    int u=aios_authority_unlock(a,AIOS_OK);
    if(u!=AIOS_OK) {
        if(rc==AIOS_OK)(void)aios_ledger_rollback(l,out);
        memset(out,0,sizeof(*out));
        return u;
    }
    return rc;
}
static int resolve(aios_ledger *l,const aios_reservation *r,slot **out) {
    if(r->ledger_id!=l->id || r->slot>=l->usage.capacity || !r->serial ||
       r->serial>l->next_serial || r->memory_class>=AIOS_MEMORY_CLASSES)return AIOS_FOREIGN;
    slot *s=&l->slots[r->slot];
    if(s->serial!=r->serial || s->state==FREE)return AIOS_STALE;
    if(s->bytes!=r->bytes || s->cls!=r->memory_class)return AIOS_FOREIGN;
    *out=s;return AIOS_OK;
}
static int transition(aios_ledger *l,const aios_reservation *r,int from,int to) {
    if(!l || !r)return AIOS_INVALID;
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    slot *s=NULL;
    aios_ledger_usage *u=&l->usage;
    aios_registry *pinned=NULL;aios_drone owner={0};
    rc=resolve(l,r,&s);
    if(rc==AIOS_OK && s->state!=(uint32_t)from)rc=AIOS_INVALID;
    if(rc!=AIOS_OK)bump(&u->invalid_transitions);
    else if(to==COMMITTED) {
        u->reserved[s->cls]-=s->bytes;u->committed[s->cls]+=s->bytes;
        s->state=COMMITTED;u->commits++;
        s->round=l->round;l->fresh_bytes+=s->bytes;
    } else {
        pinned=s->pinned;owner=s->owner;
        if(from==RESERVED){erase(l,s,&u->reserved[s->cls]);u->rollbacks++;}
        else {
            if(s->round==l->round)l->fresh_bytes-=s->bytes;
            else if(s->round>l->settled)l->fresh_observed-=s->bytes;
            erase(l,s,&u->committed[s->cls]);u->releases++;
        }
    }
    rc=unlock(l,rc);
    if(pinned)aios_registry_unpin(pinned,owner);
    return rc;
}
int aios_ledger_commit(aios_ledger *l,const aios_reservation *r){return transition(l,r,RESERVED,COMMITTED);}
int aios_ledger_rollback(aios_ledger *l,const aios_reservation *r){return transition(l,r,RESERVED,FREE);}
int aios_ledger_release(aios_ledger *l,const aios_reservation *r){return transition(l,r,COMMITTED,FREE);}

int aios_ledger_get_usage(aios_ledger *l,aios_ledger_usage *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!l || !out)return AIOS_INVALID;
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    *out=l->usage;
    return unlock(l,AIOS_OK);
}
int aios_ledger_observe(aios_ledger *l,aios_ledger_usage *out,uint64_t *fresh) {
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    l->fresh_observed+=l->fresh_bytes;l->fresh_bytes=0;l->round++;
    *out=l->usage;*fresh=l->fresh_observed;
    return unlock(l,AIOS_OK);
}
int aios_ledger_settle(aios_ledger *l,uint64_t budget) {
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    l->usage.budget_bytes=budget;l->settled=l->round-1;l->fresh_observed=0;
    return unlock(l,AIOS_OK);
}
int aios_ledger_context_bytes(aios_ledger *l,aios_drone d,uint64_t *reserved,uint64_t *committed) {
    if(!l || !reserved || !committed || !d.generation)return AIOS_INVALID;
    *reserved=*committed=0;
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    for(uint32_t i=0;i<l->usage.capacity;i++) {
        const slot *s=&l->slots[i];
        if(s->state==FREE || s->cls!=AIOS_MEMORY_PRIVATE_CONTEXT || s->owner.slot!=d.slot ||
           s->owner.generation!=d.generation || s->owner.registry_id!=d.registry_id)continue;
        if(s->state==RESERVED)*reserved+=s->bytes;else *committed+=s->bytes;
    }
    return unlock(l,AIOS_OK);
}
int aios_ledger_destroy(aios_ledger *l) {
    if(!l)return AIOS_INVALID;
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    aios_authority *a=l->authority;
    rc=unlock(l,l->usage.outstanding?AIOS_BUSY:AIOS_OK);
    if(rc!=AIOS_OK)return rc;
    if(a) {
        rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
        if(a->claimed || a->pool)rc=AIOS_BUSY;
        else a->ledger=NULL;
        rc=aios_authority_unlock(a,rc);
        if(rc!=AIOS_OK)return rc;
    }
    l->platform.mutex_destroy(l->platform.context,l->mutex);
    AIOS_FREE(l);return AIOS_OK;
}
