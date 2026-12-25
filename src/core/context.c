/* Admission and retirement of a context over every attached service. No lock is
 * held between the steps: during retirement the registry refuses anything new
 * for the context, so what has been checked and released stays so. */
#include "internal.h"
#include "aios/context.h"
#include <string.h>

typedef struct {
    aios_registry *registry;aios_memory *memory;aios_directory *directory;aios_exchange *exchange;
    int devices;                           /* there are some */
    int idle;                              /* a control service, and not one lane granted */
} services;
static int attached(aios_authority *a,services *s) {
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    *s=(services){a->registry,a->memory,a->directory,a->exchange,a->devices!=NULL,
        a->control && !a->publication.lane_ceiling};
    return aios_authority_unlock(a,s->registry?AIOS_OK:AIOS_INVALID);
}
int aios_context_admit(aios_authority *a,const aios_context_config *c,aios_drone *out) {
    if(out)*out=(aios_drone){0};
    if(!a || !c || !out || !a->platform.monotonic_ns)return AIOS_INVALID;
    services s;
    int rc=attached(a,&s);if(rc!=AIOS_OK)return rc;
    if(c->private_bytes && !s.memory)return AIOS_INVALID;
    aios_drone d;
    rc=aios_registry_admit_clocked(s.registry,&d);
    if(rc==AIOS_OK && c->private_bytes) {
        rc=aios_memory_grant(s.memory,d,c->private_bytes);
        if(rc!=AIOS_OK && aios_registry_lock(s.registry)==AIOS_OK) {
            /* Nobody has seen the handle: undo the admission itself. */
            aios_registry_rollback_locked(s.registry,d);
            (void)aios_registry_unlock(s.registry,AIOS_OK);
        }
    }
    if(rc==AIOS_OK)*out=d;
    /* Lanes are granted for contexts that exist, with the next sample. This may be the first
       one, and its work should not wait until that is due. The lock keeps the service. */
    if(rc==AIOS_OK && s.idle && aios_authority_lock(a)==AIOS_OK) {
        if(a->control)(void)aios_control_poke(a->control);
        (void)aios_authority_unlock(a,AIOS_OK);
    }
    return rc;
}
int aios_context_retire(aios_authority *a,aios_drone d) {
    if(!a)return AIOS_INVALID;
    services s;
    int rc=attached(a,&s);if(rc!=AIOS_OK)return rc;
    rc=aios_registry_begin_retire(s.registry,d);if(rc!=AIOS_OK)return rc;
    if(s.memory)rc=aios_memory_context_close(s.memory,d,1);
    if(rc==AIOS_OK && s.directory)rc=aios_directory_context_close(s.directory,d,1);
    if(rc==AIOS_OK && s.exchange)rc=aios_exchange_context_close(s.exchange,d,1);
    if(rc!=AIOS_OK) {
        /* Opening what was not closed does nothing. */
        if(s.directory)(void)aios_directory_context_close(s.directory,d,0);
        if(s.memory)(void)aios_memory_context_close(s.memory,d,0);
        int u=aios_registry_end_retire(s.registry,d,0);
        return u==AIOS_OK?rc:u;
    }
    /* From here on it either succeeds or a lock has failed for good. */
    aios_devices *devices=s.devices?aios_devices_visit(a):NULL;
    if(devices){rc=aios_devices_context_drop(devices,d);aios_devices_leave(a);}
    if(rc==AIOS_OK && s.exchange)rc=aios_exchange_context_drop(s.exchange,d);
    if(rc==AIOS_OK && s.directory)rc=aios_directory_context_drop(s.directory,d);
    if(rc==AIOS_OK && s.memory)rc=aios_memory_context_drop(s.memory,d);
    int u=aios_registry_end_retire(s.registry,d,rc==AIOS_OK);
    return rc==AIOS_OK?u:rc;
}
static int state(aios_authority *a,aios_drone d,void *const *set,void **get) {
    if(!a)return AIOS_INVALID;
    services s;
    int rc=attached(a,&s);
    return rc==AIOS_OK?aios_registry_state(s.registry,d,set,get):rc;
}
int aios_context_set_state(aios_authority *a,aios_drone d,void *p){return state(a,d,&p,NULL);}
int aios_context_get_state(aios_authority *a,aios_drone d,void **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    return state(a,d,NULL,out);
}
int aios_context_get_status(aios_authority *a,aios_drone d,aios_context_status *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!a || !out)return AIOS_INVALID;
    services s;
    int rc=attached(a,&s);if(rc!=AIOS_OK)return rc;
    /* A pin proves residency and keeps it while the services are asked. */
    rc=aios_registry_pin(s.registry,d);if(rc!=AIOS_OK)return rc;
    aios_memory_account m;memset(&m,0,sizeof(m));
    uint32_t references=0;
    if(s.memory)rc=aios_memory_get_account(s.memory,d,&m);
    if(rc==AIOS_OK && s.directory)rc=aios_directory_context_count(s.directory,d,&references);
    aios_registry_unpin(s.registry,d);
    if(rc==AIOS_OK)*out=(aios_context_status){m.limit_bytes,m.used_bytes,m.blocks,references};
    return rc;
}
