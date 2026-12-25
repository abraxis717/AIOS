#define _POSIX_C_SOURCE 200809L
#include "aios/instance.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct aios_instance {
    aios_instance_parts part;
    aios_platform platform;
    aios_thread_ops threads;
    aios_host_sampler *sampler;
    char name[33];
};
#define TRY(call) do {rc=(call);if(rc!=AIOS_OK)goto fail;} while(0)

/* The reverse of open, from wherever it got to. Stops at the first refusal and
   can be called again. */
static int dismantle(aios_instance *i,int cancel) {
    aios_instance_parts *p=&i->part;int rc=AIOS_OK;
    if(p->diagnostics){TRY(aios_diagnostics_destroy(p->diagnostics));p->diagnostics=NULL;}
    if(p->async) {
        rc=aios_async_close(p->async,cancel?AIOS_POOL_CANCEL:AIOS_POOL_DRAIN);
        if(rc!=AIOS_OK && rc!=AIOS_BUSY)goto fail;
        TRY(aios_async_destroy(p->async));p->async=NULL;
    }
    if(p->pool) {
        rc=aios_pool_close(p->pool,cancel?AIOS_POOL_CANCEL:AIOS_POOL_DRAIN);
        if(rc!=AIOS_OK && rc!=AIOS_BUSY)goto fail;
    }
    if(p->control){TRY(aios_control_destroy(p->control));p->control=NULL;}
    if(i->sampler){TRY(aios_host_sampler_destroy(i->sampler));i->sampler=NULL;}
    if(p->pool){TRY(aios_pool_destroy(p->pool));p->pool=NULL;}
    if(p->fms){TRY(aios_fms_destroy(p->fms));p->fms=NULL;}
    if(p->exchange){TRY(aios_exchange_destroy(p->exchange));p->exchange=NULL;}
    if(p->resources){TRY(aios_directory_destroy(p->resources));p->resources=NULL;}
    if(p->memory){TRY(aios_memory_destroy(p->memory));p->memory=NULL;}
    if(p->ledger){TRY(aios_ledger_destroy(p->ledger));p->ledger=NULL;}
    if(p->registry){TRY(aios_registry_destroy(p->registry));p->registry=NULL;}
    if(p->authority){TRY(aios_authority_close(p->authority));TRY(aios_authority_destroy(p->authority));p->authority=NULL;}
    free(i);return AIOS_OK;
fail:
    return rc;
}
int aios_instance_open(const aios_profile *c,aios_instance **out) {
    if(out)*out=NULL;
    if(!c || !out || !memchr(c->name,0,sizeof(c->name)))return AIOS_INVALID;
    aios_instance *i=calloc(1,sizeof(*i));if(!i)return AIOS_NOMEM;
    aios_instance_parts *p=&i->part;aios_memory_ops host;int rc;
    memcpy(i->name,c->name,sizeof(i->name));
    TRY(aios_host_platform(&i->platform));TRY(aios_posix_threads(&i->threads));TRY(aios_posix_memory(&host));
    p->platform=&i->platform;p->threads=&i->threads;
    TRY(aios_authority_create_lanes(p->platform,c->lanes,&p->authority));
    TRY(aios_registry_create(p->platform,c->contexts,&p->registry));
    TRY(aios_registry_bind(p->registry,p->authority));
    uint32_t blocks=c->resources+c->ports+4*c->contexts+2*c->lanes;
    TRY(aios_ledger_create(p->platform,blocks+c->contexts+64,c->memory_cap_bytes,&p->ledger));
    TRY(aios_ledger_bind(p->ledger,p->authority));
    TRY(aios_memory_create(&host,&(aios_memory_config){c->arena_bytes,blocks,0},p->authority,&p->memory));
    TRY(aios_directory_create(p->memory,&(aios_directory_config){c->resources,c->references},&p->resources));
    TRY(aios_exchange_create(p->resources,&(aios_exchange_config){c->ports,0},&p->exchange));
    aios_fms_config f;memset(&f,0,sizeof(f));
    f.governor=(aios_governor_config){.memory_cap_bytes=c->memory_cap_bytes,.host_reserve_bytes=c->host_reserve_bytes,
        .state_bytes_per_drone=c->context_bytes,.scratch_bytes_per_lane=c->scratch_bytes,.max_drones=c->contexts,
        .max_lanes=c->lanes,.recovery_samples=c->recovery_samples,.reserved_cores=c->reserved_cores,
        .cores_per_lane=c->cores_per_lane,.max_batch=1};
    f.max_sample_age_ns=c->sample_validity_ns;
    f.warning_available_bytes=c->warning_available_bytes;f.critical_available_bytes=c->critical_available_bytes;
    TRY(aios_fms_create(&f,p->authority,&p->fms));
    TRY(aios_fms_set_graduated(p->fms,&(aios_fms_graduated){c->sample_interval_ns*2,1,0}));
    aios_pool_config w={.workers=c->lanes,.queue_capacity=c->queue_capacity,
        .deferrable_capacity=c->deferrable_capacity,.scratch_bytes=(size_t)c->scratch_bytes};
    TRY(aios_pool_create(p->threads,&w,p->authority,&p->pool));
    TRY(aios_async_create(p->threads,&(aios_async_config){.capacity=c->async_capacity},p->pool,&p->async));
    aios_host_config h;memset(&h,0,sizeof(h));
    h.validity_ns=c->sample_validity_ns;h.min_window_ns=UINT64_C(90000000);
    TRY(aios_host_sampler_create(p->platform,&h,&i->sampler));
    TRY(aios_control_create(p->threads,&(aios_control_config){.interval_ns=c->sample_interval_ns,
        .sample=aios_host_source,.source=i->sampler},p->fms,&p->control));
    if(c->diagnostics) {
        aios_diagnostics_config d={.name=i->name,.authority=p->authority,.registry=p->registry,.ledger=p->ledger,
            .fms=p->fms,.memory=p->memory,.resources=p->resources,.exchange=p->exchange,.pool=p->pool,
            .async=p->async,.control=p->control};
        (void)aios_diagnostics_create(p->platform,&d,&p->diagnostics);
    }
    *out=i;return AIOS_OK;
fail:
    (void)dismantle(i,1);
    return rc;
}
int aios_instance_wait(aios_instance *i,uint64_t timeout_ns) {
    if(!i)return AIOS_INVALID;
    const aios_platform *p=&i->platform;uint64_t start,now;
    if(p->monotonic_ns(p->context,&start)!=0)return AIOS_INTERNAL;
    for(;;) {
        aios_entitlement e;aios_counters n;uint32_t executing;
        int rc=aios_authority_snapshot(i->part.authority,&e,&n,&executing);
        if(rc!=AIOS_OK)return rc;
        if(p->monotonic_ns(p->context,&now)!=0)return AIOS_INTERNAL;
        if(!e.drain && e.expires_ns>now && e.resident_ceiling)return AIOS_OK;
        if(now-start>=timeout_ns)return AIOS_BUSY;
        (void)nanosleep(&(struct timespec){0,5000000},NULL);
    }
}
int aios_instance_get(aios_instance *i,aios_instance_parts *out) {
    if(!i || !out)return AIOS_INVALID;
    *out=i->part;return AIOS_OK;
}
int aios_instance_close(aios_instance *i,int cancel){return i?dismantle(i,cancel):AIOS_INVALID;}
