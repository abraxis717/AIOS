#include "internal.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
static atomic_uint_fast64_t next_id=1;
/* A lane whose generation reaches the limit is never granted again.
   Qualification lowers the limit. */
#ifndef AIOS_LANE_GENERATION_LIMIT
#define AIOS_LANE_GENERATION_LIMIT UINT64_MAX
#endif
int aios_authority_lock(aios_authority *a) {
    return a->platform.mutex_lock(a->platform.context,a->mutex)==0 ? AIOS_OK:AIOS_INTERNAL;
}
int aios_authority_unlock(aios_authority *a,int rc) {
    if(a->platform.mutex_unlock(a->platform.context,a->mutex)==0)return rc;
    a->poisoned=1;return AIOS_INTERNAL;
}
int aios_authority_create(const aios_platform *p,aios_authority **out) {
    return aios_authority_create_lanes(p,1,out);
}
int aios_authority_create_lanes(const aios_platform *p,uint32_t capacity,aios_authority **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!aios_valid_platform(p) || !capacity || capacity>AIOS_LANE_CAPACITY_LIMIT)return AIOS_INVALID;
    aios_authority *a=AIOS_CALLOC(1,sizeof(*a)+capacity*sizeof(a->lanes[0]));
    if(!a)return AIOS_NOMEM;
    a->capacity=capacity;
    for(uint32_t i=0;i<capacity;i++)a->lanes[i].next_free=i+1;
    a->platform=*p;
    uint64_t id=atomic_fetch_add_explicit(&next_id,1,memory_order_relaxed);
    if(!id || id==UINT64_MAX) {AIOS_FREE(a);return AIOS_OVERFLOW;}
    a->id=id;
    if(p->mutex_create(p->context,&a->mutex)!=0) {AIOS_FREE(a);return AIOS_INTERNAL;}
    *out=a;return AIOS_OK;
}
uint32_t aios_authority_open_lanes_locked(const aios_authority *a) {
    const aios_entitlement *p=&a->publication;
    if(a->closing || a->poisoned || !p->generation || !p->permitted || p->drain)return 0;
    return p->lane_ceiling<a->capacity?p->lane_ceiling:a->capacity;
}
static void notify_locked(aios_authority *a) {
    if(a->pool)aios_pool_notify_locked(a->pool,aios_authority_open_lanes_locked(a));
}
/* A publication, or its end, also decides whether memory may grow. */
static void published_locked(aios_authority *a) {
    if(a->memory)aios_memory_notify_locked(a->memory,aios_authority_growth_locked(a));
    notify_locked(a);
}
uint64_t aios_authority_growth_locked(const aios_authority *a) {
    const aios_entitlement *p=&a->publication;
    return a->closing || a->poisoned || !p->generation || p->drain?0:p->expires_ns;
}
int aios_authority_time_locked(aios_authority *a,const uint64_t *supplied,uint64_t *now) {
    if(supplied) {
        if(*supplied<a->last_now)return AIOS_STALE;
        a->last_now=*supplied;
    } else {
        uint64_t t;
        if(!a->platform.monotonic_ns || a->platform.monotonic_ns(a->platform.context,&t)!=0)
            return AIOS_INTERNAL;
        /* Expiry is judged at the latest time anyone has observed. */
        if(t>a->last_now)a->last_now=t;
    }
    *now=a->last_now;
    return AIOS_OK;
}
uint64_t aios_authority_footprint(const aios_authority *a) {
    return sizeof(*a)+(uint64_t)a->capacity*sizeof(a->lanes[0]);
}
int aios_authority_apply_locked(aios_authority *a,const aios_entitlement *e,uint64_t now) {
    /* A concurrent acquirer may already have observed a later time than the
       publisher sampled. That must never cause a revocation to be dropped:
       revocations are ordered by generation alone. A permissive publication
       must additionally be unexpired at the latest observed time. */
    uint64_t seen=now>a->last_now?now:a->last_now;
    if(a->closing)return AIOS_REFUSED;
    if(a->poisoned)return AIOS_INTERNAL;
    if(AIOS_PUBLISH_FAULT())return AIOS_STALE;
    if(e->generation<=a->publication.generation ||
       (e->permitted && (e->published_ns<a->publication.published_ns || e->expires_ns<=seen)))
        return AIOS_STALE;
    a->publication=*e;a->last_now=seen;
    if(a->counters.publications<UINT64_MAX)a->counters.publications++;
    published_locked(a);
    return AIOS_OK;
}
int aios_authority_revoke_locked(aios_authority *a) {
    if(!a->publication.generation)return AIOS_OK;
    if(a->publication.generation==UINT64_MAX || a->last_now==UINT64_MAX)return AIOS_OVERFLOW;
    aios_entitlement e;memset(&e,0,sizeof(e));
    e.generation=a->publication.generation+1;
    e.published_ns=a->last_now;e.expires_ns=a->last_now+1;e.drain=1;
    a->publication=e;
    if(a->counters.publications<UINT64_MAX)a->counters.publications++;
    published_locked(a);
    return AIOS_OK;
}
int aios_authority_publish(aios_authority *a,const aios_entitlement *e,uint64_t now) {
    if(!a || !e || !e->generation || e->published_ns>now || e->expires_ns<=e->published_ns ||
       e->permitted>1 || e->drain>1 ||
       (e->permitted && (!e->batch_ceiling || !e->lane_ceiling || e->drain || e->expires_ns<=now)) ||
       (!e->permitted && e->batch_ceiling)) return AIOS_INVALID;
    int rc=aios_authority_lock(a); if(rc!=AIOS_OK)return rc;
    rc=a->claimed && !a->closing?AIOS_REFUSED:aios_authority_apply_locked(a,e,now);
    return aios_authority_unlock(a,rc);
}
/* Caller holds the lock and has advanced last_now. */
static int grant_locked(aios_authority *a,uint32_t requested,aios_ticket *out) {
    const aios_entitlement *p=&a->publication;
    if(a->closing || !p->generation || !p->permitted || p->drain || a->last_now>=p->expires_ns) {
        if(a->counters.refusals<UINT64_MAX)a->counters.refusals++;
        return AIOS_REFUSED;
    }
    if(a->executing>=a->capacity || a->executing>=p->lane_ceiling) {
        if(a->counters.busy_refusals<UINT64_MAX)a->counters.busy_refusals++;
        return AIOS_BUSY;
    }
    /* Below capacity with no free lane: the rest have exhausted their
       generations. */
    if(a->free_lane==a->capacity || a->next_serial==UINT64_MAX ||
       a->counters.acquisitions==UINT64_MAX)return AIOS_OVERFLOW;
    uint32_t width=requested<p->batch_ceiling?requested:p->batch_ceiling;
    if(!width)return AIOS_REFUSED;
    uint32_t lane=a->free_lane;
    aios_lane_slot *s=&a->lanes[lane];
    a->free_lane=s->next_free;
    s->generation++;
    a->next_serial++;
    s->active=(aios_ticket){a->id,p->generation,a->next_serial,width,lane};
    *out=s->active;
    if(++a->executing>a->peak)a->peak=a->executing;
    a->counters.acquisitions++;
    return AIOS_OK;
}
static void free_lane_locked(aios_authority *a,uint32_t lane) {
    aios_lane_slot *s=&a->lanes[lane];
    memset(&s->active,0,sizeof(s->active));a->executing--;
    if(s->generation<AIOS_LANE_GENERATION_LIMIT){s->next_free=a->free_lane;a->free_lane=lane;}
}
/* Caller holds the lock. The slot a genuine outstanding ticket names, or NULL. */
static aios_lane_slot *resolve_locked(aios_authority *a,const aios_ticket *t) {
    if(!t->serial || t->reserved>=a->capacity)return NULL;
    aios_lane_slot *s=&a->lanes[t->reserved];
    const aios_ticket *k=&s->active;
    return t->authority_id==k->authority_id && t->generation==k->generation &&
           t->serial==k->serial && t->width==k->width?s:NULL;
}
static int finish_acquire(aios_authority *a,int rc,aios_ticket *out) {
    int u=aios_authority_unlock(a,AIOS_OK);
    if(u==AIOS_OK)return rc;
    if(rc==AIOS_OK) {
        /* AIOS_INTERNAL means no ticket was granted: roll the grant back. */
        free_lane_locked(a,out->reserved);a->counters.acquisitions--;
        memset(out,0,sizeof(*out));
    }
    return u;
}
int aios_authority_acquire(aios_authority *a,uint64_t now,uint32_t requested,aios_ticket *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!a || !out || !requested)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(now<a->last_now)rc=AIOS_STALE;
    else {a->last_now=now;rc=grant_locked(a,requested,out);}
    return finish_acquire(a,rc,out);
}
/* Caller holds the lock, which is given back. */
static int acquire_clocked_locked(aios_authority *a,uint32_t requested,aios_ticket *out,
                                  uint64_t *lane_generation) {
    memset(out,0,sizeof(*out));*lane_generation=0;
    uint64_t now=0;
    int rc;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else rc=aios_authority_time_locked(a,NULL,&now);
    if(rc==AIOS_OK) {
        rc=grant_locked(a,requested,out);
        if(rc==AIOS_OK)*lane_generation=a->lanes[out->reserved].generation;
    }
    return finish_acquire(a,rc,out);
}
int aios_authority_acquire_clocked(aios_authority *a,uint32_t requested,aios_ticket *out,
                                   uint64_t *lane_generation) {
    int rc=aios_authority_lock(a);
    if(rc!=AIOS_OK){memset(out,0,sizeof(*out));*lane_generation=0;return rc;}
    return acquire_clocked_locked(a,requested,out,lane_generation);
}
/* Caller holds the lock. */
static int retire_locked(aios_authority *a,const aios_ticket *ticket,uint32_t operations) {
    const aios_lane_slot *s=resolve_locked(a,ticket);
    /* A genuine ticket whose report is not genuine stays outstanding. */
    int rc=!s?AIOS_FOREIGN:operations>ticket->width?AIOS_INVALID:AIOS_OK;
    if(rc!=AIOS_OK) {
        if(a->counters.invalid_retirements<UINT64_MAX)a->counters.invalid_retirements++;
        return rc;
    }
    /* Retiring an active ticket never fails on diagnostic arithmetic:
       retirements <= acquisitions, and operations saturates. */
    a->counters.retirements++;
    a->counters.operations=UINT64_MAX-a->counters.operations<operations?
        UINT64_MAX:a->counters.operations+operations;
    free_lane_locked(a,ticket->reserved);
    return AIOS_OK;
}
static int retire(aios_authority *a,const aios_ticket *ticket,uint32_t operations,int notify) {
    if(!a || !ticket)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    rc=retire_locked(a,ticket,operations);
    if(rc==AIOS_OK && notify)notify_locked(a);
    return aios_authority_unlock(a,rc);
}
int aios_authority_retire(aios_authority *a,const aios_ticket *ticket,uint32_t operations) {
    return retire(a,ticket,operations,1);
}
int aios_authority_retire_quiet(aios_authority *a,const aios_ticket *ticket,uint32_t operations) {
    return retire(a,ticket,operations,0);
}
int aios_authority_exchange(aios_authority *a,const aios_ticket *old,uint32_t operations,
                            uint32_t requested,aios_ticket *out,uint64_t *lane_generation) {
    int rc=aios_authority_lock(a);
    if(rc!=AIOS_OK){memset(out,0,sizeof(*out));*lane_generation=0;return rc;}
    (void)retire_locked(a,old,operations);
    return acquire_clocked_locked(a,requested,out,lane_generation);
}
int aios_authority_ticket_lane(aios_authority *a,const aios_ticket *ticket,aios_lane *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!a || !ticket || !out)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    const aios_lane_slot *s=resolve_locked(a,ticket);
    if(s){out->index=ticket->reserved;out->generation=s->generation;}
    else rc=AIOS_FOREIGN;
    return aios_authority_unlock(a,rc);
}
int aios_authority_lanes(aios_authority *a,aios_lane_status *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!a || !out)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    out->capacity=a->capacity;out->executing=a->executing;out->peak=a->peak;
    for(uint32_t i=0;i<a->capacity;i++)
        if(!a->lanes[i].active.serial && a->lanes[i].generation>=AIOS_LANE_GENERATION_LIMIT)
            out->exhausted++;
    return aios_authority_unlock(a,AIOS_OK);
}
int aios_authority_snapshot(aios_authority *a,aios_entitlement *p,aios_counters *c,uint32_t *executing) {
    if(!a)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    if(p)*p=a->publication;
    if(c)*c=a->counters;
    if(executing)*executing=a->executing;
    return aios_authority_unlock(a,AIOS_OK);
}
int aios_authority_close(aios_authority *a) {
    if(!a)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    a->closing=1;
    published_locked(a);
    rc=a->executing?AIOS_BUSY:AIOS_OK;
    return aios_authority_unlock(a,rc);
}
int aios_authority_destroy(aios_authority *a) {
    if(!a)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    rc=(!a->closing || a->executing || a->claimed || a->registry ||
        a->ledger || a->pool || a->memory || a->directory || a->devices || a->workloads)?AIOS_BUSY:AIOS_OK;
    int u=aios_authority_unlock(a,AIOS_OK);if(u!=AIOS_OK)return u;
    if(rc!=AIOS_OK)return rc;
    a->platform.mutex_destroy(a->platform.context,a->mutex);AIOS_FREE(a);return AIOS_OK;
}
