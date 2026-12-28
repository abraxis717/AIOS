/* Many lives in one table: a seeded walk through every state against what must hold after
   each step, and then the same from several threads at once with capacity that comes and
   goes. Counts transitions; nothing here is a process. */
#include "support/aios_test.h"
#include "support/workload_rig.h"
#include <pthread.h>
#include <sched.h>
#include <string.h>

static workloads_rig w;
static uint32_t dice(uint64_t *seed,uint32_t n) {
    *seed^=*seed<<13;*seed^=*seed>>7;*seed^=*seed<<17;
    return (uint32_t)(*seed%n);
}
static script roll(uint64_t *seed) {
    script s;memset(&s,0,sizeof(s));
    if(!dice(seed,12)){s.start=dice(seed,2)?AIOS_NOMEM:AIOS_LOST;s.leaves_something=(int)dice(seed,2);}
    s.slow_start=dice(seed,3);
    if(!dice(seed,3))s.exit_after=dice(seed,12)+1;
    s.code=dice(seed,4)?0:7;
    s.ignores_input=!dice(seed,5);s.ignores_stop=!dice(seed,5);
    s.dies_slowly=dice(seed,3);s.clears_slowly=dice(seed,3);
    s.echo=dice(seed,3)!=0;
    s.known=AIOS_WORKLOAD_KNOWS_CURRENT;s.current=dice(seed,3*(uint32_t)MIB);
    return s;
}
static aios_workload_spec spec(uint64_t *seed) {
    aios_workload_spec s=rig_spec();
    s.reserve_bytes=MIB+dice(seed,4)*MIB;s.links=2;s.link[1]=s.link[0];
    s.ready=dice(seed,4)?AIOS_READY_AT_ONCE:AIOS_READY_DECLARED;s.ready_ns=1000000;
    s.stop=1+dice(seed,3);
    return s;
}
static void open_rig(uint32_t lanes,uint32_t capacity) {
    workloads_rig_config c;memset(&c,0,sizeof(c));
    c.base.lanes=lanes;c.base.pool.queue_capacity=4;c.base.pool.deferrable_capacity=4;
    aios_workloads_defaults(&c.table);c.table.capacity=capacity;c.table.output_bytes=256;c.table.measure_ns=0;
    rig_workloads_open(&w,&c);
    rig_sample(&w.g,lanes,2048*MIB,AIOS_PRESSURE_NORMAL);
}
/* One random call. What is right for the state it is in succeeds or says why not; what is
   not right changes nothing. */
static void poke(aios_workload *h,uint64_t *seed,int alone) {
    char b[600];uint32_t n;
    if(!h->table_id) {
        aios_workload_spec s=spec(seed);
        int rc=aios_workload_register(w.t,&s,h);
        MUST(rc==AIOS_OK || rc==AIOS_BUSY);
        return;
    }
    int rc;aios_workload_snapshot q;
    MUST(aios_workload_get_snapshot(w.t,*h,&q)==AIOS_OK);
    switch(dice(seed,12)) {
    case 0:case 1:
        rc=aios_workload_admit(w.t,*h);
        MUST(rc==AIOS_OK || rc==AIOS_REFUSED || rc==AIOS_BUSY || (rc==AIOS_INVALID && q.state!=AIOS_WORKLOAD_REGISTERED));break;
    case 2:case 3:{
        script s=roll(seed);
        rc=aios_workload_start(w.t,*h,&s);
        MUST(rc==AIOS_OK || rc==AIOS_REFUSED || rc==AIOS_NOMEM || rc==AIOS_LOST || rc==AIOS_BUSY || (rc==AIOS_INVALID && q.state!=AIOS_WORKLOAD_ADMITTED));break;}
    case 4:rc=aios_workload_declare_ready(w.t,*h);MUST(rc==AIOS_OK || rc==AIOS_INVALID);break;
    case 5:
        rc=aios_workload_send(w.t,*h,dice(seed,2),b,dice(seed,512)+1,dice(seed,2)?dice(seed,100000)+1:0);
        MUST(rc==AIOS_OK || rc==AIOS_REFUSED || rc==AIOS_BUSY || rc==AIOS_LOST || rc==AIOS_INVALID);break;
    case 6:
        rc=aios_workload_receive(w.t,*h,dice(seed,2),b,sizeof(b),&n);
        MUST(rc==AIOS_OK || rc==AIOS_EXPIRED || rc==AIOS_BUSY || rc==AIOS_LOST || rc==AIOS_INVALID);break;
    case 7:rc=aios_workload_drain(w.t,*h,dice(seed,100000),(int)dice(seed,2));MUST(rc==AIOS_OK || rc==AIOS_INVALID);break;
    case 8:if(!dice(seed,3)){rc=aios_workload_terminate(w.t,*h);MUST(rc==AIOS_OK || rc==AIOS_INVALID);}break;
    case 9:rc=aios_workload_freeze(w.t,*h,(int)dice(seed,2));MUST(rc==AIOS_OK || rc==AIOS_INVALID || rc==AIOS_BUSY);break;
    case 10:rc=aios_workload_step(w.t,*h,NULL);MUST(rc==AIOS_OK || (rc==AIOS_BUSY && !alone));break;
    default:
        rc=aios_workload_retire(w.t,*h);
        MUST(rc==AIOS_OK || rc==AIOS_BUSY);
        if(rc==AIOS_OK){aios_workload old=*h;MUST(aios_workload_retire(w.t,old)==AIOS_STALE);memset(h,0,sizeof(*h));}
    }
}
static void finish(aios_workload *h) {
    aios_workload_snapshot q;
    if(!h->table_id)return;
    (void)aios_workload_terminate(w.t,*h);
    /* Of real time: another thread may be at it, and not have a processor at the moment. */
    for(uint64_t limit=rig_real_ns()+UINT64_C(20000000000);rig_real_ns()<limit;) {
        int rc=aios_workload_retire(w.t,*h);
        if(rc==AIOS_OK){memset(h,0,sizeof(*h));return;}
        MUST(rc==AIOS_BUSY);
        atomic_fetch_add(&rig_clock,60000000);
        if(aios_workload_step(w.t,*h,NULL)==AIOS_BUSY)rig_nap();
    }
    MUST(aios_workload_get_snapshot(w.t,*h,&q)==AIOS_OK);
    fprintf(stderr,"stuck in state %u\n",q.state);MUST(0);
}
static void capacity(uint64_t *seed,uint32_t lanes) {
    uint32_t n=0;
    MUST(aios_registry_count(w.g.registry,&n)==AIOS_OK);
    if(!dice(seed,4))rig_sample(&w.g,lanes,2048*MIB,AIOS_PRESSURE_CRITICAL);
    else rig_sample(&w.g,dice(seed,lanes+1),dice(seed,8)?2048*MIB:100*MIB,AIOS_PRESSURE_NORMAL);
}
static void test_walk(void) {
    open_rig(4,16);
    uint64_t seed=99;
    aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
    static aios_workload h[20];                    /* more than there are places */
    uint64_t rounds=0;
    while(rig_table(&w).transitions<150000) {
        for(int i=0;i<64;i++)poke(&h[dice(&seed,20)],&seed,1);
        MUST(aios_workloads_step(w.t,NULL)==AIOS_OK);
        atomic_fetch_add(&rig_clock,dice(&seed,200000));
        capacity(&seed,4);
        /* rig_table compares the table with the ledger, one workload after the other. */
        aios_ledger_class now=rig_class(&w.g,AIOS_MEMORY_ALL);
        aios_workloads_stats s=rig_table(&w);
        MUST(now.reserved+now.committed==before.reserved+before.committed+s.reserved_bytes);
        MUST(now.committed==before.committed+s.drawn_bytes && s.registered<=16 && atomic_load(&w.alive)<=16);
        rounds++;
    }
    for(int i=0;i<20;i++)finish(&h[i]);
    aios_workloads_stats s=rig_table(&w);
    aios_ledger_class now=rig_class(&w.g,AIOS_MEMORY_ALL);
    CHECK(!s.registered && !s.active && !s.reserved_bytes && !s.drawn_bytes && s.requests==s.answers+s.abandoned);
    CHECK(now.reserved==before.reserved && now.committed==before.committed && s.starts==s.ended+s.failed);
    printf("walk: transitions=%" PRIu64 " starts=%" PRIu64 " ended=%" PRIu64 " failed=%" PRIu64 " answers=%" PRIu64 " abandoned=%" PRIu64
           " not_admitted=%" PRIu64 " not_dispatched=%" PRIu64 " wrong_calls=%" PRIu64 " rounds=%" PRIu64 "\n",
           s.transitions,s.starts,s.ended,s.failed,s.answers,s.abandoned,s.refusals,s.dispatch_refusals,s.invalid_transitions,rounds);
    (void)fflush(stdout);
    CHECK(s.transitions>=150000 && s.invalid_transitions>1000 && s.answers>1000 && s.abandoned>500 && s.refusals>100 && s.dispatch_refusals>100);
    rig_workloads_shut(&w);
}
#define THREADS 4
#define EACH 6
#define ENOUGH 500
#define LOOKS 50
static atomic_uint_fast64_t steps,seen;
static atomic_int over;
static aios_workload shared[THREADS][EACH];        /* written by their owner only */
static pthread_mutex_t names=PTHREAD_MUTEX_INITIALIZER;
static void *owner(void *argument) {
    unsigned me=(unsigned)(uintptr_t)argument;
    uint64_t seed=1000+me;
    aios_workload mine[EACH];memset(mine,0,sizeof(mine));
    /* So many calls, and further until enough has come of them: how much does depends on whose
       turn it is. */
    const uint64_t limit=rig_real_ns()+UINT64_C(20000000000);
    aios_workloads_stats s;memset(&s,0,sizeof(s));
    for(int i=0;i<40000 || ((s.starts<ENOUGH || atomic_load(&seen)<LOOKS) && rig_real_ns()<limit);i++) {
        uint32_t k=dice(&seed,EACH);
        if(!(i%1024))MUST(aios_workloads_get_stats(w.t,&s)==AIOS_OK);
        poke(&mine[k],&seed,0);
        if(!(i%64)){pthread_mutex_lock(&names);memcpy(shared[me],mine,sizeof(mine));pthread_mutex_unlock(&names);}
    }
    for(int i=0;i<EACH;i++)finish(&mine[i]);
    return NULL;
}
/* Who calls again and again gives way now and then, holding nothing. The mutex of the table is
   not fair, and Memcheck runs one thread at a time: one that never stops holds the mutex nearly
   always when its turn ends, and the owners, whose real time is limited, get hardly any of their
   calls through. Now and then, so that it still does most of its turn. */
static void give_way(uint64_t pass){if(!(pass%16))(void)sched_yield();}
static void *stepping(void *argument) {
    uint64_t seed=(uintptr_t)argument,pass=0;
    while(!atomic_load(&over)) {
        MUST(aios_workloads_step(w.t,NULL)==AIOS_OK);
        atomic_fetch_add(&rig_clock,dice(&seed,100000));
        give_way(++pass);
    }
    atomic_fetch_add(&steps,pass);
    return NULL;
}
/* Names may be old here: they answer, or say so, and never belong to another. */
static void *looking(void *argument) {
    uint64_t seed=(uintptr_t)argument,pass=0;
    while(!atomic_load(&over)) {
        give_way(++pass);
        pthread_mutex_lock(&names);
        aios_workload h=shared[dice(&seed,THREADS)][dice(&seed,EACH)];
        pthread_mutex_unlock(&names);
        aios_workload_snapshot q;
        if(!h.table_id)continue;
        int rc=aios_workload_get_snapshot(w.t,h,&q);
        MUST(rc==AIOS_OK || rc==AIOS_STALE);
        if(rc==AIOS_OK) {
            atomic_fetch_add(&seen,1);
            MUST(q.id.generation==h.generation && q.state>=AIOS_WORKLOAD_REGISTERED && q.state<=AIOS_WORKLOAD_FAILED);
            MUST(q.drawn_bytes<=q.reserved_bytes && q.outstanding<=q.links && (q.state<=AIOS_WORKLOAD_RUNNING || q.state==AIOS_WORKLOAD_DRAINING || q.cause));
        }
        char b[64];uint32_t n;
        rc=aios_workload_output(w.t,h,0,b,sizeof(b),&n);MUST(rc==AIOS_OK || rc==AIOS_STALE);
        if(!dice(&seed,50))capacity(&seed,4);
    }
    MUST(atomic_load(&seen)>=LOOKS);
    return NULL;
}
static void test_threads(void) {
    open_rig(4,THREADS*EACH);
    aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
    pthread_t t[THREADS+3];
    for(unsigned i=0;i<THREADS;i++)MUST(pthread_create(&t[i],NULL,owner,(void*)(uintptr_t)i)==0);
    MUST(pthread_create(&t[THREADS],NULL,stepping,(void*)(uintptr_t)5)==0);
    MUST(pthread_create(&t[THREADS+1],NULL,stepping,(void*)(uintptr_t)6)==0);
    MUST(pthread_create(&t[THREADS+2],NULL,looking,(void*)(uintptr_t)7)==0);
    for(unsigned i=0;i<THREADS;i++)MUST(pthread_join(t[i],NULL)==0);
    atomic_store(&over,1);
    for(unsigned i=THREADS;i<THREADS+3;i++)MUST(pthread_join(t[i],NULL)==0);
    aios_workloads_stats s=rig_table(&w);
    aios_ledger_class now=rig_class(&w.g,AIOS_MEMORY_ALL);
    CHECK(!s.registered && !s.reserved_bytes && !s.drawn_bytes && s.requests==s.answers+s.abandoned && s.starts==s.ended+s.failed);
    CHECK(now.reserved==before.reserved && now.committed==before.committed);
    printf("threads: starts=%" PRIu64 " transitions=%" PRIu64 " steps=%" PRIu64 " looks=%" PRIu64 "\n",s.starts,s.transitions,
           (uint64_t)atomic_load(&steps),(uint64_t)atomic_load(&seen));(void)fflush(stdout);
    CHECK(atomic_load(&w.alive)==0);
    CHECK(s.starts>=ENOUGH);
    rig_workloads_shut(&w);
}
int main(void) {
    test_walk();test_threads();
    SUITE_END("workload_stress");
    return 0;
}
