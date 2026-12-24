/* Cost of the execution modes on this host, callbacks kept apart. Reported, not
 * thresholded. Every figure includes the clock reads around it. */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "aios/async.h"
#include <string.h>
#include <time.h>

#define N 20000
#define TRIPS 3000
static uint64_t v[N],w[N],began[N],ended[N];
static int order(const void *a,const void *b) {
    uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b;return x<y?-1:x>y;
}
static void report(const char *name,uint64_t *t,size_t n) {
    qsort(t,n,sizeof(t[0]),order);
    printf("TIMING name=%s n=%zu p50_ns=%" PRIu64 " p95_ns=%" PRIu64 " p99_ns=%" PRIu64 "\n",
           name,n,t[n/2],t[n*95/100],t[n*99/100]);
}
static uint64_t cpu_ns(void) {
    struct timespec t;MUST(clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&t)==0);
    return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec;
}
static uint32_t index_of[N];
static int stamp(void *user,aios_lane_view *lane) {
    uint32_t i=*(uint32_t*)user;
    began[i]=rig_real_ns();lane->operations=1;ended[i]=rig_real_ns();
    return AIOS_TASK_DONE;
}
static rig g;static aios_async *s;
static aios_request_spec spec(uint32_t i) {
    aios_request_spec q;memset(&q,0,sizeof(q));
    q.context=g.context[i%g.contexts];q.run=stamp;q.user=&index_of[i];q.width=1;
    return q;
}
int main(void) {
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=2;c.contexts=64;c.pool.queue_capacity=N;c.pool.deferrable_capacity=64;c.pool.scratch_bytes=4096;
    atomic_store(&rig_live_clock,1);
    rig_open(&g,&c);
    aios_async_config a;memset(&a,0,sizeof(a));a.capacity=N;
    CHECK(aios_async_create(&g.ops,&a,g.pool,&s)==AIOS_OK);
    for(uint32_t i=0;i<N;i++)index_of[i]=i;
    for(int i=0;i<N;i++){uint64_t t=rig_real_ns();v[i]=rig_real_ns()-t;}
    report("clock_read_overhead",v,N);

    /* Synchronous: the whole call less the callback. */
    rig_capacity(&g,2);
    for(uint32_t i=0;i<N;i++) {
        aios_task t=rig_task(&g,i%64,stamp,&index_of[i]);int code;
        uint64_t t0=rig_real_ns();
        int rc=aios_pool_execute(g.pool,&t,&code);
        v[i]=rig_real_ns()-t0-(ended[i]-began[i]);
        MUST(rc==AIOS_OK && !code);
    }
    report("sync_execute_overhead",v,N);

    /* Submission alone: nothing can run meanwhile. */
    rig_capacity(&g,0);
    aios_request r[AIOS_POOL_GROUP];aios_request_spec q[AIOS_POOL_GROUP];
    for(uint32_t i=0;i<N;i++) {
        q[0]=spec(i);
        uint64_t t0=rig_real_ns();int rc=aios_async_submit(s,q,r);v[i]=rig_real_ns()-t0;
        MUST(rc==AIOS_OK);
    }
    report("async_submit",v,N);
    /* Then one lane works through them: from the end of a callback to the start of
       the next is the pool's and the service's whole cost per request. */
    rig_capacity(&g,1);
    static aios_completion done[N];uint32_t got=0;
    aios_async_stats x;
    do {rig_nap();MUST(aios_async_get_stats(s,&x)==AIOS_OK);} while(x.ready<N);
    for(int i=1;i<N;i++)v[i-1]=began[i]-ended[i-1];
    report("async_dispatch_queued",v,N-1);
    for(uint32_t i=0;i<N;i++) {
        uint32_t n;uint64_t t0=rig_real_ns();int rc=aios_async_take(s,&done[i],1,0,&n);
        v[i]=rig_real_ns()-t0;MUST(rc==AIOS_OK && n==1);got++;
    }
    CHECK(got==N);
    report("completion_take",v,N);

    rig_capacity(&g,0);
    uint32_t groups=N/16;
    for(uint32_t k=0;k<groups;k++) {
        for(uint32_t i=0;i<16;i++)q[i]=spec(k*16+i);
        uint64_t t0=rig_real_ns();int rc=aios_async_submit_group(s,q,16,r);v[k]=(rig_real_ns()-t0)/16;
        MUST(rc==AIOS_OK);
    }
    report("async_submit_in_group_of_16",v,groups);
    rig_capacity(&g,2);
    for(got=0;got<groups*16;) {
        uint32_t n;MUST(aios_async_take(s,done,64,AIOS_WAIT_FOREVER,&n)==AIOS_OK);got+=n;
    }

    /* One request at a time. With no waiting in between, spinning spares the
       wakeup; the price is the processor time printed below. */
    for(int spin=0;spin<2;spin++) {
        CHECK(aios_pool_set_spin(g.pool,spin?50000:0)==AIOS_OK);
        rig_wait_parked(&g);
        uint64_t wall=rig_real_ns(),cpu=cpu_ns();
        for(uint32_t i=0;i<TRIPS;i++) {
            q[0]=spec(i);aios_completion x;
            uint64_t t0=rig_real_ns();
            MUST(aios_async_submit(s,q,r)==AIOS_OK);
            MUST(aios_async_wait(s,r[0],AIOS_WAIT_FOREVER,&x)==AIOS_OK);
            uint64_t t1=rig_real_ns();
            v[i]=began[i]-t0;w[i]=t1-ended[i];
        }
        wall=rig_real_ns()-wall;cpu=cpu_ns()-cpu;
        report(spin?"async_wakeup_spinning":"async_wakeup_parked",v,TRIPS);
        report(spin?"completion_publish_spinning":"completion_publish_parked",w,TRIPS);
        aios_pool_direct_stats d;CHECK(aios_pool_get_direct_stats(g.pool,&d)==AIOS_OK);
        printf("COUNTERS async_trips spin=%d trips=%d wall_ns=%" PRIu64 " cpu_ns=%" PRIu64
               " spins=%" PRIu64 " spin_hits=%" PRIu64 "\n",spin,TRIPS,wall,cpu,d.spins,d.spin_hits);
    }
    /* Spinning switched on costs nothing while idle or at zero. */
    for(int phase=0;phase<2;phase++) {
        rig_capacity(&g,phase?0:2);rig_wait_parked(&g);
        uint64_t cpu=cpu_ns();
        struct timespec t={0,200000000};nanosleep(&t,NULL);
        cpu=cpu_ns()-cpu;
        printf("COUNTERS async_idle lanes=%d window_ns=200000000 cpu_ns=%" PRIu64 "\n",phase?0:2,cpu);
        CHECK(cpu<UINT64_C(100000000));
    }
    CHECK(aios_async_close(s,AIOS_POOL_DRAIN)==AIOS_OK && aios_async_destroy(s)==AIOS_OK);
    rig_finish(&g);rig_shut(&g);
    SUITE_END("async_timing");
    return 0;
}
