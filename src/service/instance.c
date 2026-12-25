#define _POSIX_C_SOURCE 200809L
#include "aios/instance.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct aios_instance {
    aios_instance_parts part;
    aios_platform platform;
    aios_thread_ops threads;
    aios_host_sampler *sampler;
    aios_host_notifier *notifier;
    char name[33];
    pthread_mutex_t lock;aios_devices *devices;    /* made when asked for */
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
    if(i->notifier){TRY(aios_host_notifier_destroy(i->notifier));i->notifier=NULL;}
    if(p->control){TRY(aios_control_destroy(p->control));p->control=NULL;}
    if(i->sampler){TRY(aios_host_sampler_destroy(i->sampler));i->sampler=NULL;}
    if(i->devices){TRY(aios_devices_destroy(i->devices));i->devices=NULL;}
    if(p->pool){TRY(aios_pool_destroy(p->pool));p->pool=NULL;}
    if(p->fms){TRY(aios_fms_destroy(p->fms));p->fms=NULL;}
    if(p->exchange){TRY(aios_exchange_destroy(p->exchange));p->exchange=NULL;}
    if(p->resources){TRY(aios_directory_destroy(p->resources));p->resources=NULL;}
    if(p->memory){TRY(aios_memory_destroy(p->memory));p->memory=NULL;}
    if(p->ledger){TRY(aios_ledger_destroy(p->ledger));p->ledger=NULL;}
    if(p->registry){TRY(aios_registry_destroy(p->registry));p->registry=NULL;}
    if(p->authority){TRY(aios_authority_close(p->authority));TRY(aios_authority_destroy(p->authority));p->authority=NULL;}
    (void)pthread_mutex_destroy(&i->lock);
    free(i);return AIOS_OK;
fail:
    return rc;
}
static void stalling(void *control){(void)aios_control_poke(control);}
/* Neither part is needed: without them the samples alone govern, as they always
   do. So a host that offers less is no reason not to open. */
static int tune(aios_instance *i,const aios_profile *c,const aios_tuning *t) {
    int rc;
    aios_control_pace pace;memset(&pace,0,sizeof(pace));
    uint64_t rare=t->idle_interval_ns,most=c->sample_validity_ns/2;
    if(rare>most)rare=most;
    pace.idle_interval_ns=rare>c->sample_interval_ns?rare:0;
    if(t->trim_after_ns){pace.trim_after_ns=t->trim_after_ns;pace.trim_bytes=UINT64_C(1)<<20;}
    if(t->watch_ns) {
        /* Everything the policy compares available memory with. */
        aios_host_watch w={{c->warning_available_bytes,c->critical_available_bytes,c->host_reserve_bytes,0},t->watch_ns,0};
        rc=aios_host_sampler_watch(i->sampler,&w);
        if(rc==AIOS_OK){pace.look=aios_host_look;pace.source=i->sampler;}
        else if(rc!=AIOS_REFUSED)return rc;
    }
    TRY(aios_control_create(i->part.threads,&(aios_control_config){.interval_ns=c->sample_interval_ns,
        .sample=aios_host_source,.source=i->sampler},i->part.fms,&i->part.control));
    TRY(aios_control_set_pace(i->part.control,&pace));
    if(t->pressure_events) {
        aios_host_notifier_config n;memset(&n,0,sizeof(n));
        /* A tenth of the time, the share the collector calls a warning. */
        n.sampler=i->sampler;n.notify=stalling;n.user=i->part.control;
        n.window_ns=UINT64_C(2000000000);n.stall_ns=UINT64_C(200000000);
        rc=aios_host_notifier_create(&n,&i->notifier);
        if(rc!=AIOS_REFUSED)return rc;
    }
    return AIOS_OK;
fail:
    return rc;
}
int aios_instance_open(const aios_profile *c,aios_instance **out){return aios_instance_open_tuned(c,NULL,out);}
int aios_instance_open_tuned(const aios_profile *c,const aios_tuning *t,aios_instance **out) {
    if(out)*out=NULL;
    if(!c || !out || !memchr(c->name,0,sizeof(c->name)) || (t && t->size!=sizeof(*t)))return AIOS_INVALID;
    aios_tuning usual;
    if(!t){aios_tuning_defaults(&usual);t=&usual;}
    aios_instance *i=calloc(1,sizeof(*i));if(!i)return AIOS_NOMEM;
    if(pthread_mutex_init(&i->lock,NULL)!=0){free(i);return AIOS_INTERNAL;}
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
    TRY(aios_pool_set_lock(p->pool,aios_posix_lock_briefly));
    TRY(aios_pool_set_spin(p->pool,t->spin_ns));
    TRY(aios_async_create(p->threads,&(aios_async_config){.capacity=c->async_capacity},p->pool,&p->async));
    TRY(aios_async_set_spin(p->async,t->spin_ns));
    aios_host_config h;memset(&h,0,sizeof(h));
    h.validity_ns=c->sample_validity_ns;h.min_window_ns=UINT64_C(90000000);
    TRY(aios_host_sampler_create(p->platform,&h,&i->sampler));
    TRY(tune(i,c,t));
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
/* The instance of the process, how many have opened it, and whether its end has begun:
   from the first attempt on it is closed for new work, so nobody may join. */
static struct {pthread_mutex_t lock;aios_instance *instance;uint32_t users;int ending;} shared={PTHREAD_MUTEX_INITIALIZER,NULL,0,0};
int aios_instance_open_shared(const aios_profile *c,const aios_tuning *t,aios_instance **out) {
    if(out)*out=NULL;
    if(!out || (t && t->size!=sizeof(*t)))return AIOS_INVALID;
    int rc=AIOS_OK;
    if(pthread_mutex_lock(&shared.lock)!=0)return AIOS_INTERNAL;
    if(shared.ending)rc=AIOS_BUSY;
    else if(!shared.instance)rc=c?aios_instance_open_tuned(c,t,&shared.instance):AIOS_REFUSED;
    if(rc==AIOS_OK){shared.users++;*out=shared.instance;}
    (void)pthread_mutex_unlock(&shared.lock);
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
int aios_instance_devices(aios_instance *i,const aios_devices_config *c,aios_devices **out) {
    if(out)*out=NULL;
    if(!i || !out)return AIOS_INVALID;
    aios_devices_config usual;
    if(!c)aios_devices_defaults(&usual);else usual=*c;
    if(pthread_mutex_lock(&i->lock)!=0)return AIOS_INTERNAL;
    int rc=i->devices?AIOS_OK:aios_devices_create(i->part.threads,&usual,i->part.fms,&i->devices);
    *out=i->devices;
    (void)pthread_mutex_unlock(&i->lock);
    return rc;
}
int aios_instance_close(aios_instance *i,int cancel) {
    if(!i)return AIOS_INVALID;
    if(pthread_mutex_lock(&shared.lock)!=0)return AIOS_INTERNAL;
    int common=i==shared.instance,rc=AIOS_OK;
    if(common && shared.users>1)shared.users--;
    else if(common) {
        shared.ending=1;
        rc=dismantle(i,cancel);
        if(rc==AIOS_OK){shared.instance=NULL;shared.users=0;shared.ending=0;}
    }
    (void)pthread_mutex_unlock(&shared.lock);
    return common?rc:dismantle(i,cancel);
}
