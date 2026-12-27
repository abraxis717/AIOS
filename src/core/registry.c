#include "internal.h"
#include <stdatomic.h>
#include <limits.h>
/* A slot whose generation reaches the limit is retired permanently, so a stale
   handle can never alias a later drone. Qualification lowers the limit. */
#ifndef AIOS_REGISTRY_GENERATION_LIMIT
#define AIOS_REGISTRY_GENERATION_LIMIT UINT32_MAX
#endif
typedef aios_registry_entry entry;
static atomic_uint_fast64_t next_registry=1;
int aios_registry_lock(aios_registry *r){
    return r->platform.mutex_lock(r->platform.context,r->mutex)==0?AIOS_OK:AIOS_INTERNAL;
}
int aios_registry_unlock(aios_registry *r,int rc){
    return r->platform.mutex_unlock(r->platform.context,r->mutex)==0?rc:AIOS_INTERNAL;
}
/* AIOS_FOREIGN: not issued by this registry. AIOS_STALE: issued, now retired.
   AIOS_BUSY: being retired. */
static int resolve(aios_registry *r,aios_drone d,entry **out){
    *out=NULL;
    if(d.registry_id!=r->identity || d.slot>=r->capacity || !d.generation ||
       d.generation>r->entries[d.slot].generation)return AIOS_FOREIGN;
    entry *e=&r->entries[d.slot];
    if(!e->resident || e->generation!=d.generation)return AIOS_STALE;
    if(e->retiring)return AIOS_BUSY;
    *out=e;return AIOS_OK;
}
int aios_registry_create(const aios_platform *p,uint32_t capacity,aios_registry **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!aios_valid_platform(p) || !capacity || capacity>UINT32_MAX/2)return AIOS_INVALID;
    aios_registry *r=AIOS_CALLOC(1,sizeof(*r));if(!r)return AIOS_NOMEM;
    r->entries=AIOS_CALLOC(capacity,sizeof(entry));
    if(!r->entries){AIOS_FREE(r);return AIOS_NOMEM;}
    uint64_t id=atomic_fetch_add_explicit(&next_registry,1,memory_order_relaxed);
    if(!id || id==UINT64_MAX){AIOS_FREE(r->entries);AIOS_FREE(r);return AIOS_OVERFLOW;}
    r->identity=id;r->capacity=capacity;r->platform=*p;
    if(p->mutex_create(p->context,&r->mutex)!=0){AIOS_FREE(r->entries);AIOS_FREE(r);return AIOS_INTERNAL;}
    *out=r;return AIOS_OK;
}
static void bump(uint64_t *counter){if(*counter<UINT64_MAX)(*counter)++;}
static void vacate(aios_registry *r,uint32_t slot) {
    r->entries[slot].resident=0;r->count--;
    if(slot<r->low)r->low=slot;
}
int aios_registry_insert_locked(aios_registry *r,uint32_t limit,aios_drone *out) {
    if(r->count<limit && r->count<r->capacity) {
        for(uint32_t i=r->low;i<r->capacity;i++){
            entry *e=&r->entries[i];
            if(e->resident || e->generation>=AIOS_REGISTRY_GENERATION_LIMIT)continue;
            r->low=i+1;
            e->generation++;e->resident=1;e->busy=0;e->state=NULL;r->count++;
            bump(&r->counters.admissions);
            *out=(aios_drone){i,e->generation,r->identity};
            return AIOS_OK;
        }
    }
    bump(&r->counters.refusals);
    return AIOS_REFUSED;
}
void aios_registry_rollback_locked(aios_registry *r,aios_drone d) {
    vacate(r,d.slot);r->counters.admissions--;
}
int aios_registry_admit(aios_registry *r,uint32_t limit,aios_drone *out) {
    if(out)*out=(aios_drone){0};
    if(!r || !out || !limit)return AIOS_INVALID;
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    if(r->authority) {
        /* A bound registry admits only under its authority's publication. */
        bump(&r->counters.refusals);rc=AIOS_REFUSED;
    } else rc=aios_registry_insert_locked(r,limit,out);
    int u=aios_registry_unlock(r,AIOS_OK);
    if(u!=AIOS_OK && rc==AIOS_OK){
        /* AIOS_INTERNAL means nothing was admitted. */
        aios_registry_rollback_locked(r,*out);*out=(aios_drone){0};
    }
    return u==AIOS_OK?rc:u;
}
int aios_registry_begin(aios_registry *r,aios_drone d) {
    if(!r)return AIOS_INVALID;
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    entry *e;rc=resolve(r,d,&e);
    if(rc==AIOS_OK && e->busy)rc=AIOS_BUSY;
    if(rc==AIOS_OK)e->busy=1;
    return aios_registry_unlock(r,rc);
}
int aios_registry_end(aios_registry *r,aios_drone d) {
    if(!r)return AIOS_INVALID;
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    entry *e;rc=resolve(r,d,&e);
    if(rc==AIOS_OK && !e->busy)rc=AIOS_INVALID;
    if(rc==AIOS_OK)e->busy=0;
    return aios_registry_unlock(r,rc);
}
int aios_registry_retire(aios_registry *r,aios_drone d) {
    if(!r)return AIOS_INVALID;
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    entry *e;rc=resolve(r,d,&e);
    if(rc==AIOS_OK && (e->busy || e->pins || e->holds))rc=AIOS_BUSY;
    if(rc==AIOS_OK){vacate(r,d.slot);bump(&r->counters.retirements);}
    return aios_registry_unlock(r,rc);
}
static int count_up(aios_registry *r,aios_drone d,int hold) {
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    entry *e;rc=resolve(r,d,&e);
    uint32_t *n=rc!=AIOS_OK?NULL:hold?&e->holds:&e->pins;
    if(n && *n==UINT32_MAX){rc=AIOS_OVERFLOW;n=NULL;}
    if(n)(*n)++;
    rc=aios_registry_unlock(r,rc);
    if(rc!=AIOS_OK && n)(*n)--;
    return rc;
}
static void count_down(aios_registry *r,aios_drone d,int hold) {
    if(aios_registry_lock(r)!=AIOS_OK)return;     /* the drone stays resident */
    entry *e=&r->entries[d.slot];
    if(hold)e->holds--;else e->pins--;
    (void)aios_registry_unlock(r,AIOS_OK);
}
int aios_registry_pin(aios_registry *r,aios_drone d){return count_up(r,d,0);}
void aios_registry_unpin(aios_registry *r,aios_drone d){count_down(r,d,0);}
int aios_registry_hold(aios_registry *r,aios_drone d){return count_up(r,d,1);}
void aios_registry_unhold(aios_registry *r,aios_drone d){count_down(r,d,1);}
static void unpin_locked(aios_registry *r,const aios_task *t,uint32_t n) {
    while(n-->0)r->entries[t[n].context.slot].pins--;
}
int aios_registry_pin_tasks(aios_registry *r,const aios_task *t,uint32_t n) {
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    uint32_t done=0;
    for(entry *e;done<n;done++) {
        rc=resolve(r,t[done].context,&e);
        if(rc==AIOS_OK && e->pins==UINT32_MAX)rc=AIOS_OVERFLOW;
        if(rc!=AIOS_OK)break;
        e->pins++;
    }
    if(rc!=AIOS_OK)unpin_locked(r,t,done);
    int pinned=rc==AIOS_OK;
    rc=aios_registry_unlock(r,rc);
    if(rc!=AIOS_OK && pinned)unpin_locked(r,t,n);
    return rc;
}
void aios_registry_unpin_tasks(aios_registry *r,const aios_task *t,uint32_t n) {
    if(aios_registry_lock(r)!=AIOS_OK)return;     /* the drones stay resident */
    unpin_locked(r,t,n);
    (void)aios_registry_unlock(r,AIOS_OK);
}
int aios_registry_check(aios_registry *r,aios_drone d) {
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    entry *e;
    return aios_registry_unlock(r,resolve(r,d,&e));
}
int aios_registry_state(aios_registry *r,aios_drone d,void *const *set,void **get) {
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    entry *e;rc=resolve(r,d,&e);
    if(rc==AIOS_OK && set)e->state=*set;
    if(rc==AIOS_OK && get)*get=e->state;
    return aios_registry_unlock(r,rc);
}
int aios_registry_begin_retire(aios_registry *r,aios_drone d) {
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    entry *e;rc=resolve(r,d,&e);
    if(rc==AIOS_OK && (e->busy || e->pins))rc=AIOS_BUSY;
    int marked=rc==AIOS_OK;
    if(marked)e->retiring=1;
    rc=aios_registry_unlock(r,rc);
    if(rc!=AIOS_OK && marked)e->retiring=0;
    return rc;
}
int aios_registry_end_retire(aios_registry *r,aios_drone d,int retire) {
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    entry *e=&r->entries[d.slot];
    if(retire && e->holds)rc=AIOS_BUSY;           /* another thread is adding to it */
    else if(retire){vacate(r,d.slot);bump(&r->counters.retirements);}
    e->retiring=0;
    return aios_registry_unlock(r,rc);
}
uint64_t aios_registry_footprint(const aios_registry *r) {
    return sizeof(*r)+(uint64_t)r->capacity*sizeof(entry);
}
int aios_registry_count(aios_registry *r,uint32_t *out) {
    if(!r || !out)return AIOS_INVALID;
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;*out=r->count;return aios_registry_unlock(r,AIOS_OK);
}
int aios_registry_counters(aios_registry *r,aios_admission_counters *out) {
    if(!r || !out)return AIOS_INVALID;
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    *out=r->counters;
    return aios_registry_unlock(r,AIOS_OK);
}
int aios_registry_destroy(aios_registry *r) {
    if(!r)return AIOS_INVALID;
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    aios_authority *a=r->authority;
    rc=r->count?AIOS_BUSY:AIOS_OK;
    rc=aios_registry_unlock(r,rc);
    if(rc!=AIOS_OK)return rc;
    if(a) {
        /* Detach in lock order. An attached FMS accounts from this registry. */
        rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
        if(a->claimed || a->pool || a->memory || a->workloads)rc=AIOS_BUSY;
        else {
            rc=aios_registry_lock(r);
            if(rc==AIOS_OK) {
                if(r->count)rc=AIOS_BUSY;
                else {a->registry=NULL;r->authority=NULL;}
                rc=aios_registry_unlock(r,rc);
            }
        }
        rc=aios_authority_unlock(a,rc);
        if(rc!=AIOS_OK)return rc;
    }
    r->platform.mutex_destroy(r->platform.context,r->mutex);
    AIOS_FREE(r->entries);AIOS_FREE(r);return AIOS_OK;
}
