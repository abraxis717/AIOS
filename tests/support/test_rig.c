#define _POSIX_C_SOURCE 200809L
#include "test_rig.h"
#include "aios_test.h"
#include <string.h>
#include <time.h>

atomic_uint_fast64_t rig_clock;
atomic_int rig_clock_gate;
atomic_uint rig_threads_created,rig_threads_joined;
atomic_int rig_fail_thread=-1;
static int (*real_create)(void *,void (*)(void *),void *,void **);
static int (*real_join)(void *,void *);

static int settable_clock(void *context,uint64_t *out) {
    (void)context;
    int armed=RIG_GATE_ARM;
    if(atomic_compare_exchange_strong(&rig_clock_gate,&armed,RIG_GATE_HELD)) {
        while(atomic_load(&rig_clock_gate)!=RIG_GATE_RELEASE)rig_nap();
        atomic_store(&rig_clock_gate,RIG_GATE_OFF);
    }
    *out=atomic_load(&rig_clock);return 0;
}
static int counted_create(void *context,void (*entry)(void *),void *argument,void **out) {
    if(atomic_load(&rig_fail_thread)>=0 && atomic_fetch_sub(&rig_fail_thread,1)==0)return -1;
    atomic_fetch_add(&rig_threads_created,1);
    return real_create(context,entry,argument,out);
}
static int counted_join(void *context,void *thread) {
    atomic_fetch_add(&rig_threads_joined,1);
    return real_join(context,thread);
}
void rig_nap(void){struct timespec t={0,100000};nanosleep(&t,NULL);}
uint64_t rig_real_ns(void) {
    struct timespec t;
    MUST(clock_gettime(CLOCK_MONOTONIC,&t)==0);
    return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec;
}
static const aios_fms_config CFG={
    {UINT64_C(4096)*MIB,64*MIB,MIB,MIB,RIG_CONTEXTS,64,1,0.0,1.0,16},UINT64_MAX/4,0,0
};
aios_entitlement rig_sample(rig *g,double cores,uint64_t available,aios_pressure pressure) {
    uint64_t t=atomic_fetch_add(&rig_clock,1)+1;
    aios_resource_sample s={t,t+g->validity,available,cores,0.0,pressure,AIOS_SAMPLE_FRESH};
    aios_entitlement e;
    MUST(aios_fms_tick(g->fms,&s,NULL,t,&e)==AIOS_OK);
    return e;
}
aios_entitlement rig_capacity(rig *g,uint32_t n) {
    aios_entitlement e=rig_sample(g,n,2048*MIB,n?AIOS_PRESSURE_NORMAL:AIOS_PRESSURE_CRITICAL);
    MUST(e.permitted==(n>0) && e.lane_ceiling==n);
    return e;
}
void rig_open_base(rig *g,const rig_config *c) {
    memset(g,0,sizeof(*g));
    MUST(c->contexts<=RIG_CONTEXTS);
    g->contexts=c->contexts;g->lanes=c->lanes;g->validity=UINT64_C(1)<<40;
    if(!atomic_load(&rig_clock))atomic_store(&rig_clock,1000);
    CHECK(aios_posix_platform(&g->platform)==AIOS_OK);
    g->platform.monotonic_ns=settable_clock;
    CHECK(aios_posix_threads(&g->ops)==AIOS_OK);
    real_create=g->ops.thread_create;real_join=g->ops.thread_join;
    g->ops.thread_create=counted_create;g->ops.thread_join=counted_join;
    CHECK(aios_authority_create_lanes(&g->platform,c->lanes,&g->authority)==AIOS_OK);
    CHECK(aios_registry_create(&g->platform,RIG_CONTEXTS,&g->registry)==AIOS_OK);
    CHECK(aios_registry_bind(g->registry,g->authority)==AIOS_OK);
    if(!c->no_ledger) {
        CHECK(aios_ledger_create(&g->platform,1024,UINT64_C(1)<<40,&g->ledger)==AIOS_OK);
        CHECK(aios_ledger_bind(g->ledger,g->authority)==AIOS_OK);
    }
    CHECK(aios_fms_create(&CFG,g->authority,&g->fms)==AIOS_OK);
    aios_entitlement e=rig_sample(g,c->lanes,2048*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(!e.drain && !e.permitted);
    for(uint32_t i=0;i<c->contexts;i++)
        CHECK(aios_registry_admit_entitled(g->registry,atomic_load(&rig_clock),&g->context[i])==AIOS_OK);
    rig_capacity(g,0);
}
void rig_open(rig *g,const rig_config *c) {
    rig_open_base(g,c);
    aios_pool_config p=c->pool;
    if(!p.workers)p.workers=c->lanes;
    CHECK(aios_pool_create(&g->ops,&p,g->authority,&g->pool)==AIOS_OK);
}
aios_task rig_task(const rig *g,uint32_t context,aios_task_run run,void *user) {
    aios_task t;memset(&t,0,sizeof(t));
    MUST(context<g->contexts);
    t.context=g->context[context];t.run=run;t.user=user;t.width=1;
    return t;
}
aios_pool_stats rig_stats(rig *g) {
    aios_pool_stats s;
    MUST(aios_pool_get_stats(g->pool,&s)==AIOS_OK);
    MUST(s.submitted==s.accepted+s.refused);
    MUST(s.accepted==s.completed+s.failed+s.cancelled+s.unfinished);
    MUST(s.running<=s.workers && s.ready+s.held+s.deferred+s.running<=s.unfinished);
    MUST(s.scratch_created==s.scratch_reclaimed+s.scratch_total && s.scratch_idle<=s.scratch_total);
    return s;
}
void rig_wait_parked(rig *g) {AWAIT(rig_stats(g).workers_parked==rig_stats(g).workers);}
void rig_shut_base(rig *g) {
    uint32_t n=0,executing=9;aios_counters c;aios_lane_status lanes;
    CHECK(aios_registry_count(g->registry,&n)==AIOS_OK && n==g->contexts);
    CHECK(aios_authority_snapshot(g->authority,NULL,&c,&executing)==AIOS_OK && executing==0);
    CHECK(c.acquisitions==c.retirements && c.invalid_retirements==0);
    CHECK(aios_authority_lanes(g->authority,&lanes)==AIOS_OK && lanes.peak<=g->lanes);
    for(uint32_t i=0;i<g->contexts;i++)
        CHECK(aios_registry_retire(g->registry,g->context[i])==AIOS_OK);
    if(g->ledger) {
        aios_ledger_usage u;
        CHECK(aios_ledger_get_usage(g->ledger,&u)==AIOS_OK);
        CHECK(u.outstanding==0 && u.reservations==u.commits+u.rollbacks && u.commits==u.releases);
        CHECK(u.invalid_transitions==0);
        for(int i=0;i<AIOS_MEMORY_CLASSES;i++)CHECK(!u.reserved[i] && !u.committed[i]);
    }
    CHECK(aios_fms_destroy(g->fms)==AIOS_OK);
    if(g->ledger)CHECK(aios_ledger_destroy(g->ledger)==AIOS_OK);
    CHECK(aios_registry_destroy(g->registry)==AIOS_OK);
    CHECK(aios_authority_close(g->authority)==AIOS_OK);
    CHECK(aios_authority_destroy(g->authority)==AIOS_OK);
    CHECK(atomic_load(&rig_threads_created)==atomic_load(&rig_threads_joined));
}
void rig_shut(rig *g) {
    CHECK(aios_pool_destroy(g->pool)==AIOS_OK);
    g->pool=NULL;
    rig_shut_base(g);
}
