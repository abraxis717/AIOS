/* Whole-runtime lifecycle stress: concurrent producers, a resumer, a canceller
 * and an FMS that keeps changing its mind, over many contexts and few lanes.
 * Every run re-checks exclusivity and order; every round ends with a shutdown
 * during contraction and full conservation. Operations are seeded; the
 * interleaving is not, so only totals that must hold are counted as assertions.
 * AIOS_STRESS_ROUNDS in the environment makes it a soak. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include <pthread.h>
#include <string.h>

#define PRODUCERS 3
#define PER_PRODUCER 40                    /* contexts */
#define TASKS 4000                         /* accepted per producer and round */
#define LANES 4
#define ROUNDS 4
typedef struct {
    atomic_uint runs,dones;
    atomic_int outcome;
    aios_task_id id;                       /* valid once published */
    atomic_int published;
    uint32_t context,flags,plan;           /* plan: seeded behaviour */
    uint32_t position;                     /* in its ordered stream */
} item;
static item items[PRODUCERS][TASKS];
static rig g;
static atomic_uint lane_owner[LANES],lanes_in_use;
static atomic_uint stream_cursor[RIG_CONTEXTS],stream_inside[RIG_CONTEXTS];
static atomic_uint producers_left;
static atomic_int stop;
static atomic_uint backpressure,cancel_ok,cancel_busy,retirements,transitions,expiries;

static uint32_t next(uint64_t *s,uint32_t n) {
    *s^=*s<<13;*s^=*s>>7;*s^=*s<<17;return (uint32_t)(*s%n);
}
static int run(void *user,aios_lane_view *v) {
    item *t=user;
    MUST(v->lane<LANES && atomic_exchange(&lane_owner[v->lane],1)==0);
    MUST(atomic_fetch_add(&lanes_in_use,1)<LANES);
    MUST(atomic_load(&t->dones)==0 && v->attempt==atomic_fetch_add(&t->runs,1)+1);
    if(t->flags&AIOS_TASK_ORDERED) {
        MUST(atomic_fetch_add(&stream_inside[t->context],1)==0);
        /* Cancelled predecessors leave gaps, never inversions. */
        MUST(atomic_load(&stream_cursor[t->context])<=t->position);
        atomic_store(&stream_cursor[t->context],t->position);
    }
    /* Scratch belongs to this run alone. */
    uint64_t *s=v->scratch;size_t n=v->scratch_bytes/sizeof(*s);
    for(size_t i=0;i<n;i++)s[i]=v->task.serial^i;
    for(volatile uint32_t spin=0;spin<t->plan%300;spin++){}
    for(size_t i=0;i<n;i++)MUST(s[i]==(v->task.serial^i));
    v->operations=t->plan%(v->width+1);
    int result=AIOS_TASK_DONE;
    if((t->flags&AIOS_TASK_DEFERRABLE) && v->attempt<=1+t->plan%2)result=AIOS_TASK_DEFER;
    else if(t->plan%11==0 && v->attempt<3)result=AIOS_TASK_YIELD;
    else if(t->plan%97==0)result=-7;
    if(t->flags&AIOS_TASK_ORDERED)atomic_fetch_sub(&stream_inside[t->context],1);
    atomic_fetch_sub(&lanes_in_use,1);
    MUST(atomic_exchange(&lane_owner[v->lane],0)==1);
    return result;
}
static void done(void *user,aios_task_id id,aios_task_outcome outcome,int code) {
    item *t=user;(void)id;
    MUST(outcome!=AIOS_TASK_FAILED || code==-7);
    atomic_store(&t->outcome,(int)outcome);
    MUST(atomic_fetch_add(&t->dones,1)==0);
}
typedef struct {uint32_t index;uint64_t seed;} producer_arg;
static void *producer(void *p) {
    producer_arg *a=p;uint64_t s=a->seed;
    static uint32_t positions[PRODUCERS][PER_PRODUCER];
    for(uint32_t i=0;i<TASKS;) {
        item *t=&items[a->index][i];
        uint32_t mine=next(&s,PER_PRODUCER),c=a->index*PER_PRODUCER+mine;
        if(next(&s,64)==0) {
            /* Retire and re-admit one of this producer's own contexts: refused
               while it has work, and admission waits for an entitlement. */
            int rc=aios_registry_retire(g.registry,g.context[c]);
            if(rc==AIOS_OK) {
                atomic_fetch_add(&retirements,1);
                AWAIT(aios_registry_admit_entitled(g.registry,atomic_load(&rig_clock)+1,&g.context[c])==AIOS_OK);
            } else MUST(rc==AIOS_BUSY);
        }
        atomic_store(&t->outcome,-1);
        t->context=c;t->plan=next(&s,1u<<20);
        t->flags=(next(&s,2)?AIOS_TASK_ORDERED:0)|(next(&s,5)==0?AIOS_TASK_DEFERRABLE:0);
        if(t->flags&AIOS_TASK_ORDERED)t->position=++positions[a->index][mine];
        aios_task k=rig_task(&g,c,run,t);
        k.done=done;k.flags=t->flags;k.width=1+t->plan%20;
        aios_task_id id;int rc;
        while((rc=aios_pool_submit(g.pool,&k,&id))==AIOS_BUSY){atomic_fetch_add(&backpressure,1);rig_nap();}
        MUST(rc==AIOS_OK);
        t->id=id;atomic_store(&t->published,1);i++;
    }
    atomic_fetch_sub(&producers_left,1);
    return NULL;
}
/* Wakes whatever is deferred, and cancels a few tasks in any state. */
static void *meddler(void *p) {
    uint64_t s=*(uint64_t*)p;
    while(!atomic_load(&stop)) {
        for(int a=0;a<PRODUCERS;a++)for(int i=0;i<TASKS;i++) {
            item *t=&items[a][i];
            if(!atomic_load(&t->published) || atomic_load(&t->dones))continue;
            aios_task_state state;
            if((t->flags&AIOS_TASK_DEFERRABLE) &&
               aios_pool_task_state(g.pool,t->id,&state)==AIOS_OK && state==AIOS_TASK_STATE_DEFERRED) {
                int rc=aios_pool_resume(g.pool,t->id);
                MUST(rc==AIOS_OK || rc==AIOS_STALE || rc==AIOS_BUSY);
            }
            if(next(&s,400)==0) {
                int rc=aios_pool_cancel(g.pool,t->id);
                MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_STALE);
                if(rc==AIOS_OK){atomic_fetch_add(&cancel_ok,1);MUST(atomic_load(&t->dones)==1);}
                if(rc==AIOS_BUSY)atomic_fetch_add(&cancel_busy,1);
            }
        }
        rig_nap();
    }
    return NULL;
}
static void *governor(void *p) {
    uint64_t s=*(uint64_t*)p;
    while(!atomic_load(&stop)) {
        uint32_t lanes=next(&s,LANES+2);
        if(lanes>LANES) {                 /* let the current grant lapse */
            g.validity=2;
            (void)rig_sample(&g,1+next(&s,LANES),2048*MIB,AIOS_PRESSURE_NORMAL);
            atomic_fetch_add(&rig_clock,5);
            g.validity=UINT64_C(1)<<40;
            atomic_fetch_add(&expiries,1);
        } else (void)rig_sample(&g,lanes,2048*MIB,lanes?AIOS_PRESSURE_NORMAL:AIOS_PRESSURE_CRITICAL);
        atomic_fetch_add(&transitions,1);
        if(next(&s,3)==0)rig_nap();
    }
    return NULL;
}
static uint64_t total_accepted,total_completed,total_cancelled,total_failed,total_deferrals,
    total_yields,total_runs,peak_unfinished,peak_ready,total_scratch,total_refused;
static uint32_t peak_running;
static void round_trip(uint64_t seed) {
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=LANES;c.contexts=PRODUCERS*PER_PRODUCER;
    c.pool.queue_capacity=200;c.pool.deferrable_capacity=60;c.pool.context_capacity=24;
    c.pool.scratch_bytes=2048;
    rig_open(&g,&c);
    unsigned threads=atomic_load(&rig_threads_created);
    memset(items,0,sizeof(items));
    for(int i=0;i<RIG_CONTEXTS;i++)atomic_store(&stream_cursor[i],0);
    atomic_store(&stop,0);atomic_store(&producers_left,PRODUCERS);
    pthread_t p[PRODUCERS],m,f;producer_arg a[PRODUCERS];
    uint64_t ms=seed*31+1,fs=seed*17+3;
    for(uint32_t i=0;i<PRODUCERS;i++) {
        a[i]=(producer_arg){i,seed*1000003u+i+1};
        CHECK(pthread_create(&p[i],NULL,producer,&a[i])==0);
    }
    CHECK(pthread_create(&m,NULL,meddler,&ms)==0 && pthread_create(&f,NULL,governor,&fs)==0);
    for(int i=0;i<PRODUCERS;i++)CHECK(pthread_join(p[i],NULL)==0);
    /* Even rounds drain under flapping entitlement; odd ones cancel what is
       left while execution is prohibited. */
    int cancelling=(int)(seed%2);
    if(!cancelling)CHECK(aios_pool_wait_idle(g.pool,AIOS_WAIT_FOREVER)==AIOS_OK);
    atomic_store(&stop,1);
    CHECK(pthread_join(m,NULL)==0 && pthread_join(f,NULL)==0);
    rig_capacity(&g,0);
    int rc=aios_pool_close(g.pool,cancelling?AIOS_POOL_CANCEL:AIOS_POOL_DRAIN);
    CHECK(rc==AIOS_OK || rc==AIOS_BUSY);
    CHECK(aios_pool_wait_idle(g.pool,AIOS_WAIT_FOREVER)==AIOS_OK);
    aios_pool_stats s=rig_stats(&g);
    uint64_t outcome[3]={0},runs=0;
    for(int i=0;i<PRODUCERS;i++)for(int k=0;k<TASKS;k++) {
        const item *t=&items[i][k];
        int o=atomic_load(&t->outcome);
        MUST(atomic_load(&t->dones)==1 && o>=0 && o<=2);
        outcome[o]++;runs+=atomic_load(&t->runs);
    }
    CHECK(s.accepted==PRODUCERS*TASKS && s.unfinished==0 && s.runs==runs);
    CHECK(s.completed==outcome[0] && s.failed==outcome[1] && s.cancelled==outcome[2]);
    CHECK(s.peak_running<=LANES && s.peak_unfinished<=260 && s.contract_violations==0);
    CHECK(atomic_load(&rig_threads_created)==threads);     /* none per task */
    aios_counters n;CHECK(aios_authority_snapshot(g.authority,NULL,&n,NULL)==AIOS_OK);
    CHECK(n.acquisitions==s.runs+s.scratch_failures && n.operations==s.operations);
    total_accepted+=s.accepted;total_completed+=s.completed;total_cancelled+=s.cancelled;
    total_failed+=s.failed;total_deferrals+=s.deferrals;total_yields+=s.yields;total_runs+=s.runs;
    total_scratch+=s.scratch_created;total_refused+=s.refused;
    if(s.peak_unfinished>peak_unfinished)peak_unfinished=s.peak_unfinished;
    if(s.peak_ready>peak_ready)peak_ready=s.peak_ready;
    if(s.peak_running>peak_running)peak_running=s.peak_running;
    rig_shut(&g);
}
int main(void) {
    const char *soak=getenv("AIOS_STRESS_ROUNDS");
    uint64_t rounds=soak?strtoull(soak,NULL,10):0;
    if(!rounds)rounds=ROUNDS;
    for(uint64_t i=0;i<rounds;i++)round_trip(2026+i);
    CHECK(total_accepted==rounds*PRODUCERS*TASKS);
    CHECK(total_completed+total_failed+total_cancelled==total_accepted);
    CHECK(total_cancelled && total_deferrals && total_yields && atomic_load(&transitions)>10);
    printf("CONCURRENCY_ARM=runtime_lifecycle RESULT=PASS contexts=%d submitted=%" PRIu64
           " accepted=%" PRIu64 " refused=%" PRIu64 " completed=%" PRIu64 " failed=%" PRIu64
           " cancelled=%" PRIu64 " deferrals=%" PRIu64 " yields=%" PRIu64 " runs=%" PRIu64
           " max_active_lanes=%u max_queue=%" PRIu64 " max_unfinished=%" PRIu64
           " duplicate_completions=0 capacity_changes=%u expiries=%u context_retirements=%u"
           " cancel_ok=%u cancel_busy=%u scratch_allocations=%" PRIu64 " workers_created=%u workers_joined=%u\n",
           PRODUCERS*PER_PRODUCER,total_accepted+total_refused,total_accepted,total_refused,
           total_completed,total_failed,total_cancelled,total_deferrals,total_yields,total_runs,
           peak_running,peak_ready,peak_unfinished,atomic_load(&transitions),atomic_load(&expiries),
           atomic_load(&retirements),atomic_load(&cancel_ok),atomic_load(&cancel_busy),total_scratch,
           atomic_load(&rig_threads_created),atomic_load(&rig_threads_joined));
    SUITE_END("pool_stress");
    return 0;
}
