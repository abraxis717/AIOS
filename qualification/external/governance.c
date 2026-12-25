/* S9F: what the application meets when the machine has less to give, and when it has more. */
#include "fixture.h"

#define N 16
#define LANES 8
static host h;static table t;static actor a[N];
static atomic_uint inside,most,runs,begun,leave;
static int busy(void *user,aios_lane_view *lane) {
    uint32_t n=atomic_fetch_add(&inside,1)+1,m=atomic_load(&most);
    while(n>m && !atomic_compare_exchange_weak(&most,&m,n)){}
    rest_ns(300000);const int rc=actor_step(user,lane);
    atomic_fetch_sub(&inside,1);atomic_fetch_add(&runs,1);
    return rc;
}
/* Hears that it is wanted back, and finishes properly all the same. */
static int lengthy(void *user,aios_lane_view *lane) {
    atomic_fetch_add(&begun,1);
    while(!atomic_load(&leave))rest_ns(50000);
    return actor_step(user,lane);
}
static void submit(uint32_t i,aios_task_run run,aios_request *r) {
    OK(aios_async_submit(h.async,&(aios_request_spec){.context=a[i].context,.run=run,.user=&a[i],.width=1,.flags=AIOS_TASK_ORDERED},r));
}
static uint32_t outcome(aios_request r){aios_completion c;OK(aios_async_wait(h.async,r,PATIENCE,&c));return c.outcome;}
static aios_entitlement granted(void){aios_entitlement e;aios_counters n;uint32_t x;OK(aios_authority_snapshot(h.authority,&e,&n,&x));return e;}

static void limits(void) {
    aios_drone more;aios_block b[2];void *p;
    CHECK(aios_context_admit(h.authority,&(aios_context_config){0},&more)==AIOS_REFUSED);          /* one too many */
    aios_context_status before,after;OK(aios_context_get_status(h.authority,a[0].context,&before));
    CHECK(aios_memory_allocate(h.memory,a[0].context,64*KIB,0,&b[0],&p)==AIOS_REFUSED);             /* over its budget */
    OK(aios_context_get_status(h.authority,a[0].context,&after));
    CHECK(!memcmp(&before,&after,sizeof(before)) && before.private_limit_bytes==before.private_used_bytes);
    CHECK(actor_agrees(&a[0],0,0));
}
static uint64_t steps[N];
/* Fewer lanes, fewer at once. Everything else stays as it is. */
static void reduction(void) {
    static const uint32_t lanes[]={8,4,2,1,3,8};
    for(size_t k=0;k<sizeof(lanes)/sizeof(*lanes);k++) {
        static aios_request r[N*8];
        for(uint32_t i=0;i<N*8;i++){submit(i%N,busy,&r[i]);steps[i%N]++;}
        host_lanes(&h,lanes[k]);
        aios_lane_status l;AWAIT(aios_authority_lanes(h.authority,&l)==AIOS_OK && l.executing<=lanes[k]);
        atomic_store(&most,0);
        for(uint32_t i=0;i<N*8;i++)NEED(outcome(r[i])==AIOS_TASK_COMPLETED);
        CHECK(atomic_load(&most)<=lanes[k] && granted().lane_ceiling==lanes[k]);
    }
    for(uint32_t i=0;i<N;i++)CHECK(actor_agrees(&a[i],i,steps[i]));
}
static void nothing(void) {
    aios_request long_ones[3],queued[N*4],late;aios_async_stats s;aios_pool_stats p;
    host_lanes(&h,LANES);atomic_store(&begun,0);atomic_store(&leave,0);
    for(uint32_t i=0;i<3;i++){submit(i,lengthy,&long_ones[i]);steps[i]++;}
    AWAIT(atomic_load(&begun)==3);
    const uint32_t reclaims=atomic_load(&h.reclaims);
    host_lanes(&h,0);
    for(uint32_t i=0;i<N*4;i++){submit(i%N,busy,&queued[i]);steps[i%N]++;}       /* taken, but not begun */
    const uint32_t count=atomic_load(&runs);
    static state kept[N];const void *at[N];
    for(uint32_t i=3;i<N;i++){memcpy(&kept[i],a[i].s,sizeof(state));at[i]=a[i].s;}
    rest_ns(30*MS);
    OK(aios_async_get_stats(h.async,&s));OK(aios_pool_get_stats(h.pool,&p));
    CHECK(s.pending==N*4+3 && p.running==3 && atomic_load(&runs)==count);
    /* Those three were not interrupted, and they end like any other. */
    atomic_store(&leave,1);
    for(uint32_t i=0;i<3;i++)CHECK(outcome(long_ones[i])==AIOS_TASK_COMPLETED);
    rest_ns(10*MS);
    OK(aios_pool_get_stats(h.pool,&p));CHECK(!p.running && atomic_load(&runs)==count && p.unfinished==N*4);
    /* What works without any capacity: looking, holding, letting go. What does not: more. */
    aios_reference extra;const void *q;size_t bytes;aios_drone more;
    OK(aios_resource_acquire(h.directory,t.resource,&a[5].context,AIOS_RIGHT_READ,&extra));
    OK(aios_reference_data(h.directory,extra,&q,&bytes));CHECK(q==t.words && bytes==t.bytes);
    OK(aios_reference_release(h.directory,&a[5].context,extra));
    CHECK(aios_context_admit(h.authority,&(aios_context_config){0},&more)==AIOS_REFUSED);
    for(uint32_t i=3;i<N;i++)NEED(a[i].s==at[i] && !memcmp(&kept[i],a[i].s,sizeof(state)));
    checks+=N-3;
    CHECK(atomic_load(&h.reclaims)==reclaims);          /* processors are missing, not memory: nothing to free */
    /* One of them ends now, with what it had queued. */
    uint32_t left;const uint32_t gone=N-1;
    CHECK(aios_context_retire(h.authority,a[gone].context)==AIOS_BUSY);
    CHECK(aios_async_end_context(h.async,a[gone].context,AIOS_POOL_CANCEL,&left)==AIOS_BUSY && left==4);
    for(uint32_t i=gone;i<N*4;i+=N){CHECK(outcome(queued[i])==AIOS_TASK_CANCELLED);steps[gone]--;}
    OK(aios_context_retire(h.authority,a[gone].context));
    submit(4,busy,&late);steps[4]++;
    /* Capacity returns, and everything goes on from where it was. Nobody opens anything again. */
    const uint64_t begun_at=now_ns();
    host_lanes(&h,LANES);
    for(uint32_t i=0;i<N*4;i++)if(i%N!=gone)NEED(outcome(queued[i])==AIOS_TASK_COMPLETED);
    CHECK(outcome(late)==AIOS_TASK_COMPLETED);
    for(uint32_t i=0;i<gone;i++)CHECK(a[i].table==t.words && actor_agrees(&a[i],i,steps[i]));
    report("\"recovery_ms\": %.1f, ",(double)(now_ns()-begun_at)/1e6);
    actor_open(&a[gone],&h,t.resource,gone);steps[gone]=0;
}
/* Memory runs short: no growth, no execution, a request to give back, and nothing taken. */
static void shortage(void) {
    const uint32_t before=atomic_load(&h.reclaims);
    aios_context_status s;
    atomic_store(&h.available,MIB);OK(aios_control_poke(h.control));
    AWAIT(!atomic_load(&h.lanes) && atomic_load(&h.reclaims)>before);
    for(uint32_t i=0;i<N;i++){OK(aios_context_get_status(h.authority,a[i].context,&s));NEED(s.blocks==1 && s.references==1 && actor_agrees(&a[i],i,steps[i]));}
    checks+=N;
    /* The application decides what it can do without: here context 1, which starts anew. */
    OK(aios_context_retire(h.authority,a[1].context));
    atomic_store(&h.available,UINT64_C(8)<<30);OK(aios_control_poke(h.control));
    AWAIT(atomic_load(&h.lanes)==LANES);
    actor_open(&a[1],&h,t.resource,1);steps[1]=0;
    aios_request r;submit(1,busy,&r);steps[1]++;CHECK(outcome(r)==AIOS_TASK_COMPLETED && actor_agrees(&a[1],1,1));
}
/* Asking how things are does not make anybody look at the host. */
static void questions(void) {
    const uint32_t samples=atomic_load(&h.samples);const uint64_t begin=now_ns();
    enum {ASKED=20000};
    for(int i=0;i<ASKED;i++)NEED(granted().lane_ceiling==LANES);
    const uint64_t spent=now_ns()-begin;
    /* The service goes on at its own pace, once in 20 ms. */
    CHECK(atomic_load(&h.samples)-samples<=spent/(20*MS)+2);
    aios_fms_status f;aios_control_stats c;aios_pool_stats p;
    OK(aios_fms_get_status(h.fms,&f));OK(aios_control_get_stats(h.control,&c));OK(aios_pool_get_stats(h.pool,&p));
    CHECK(f.reason==AIOS_FMS_GRANTED && c.lanes==LANES && c.phase==AIOS_CONTROL_STEADY && p.workers==LANES);
    report("\"question_ns\": %" PRIu64 ", ",spent/ASKED);
}
/* The end comes while nothing may run, with work that never started. */
static void end_at_zero(void) {
    aios_request r[N*2];aios_completion c[N*2];uint32_t n,cancelled=0;
    host_lanes(&h,0);
    for(uint32_t i=0;i<N*2;i++)submit(i%N,busy,&r[i]);
    CHECK(aios_async_close(h.async,AIOS_POOL_CANCEL)==AIOS_BUSY);
    CHECK(aios_async_submit(h.async,&(aios_request_spec){.context=a[0].context,.run=busy,.user=&a[0],.width=1},&r[0])==AIOS_REFUSED);
    for(uint32_t left=N*2;left;left-=n){OK(aios_async_take(h.async,c,N*2,PATIENCE,&n));for(uint32_t i=0;i<n;i++)cancelled+=c[i].outcome==AIOS_TASK_CANCELLED;}
    CHECK(cancelled==N*2);
    for(uint32_t i=0;i<N;i++){NEED(actor_agrees(&a[i],i,steps[i]));OK(aios_context_retire(h.authority,a[i].context));}
    table_close(&t,&h);
}
/* Two runtimes in one process, and one for two parts of it. On the real host. */
static uint32_t grant_of(aios_instance *i,uint32_t contexts) {
    aios_instance_parts p;aios_drone c[LANES];uint32_t best=0;
    OK(aios_instance_wait(i,PATIENCE));OK(aios_instance_get(i,&p));
    for(uint32_t k=0;k<contexts;k++)OK(aios_context_admit(p.authority,&(aios_context_config){0},&c[k]));
    for(int k=0;k<30 && best<contexts;k++) {
        aios_entitlement e;aios_counters n;uint32_t x;
        rest_ns(50*MS);OK(aios_authority_snapshot(p.authority,&e,&n,&x));if(e.lane_ceiling>best)best=e.lane_ceiling;
    }
    for(uint32_t k=0;k<contexts;k++)OK(aios_context_retire(p.authority,c[k]));
    return best;
}
static void several(void) {
    aios_profile f;aios_profile_defaults(&f);f.diagnostics=0;
    const long cpus=sysconf(_SC_NPROCESSORS_ONLN);
    f.lanes=(uint32_t)(cpus<LANES?cpus:LANES);f.reserved_cores=0;f.cores_per_lane=1;f.contexts=LANES;
    aios_instance *one,*two;
    OK(aios_instance_open(&f,&one));OK(aios_instance_open(&f,&two));CHECK(one!=two);
    const uint32_t x=grant_of(one,f.lanes),y=grant_of(two,f.lanes);
    CHECK(x<=f.lanes && y<=f.lanes);                 /* each for itself; nobody watches the sum */
    OK(aios_instance_close(one,0));OK(aios_instance_close(two,0));
    OK(aios_instance_open_shared(&f,NULL,&one));OK(aios_instance_open_shared(NULL,NULL,&two));CHECK(one==two);
    aios_instance_parts p,q;OK(aios_instance_get(one,&p));OK(aios_instance_get(two,&q));CHECK(p.authority==q.authority);
    const uint32_t z=grant_of(two,f.lanes);
    CHECK(z<=f.lanes);
    OK(aios_instance_close(two,0));
    aios_entitlement e;aios_counters n;uint32_t w;OK(aios_authority_snapshot(p.authority,&e,&n,&w));       /* still there for the other */
    OK(aios_instance_close(one,0));
    say("  %ld processors: two runtimes were granted %u and %u lanes, a shared one %u for both parts\n",cpus,x,y,z);
    report("\"separate_lanes\": [%u, %u], \"shared_lanes\": %u, ",x,y,z);
}
void stage_governance(void) {
    host_open(&h,&(host_options){.lanes=LANES,.contexts=N,.private_bytes=MIB});
    table_open(&t,&h,TABLE_WORDS);
    for(uint32_t i=0;i<N;i++)actor_open(&a[i],&h,t.resource,i);
    host_lanes(&h,LANES);
    memset(steps,0,sizeof(steps));
    limits();reduction();nothing();shortage();questions();end_at_zero();
    host_close(&h);
    several();
}
