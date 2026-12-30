/* Transactional resource accounting. Lock order: authority, registry, ledger. */
#include "internal.h"
#include <stdatomic.h>
#include <string.h>

#define MAX_RESERVATIONS (UINT32_C(1)<<24)
enum {FREE=0,RESERVED=1,COMMITTED=2};
typedef struct {
    uint64_t serial,bytes;aios_drone owner;
    uint64_t drawn;                    /* of a reservation: bytes in use */
    uint64_t round,fresh;              /* bytes committed in that observation round */
    aios_registry *pinned;             /* registry holding a pin or hold for owner */
    uint32_t cls,state,next_free;
    int hold;                          /* pinned is a hold */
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
    /* By class; the last entry is their sum. The arrays inside usage are unused. */
    aios_ledger_class held[AIOS_MEMORY_CLASS_COUNT+1];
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
#define ALL AIOS_MEMORY_CLASS_COUNT
/* Cannot overflow: every reservation is checked against limit_bytes. */
static uint64_t total(const aios_ledger *l){return l->held[ALL].reserved+l->held[ALL].committed;}
static void add_reserved(aios_ledger *l,uint32_t cls,uint64_t n) {
    for(uint32_t i=cls;;i=ALL) {
        aios_ledger_class *h=&l->held[i];
        h->reserved+=n;if(h->reserved>h->peak_reserved)h->peak_reserved=h->reserved;
        if(i==ALL)return;
    }
}
static void add_committed(aios_ledger *l,uint32_t cls,uint64_t n) {
    for(uint32_t i=cls;;i=ALL) {
        aios_ledger_class *h=&l->held[i];
        h->committed+=n;if(h->committed>h->peak_committed)h->peak_committed=h->committed;
        if(i==ALL)return;
    }
}
static void sub_reserved(aios_ledger *l,uint32_t cls,uint64_t n){l->held[cls].reserved-=n;l->held[ALL].reserved-=n;}
static void sub_committed(aios_ledger *l,uint32_t cls,uint64_t n){l->held[cls].committed-=n;l->held[ALL].committed-=n;}
/* Forget up to n fresh bytes of s: they are gone before a sample could miss them. */
static void unfresh(aios_ledger *l,slot *s,uint64_t n) {
    if(n>s->fresh)n=s->fresh;
    if(s->round==l->round)l->fresh_bytes-=n;
    else if(s->round>l->settled)l->fresh_observed-=n;
    s->fresh-=n;
}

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
static void erase(aios_ledger *l,slot *s) {
    s->state=FREE;s->next_free=l->free_slot;l->free_slot=(uint32_t)(s-l->slots);
    l->usage.outstanding--;
}
static int take_locked(aios_ledger *l,uint64_t ceiling,uint32_t cls,const aios_drone *owner,
                       aios_registry *pinned,int hold,uint64_t bytes,aios_reservation *out) {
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
    s->owner=owner?*owner:(aios_drone){0};s->pinned=pinned;s->hold=hold;
    s->drawn=0;s->fresh=0;
    add_reserved(l,cls,bytes);u->outstanding++;u->reservations++;
    if(used+bytes>u->peak_bytes)u->peak_bytes=used+bytes;
    *out=(aios_reservation){l->id,s->serial,bytes,index,cls};
    return AIOS_OK;
}
/* Lock held around take_locked; an unlock failure undoes the reservation. */
static int take(aios_ledger *l,uint64_t ceiling,uint32_t cls,const aios_drone *owner,
                aios_registry *pinned,int hold,uint64_t bytes,aios_reservation *out) {
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    rc=take_locked(l,ceiling,cls,owner,pinned,hold,bytes,out);
    int u=unlock(l,AIOS_OK);
    if(u==AIOS_OK)return rc;
    if(rc==AIOS_OK) {
        sub_reserved(l,cls,bytes);erase(l,&l->slots[out->slot]);l->usage.reservations--;
    }
    memset(out,0,sizeof(*out));
    return u;
}
int aios_ledger_take(aios_ledger *l,uint32_t cls,uint64_t bytes,aios_reservation *out) {
    memset(out,0,sizeof(*out));
    return take(l,UINT64_MAX,cls,NULL,NULL,0,bytes,out);
}
static int entitled(aios_ledger *l,uint32_t cls,const aios_drone *owner,int hold,
                    uint64_t bytes,const uint64_t *supplied,aios_reservation *out) {
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    aios_authority *a=l->authority;              /* permanent once set */
    rc=unlock(l,AIOS_OK);if(rc!=AIOS_OK)return rc;
    if(!a)return take(l,UINT64_MAX,cls,owner,NULL,0,bytes,out);

    /* The publication cannot change until the reservation is in the ledger. */
    rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    uint64_t now=0;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else rc=aios_authority_time_locked(a,supplied,&now);
    if(rc==AIOS_OK) {
        const aios_entitlement *p=&a->publication;
        int live=!a->closing && p->generation && !p->drain && now<p->expires_ns;
        uint64_t ceiling=!live?0:a->claimed?l->usage.budget_bytes:UINT64_MAX;
        /* Private memory keeps its context from being retired. */
        aios_registry *r=owner?a->registry:NULL;
        if(r)rc=hold?aios_registry_hold(r,*owner):aios_registry_pin(r,*owner);
        if(rc==AIOS_OK)rc=take(l,ceiling,cls,owner,r,hold,bytes,out);
        else r=NULL;
        if(rc!=AIOS_OK && r){if(hold)aios_registry_unhold(r,*owner);else aios_registry_unpin(r,*owner);}
    }
    int u=aios_authority_unlock(a,AIOS_OK);
    if(u!=AIOS_OK) {
        if(rc==AIOS_OK)(void)aios_ledger_rollback(l,out);
        memset(out,0,sizeof(*out));
        return u;
    }
    return rc;
}
int aios_ledger_reserve(aios_ledger *l,aios_memory_class cls,const aios_drone *owner,
                        uint64_t bytes,uint64_t now,aios_reservation *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!l || !out || !bytes || (unsigned)cls>=AIOS_MEMORY_CLASS_COUNT ||
       (cls==AIOS_MEMORY_PRIVATE_CONTEXT)!=(owner && owner->generation))return AIOS_INVALID;
    return entitled(l,(uint32_t)cls,owner,0,bytes,&now,out);
}
int aios_ledger_reserve_clocked(aios_ledger *l,uint32_t cls,const aios_drone *owner,
                                uint64_t bytes,aios_reservation *out) {
    memset(out,0,sizeof(*out));
    return entitled(l,cls,owner,owner!=NULL,bytes,NULL,out);
}
static int resolve(aios_ledger *l,const aios_reservation *r,slot **out) {
    if(r->ledger_id!=l->id || r->slot>=l->usage.capacity || !r->serial ||
       r->serial>l->next_serial || r->memory_class>=AIOS_MEMORY_CLASS_COUNT)return AIOS_FOREIGN;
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
    aios_registry *pinned=NULL;aios_drone owner={0};int hold=0;
    rc=resolve(l,r,&s);
    if(rc==AIOS_OK && (s->state!=(uint32_t)from || s->drawn))rc=AIOS_INVALID;
    if(rc!=AIOS_OK)bump(&u->invalid_transitions);
    else if(to==COMMITTED) {
        sub_reserved(l,s->cls,s->bytes);add_committed(l,s->cls,s->bytes);
        s->state=COMMITTED;u->commits++;
        s->round=l->round;s->fresh=s->bytes;l->fresh_bytes+=s->bytes;
    } else {
        pinned=s->pinned;owner=s->owner;hold=s->hold;
        if(from==RESERVED){sub_reserved(l,s->cls,s->bytes);u->rollbacks++;}
        else {unfresh(l,s,s->bytes);sub_committed(l,s->cls,s->bytes);u->releases++;}
        erase(l,s);
    }
    rc=unlock(l,rc);
    if(pinned){if(hold)aios_registry_unhold(pinned,owner);else aios_registry_unpin(pinned,owner);}
    return rc;
}
int aios_ledger_commit(aios_ledger *l,const aios_reservation *r){return transition(l,r,RESERVED,COMMITTED);}
int aios_ledger_rollback(aios_ledger *l,const aios_reservation *r){return transition(l,r,RESERVED,FREE);}
int aios_ledger_release(aios_ledger *l,const aios_reservation *r){return transition(l,r,COMMITTED,FREE);}

/* Part of a reservation becomes, or stops being, allocated memory. */
static int move(aios_ledger *l,const aios_reservation *r,uint64_t bytes,int draw) {
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    slot *s=NULL;
    rc=resolve(l,r,&s);
    if(rc==AIOS_OK && (s->state!=RESERVED || bytes>(draw?s->bytes-s->drawn:s->drawn)))rc=AIOS_INVALID;
    if(rc!=AIOS_OK)bump(&l->usage.invalid_transitions);
    else if(draw) {
        if(s->round!=l->round){s->round=l->round;s->fresh=0;}
        s->drawn+=bytes;s->fresh+=bytes;l->fresh_bytes+=bytes;
        sub_reserved(l,s->cls,bytes);add_committed(l,s->cls,bytes);
    } else {
        unfresh(l,s,bytes);s->drawn-=bytes;
        sub_committed(l,s->cls,bytes);add_reserved(l,s->cls,bytes);
    }
    return unlock(l,rc);
}
int aios_ledger_draw(aios_ledger *l,const aios_reservation *r,uint64_t bytes){return move(l,r,bytes,1);}
int aios_ledger_undraw(aios_ledger *l,const aios_reservation *r,uint64_t bytes){return move(l,r,bytes,0);}

/* A committed block has become smaller. */
int aios_ledger_shrink(aios_ledger *l,aios_reservation *r,uint64_t bytes) {
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    slot *s=NULL;
    rc=resolve(l,r,&s);
    if(rc==AIOS_OK && (s->state!=COMMITTED || !bytes || bytes>s->bytes))rc=AIOS_INVALID;
    if(rc!=AIOS_OK)bump(&l->usage.invalid_transitions);
    else {
        unfresh(l,s,s->bytes-bytes);sub_committed(l,s->cls,s->bytes-bytes);
        s->bytes=r->bytes=bytes;
    }
    return unlock(l,rc);
}

int aios_ledger_get_class(aios_ledger *l,unsigned cls,aios_ledger_class *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!l || !out || (cls>=AIOS_MEMORY_CLASS_COUNT && cls!=AIOS_MEMORY_ALL))return AIOS_INVALID;
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    *out=l->held[cls==AIOS_MEMORY_ALL?ALL:cls];
    return unlock(l,AIOS_OK);
}
int aios_ledger_get_usage(aios_ledger *l,aios_ledger_usage *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!l || !out)return AIOS_INVALID;
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    *out=l->usage;
    for(int i=0;i<AIOS_MEMORY_CLASSES;i++) {
        out->reserved[i]=l->held[i].reserved;out->committed[i]=l->held[i].committed;
    }
    return unlock(l,AIOS_OK);
}
int aios_ledger_observe(aios_ledger *l,aios_ledger_class held[AIOS_MEMORY_CLASS_COUNT+1],uint64_t *fresh) {
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    l->fresh_observed+=l->fresh_bytes;l->fresh_bytes=0;l->round++;
    memcpy(held,l->held,sizeof(l->held));*fresh=l->fresh_observed;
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
        if(s->state==RESERVED){*reserved+=s->bytes-s->drawn;*committed+=s->drawn;}
        else *committed+=s->bytes;
    }
    return unlock(l,AIOS_OK);
}
uint64_t aios_ledger_footprint(const aios_ledger *l) {
    return sizeof(*l)+(uint64_t)l->usage.capacity*sizeof(slot);
}
int aios_ledger_destroy(aios_ledger *l) {
    if(!l)return AIOS_INVALID;
    int rc=lock(l);if(rc!=AIOS_OK)return rc;
    aios_authority *a=l->authority;
    rc=unlock(l,l->usage.outstanding?AIOS_BUSY:AIOS_OK);
    if(rc!=AIOS_OK)return rc;
    if(a) {
        rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
        if(a->claimed || a->pool || a->memory)rc=AIOS_BUSY;
        else a->ledger=NULL;
        rc=aios_authority_unlock(a,rc);
        if(rc!=AIOS_OK)return rc;
    }
    l->platform.mutex_destroy(l->platform.context,l->mutex);
    AIOS_FREE(l);return AIOS_OK;
}
