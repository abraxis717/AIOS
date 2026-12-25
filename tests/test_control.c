/* The control service on injected telemetry: every kind of evidence and what
 * follows from it, contraction in order, recovery, and shutdown at any point. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "aios/control.h"
#include <string.h>

#define LANES 4
#define SCRATCH 8192
/* --- the source: a script of one sample, repeated until changed --- */
typedef struct {
    int result;                    /* returned as is */
    double cores,external;uint64_t available;
    aios_pressure pressure;aios_sample_quality quality;
    int frozen;                    /* same timestamp again */
    int64_t age;                   /* of the timestamp */
    uint64_t validity;
    atomic_uint calls;
} script;
static uint64_t frozen_at;
static int source(void *argument,aios_resource_sample *out) {
    script *s=argument;
    atomic_fetch_add(&s->calls,1);
    if(s->result!=AIOS_OK)return s->result;
    uint64_t t=s->frozen?frozen_at:atomic_fetch_add(&rig_clock,1)+1-(uint64_t)s->age;
    frozen_at=t;
    *out=(aios_resource_sample){t,t+s->validity,s->available,s->cores,s->external,s->pressure,s->quality};
    return AIOS_OK;
}
static aios_reclaim_request last;static unsigned requests;
static void reclaim(void *user,const aios_reclaim_request *r) {
    (void)user;MUST(r->sequence==++requests);last=*r;
}
static rig g;static script s;static aios_control *c;
static void healthy(void) {
    s.result=AIOS_OK;s.cores=LANES;s.external=0;s.available=2048*MIB;s.pressure=AIOS_PRESSURE_NORMAL;
    s.quality=AIOS_SAMPLE_FRESH;s.frozen=0;s.age=0;s.validity=1000000;
}
static void open_with(uint64_t private_bytes) {
    rig_config rc={.lanes=LANES,.contexts=8,.memory={4*MIB,64,0},.private_bytes=private_bytes};
    rc.pool.queue_capacity=64;rc.pool.deferrable_capacity=8;rc.pool.scratch_bytes=SCRATCH;
    rig_open(&g,&rc);
    healthy();requests=0;memset(&last,0,sizeof(last));
    aios_control_config cc={1000,source,&s,reclaim,NULL};
    CHECK(aios_control_create(NULL,&cc,g.fms,&c)==AIOS_OK);
}
static aios_control_stats step(void) {
    aios_control_stats t;
    MUST(aios_control_step(c)==AIOS_OK && aios_control_get_stats(c,&t)==AIOS_OK);
    MUST(t.samples+t.waiting+t.failures==t.cycles);
    MUST(t.publications+t.publication_errors==t.samples-t.duplicates-t.out_of_order+t.failures+t.expirations);
    return t;
}
static void shut(void) {
    healthy();(void)step();
    CHECK(aios_pool_destroy(g.pool)==AIOS_BUSY);
    rig_finish(&g);
    CHECK(aios_pool_destroy(g.pool)==AIOS_BUSY);      /* the service still uses it */
    CHECK(aios_control_destroy(c)==AIOS_OK);
    rig_shut(&g);
}
typedef struct {atomic_int entered,release;atomic_uint runs;} gate;
static int hold(void *user,aios_lane_view *v) {
    gate *x=user;(void)v;
    atomic_store(&x->entered,1);
    while(!atomic_load(&x->release))rig_nap();
    atomic_fetch_add(&x->runs,1);
    return AIOS_TASK_DONE;
}
static void submit(uint32_t context,gate *x) {
    aios_task t=rig_task(&g,context,hold,x);aios_task_id id;
    MUST(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
}

static void arguments(void) {
    rig_open_base(&g,&(rig_config){.lanes=1,.contexts=1});
    aios_control_config cc={1000,source,&s,NULL,NULL};
    CHECK(aios_control_create(NULL,NULL,g.fms,&c)==AIOS_INVALID && !c);
    CHECK(aios_control_create(NULL,&cc,NULL,&c)==AIOS_INVALID && aios_control_create(NULL,&cc,g.fms,NULL)==AIOS_INVALID);
    cc.interval_ns=0;CHECK(aios_control_create(NULL,&cc,g.fms,&c)==AIOS_INVALID);
    cc.interval_ns=1000;cc.sample=NULL;CHECK(aios_control_create(NULL,&cc,g.fms,&c)==AIOS_INVALID);
    cc.sample=source;
    aios_thread_ops bad=g.ops;bad.thread_join=NULL;CHECK(aios_control_create(&bad,&cc,g.fms,&c)==AIOS_INVALID);
    atomic_store(&rig_fail_thread,0);
    CHECK(aios_control_create(&g.ops,&cc,g.fms,&c)==AIOS_INTERNAL && !c);
    CHECK(aios_control_create(NULL,&cc,g.fms,&c)==AIOS_OK);
    aios_control *second;
    CHECK(aios_control_create(NULL,&cc,g.fms,&second)==AIOS_BUSY && !second);
    CHECK(aios_fms_destroy(g.fms)==AIOS_BUSY);
    aios_control_stats t;
    CHECK(aios_control_get_stats(c,&t)==AIOS_OK && !t.cycles && t.phase==AIOS_CONTROL_IDLE);
    CHECK(aios_control_get_stats(c,NULL)==AIOS_INVALID && aios_control_step(NULL)==AIOS_INVALID &&
          aios_control_poke(NULL)==AIOS_INVALID && aios_control_destroy(NULL)==AIOS_INVALID);
    CHECK(aios_control_poke(c)==AIOS_OK && aios_control_destroy(c)==AIOS_OK);
    rig_shut_base(&g);
}
/* What each kind of evidence does to a running grant of four lanes. */
static void evidence(void) {
    open_with(0);
    aios_control_stats t=step();
    CHECK(t.lanes==LANES && t.phase==AIOS_CONTROL_STEADY && t.recoveries==1 && !requests);

    /* The same measurement again, any number of times: nothing happens. */
    s.frozen=1;
    for(int i=0;i<50;i++)t=step();
    CHECK(t.duplicates==50 && t.publications==1 && t.lanes==LANES && !t.contractions);
    /* An older one: ignored, though critical. A newer one supersedes it. */
    s.frozen=0;s.age=100;s.pressure=AIOS_PRESSURE_CRITICAL;t=step();
    CHECK(t.out_of_order==1 && t.lanes==LANES && t.publications==1);
    healthy();
    /* No new measurement: the grant holds until it expires, then goes at once. */
    s.result=AIOS_BUSY;t=step();CHECK(t.waiting==1 && t.lanes==LANES && !t.expirations);
    atomic_fetch_add(&rig_clock,s.validity);
    t=step();CHECK(t.waiting==2 && t.expirations==1 && t.lanes==0 && t.phase==AIOS_CONTROL_CONTRACTED);
    t=step();CHECK(t.expirations==1 && t.publications==2);                /* said once */
    healthy();t=step();CHECK(t.lanes==LANES && t.recoveries==2);

    /* CPU contention: fewer lanes, no reclamation. */
    s.external=2.0;t=step();
    CHECK(t.lanes==2 && t.contractions==2 && !requests && t.phase==AIOS_CONTROL_STEADY);
    healthy();t=step();CHECK(t.lanes==LANES);
    /* Not even one lane's worth of processors left: revoked, and still nobody is
       asked for memory. */
    s.external=LANES;t=step();
    CHECK(t.lanes==0 && !requests && !t.requests && t.phase==AIOS_CONTROL_CONTRACTED);
    healthy();t=step();CHECK(t.lanes==LANES);
    /* Critical: revoked, owners asked, every time it is measured anew. */
    s.pressure=AIOS_PRESSURE_CRITICAL;t=step();
    CHECK(t.lanes==0 && requests==1 && last.cause==AIOS_RECLAIM_CRITICAL && last.lanes==0 && t.reaction.count==3);
    s.frozen=1;t=step();CHECK(requests==1);
    s.frozen=0;t=step();CHECK(requests==2 && t.contractions==4);
    /* Memory below the reserve, as reported by a calm host. */
    healthy();t=step();CHECK(t.lanes==LANES);
    s.available=32*MIB;t=step();
    CHECK(t.lanes==0 && requests==3 && last.cause==AIOS_RECLAIM_CRITICAL);
    /* Warning under the strict policy revokes as well. */
    healthy();t=step();s.pressure=AIOS_PRESSURE_WARNING;t=step();
    CHECK(t.lanes==0 && requests==4 && last.bytes==0);
    /* Not measured, still measuring, too old, lost: revoked without a request. */
    const aios_sample_quality q[]={AIOS_SAMPLE_INVALID,AIOS_SAMPLE_PENDING,AIOS_SAMPLE_STALE};
    for(int i=0;i<3;i++) {
        healthy();t=step();CHECK(t.lanes==LANES);
        s.quality=q[i];t=step();CHECK(t.lanes==0 && requests==4);
    }
    CHECK(t.invalid==1 && t.pending==1 && t.stale==1);
    healthy();t=step();s.validity=0;t=step();CHECK(t.lanes==0 && t.stale==2);
    healthy();t=step();s.result=AIOS_INTERNAL;t=step();CHECK(t.lanes==0 && t.failures==1 && requests==4);
    healthy();t=step();CHECK(t.lanes==LANES);
    /* Neither processors nor memory: they are asked for the memory. */
    s.external=LANES;s.available=32*MIB;t=step();
    CHECK(t.lanes==0 && requests==5 && last.cause==AIOS_RECLAIM_CRITICAL);
    shut();
}
/* Contraction in order, on work that takes its time. */
static void contraction(void) {
    open_with(4096);
    aios_control_stats t=step();
    CHECK(t.lanes==LANES);
    aios_block b[8];void *p[8];
    for(int i=0;i<8;i++) {
        CHECK(aios_memory_allocate(g.memory,g.context[i],4096,0,&b[i],&p[i])==AIOS_OK);
        memset(p[i],i+1,4096);
    }
    gate x[6];memset(x,0,sizeof(x));
    for(uint32_t i=0;i<4;i++)submit(i,&x[i]);
    for(int i=0;i<4;i++)AWAIT(atomic_load(&x[i].entered));
    submit(4,&x[4]);submit(5,&x[5]);
    s.pressure=AIOS_PRESSURE_CRITICAL;t=step();
    /* Revoked, but nothing that is in use has been touched. */
    CHECK(t.lanes==0 && t.phase==AIOS_CONTROL_CONTRACTING && !t.draining.count && !t.trimmed_bytes);
    CHECK(rig_class(&g,AIOS_MEMORY_LANE_SCRATCH).committed==4*SCRATCH);
    for(int i=0;i<3;i++)atomic_store(&x[i].release,1);
    AWAIT(rig_stats(&g).completed==3);
    AWAIT(rig_class(&g,AIOS_MEMORY_LANE_SCRATCH).committed==SCRATCH);   /* workers did that */
    t=step();CHECK(t.phase==AIOS_CONTROL_CONTRACTING && !t.draining.count);
    CHECK(!atomic_load(&x[4].entered) && !atomic_load(&x[5].entered));
    atomic_store(&x[3].release,1);
    AWAIT(rig_stats(&g).scratch_total==0 && rig_stats(&g).workers_parked==LANES);
    t=step();
    CHECK(t.phase==AIOS_CONTROL_CONTRACTED && t.draining.count==1 && t.reclaiming.count==1 && t.trimmed_bytes>=4*SCRATCH);
    CHECK(rig_memory(&g).retained_bytes==0);
    /* A long time at zero: no work, no loss. */
    aios_pool_stats before=rig_stats(&g);
    for(int i=0;i<200;i++)t=step();
    CHECK(rig_stats(&g).wakeups==before.wakeups && rig_stats(&g).runs==4 && rig_stats(&g).ready==2);
    for(int i=0;i<8;i++)CHECK(((unsigned char*)p[i])[4095]==i+1);
    uint32_t n=0;CHECK(aios_registry_count(g.registry,&n)==AIOS_OK && n==8);
    CHECK(rig_class(&g,AIOS_MEMORY_PRIVATE_CONTEXT).committed==8*4096);
    /* Zero to one lane, then all; the same work continues. */
    healthy();s.cores=1;t=step();CHECK(t.lanes==1 && t.phase==AIOS_CONTROL_STEADY);
    AWAIT(atomic_load(&x[4].entered));CHECK(!atomic_load(&x[5].entered));
    healthy();t=step();
    AWAIT(atomic_load(&x[5].entered));
    CHECK(rig_stats(&g).scratch_total==2);
    atomic_store(&x[4].release,1);atomic_store(&x[5].release,1);
    CHECK(aios_pool_wait_idle(g.pool,RIG_LIMIT_NS)==AIOS_OK);
    for(int i=0;i<6;i++)CHECK(atomic_load(&x[i].runs)==1);
    CHECK(atomic_load(&rig_threads_created)-atomic_load(&rig_threads_joined)==LANES);  /* the same workers */
    shut();
}
/* Graduated pressure and hysteresis through the service, at two sampling rates. */
static uint32_t graduated(uint32_t samples_per_step) {
    open_with(0);
    aios_fms_graduated gr={1000,1,0};
    CHECK(aios_fms_set_graduated(g.fms,&gr)==AIOS_OK);
    aios_control_stats t=step();CHECK(t.lanes==LANES);
    s.pressure=AIOS_PRESSURE_WARNING;
    uint32_t seen=0;
    for(uint32_t i=0;i<3*samples_per_step;i++) {
        t=step();seen=t.lanes;
        atomic_fetch_add(&rig_clock,1000/samples_per_step-1);
        if(i==0)CHECK(t.lanes==LANES-1 && last.cause==AIOS_RECLAIM_WARNING && last.lanes==LANES-1);
    }
    healthy();t=step();CHECK(t.lanes==LANES);
    shut();
    return seen;
}
static void exhaustion(void) {
    open_with(4096);
    aios_control_stats t=step();
    gate x;memset(&x,0,sizeof(x));atomic_store(&x.release,1);
    submit(0,&x);CHECK(aios_pool_wait_idle(g.pool,RIG_LIMIT_NS)==AIOS_OK);
    CHECK(rig_stats(&g).scratch_total==1);
    aios_drone d;aios_context_config big={UINT64_C(1)<<41};
    CHECK(aios_context_admit(g.authority,&big,&d)==AIOS_REFUSED);
    t=step();                      /* idle scratch goes, the entitlement stays */
    CHECK(t.exhaustions==1 && requests==1 && last.cause==AIOS_RECLAIM_EXHAUSTED && t.lanes==LANES);
    CHECK(rig_stats(&g).scratch_total==0);
    t=step();CHECK(t.exhaustions==1);
    /* Over its own budget is the context's affair. */
    aios_block b;void *p;
    CHECK(aios_memory_allocate(g.memory,g.context[0],8192,0,&b,&p)==AIOS_REFUSED);
    t=step();CHECK(t.exhaustions==1 && requests==1);
    shut();
}
static void oscillation(void) {
    open_with(4096);
    static gate x[8];
    memset(x,0,sizeof(x));
    uint64_t submitted=0;aios_control_stats t;
    for(int i=0;i<8;i++)atomic_store(&x[i].release,1);
    for(uint32_t i=0;i<400;i++) {
        healthy();
        switch(i%8) {
        case 1: s.cores=1;break;
        case 2: s.pressure=AIOS_PRESSURE_CRITICAL;break;
        case 3: s.result=AIOS_INTERNAL;break;
        case 5: s.quality=AIOS_SAMPLE_INVALID;break;
        case 6: s.external=3;break;
        }
        t=step();
        if(rig_stats(&g).unfinished<32){submit(i%8,&x[i%8]);submitted++;}
        MUST(rig_stats(&g).peak_running<=LANES);
    }
    /* Shut down in the middle of a contraction: nothing accepted is lost. */
    s.pressure=AIOS_PRESSURE_CRITICAL;s.quality=AIOS_SAMPLE_FRESH;s.result=AIOS_OK;t=step();
    CHECK(t.lanes==0 && t.contractions>=100 && t.recoveries>=100);
    int rc=aios_pool_close(g.pool,AIOS_POOL_DRAIN);CHECK(rc==AIOS_OK || rc==AIOS_BUSY);
    healthy();t=step();
    CHECK(aios_pool_wait_idle(g.pool,RIG_LIMIT_NS)==AIOS_OK);
    aios_pool_stats q=rig_stats(&g);
    CHECK(q.completed==submitted && q.accepted==submitted && q.failed==0 && q.cancelled==0);
    uint64_t runs=0;for(int i=0;i<8;i++)runs+=atomic_load(&x[i].runs);
    CHECK(runs==submitted);
    CHECK(aios_control_destroy(c)==AIOS_OK);
    CHECK(aios_pool_close(g.pool,AIOS_POOL_DRAIN)==AIOS_OK);
    rig_shut(&g);
}
/* With its own thread, against a frozen platform clock: the cadence must not
   depend on it. */
static void threaded(void) {
    rig_config rc={.lanes=LANES,.contexts=8};rc.pool.queue_capacity=8;
    rig_open(&g,&rc);healthy();atomic_store(&s.calls,0);requests=0;
    aios_control_config cc={2000000,source,&s,reclaim,NULL};
    CHECK(aios_control_create(&g.ops,&cc,g.fms,&c)==AIOS_OK && aios_control_step(c)==AIOS_INVALID);
    AWAIT(atomic_load(&s.calls)>=5);
    CHECK(aios_control_destroy(c)==AIOS_OK);
    unsigned calls=atomic_load(&s.calls);
    rig_nap();CHECK(atomic_load(&s.calls)==calls);
    /* An hour between samples: only a poke gets another one. */
    cc.interval_ns=UINT64_C(3600000000000);atomic_store(&s.calls,0);
    CHECK(aios_control_create(&g.ops,&cc,g.fms,&c)==AIOS_OK);
    AWAIT(atomic_load(&s.calls)==1);
    for(unsigned i=2;i<=20;i++){CHECK(aios_control_poke(c)==AIOS_OK);AWAIT(atomic_load(&s.calls)>=i);}
    aios_control_stats t;
    AWAIT(aios_control_get_stats(c,&t)==AIOS_OK && t.lanes==LANES);
    CHECK(aios_control_destroy(c)==AIOS_OK);
    for(int i=0;i<50;i++) {        /* started and stopped at once */
        CHECK(aios_control_create(&g.ops,&cc,g.fms,&c)==AIOS_OK && aios_control_destroy(c)==AIOS_OK);
    }
    rig_finish(&g);rig_shut(&g);
}
/* Free pages go back once nobody has allocated for a while, not before. */
static void idle_pages(void) {
    open_with(4*MIB);s.validity=UINT64_C(1000000000);
    aios_control_pace p;memset(&p,0,sizeof(p));p.trim_after_ns=1000000;p.trim_bytes=MIB;
    aios_control_pace_stats k;aios_block b;void *q;
    CHECK(aios_control_set_pace(NULL,&p)==AIOS_INVALID && aios_control_get_pace_stats(c,NULL)==AIOS_INVALID);
    CHECK(aios_control_set_pace(c,&(aios_control_pace){.trim_bytes=1})==AIOS_INVALID);
    CHECK(aios_control_set_pace(c,&(aios_control_pace){.idle_interval_ns=999})==AIOS_INVALID);
    CHECK(aios_control_set_pace(c,&p)==AIOS_OK);
    (void)step();(void)step();(void)step();
    CHECK(aios_memory_allocate(g.memory,g.context[0],2*MIB,0,&b,&q)==AIOS_OK);
    memset(q,1,2*MIB);
    CHECK(aios_memory_free(g.memory,g.context[0],b)==AIOS_OK);
    aios_memory_stats m;
    for(int i=0;i<5;i++)(void)step();
    CHECK(aios_memory_get_stats(g.memory,&m)==AIOS_OK && m.retained_bytes>=2*MIB && !m.trims);
    atomic_fetch_add(&rig_clock,p.trim_after_ns);
    CHECK(aios_memory_allocate(g.memory,g.context[0],64,0,&b,&q)==AIOS_OK);   /* still in use */
    (void)step();
    CHECK(aios_control_get_pace_stats(c,&k)==AIOS_OK && !k.idle_trims);
    atomic_fetch_add(&rig_clock,p.trim_after_ns);
    (void)step();
    CHECK(aios_control_get_pace_stats(c,&k)==AIOS_OK && k.idle_trims==1 && k.idle_trimmed_bytes>MIB && !k.looks);
    CHECK(aios_memory_get_stats(g.memory,&m)==AIOS_OK && !m.retained_bytes);
    /* Too little to be worth it. */
    CHECK(aios_memory_free(g.memory,g.context[0],b)==AIOS_OK);
    atomic_fetch_add(&rig_clock,p.trim_after_ns);(void)step();
    CHECK(aios_control_get_pace_stats(c,&k)==AIOS_OK && k.idle_trims==1);
    CHECK(aios_control_set_pace(c,NULL)==AIOS_OK);(void)step();
    shut();
}
/* Looks between samples, on the service's own thread. */
typedef struct {atomic_uint looks;atomic_int answer;_Atomic uint64_t next;} eye;
static int glance(void *user,uint64_t *next) {
    eye *e=user;atomic_fetch_add(&e->looks,1);
    *next=atomic_load(&e->next);
    return atomic_load(&e->answer);
}
static aios_control_pace_stats paced(void) {
    aios_control_pace_stats k;MUST(aios_control_get_pace_stats(c,&k)==AIOS_OK);return k;
}
static uint64_t cycles(void){aios_control_stats t;MUST(aios_control_get_stats(c,&t)==AIOS_OK);return t.cycles;}
static void looking(void) {
    rig_config rc={.lanes=LANES,.contexts=8};rc.pool.queue_capacity=8;
    atomic_store(&rig_live_clock,1);
    rig_open(&g,&rc);healthy();requests=0;s.validity=UINT64_C(60000000000);
    /* A sample every ten seconds: whatever comes sooner is due to the looks. */
    aios_control_config cc={UINT64_C(10000000000),source,&s,NULL,NULL};
    CHECK(aios_control_create(&g.ops,&cc,g.fms,&c)==AIOS_OK);
    eye e;memset(&e,0,sizeof(e));atomic_store(&e.next,1000000);
    aios_control_pace p;memset(&p,0,sizeof(p));p.look=glance;p.source=&e;
    CHECK(aios_control_set_pace(c,&p)==AIOS_OK);
    AWAIT(atomic_load(&e.looks)>=20);
    uint64_t before=cycles();CHECK(before<=2 && paced().alarms==0);
    atomic_store(&e.next,UINT64_C(5000000000));                     /* seldom, */
    atomic_store(&e.answer,1);AWAIT(cycles()>before);              /* then an alarm */
    atomic_store(&e.answer,0);
    CHECK(paced().alarms>=1);
    /* An alarm that no sample agrees with does not make it spin. */
    CHECK(aios_control_destroy(c)==AIOS_OK);
    cc.interval_ns=UINT64_C(640000000);atomic_store(&e.answer,1);
    CHECK(aios_control_create(&g.ops,&cc,g.fms,&c)==AIOS_OK && aios_control_set_pace(c,&p)==AIOS_OK);
    unsigned looks=atomic_load(&e.looks);uint64_t t0=rig_real_ns();
    while(rig_real_ns()-t0<UINT64_C(300000000))rig_nap();
    looks=atomic_load(&e.looks)-looks;
    CHECK(looks>=1 && looks<=40);                                  /* every 10 ms at most */
    /* What cannot be told is asked again after the next sample but one. */
    atomic_store(&e.answer,AIOS_INTERNAL);
    AWAIT(paced().blind>=2);
    CHECK(paced().blind<=paced().looks && cycles()>=paced().blind);
    CHECK(aios_control_destroy(c)==AIOS_OK);
    atomic_store(&rig_live_clock,0);
    rig_finish(&g);rig_shut(&g);
}
static int now_source(void *argument,aios_resource_sample *out) {
    int rc=source(argument,out);
    if(rc==AIOS_OK){out->timestamp_ns=rig_real_ns();out->valid_until_ns=out->timestamp_ns+s.validity;}
    return rc;
}
/* With nothing to do samples are rare; work brings the usual interval back. */
static void seldom(void) {
    rig_config rc={.lanes=LANES,.contexts=8};rc.pool.queue_capacity=8;
    atomic_store(&rig_live_clock,1);
    rig_open(&g,&rc);healthy();requests=0;s.validity=UINT64_C(60000000000);
    aios_control_config cc={UINT64_C(2000000),now_source,&s,NULL,NULL};
    CHECK(aios_control_create(&g.ops,&cc,g.fms,&c)==AIOS_OK);
    aios_control_pace p;memset(&p,0,sizeof(p));p.idle_interval_ns=UINT64_C(200000000);
    CHECK(aios_control_set_pace(c,&p)==AIOS_OK);
    AWAIT(paced().stretched>=2);
    unsigned calls=atomic_load(&s.calls);uint64_t t0=rig_real_ns();
    while(rig_real_ns()-t0<UINT64_C(500000000))rig_nap();
    calls=atomic_load(&s.calls)-calls;
    CHECK(calls<=5);
    /* Not while something runs. */
    static gate x;atomic_store(&x.entered,0);atomic_store(&x.release,0);
    submit(0,&x);AWAIT(atomic_load(&x.entered));
    calls=atomic_load(&s.calls);AWAIT(atomic_load(&s.calls)>calls+20);
    atomic_store(&x.release,1);
    CHECK(aios_control_destroy(c)==AIOS_OK);
    atomic_store(&rig_live_clock,0);
    rig_finish(&g);rig_shut(&g);
}
/* Asked for a sample too early, the service comes back soon, but not for ever. */
static uint64_t until(unsigned calls) {
    uint64_t t=rig_real_ns();
    AWAIT(atomic_load(&s.calls)>=calls);
    return rig_real_ns()-t;
}
static void early(void) {
    const uint64_t interval=UINT64_C(400000000);
    rig_config rc={.lanes=LANES,.contexts=8};rc.pool.queue_capacity=8;
    atomic_store(&rig_live_clock,1);
    rig_open(&g,&rc);healthy();requests=0;atomic_store(&s.calls,0);
    s.result=AIOS_BUSY;
    aios_control_config cc={interval,now_source,&s,NULL,NULL};
    CHECK(aios_control_create(&g.ops,&cc,g.fms,&c)==AIOS_OK);
    (void)until(1);
    /* Nobody has asked: at the usual pace. */
    CHECK(until(2)>interval/2);
    CHECK(aios_control_poke(c)==AIOS_OK);
    (void)until(3);
    CHECK(until(11)<6*interval);           /* eight times a quarter, not eight times the whole */
    CHECK(until(13)>interval);             /* and now as before */
    CHECK(aios_control_destroy(c)==AIOS_OK);
    atomic_store(&rig_live_clock,0);
    rig_finish(&g);rig_shut(&g);
}
int main(void) {
    arguments();evidence();contraction();
    uint32_t slow=graduated(1),fast=graduated(100);
    CHECK(slow==1 && fast==1);     /* three steps either way: 4 -> 3 -> 2 -> 1 */
    exhaustion();oscillation();threaded();
    idle_pages();looking();seldom();early();
    SUITE_END("control");
    return 0;
}
