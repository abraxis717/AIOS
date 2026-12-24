#include "internal.h"
#include <stdatomic.h>
#include <limits.h>
/* A slot whose generation reaches the limit is retired permanently, so a stale
   handle can never alias a later drone. Qualification lowers the limit. */
#ifndef AIOS_REGISTRY_GENERATION_LIMIT
#define AIOS_REGISTRY_GENERATION_LIMIT UINT32_MAX
#endif
typedef struct {uint32_t generation;int resident,busy;} entry;
struct aios_registry {
    aios_platform platform;void *mutex;entry *entries;
    uint32_t capacity,count;uint64_t identity;
};
static atomic_uint_fast64_t next_registry=1;
static int lock(aios_registry *r){return r->platform.mutex_lock(r->platform.context,r->mutex)==0?AIOS_OK:AIOS_INTERNAL;}
static int unlock(aios_registry *r){return r->platform.mutex_unlock(r->platform.context,r->mutex)==0?AIOS_OK:AIOS_INTERNAL;}
/* AIOS_FOREIGN: not issued by this registry. AIOS_STALE: issued, now retired. */
static int resolve(aios_registry *r,aios_drone d,entry **out){
    *out=NULL;
    if(d.registry_id!=r->identity || d.slot>=r->capacity || !d.generation ||
       d.generation>r->entries[d.slot].generation)return AIOS_FOREIGN;
    entry *e=&r->entries[d.slot];
    if(!e->resident || e->generation!=d.generation)return AIOS_STALE;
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
int aios_registry_admit(aios_registry *r,uint32_t limit,aios_drone *out) {
    if(out)*out=(aios_drone){0};
    if(!r || !out || !limit)return AIOS_INVALID;
    int rc=lock(r);if(rc!=AIOS_OK)return rc;
    if(r->count>=limit || r->count>=r->capacity)rc=AIOS_REFUSED;
    else {
        rc=AIOS_REFUSED;
        for(uint32_t i=0;i<r->capacity;i++){
            entry *e=&r->entries[i];if(e->resident || e->generation>=AIOS_REGISTRY_GENERATION_LIMIT)continue;
            e->generation++;e->resident=1;e->busy=0;r->count++;
            *out=(aios_drone){i,e->generation,r->identity};rc=AIOS_OK;break;
        }
    }
    int u=unlock(r);
    if(u!=AIOS_OK && rc==AIOS_OK){
        /* AIOS_INTERNAL means nothing was admitted. */
        r->entries[out->slot].resident=0;r->count--;*out=(aios_drone){0};
    }
    return u==AIOS_OK?rc:u;
}
int aios_registry_begin(aios_registry *r,aios_drone d) {
    if(!r)return AIOS_INVALID;
    int rc=lock(r);if(rc!=AIOS_OK)return rc;
    entry *e;rc=resolve(r,d,&e);
    if(rc==AIOS_OK && e->busy)rc=AIOS_BUSY;
    if(rc==AIOS_OK)e->busy=1;
    int u=unlock(r);return u==AIOS_OK?rc:u;
}
int aios_registry_end(aios_registry *r,aios_drone d) {
    if(!r)return AIOS_INVALID;
    int rc=lock(r);if(rc!=AIOS_OK)return rc;
    entry *e;rc=resolve(r,d,&e);
    if(rc==AIOS_OK && !e->busy)rc=AIOS_INVALID;
    if(rc==AIOS_OK)e->busy=0;
    int u=unlock(r);return u==AIOS_OK?rc:u;
}
int aios_registry_retire(aios_registry *r,aios_drone d) {
    if(!r)return AIOS_INVALID;
    int rc=lock(r);if(rc!=AIOS_OK)return rc;
    entry *e;rc=resolve(r,d,&e);
    if(rc==AIOS_OK && e->busy)rc=AIOS_BUSY;
    if(rc==AIOS_OK){e->resident=0;r->count--;}
    int u=unlock(r);return u==AIOS_OK?rc:u;
}
int aios_registry_count(aios_registry *r,uint32_t *out) {
    if(!r || !out)return AIOS_INVALID;
    int rc=lock(r);if(rc!=AIOS_OK)return rc;*out=r->count;return unlock(r);
}
int aios_registry_destroy(aios_registry *r) {
    if(!r)return AIOS_INVALID;
    int rc=lock(r);if(rc!=AIOS_OK)return rc;
    rc=r->count?AIOS_BUSY:AIOS_OK;
    int u=unlock(r);if(u!=AIOS_OK)return u;
    if(rc!=AIOS_OK)return rc;
    r->platform.mutex_destroy(r->platform.context,r->mutex);
    AIOS_FREE(r->entries);AIOS_FREE(r);return AIOS_OK;
}
