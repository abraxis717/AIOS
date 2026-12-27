#include "fixture.h"
#include <time.h>

uint64_t now_ns(void){struct timespec t;NEED(clock_gettime(CLOCK_MONOTONIC,&t)==0);return (uint64_t)t.tv_sec*SECOND+(uint64_t)t.tv_nsec;}
void rest_ns(uint64_t n){struct timespec t={(time_t)(n/SECOND),(long)(n%SECOND)};(void)nanosleep(&t,NULL);}
uint32_t next_random(uint32_t *seed){uint32_t x=*seed;x^=x<<13;x^=x>>17;x^=x<<5;return *seed=x;}
footprint measure(void) {
    footprint f={0,0,0};char line[256];uint64_t v;
    FILE *s=fopen("/proc/self/smaps_rollup","r");NEED(s);
    while(fgets(line,sizeof(line),s)) {
        if(sscanf(line,"Pss: %" SCNu64,&v)==1)f.pss=v*KIB;
        if(sscanf(line,"Rss: %" SCNu64,&v)==1)f.rss=v*KIB;
    }
    (void)fclose(s);
    s=fopen("/proc/self/status","r");NEED(s);
    while(fgets(line,sizeof(line),s))if(sscanf(line,"VmHWM: %" SCNu64,&v)==1)f.peak_rss=v*KIB;
    (void)fclose(s);
    return f;
}
/* The documented place for a policy of the application: between host and FMS. */
static int declare(void *source,aios_resource_sample *out) {
    host *h=source;uint64_t t=now_ns();
    atomic_fetch_add(&h->samples,1);
    memset(out,0,sizeof(*out));
    out->timestamp_ns=t;out->valid_until_ns=t+30*SECOND;
    out->available_bytes=atomic_load(&h->available);out->capacity_cores=atomic_load(&h->declared);
    out->pressure=AIOS_PRESSURE_NORMAL;out->quality=AIOS_SAMPLE_FRESH;
    return AIOS_OK;
}
static void changed(void *user,const aios_entitlement *e) {
    host *h=user;
    atomic_store(&h->lanes,e->permitted?e->lane_ceiling:0);atomic_fetch_add(&h->changes,1);
}
static void reclaim(void *user,const aios_reclaim_request *r){host *h=user;(void)r;atomic_fetch_add(&h->reclaims,1);}
void host_open(host *h,const host_options *o) {
    memset(h,0,sizeof(*h));h->options=*o;o=&h->options;
    const uint32_t n=o->contexts;
    if(!h->options.requests)h->options.requests=4*n>256?4*n:256;
    if(!h->options.references)h->options.references=2*n+64;
    if(!h->options.ports)h->options.ports=n+8;
    if(!h->options.scratch_bytes)h->options.scratch_bytes=4096;
    atomic_store(&h->declared,o->lanes);atomic_store(&h->available,UINT64_C(8)<<30);
    OK(aios_host_platform(&h->platform));OK(aios_posix_threads(&h->threads));OK(aios_posix_memory(&h->memory_ops));
    OK(aios_authority_create_lanes(&h->platform,o->lanes,&h->authority));
    OK(aios_registry_create(&h->platform,n,&h->registry));OK(aios_registry_bind(h->registry,h->authority));
    const uint64_t arena=(o->private_bytes+o->lanes*o->scratch_bytes+4*MIB+KIB*n+MIB-1)/MIB*MIB;
    const uint64_t cap=arena+(uint64_t)n*8*KIB+32*MIB;
    OK(aios_ledger_create(&h->platform,3*n+256,cap,&h->ledger));OK(aios_ledger_bind(h->ledger,h->authority));
    OK(aios_memory_create(&h->memory_ops,&(aios_memory_config){arena,3*n+256,0},h->authority,&h->memory));
    OK(aios_directory_create(h->memory,&(aios_directory_config){32,o->references},&h->directory));
    OK(aios_exchange_create(h->directory,&(aios_exchange_config){o->ports,0},&h->exchange));
    aios_fms_config f;memset(&f,0,sizeof(f));
    f.governor=(aios_governor_config){.memory_cap_bytes=cap,.host_reserve_bytes=64*MIB,
        .state_bytes_per_drone=o->private_bytes/n+1,.scratch_bytes_per_lane=o->scratch_bytes,.max_drones=n,
        .max_lanes=o->lanes,.recovery_samples=1,.cores_per_lane=1,.max_batch=8};
    f.max_sample_age_ns=30*SECOND;f.warning_available_bytes=256*MIB;f.critical_available_bytes=128*MIB;
    OK(aios_fms_create(&f,h->authority,&h->fms));
    OK(aios_pool_create(&h->threads,&(aios_pool_config){.workers=o->lanes,.queue_capacity=o->requests,
        .deferrable_capacity=o->requests,.scratch_bytes=(size_t)o->scratch_bytes},h->authority,&h->pool));
    /* As aios_instance_open does it. */
    OK(aios_pool_set_lock(h->pool,aios_posix_lock_briefly));OK(aios_pool_set_spin(h->pool,20000));
    OK(aios_async_create(&h->threads,&(aios_async_config){.capacity=o->requests},h->pool,&h->async));
    OK(aios_async_set_spin(h->async,20000));
    OK(aios_control_create(&h->threads,&(aios_control_config){.interval_ns=20*MS,.sample=declare,.source=h},h->fms,&h->control));
    OK(aios_control_listen(h->control,&(aios_control_listener_config){reclaim,changed,h},&h->listener));
    AWAIT(atomic_load(&h->changes));
}
void host_lanes(host *h,uint32_t n) {
    atomic_store(&h->declared,n);
    uint32_t resident;OK(aios_registry_count(h->registry,&resident));
    const uint32_t expected=n<resident?n:resident;
    OK(aios_control_poke(h->control));
    AWAIT(atomic_load(&h->lanes)==expected);
}
void host_admit(host *h,aios_drone *out,uint64_t private_bytes) {
    /* There is room; what may be missing is the first publication after a change. */
    int rc;uint64_t t=now_ns();
    while((rc=aios_context_admit(h->authority,&(aios_context_config){private_bytes},out))==AIOS_REFUSED) {
        NEED(now_ns()-t<PATIENCE);rest_ns(MS);
    }
    OK(rc);
}
void host_close(host *h) {
    uint32_t resident;OK(aios_registry_count(h->registry,&resident));CHECK(!resident);
    /* Busy while it is being called, which ends by itself. */
    int rc;AWAIT((rc=aios_control_unlisten(h->listener))!=AIOS_BUSY);OK(rc);
    OK(aios_control_destroy(h->control));
    OK(aios_async_close(h->async,AIOS_POOL_DRAIN));count_requests(h->async);OK(aios_async_destroy(h->async));
    OK(aios_pool_close(h->pool,AIOS_POOL_DRAIN));OK(aios_pool_destroy(h->pool));OK(aios_fms_destroy(h->fms));
    OK(aios_exchange_destroy(h->exchange));OK(aios_directory_destroy(h->directory));
    aios_memory_stats m;OK(aios_memory_get_stats(h->memory,&m));CHECK(!m.blocks && !m.allocated_bytes);
    OK(aios_memory_destroy(h->memory));
    aios_ledger_usage l;OK(aios_ledger_get_usage(h->ledger,&l));CHECK(!l.outstanding);
    OK(aios_ledger_destroy(h->ledger));OK(aios_registry_destroy(h->registry));
    OK(aios_authority_close(h->authority));OK(aios_authority_destroy(h->authority));
}
aios_instance_parts host_parts(const host *h) {
    aios_instance_parts p;memset(&p,0,sizeof(p));
    p.platform=&h->platform;p.threads=&h->threads;p.authority=h->authority;p.registry=h->registry;p.ledger=h->ledger;
    p.memory=h->memory;p.resources=h->directory;p.exchange=h->exchange;p.fms=h->fms;p.pool=h->pool;p.async=h->async;p.control=h->control;
    return p;
}
