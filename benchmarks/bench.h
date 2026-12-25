/* A runtime with its capacity under the program's control, for measurements.
 * Declares only what S7 declared, so that one binary runs on either library, and
 * sets the pool up as an instance of that library does. */
#ifndef AIOS_BENCH_H
#define AIOS_BENCH_H
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "aios/async.h"
#include "aios/context.h"
#include "aios/exchange.h"
#include "aios/fms.h"
#include "aios/host.h"
#include "aios/ledger.h"
#include "aios/pool.h"
#include <dlfcn.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MIB (UINT64_C(1)<<20)
#define MUST(x) do {if(!(x)){fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x);exit(1);}} while(0)
#define OK(x) MUST((x)==AIOS_OK)

static inline uint64_t read_clock(clockid_t id) {
    struct timespec t;
    (void)clock_gettime(id,&t);
    return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec;
}
static inline uint64_t ns(void){return read_clock(CLOCK_MONOTONIC);}
static inline uint64_t cpu_ns(void){return read_clock(CLOCK_PROCESS_CPUTIME_ID);}
static inline void pause_ns(uint64_t n) {
    struct timespec t={(time_t)(n/1000000000u),(long)(n%1000000000u)};
    (void)nanosleep(&t,NULL);
}
typedef struct {
    uint32_t lanes,contexts,workers,queue,deferrable,async,blocks,resources,references,ports;
    uint64_t arena,private_bytes;
    size_t scratch;
} bench_config;
typedef struct {
    bench_config c;
    aios_platform platform;aios_thread_ops ops;
    aios_authority *authority;aios_registry *registry;aios_ledger *ledger;aios_memory *memory;
    aios_directory *directory;aios_exchange *exchange;aios_fms *fms;aios_pool *pool;aios_async *async;
    aios_drone *context;uint32_t admitted;
} bench;
static inline aios_entitlement bench_sample(bench *b,double cores,uint64_t available,aios_pressure pressure) {
    uint64_t t=ns();
    aios_resource_sample s={t,t+UINT64_C(3600000000000),available,cores,0.0,pressure,AIOS_SAMPLE_FRESH};
    aios_entitlement e;
    OK(aios_fms_tick(b->fms,&s,NULL,t,&e));
    return e;
}
#define BENCH_AVAILABLE (UINT64_C(1)<<40)
static inline void bench_lanes(bench *b,uint32_t lanes) {
    aios_entitlement e=bench_sample(b,lanes,BENCH_AVAILABLE,lanes?AIOS_PRESSURE_NORMAL:AIOS_PRESSURE_CRITICAL);
    MUST(e.lane_ceiling==(lanes<b->admitted?lanes:b->admitted));
}
static inline void bench_admit(bench *b,uint32_t n) {
    for(;b->admitted<n;b->admitted++) {
        aios_context_config cc={b->c.private_bytes};
        OK(aios_context_admit(b->authority,&cc,&b->context[b->admitted]));
    }
}
/* S8: how the pool takes its mutex. */
static inline void bench_lock(aios_pool *p) {
    typedef int (*take)(void *,void *);
    int (*set)(aios_pool *,take);take brief;
    *(void **)&set=dlsym(RTLD_DEFAULT,"aios_pool_set_lock");
    *(void **)&brief=dlsym(RTLD_DEFAULT,"aios_posix_lock_briefly");
    if(set && brief)OK(set(p,brief));
}
static inline void bench_open(bench *b,const bench_config *c) {
    memset(b,0,sizeof(*b));b->c=*c;
    OK(aios_posix_platform(&b->platform));OK(aios_posix_threads(&b->ops));
    OK(aios_authority_create_lanes(&b->platform,c->lanes,&b->authority));
    OK(aios_registry_create(&b->platform,c->contexts,&b->registry));OK(aios_registry_bind(b->registry,b->authority));
    uint32_t reservations=c->contexts*2+c->resources+c->ports*2+c->lanes+16;
    OK(aios_ledger_create(&b->platform,reservations,UINT64_C(1)<<40,&b->ledger));OK(aios_ledger_bind(b->ledger,b->authority));
    if(c->arena) {
        aios_memory_ops mo;OK(aios_posix_memory(&mo));
        aios_memory_config mc={c->arena,c->blocks,0};
        OK(aios_memory_create(&mo,&mc,b->authority,&b->memory));
        if(c->resources) {
            aios_directory_config dc={c->resources,c->references};
            OK(aios_directory_create(b->memory,&dc,&b->directory));
            if(c->ports){aios_exchange_config xc={c->ports,0};OK(aios_exchange_create(b->directory,&xc,&b->exchange));}
        }
    }
    aios_fms_config fc={{UINT64_C(1)<<40,64*MIB,4096,65536,c->contexts,c->lanes,1,0.0,1.0,64},UINT64_C(3600000000000),0,0};
    OK(aios_fms_create(&fc,b->authority,&b->fms));
    if(c->workers) {
        aios_pool_config pc={c->workers,c->queue,c->deferrable,0,c->scratch};
        OK(aios_pool_create(&b->ops,&pc,b->authority,&b->pool));bench_lock(b->pool);
        if(c->async) {
            aios_async_config ac;memset(&ac,0,sizeof(ac));ac.capacity=c->async;
            OK(aios_async_create(&b->ops,&ac,b->pool,&b->async));
        }
    }
    b->context=calloc(c->contexts,sizeof(*b->context));MUST(b->context);
    (void)bench_sample(b,c->lanes,BENCH_AVAILABLE,AIOS_PRESSURE_NORMAL);
}
static inline void bench_close(bench *b) {
    if(b->async){(void)aios_async_close(b->async,AIOS_POOL_DRAIN);OK(aios_async_destroy(b->async));}
    if(b->pool){OK(aios_pool_close(b->pool,AIOS_POOL_DRAIN));}
    for(uint32_t i=0;i<b->admitted;i++)OK(aios_context_retire(b->authority,b->context[i]));
    if(b->pool)OK(aios_pool_destroy(b->pool));
    OK(aios_fms_destroy(b->fms));
    if(b->exchange)OK(aios_exchange_destroy(b->exchange));
    if(b->directory)OK(aios_directory_destroy(b->directory));
    if(b->memory)OK(aios_memory_destroy(b->memory));
    OK(aios_ledger_destroy(b->ledger));OK(aios_registry_destroy(b->registry));
    OK(aios_authority_close(b->authority));OK(aios_authority_destroy(b->authority));
    free(b->context);
}
static inline aios_pool_stats bench_stats(bench *b){aios_pool_stats s;OK(aios_pool_get_stats(b->pool,&s));return s;}
static inline void bench_settle(bench *b) {
    OK(aios_pool_wait_idle(b->pool,AIOS_WAIT_FOREVER));
    while(bench_stats(b).workers_parked<b->c.workers)pause_ns(5000);
}
static inline uint64_t bench_draw(uint64_t *seed) {
    *seed^=*seed<<13;*seed^=*seed>>7;*seed^=*seed<<17;return *seed>>32;
}
static inline int bench_order(const void *a,const void *b) {
    uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b;return x<y?-1:x>y;
}
static inline void metric(const char *name,const char *what,double value){printf("M %s.%s %.3f\n",name,what,value);}
static inline void distribution(const char *name,uint64_t *v,size_t n) {
    qsort(v,n,sizeof(*v),bench_order);
    metric(name,"p50_ns",(double)v[n/2]);metric(name,"p95_ns",(double)v[n*95/100]);
    metric(name,"p99_ns",(double)v[n*99/100]);metric(name,"max_ns",(double)v[n-1]);
}
#endif
