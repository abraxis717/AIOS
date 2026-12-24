/* Live resource contraction on Linux: this process really allocates memory, the
 * collector really measures it, and the running pool contracts and recovers.
 *
 * What it shows is the path from MemAvailable through the FMS floors to worker
 * lanes. It does not put the machine under memory pressure: the floor is set
 * just below what is available, and the operating system's own pressure signal
 * is not provoked. */
#define _DEFAULT_SOURCE
#include "aios/fms.h"
#include "aios/host.h"
#include "aios/ledger.h"
#include "aios/pool.h"
#include "support/aios_test.h"
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#define LANES 2
#define CONTEXTS 6
/* An eighth of what is available, within these bounds; the floor lies a third of
 * it down. MemAvailable of a virtual machine was seen to wander by 250 MiB. */
#define BALLAST_MIN (384*MIB)
#define BALLAST_MAX (1536*MIB)
#define SECOND UINT64_C(1000000000)
static aios_platform platform;
static aios_authority *a;static aios_registry *r;static aios_ledger *l;static aios_fms *f;
static aios_pool *p;static aios_host_sampler *sampler;
static atomic_int stop,abandoned;
static atomic_uint in_use;
static void pause_ms(long ms){struct timespec t={ms/1000,ms%1000*1000000};nanosleep(&t,NULL);}
static uint64_t now(void){uint64_t t;MUST(platform.monotonic_ns(platform.context,&t)==0);return t;}
/* Application state that must survive contraction untouched. */
typedef struct {uint64_t steps,check;atomic_uint done;} session;
static int step(void *user,aios_lane_view *lane) {
    session *s=user;(void)lane;
    MUST(s->check==(s->steps*UINT64_C(2654435761)));
    MUST(atomic_fetch_add(&in_use,1)<LANES);
    pause_ms(1);
    s->steps++;s->check=s->steps*UINT64_C(2654435761);
    atomic_fetch_sub(&in_use,1);
    return atomic_load(&stop)?AIOS_TASK_DONE:AIOS_TASK_YIELD;
}
static void finished(void *user,aios_task_id id,aios_task_outcome outcome,int code) {
    (void)id;(void)code;MUST(outcome==AIOS_TASK_COMPLETED ||
         (outcome==AIOS_TASK_CANCELLED && atomic_load(&abandoned)));
    MUST(atomic_fetch_add(&((session*)user)->done,1)==0);
}
static uint64_t available,floor_bytes;
static aios_entitlement govern(void) {
    aios_resource_sample s;aios_entitlement e;
    int rc;
    while((rc=aios_host_sampler_sample(sampler,&s,NULL))==AIOS_BUSY)pause_ms(5);
    MUST(rc==AIOS_OK);
    available=s.available_bytes;
    MUST(aios_fms_tick(f,&s,NULL,now(),&e)==AIOS_OK);
    return e;
}
static void report(const char *what,uint32_t lanes) {
    aios_fms_status st;aios_fms_demand want;
    MUST(aios_fms_get_status(f,&st)==AIOS_OK && aios_fms_get_demand(f,&want)==AIOS_OK);
    fprintf(stderr,"%s wanted_lanes=%u lane_limit=%u reason=%d pressure=%d recovery=%u/%u"
            " available=%" PRIu64 " floor=%" PRIu64 "\n",what,lanes,want.lane_limit,(int)st.reason,
            (int)st.pressure,st.recovery_count,st.recovery_required,available,floor_bytes);
}
/* Governs until the lane ceiling is as wanted. The other processes of the host
 * share MemAvailable, so the sample decides what a wrong ceiling means: when the
 * sample asks for the wanted ceiling and the FMS does not follow, the runtime is
 * at fault and the test fails; when the sample itself is on the other side of
 * the floor, the host moved and the caller starts over. */
static int until(uint32_t lanes,uint64_t *took) {
    uint64_t t0=now();int owed=0;
    for(;;) {
        uint32_t ceiling=govern().lane_ceiling;
        aios_fms_status st;MUST(aios_fms_get_status(f,&st)==AIOS_OK);
        *took=now()-t0;
        if(ceiling==lanes)return 1;
        int calm=available>=floor_bytes && st.pressure==AIOS_PRESSURE_NORMAL;
        int warned=st.pressure==AIOS_PRESSURE_WARNING;
        /* Contraction is due at the first warning, recovery after a few calm samples. */
        owed=(lanes==LANES?calm:warned)?owed+1:0;
        if(owed>=(lanes==LANES?20:1)){report("RUNTIME_FAULT",lanes);MUST(!"the ceiling ignores the sample");}
        if(*took>2*SECOND){report("HOST_MOVED",lanes);return 0;}
        pause_ms(20);
    }
}
/* One whole scenario on a fresh runtime. 1: shown, 0: the host moved. */
static int scenario(const aios_thread_ops *ops) {
    static session s[CONTEXTS];
    memset(s,0,sizeof(s));atomic_store(&stop,0);atomic_store(&abandoned,0);
    aios_host_config hc;memset(&hc,0,sizeof(hc));
    hc.validity_ns=20*SECOND;hc.min_window_ns=SECOND/50;
    CHECK(aios_host_sampler_create(&platform,&hc,&sampler)==AIOS_OK);
    aios_resource_sample first;
    CHECK(aios_host_sampler_sample(sampler,&first,NULL)==AIOS_OK);
    aios_fms_config c;memset(&c,0,sizeof(c));
    c.governor=(aios_governor_config){.memory_cap_bytes=64*MIB,.host_reserve_bytes=64*MIB,
        .state_bytes_per_drone=4096,.scratch_bytes_per_lane=65536,.max_drones=CONTEXTS,
        .max_lanes=LANES,.recovery_samples=2,.cores_per_lane=0.01,.max_batch=1};
    c.max_sample_age_ns=20*SECOND;
    size_t size=(size_t)(first.available_bytes/8);
    size=size<BALLAST_MIN?BALLAST_MIN:size>BALLAST_MAX?BALLAST_MAX:size;
    c.warning_available_bytes=floor_bytes=first.available_bytes-size/3;
    CHECK(aios_authority_create_lanes(&platform,LANES,&a)==AIOS_OK);
    CHECK(aios_registry_create(&platform,CONTEXTS,&r)==AIOS_OK && aios_registry_bind(r,a)==AIOS_OK);
    CHECK(aios_ledger_create(&platform,32,64*MIB,&l)==AIOS_OK && aios_ledger_bind(l,a)==AIOS_OK);
    CHECK(aios_fms_create(&c,a,&f)==AIOS_OK);
    aios_fms_graduated g={SECOND/20,1,0};
    CHECK(aios_fms_set_graduated(f,&g)==AIOS_OK);
    aios_pool_config pc;memset(&pc,0,sizeof(pc));
    pc.workers=LANES;pc.queue_capacity=CONTEXTS;pc.scratch_bytes=65536;
    CHECK(aios_pool_create(ops,&pc,a,&p)==AIOS_OK);

    aios_drone d[CONTEXTS];uint32_t n=0;uint64_t took;
    int shown=1;
    uint64_t t0=now();
    while(shown && n<CONTEXTS) {
        (void)govern();
        while(n<CONTEXTS && aios_registry_admit_entitled(r,now(),&d[n])==AIOS_OK)n++;
        if(n<CONTEXTS && now()-t0>2*SECOND) {
            report("HOST_MOVED",LANES);
            MUST(available<floor_bytes);
            shown=0;
        }
    }
    for(uint32_t i=0;i<n;i++) {
        aios_task t;memset(&t,0,sizeof(t));
        t.context=d[i];t.run=step;t.done=finished;t.user=&s[i];t.width=1;
        aios_task_id id;CHECK(aios_pool_submit(p,&t,&id)==AIOS_OK);
    }
    if(shown)shown=until(LANES,&took);
    uint64_t contraction=0,recovery=0,before=0,low=0;
    aios_pool_stats q;
    if(shown) {
        before=available;
        unsigned char *ballast=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        CHECK(ballast!=MAP_FAILED);
        for(size_t i=0;i<size;i+=4096)ballast[i]=(unsigned char)(i>>12)|1;
        shown=until(1,&contraction);
        low=available;
        if(shown) {
            aios_fms_demand want;aios_fms_status status;
            CHECK(aios_fms_get_demand(f,&want)==AIOS_OK && want.contracted && want.reclaim_bytes>0);
            CHECK(aios_fms_get_status(f,&status)==AIOS_OK && status.reason==AIOS_FMS_CONTRACTED);
            /* One lane keeps working and every context is still there. in_use counts
             * callbacks; the pool's own `running` also counts a worker that is asking. */
            CHECK(aios_pool_get_stats(p,&q)==AIOS_OK && q.unfinished==CONTEXTS);
            uint64_t runs0=q.runs;
            pause_ms(200);
            CHECK(atomic_load(&in_use)<=1);
            CHECK(aios_pool_get_stats(p,&q)==AIOS_OK && q.unfinished==CONTEXTS && q.runs>runs0);
            uint32_t residents=0;
            CHECK(aios_registry_count(r,&residents)==AIOS_OK && residents==CONTEXTS);
        }
        /* The application answers the reclamation request; the FMS never would. */
        CHECK(munmap(ballast,size)==0);
        if(shown)shown=until(LANES,&recovery);
    }
    atomic_store(&stop,1);
    /* Without a ceiling there may be no lane left to drain on. */
    if(shown)CHECK(aios_pool_wait_idle(p,30*SECOND)==AIOS_OK);
    else {
        atomic_store(&abandoned,1);
        int rc=aios_pool_close(p,AIOS_POOL_CANCEL);   /* BUSY while a callback runs */
        CHECK((rc==AIOS_OK || rc==AIOS_BUSY) && aios_pool_wait_idle(p,30*SECOND)==AIOS_OK);
    }
    uint64_t steps=0;
    for(uint32_t i=0;i<n;i++) {
        CHECK(atomic_load(&s[i].done)==1 && (!shown || s[i].steps>0));
        CHECK(s[i].check==s[i].steps*UINT64_C(2654435761));
        steps+=s[i].steps;
    }
    CHECK(aios_pool_get_stats(p,&q)==AIOS_OK && q.runs==steps && q.completed+q.cancelled==n && (!shown || !q.cancelled));
    if(shown)printf("COUNTERS live_contraction result=RUN available_before=%" PRIu64 " available_low=%" PRIu64
           " contraction_ns=%" PRIu64 " recovery_ns=%" PRIu64 " steps=%" PRIu64
           " ballast_bytes=%zu\n",
           before,low,contraction,recovery,steps,size);
    if(shown)CHECK(aios_pool_close(p,AIOS_POOL_DRAIN)==AIOS_OK);
    CHECK(aios_pool_destroy(p)==AIOS_OK);
    for(uint32_t i=0;i<n;i++)CHECK(aios_registry_retire(r,d[i])==AIOS_OK);
    CHECK(aios_host_sampler_destroy(sampler)==AIOS_OK);
    CHECK(aios_fms_destroy(f)==AIOS_OK && aios_ledger_destroy(l)==AIOS_OK && aios_registry_destroy(r)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_OK && aios_authority_destroy(a)==AIOS_OK);
    return shown;
}
int main(void) {
    aios_thread_ops ops;
    CHECK(aios_host_platform(&platform)==AIOS_OK && aios_posix_threads(&ops)==AIOS_OK);
    aios_host_config hc;memset(&hc,0,sizeof(hc));hc.validity_ns=20*SECOND;hc.min_window_ns=SECOND/50;
    CHECK(aios_host_sampler_create(&platform,&hc,&sampler)==AIOS_OK);
    aios_resource_sample s;
    CHECK(aios_host_sampler_sample(sampler,&s,NULL)==AIOS_OK);
    CHECK(aios_host_sampler_destroy(sampler)==AIOS_OK);
    if(s.available_bytes<1024*MIB) {
        printf("COUNTERS live_contraction result=NOT_RUN available_bytes=%" PRIu64 "\n",s.available_bytes);
    } else {
        int attempts=1;
        while(!scenario(&ops))MUST(attempts++<5);
        printf("COUNTERS live_contraction_host attempts=%d\n",attempts);
    }
    SUITE_END("live_contraction");
    return 0;
}
