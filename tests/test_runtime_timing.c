/* Runtime overhead on this host, with the time spent in callbacks kept apart.
 * Reported, not thresholded: these are not performance guarantees. Every
 * figure includes the clock reads around it (see clock_read_overhead). */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif
#include "aios/fms.h"
#include "aios/ledger.h"
#include "aios/pool.h"
#include "support/aios_test.h"
#include <sched.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

#define N 20000
#define ROUNDS 500
#define LANES 2
#define CONTEXTS 64
static uint64_t v[N],started[N],ended[N];
static uint64_t read_clock(clockid_t id) {
    struct timespec t;
    MUST(clock_gettime(id,&t)==0);
    return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec;
}
static uint64_t ns(void){return read_clock(CLOCK_MONOTONIC);}
static void pause_ns(long n){struct timespec t={0,n};nanosleep(&t,NULL);}
static int order(const void *a,const void *b) {
    uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b;return x<y?-1:x>y;
}
static void report(const char *name,size_t n) {
    qsort(v,n,sizeof(v[0]),order);
    printf("TIMING name=%s n=%zu p50_ns=%" PRIu64 " p95_ns=%" PRIu64 " p99_ns=%" PRIu64 "\n",
           name,n,v[n/2],v[n*95/100],v[n*99/100]);
}
static aios_authority *a;static aios_registry *r;static aios_ledger *l;static aios_fms *f;static aios_pool *p;
static aios_drone context[CONTEXTS];
static void capacity(uint32_t lanes) {
    uint64_t t=ns();
    aios_resource_sample s={t,t+UINT64_C(60000000000),UINT64_C(2048)*MIB,lanes,0.0,
        lanes?AIOS_PRESSURE_NORMAL:AIOS_PRESSURE_CRITICAL,AIOS_SAMPLE_FRESH};
    aios_entitlement e;
    MUST(aios_fms_tick(f,&s,NULL,t,&e)==AIOS_OK && e.lane_ceiling==lanes);
}
static atomic_int release;static atomic_uint begun;
typedef struct {uint32_t index,wait;} arg;     /* wait: until released */
static arg args[N];
static int stamp(void *user,aios_lane_view *lane) {
    const arg *x=user;
    started[x->index]=ns();
    if(x->wait)atomic_fetch_add(&begun,1);
    while(x->wait && !atomic_load(&release))sched_yield();
    lane->operations=1;
    ended[x->index]=ns();
    return AIOS_TASK_DONE;
}
static aios_task_id submit(uint32_t i,uint32_t wait) {
    args[i]=(arg){i,wait};
    aios_task t;memset(&t,0,sizeof(t));
    t.context=context[i%CONTEXTS];t.run=stamp;t.user=&args[i];t.width=1;
    aios_task_id id;
    MUST(aios_pool_submit(p,&t,&id)==AIOS_OK);
    return id;
}
static aios_pool_stats stats(void){aios_pool_stats s;MUST(aios_pool_get_stats(p,&s)==AIOS_OK);return s;}
static void settle(void) {
    MUST(aios_pool_wait_idle(p,AIOS_WAIT_FOREVER)==AIOS_OK);
    while(stats().workers_parked<LANES)pause_ns(20000);
}
int main(void) {
    aios_platform platform;aios_thread_ops ops;
    CHECK(aios_posix_platform(&platform)==AIOS_OK && aios_posix_threads(&ops)==AIOS_OK);
    static const aios_fms_config cfg={
        {UINT64_C(1024)*MIB,64*MIB,MIB,MIB,CONTEXTS,LANES,1,0.0,1.0,16},UINT64_C(60000000000),0,0
    };
    CHECK(aios_authority_create_lanes(&platform,LANES,&a)==AIOS_OK);
    CHECK(aios_registry_create(&platform,CONTEXTS,&r)==AIOS_OK && aios_registry_bind(r,a)==AIOS_OK);
    CHECK(aios_ledger_create(&platform,64,UINT64_MAX/2,&l)==AIOS_OK && aios_ledger_bind(l,a)==AIOS_OK);
    CHECK(aios_fms_create(&cfg,a,&f)==AIOS_OK);
    aios_entitlement e;uint64_t t=ns();
    aios_resource_sample s={t,t+UINT64_C(60000000000),UINT64_C(2048)*MIB,LANES,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    CHECK(aios_fms_tick(f,&s,NULL,t,&e)==AIOS_OK && !e.drain);
    for(int i=0;i<CONTEXTS;i++)CHECK(aios_registry_admit_entitled(r,ns(),&context[i])==AIOS_OK);
    capacity(LANES);

    for(int i=0;i<N;i++){uint64_t t0=ns();v[i]=ns()-t0;}
    report("clock_read_overhead",N);
    /* Tickets alone, the other lane being held throughout. */
    aios_ticket held,k;static uint64_t retire[N];
    CHECK(aios_authority_acquire(a,ns(),16,&held)==AIOS_OK);
    for(int i=0;i<N;i++) {
        uint64_t now=ns(),t0=ns();
        int rc=aios_authority_acquire(a,now,16,&k);
        uint64_t t1=ns();
        int rr=aios_authority_retire(a,&k,16);
        uint64_t t2=ns();
        MUST(rc==AIOS_OK && rr==AIOS_OK);
        v[i]=t1-t0;retire[i]=t2-t1;
    }
    report("lane_authorization",N);
    memcpy(v,retire,sizeof(v));report("lane_retirement",N);
    CHECK(aios_authority_retire(a,&held,0)==AIOS_OK);

    aios_pool_config pc;memset(&pc,0,sizeof(pc));
    pc.workers=LANES;pc.queue_capacity=N;pc.scratch_bytes=4096;
    CHECK(aios_pool_create(&ops,&pc,a,&p)==AIOS_OK);
    settle();
    /* Submission to callback start with every worker asleep: includes the
       operating system waking a thread. */
    for(uint32_t i=0;i<2000;i++) {
        uint64_t t0=ns();
        (void)submit(i,0);
        settle();v[i]=started[i]-t0;
    }
    report("dispatch_from_idle",2000);
    /* One lane working through a full queue: end of one callback to the start of
       the next is the whole per-task cost of the runtime. */
    capacity(0);
    for(uint32_t i=0;i<N;i++){uint64_t t0=ns();(void)submit(i,0);v[i]=ns()-t0;}
    report("submit",N);
    capacity(1);settle();
    uint64_t in_callbacks=0,wall=ended[N-1]-started[0];
    for(int i=0;i<N;i++)in_callbacks+=ended[i]-started[i];
    for(int i=1;i<N;i++)v[i-1]=started[i]-ended[i-1];
    report("dispatch_queued",N-1);
    capacity(LANES);
    /* Contraction to zero with both lanes busy: the call that forbids new work,
       and until the running callbacks, told to return as soon as it has, have
       retired. Recovery: from the healthy sample to the first queued callback. */
    static uint64_t drain[ROUNDS],recover[ROUNDS];
    for(int i=0;i<ROUNDS;i++) {
        atomic_store(&release,0);atomic_store(&begun,0);
        for(uint32_t q=0;q<16;q++)(void)submit(q,q<LANES);
        while(atomic_load(&begun)<LANES)pause_ns(20000);
        uint64_t t0=ns();capacity(0);v[i]=ns()-t0;
        atomic_store(&release,1);
        while(stats().running)sched_yield();
        drain[i]=ns()-t0;
        MUST(stats().ready==16-LANES);
        while(stats().workers_parked<LANES)pause_ns(20000);
        t0=ns();capacity(LANES);
        settle();
        recover[i]=started[LANES]-t0;        /* the queue is first in, first out */
    }
    report("contraction_publish",ROUNDS);
    memcpy(v,drain,sizeof(drain));report("contraction_drained",ROUNDS);
    memcpy(v,recover,sizeof(recover));report("recovery_first_run",ROUNDS);
    /* Idle cost: processor time of the whole process over 0.3 s, first with
       work queued but prohibited, then permitted with nothing to do. */
    uint64_t cpu[2],wakeups[2];
    capacity(0);
    for(uint32_t i=0;i<16;i++)(void)submit(i,0);
    for(int phase=0;phase<2;phase++) {
        if(phase){capacity(LANES);settle();}
        uint64_t w=stats().wakeups,c=read_clock(CLOCK_PROCESS_CPUTIME_ID);
        for(int i=0;i<3;i++){capacity(phase?LANES:0);pause_ns(100000000);}
        cpu[phase]=read_clock(CLOCK_PROCESS_CPUTIME_ID)-c;wakeups[phase]=stats().wakeups-w;
        CHECK(wakeups[phase]<=4);
        CHECK(cpu[phase]<UINT64_C(150000000));   /* a spinning worker would use 300 ms */
    }
    aios_pool_stats st=stats();
    CHECK(st.accepted==st.completed && st.peak_running==LANES);
    struct rusage ru;CHECK(getrusage(RUSAGE_SELF,&ru)==0);
    uint64_t peak=(uint64_t)ru.ru_maxrss;
#ifndef __APPLE__
    peak*=1024;
#endif
    aios_ledger_usage u;CHECK(aios_ledger_get_usage(l,&u)==AIOS_OK);
    printf("COUNTERS runtime_timing idle_cpu_ns_prohibited=%" PRIu64 " idle_cpu_ns_permitted=%" PRIu64
           " idle_window_ns=300000000 idle_wakeups=%" PRIu64 " peak_rss_bytes=%" PRIu64
           " runtime_metadata_bytes=%" PRIu64 " callback_ns=%" PRIu64 " wall_ns=%" PRIu64
           " tasks=%" PRIu64 " workers_created=%u scratch_allocations=%" PRIu64 "\n",
           cpu[0],cpu[1],wakeups[0]+wakeups[1],peak,u.committed[AIOS_MEMORY_RUNTIME_METADATA],
           in_callbacks,wall,st.completed,st.workers,st.scratch_created);
    CHECK(aios_pool_close(p,AIOS_POOL_DRAIN)==AIOS_OK && aios_pool_destroy(p)==AIOS_OK);
    for(int i=0;i<CONTEXTS;i++)CHECK(aios_registry_retire(r,context[i])==AIOS_OK);
    CHECK(aios_fms_destroy(f)==AIOS_OK && aios_ledger_destroy(l)==AIOS_OK && aios_registry_destroy(r)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_OK && aios_authority_destroy(a)==AIOS_OK);
    SUITE_END("runtime_timing");
    return 0;
}
