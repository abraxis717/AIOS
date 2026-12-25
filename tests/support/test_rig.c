#define _POSIX_C_SOURCE 200809L
#include "test_rig.h"
#include "aios_test.h"
#include <string.h>
#include <time.h>

atomic_uint_fast64_t rig_clock;
atomic_int rig_clock_gate,rig_live_clock;
static uint64_t now(void) {
    return atomic_load(&rig_live_clock)?rig_real_ns():atomic_load(&rig_clock);
}
atomic_uint rig_threads_created,rig_threads_joined;
atomic_int rig_fail_thread=-1;
atomic_int rig_fail_acquire,rig_fail_discard,rig_fail_protect,rig_regions;
atomic_uint rig_discards,rig_protects;
static aios_memory_ops host;
static int failing(atomic_int *n) {
    int v=atomic_load(n);
    while(v>0 && !atomic_compare_exchange_weak(n,&v,v-1)){}
    return v>0;
}
static void *test_acquire(void *context,size_t bytes) {
    void *p=failing(&rig_fail_acquire)?NULL:host.acquire(context,bytes);
    if(p)atomic_fetch_add(&rig_regions,1);
    return p;
}
static void test_release(void *context,void *base,size_t bytes) {
    atomic_fetch_sub(&rig_regions,1);host.release(context,base,bytes);
}
static int test_discard(void *context,void *start,size_t bytes) {
    atomic_fetch_add(&rig_discards,1);
    return failing(&rig_fail_discard)?-1:host.discard(context,start,bytes);
}
static int test_protect(void *context,void *start,size_t bytes,int read_only) {
    atomic_fetch_add(&rig_protects,1);
    return failing(&rig_fail_protect)?-1:host.protect(context,start,bytes,read_only);
}
static int (*real_create)(void *,void (*)(void *),void *,void **);
static int (*real_join)(void *,void *);

static int settable_clock(void *context,uint64_t *out) {
    (void)context;
    int armed=RIG_GATE_ARM;
    if(atomic_compare_exchange_strong(&rig_clock_gate,&armed,RIG_GATE_HELD)) {
        while(atomic_load(&rig_clock_gate)!=RIG_GATE_RELEASE)rig_nap();
        atomic_store(&rig_clock_gate,RIG_GATE_OFF);
    }
    *out=now();return 0;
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
    if(atomic_load(&rig_live_clock))t=now();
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
    CHECK(aios_posix_memory(&host)==AIOS_OK);
    g->memory_ops=(aios_memory_ops){host.context,host.granularity,test_acquire,test_release,
                                    test_discard,test_protect};
    if(c->memory.arena_bytes)
        CHECK(aios_memory_create(&g->memory_ops,&c->memory,g->authority,&g->memory)==AIOS_OK);
    if(c->directory.resources)
        CHECK(aios_directory_create(g->memory,&c->directory,&g->directory)==AIOS_OK);
    CHECK(aios_fms_create(&CFG,g->authority,&g->fms)==AIOS_OK);
    aios_entitlement e=rig_sample(g,c->lanes,2048*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(!e.drain && !e.permitted);
    for(uint32_t i=0;i<c->contexts;i++)
        if(c->private_bytes) {
            aios_context_config x={c->private_bytes};
            CHECK(aios_context_admit(g->authority,&x,&g->context[i])==AIOS_OK);
        } else CHECK(aios_registry_admit_entitled(g->registry,now(),&g->context[i])==AIOS_OK);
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
aios_ledger_class rig_class(rig *g,unsigned cls) {
    aios_ledger_class c;
    MUST(aios_ledger_get_class(g->ledger,cls,&c)==AIOS_OK);
    return c;
}
aios_memory_stats rig_memory(rig *g) {
    aios_memory_stats s;
    MUST(aios_memory_get_stats(g->memory,&s)==AIOS_OK);
    MUST(s.allocations==s.releases+s.blocks && s.blocks<=s.peak_blocks && s.peak_blocks<=s.max_blocks);
    MUST(s.allocated_bytes+s.free_bytes==s.capacity_bytes && s.requested_bytes<=s.allocated_bytes);
    MUST(s.largest_free_bytes<=s.free_bytes && s.retained_bytes<=s.free_bytes);
    MUST((s.free_bytes==0)==(s.free_ranges==0) && s.allocated_bytes<=s.peak_allocated_bytes);
    uint64_t held=0;
    for(unsigned c=0;c<AIOS_MEMORY_CLASS_COUNT;c++)
        if(c!=AIOS_MEMORY_RUNTIME_METADATA && c!=AIOS_MEMORY_DEVICE)held+=rig_class(g,c).committed;
    MUST(held==s.allocated_bytes);
    return s;
}
aios_directory_stats rig_directory(rig *g) {
    aios_directory_stats s;
    MUST(aios_directory_get_stats(g->directory,&s)==AIOS_OK);
    MUST(s.created==s.destroyed+s.resources && s.acquired==s.released+s.references);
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
        CHECK((g->memory?aios_context_retire(g->authority,g->context[i]):
               aios_registry_retire(g->registry,g->context[i]))==AIOS_OK);
    if(g->directory) {
        aios_directory_stats s=rig_directory(g);
        CHECK(!s.resources && !s.references && !s.pins && !s.resource_bytes);
        CHECK(aios_directory_destroy(g->directory)==AIOS_OK);
    }
    if(g->memory) {
        aios_memory_stats s=rig_memory(g);
        /* Everything returned, and merged back into one range. */
        CHECK(!s.blocks && !s.allocated_bytes && s.free_ranges==1 && s.largest_free_bytes==s.capacity_bytes);
        CHECK(aios_memory_destroy(g->memory)==AIOS_OK);
    }
    CHECK(atomic_load(&rig_regions)==0);
    if(g->ledger) {
        aios_ledger_usage u;
        CHECK(aios_ledger_get_usage(g->ledger,&u)==AIOS_OK);
        CHECK(u.outstanding==0 && u.reservations==u.commits+u.rollbacks && u.commits==u.releases);
        CHECK(u.invalid_transitions==0);
        for(int i=0;i<AIOS_MEMORY_CLASSES;i++)CHECK(!u.reserved[i] && !u.committed[i]);
        aios_ledger_class all=rig_class(g,AIOS_MEMORY_ALL),mail=rig_class(g,AIOS_MEMORY_COMMUNICATION);
        CHECK(!all.reserved && !all.committed && !mail.reserved && !mail.committed);
    }
    CHECK(aios_fms_destroy(g->fms)==AIOS_OK);
    if(g->ledger)CHECK(aios_ledger_destroy(g->ledger)==AIOS_OK);
    CHECK(aios_registry_destroy(g->registry)==AIOS_OK);
    CHECK(aios_authority_close(g->authority)==AIOS_OK);
    CHECK(aios_authority_destroy(g->authority)==AIOS_OK);
    CHECK(atomic_load(&rig_threads_created)==atomic_load(&rig_threads_joined));
}
void rig_finish(rig *g) {
    int rc=aios_pool_close(g->pool,AIOS_POOL_DRAIN);
    CHECK(rc==AIOS_OK || rc==AIOS_BUSY);
    CHECK(aios_pool_wait_idle(g->pool,RIG_LIMIT_NS)==AIOS_OK && aios_pool_close(g->pool,AIOS_POOL_DRAIN)==AIOS_OK);
}
void rig_shut(rig *g) {
    CHECK(aios_pool_destroy(g->pool)==AIOS_OK);
    g->pool=NULL;
    rig_shut_base(g);
}
