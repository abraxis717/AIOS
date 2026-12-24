#include "aios/api.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
struct aios_authority {
    aios_platform platform;
    void *mutex;
    aios_entitlement publication;
    aios_ticket active;
    aios_counters counters;
    uint64_t id,next_serial,last_now;
    int executing,closing;
};
static atomic_uint_fast64_t next_id=ATOMIC_VAR_INIT(1);
static int valid_platform(const aios_platform *p) {
    return p && p->mutex_create && p->mutex_lock && p->mutex_unlock && p->mutex_destroy;
}
static int lock(aios_authority *a) {return a->platform.mutex_lock(a->platform.context,a->mutex)==0 ? AIOS_OK:AIOS_INTERNAL;}
static int unlock(aios_authority *a) {return a->platform.mutex_unlock(a->platform.context,a->mutex)==0 ? AIOS_OK:AIOS_INTERNAL;}
int aios_authority_create(const aios_platform *p,aios_authority **out) {
    if(!out || !valid_platform(p)) return AIOS_INVALID;
    *out=NULL;
    aios_authority *a=calloc(1,sizeof(*a));
    if(!a)return AIOS_NOMEM;
    a->platform=*p;
    uint64_t id=atomic_fetch_add_explicit(&next_id,1,memory_order_relaxed);
    if(!id || id==UINT64_MAX) {free(a);return AIOS_OVERFLOW;}
    a->id=id;
    if(p->mutex_create(p->context,&a->mutex)!=0) {free(a);return AIOS_INTERNAL;}
    *out=a;return AIOS_OK;
}
int aios_authority_publish(aios_authority *a,const aios_entitlement *e,uint64_t now) {
    if(!a || !e || !e->generation || e->published_ns>now || e->expires_ns<=e->published_ns ||
       e->permitted>1 || e->drain>1 ||
       (e->permitted && (!e->batch_ceiling || !e->lane_ceiling || e->drain || e->expires_ns<=now)) ||
       (!e->permitted && e->batch_ceiling)) return AIOS_INVALID;
    int rc=lock(a); if(rc!=AIOS_OK)return rc;
    if(a->closing)rc=AIOS_REFUSED;
    else if(now<a->last_now || e->generation<=a->publication.generation ||
            e->published_ns<a->publication.published_ns)rc=AIOS_STALE;
    else if(a->counters.publications==UINT64_MAX)rc=AIOS_OVERFLOW;
    else { a->publication=*e;a->last_now=now;a->counters.publications++; }
    int u=unlock(a);return u==AIOS_OK?rc:u;
}
int aios_authority_acquire(aios_authority *a,uint64_t now,uint32_t requested,aios_ticket *out) {
    if(!a || !out || !requested)return AIOS_INVALID;
    memset(out,0,sizeof(*out));
    int rc=lock(a);if(rc!=AIOS_OK)return rc;
    if(now<a->last_now)rc=AIOS_STALE;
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
    int u=unlock(a);return u==AIOS_OK?rc:u;
}
int aios_authority_retire(aios_authority *a,const aios_ticket *ticket,uint32_t operations) {
    if(!a || !ticket)return AIOS_INVALID;
    int rc=lock(a);if(rc!=AIOS_OK)return rc;
    if(!a->executing || ticket->authority_id!=a->active.authority_id ||
       ticket->generation!=a->active.generation || ticket->serial!=a->active.serial ||
       ticket->width!=a->active.width || ticket->reserved || operations>ticket->width) {
        rc=AIOS_FOREIGN;
        if(a->counters.invalid_retirements<UINT64_MAX)a->counters.invalid_retirements++;
    } else if(a->counters.retirements==UINT64_MAX || UINT64_MAX-a->counters.operations<operations)
        rc=AIOS_OVERFLOW;
    else {
        a->counters.retirements++;a->counters.operations+=operations;
        memset(&a->active,0,sizeof(a->active));a->executing=0;
    }
    int u=unlock(a);return u==AIOS_OK?rc:u;
}
int aios_authority_snapshot(aios_authority *a,aios_entitlement *p,aios_counters *c,uint32_t *executing) {
    if(!a)return AIOS_INVALID;
    int rc=lock(a);if(rc!=AIOS_OK)return rc;
    if(p)*p=a->publication;
    if(c)*c=a->counters;
    if(executing)*executing=(uint32_t)a->executing;
    return unlock(a);
}
int aios_authority_close(aios_authority *a) {
    if(!a)return AIOS_INVALID;
    int rc=lock(a);if(rc!=AIOS_OK)return rc;
    a->closing=1;
    rc=a->executing?AIOS_BUSY:AIOS_OK;
    int u=unlock(a);return u==AIOS_OK?rc:u;
}
int aios_authority_destroy(aios_authority *a) {
    if(!a)return AIOS_INVALID;
    int rc=lock(a);if(rc!=AIOS_OK)return rc;
    rc=(!a->closing || a->executing)?AIOS_BUSY:AIOS_OK;
    int u=unlock(a);if(u!=AIOS_OK)return u;
    if(rc!=AIOS_OK)return rc;
    a->platform.mutex_destroy(a->platform.context,a->mutex);free(a);return AIOS_OK;
}
