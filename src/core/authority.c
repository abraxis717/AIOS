#include "internal.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
static atomic_uint_fast64_t next_id=1;
int aios_authority_lock(aios_authority *a) {
    return a->platform.mutex_lock(a->platform.context,a->mutex)==0 ? AIOS_OK:AIOS_INTERNAL;
}
int aios_authority_unlock(aios_authority *a,int rc) {
    if(a->platform.mutex_unlock(a->platform.context,a->mutex)==0)return rc;
    a->poisoned=1;return AIOS_INTERNAL;
}
int aios_authority_create(const aios_platform *p,aios_authority **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!aios_valid_platform(p))return AIOS_INVALID;
    aios_authority *a=AIOS_CALLOC(1,sizeof(*a));
    if(!a)return AIOS_NOMEM;
    a->platform=*p;
    uint64_t id=atomic_fetch_add_explicit(&next_id,1,memory_order_relaxed);
    if(!id || id==UINT64_MAX) {AIOS_FREE(a);return AIOS_OVERFLOW;}
    a->id=id;
    if(p->mutex_create(p->context,&a->mutex)!=0) {AIOS_FREE(a);return AIOS_INTERNAL;}
    *out=a;return AIOS_OK;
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
int aios_authority_acquire(aios_authority *a,uint64_t now,uint32_t requested,aios_ticket *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!a || !out || !requested)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(now<a->last_now)rc=AIOS_STALE;
    else {
        a->last_now=now;
        if(a->closing || !a->publication.generation || !a->publication.permitted ||
           a->publication.drain || now>=a->publication.expires_ns) {
            rc=AIOS_REFUSED;
            if(a->counters.refusals<UINT64_MAX)a->counters.refusals++;
        } else if(a->executing) {
            rc=AIOS_BUSY;
            if(a->counters.busy_refusals<UINT64_MAX)a->counters.busy_refusals++;
        } else if(a->next_serial==UINT64_MAX || a->counters.acquisitions==UINT64_MAX)rc=AIOS_OVERFLOW;
        else {
            uint32_t width=requested<a->publication.batch_ceiling?requested:a->publication.batch_ceiling;
            if(!width)rc=AIOS_REFUSED;
            else {
                a->next_serial++;
                a->active=(aios_ticket){a->id,a->publication.generation,a->next_serial,width,0};
                *out=a->active;a->executing=1;a->counters.acquisitions++;
            }
        }
    }
    int u=aios_authority_unlock(a,AIOS_OK);
    if(u!=AIOS_OK && rc==AIOS_OK) {
        /* AIOS_INTERNAL means no ticket was granted: roll the grant back. */
        memset(&a->active,0,sizeof(a->active));a->executing=0;a->counters.acquisitions--;
        memset(out,0,sizeof(*out));
    }
    return u==AIOS_OK?rc:u;
}
int aios_authority_retire(aios_authority *a,const aios_ticket *ticket,uint32_t operations) {
    if(!a || !ticket)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    if(!a->executing || ticket->authority_id!=a->active.authority_id ||
       ticket->generation!=a->active.generation || ticket->serial!=a->active.serial ||
       ticket->width!=a->active.width || ticket->reserved) {
        rc=AIOS_FOREIGN;
        if(a->counters.invalid_retirements<UINT64_MAX)a->counters.invalid_retirements++;
    } else if(operations>ticket->width) {
        /* The ticket is genuine but the report is not: it stays outstanding. */
        rc=AIOS_INVALID;
        if(a->counters.invalid_retirements<UINT64_MAX)a->counters.invalid_retirements++;
    } else {
        /* Retiring the active ticket never fails on diagnostic arithmetic:
           retirements <= acquisitions, and operations saturates. */
        a->counters.retirements++;
        a->counters.operations=UINT64_MAX-a->counters.operations<operations?
            UINT64_MAX:a->counters.operations+operations;
        memset(&a->active,0,sizeof(a->active));a->executing=0;
    }
    return aios_authority_unlock(a,rc);
}
int aios_authority_snapshot(aios_authority *a,aios_entitlement *p,aios_counters *c,uint32_t *executing) {
    if(!a)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    if(p)*p=a->publication;
    if(c)*c=a->counters;
    if(executing)*executing=(uint32_t)a->executing;
    return aios_authority_unlock(a,AIOS_OK);
}
int aios_authority_close(aios_authority *a) {
    if(!a)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    a->closing=1;
    rc=a->executing?AIOS_BUSY:AIOS_OK;
    return aios_authority_unlock(a,rc);
}
int aios_authority_destroy(aios_authority *a) {
    if(!a)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    rc=(!a->closing || a->executing || a->claimed || a->registry)?AIOS_BUSY:AIOS_OK;
    int u=aios_authority_unlock(a,AIOS_OK);if(u!=AIOS_OK)return u;
    if(rc!=AIOS_OK)return rc;
    a->platform.mutex_destroy(a->platform.context,a->mutex);AIOS_FREE(a);return AIOS_OK;
}
