/* Asynchronous requests under concurrency: producers, consumers, cancellers and
   resumers against changing capacity. Every accepted request must have exactly
   one completion, ordered ones in their order, with nothing left behind. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "aios/async.h"
#include <pthread.h>
#include <string.h>

#define PRODUCERS 4
#define PER_PRODUCER 4000
#define CONTEXTS 32            /* 8 per producer */
#define CAPACITY 96
#define RECENT 16

typedef struct {
    uint32_t context,flags;
    uint64_t sequence;         /* among the ordered requests of its context */
    uint32_t defers;
    int result;
    atomic_uint runs,ended;    /* completions seen: must end at 1 */
} item;
static item items[PRODUCERS][PER_PRODUCER];
static rig g;static aios_async *s;
static atomic_uint accepted,taken,producing,consuming,refused_full;
static atomic_uint_fast64_t issued[CONTEXTS];
static atomic_uint by_outcome[3],successful_cancels,resumed;
static atomic_uint running[CONTEXTS];          /* ordered requests of the context */
/* The latest request in every place, so interference reaches every pending one. */
static pthread_mutex_t recent_lock=PTHREAD_MUTEX_INITIALIZER;
static aios_request recent[CAPACITY];

static uint32_t roll(uint64_t *x){*x^=*x<<13;*x^=*x>>7;*x^=*x<<17;return (uint32_t)(*x>>32);}
static int work(void *user,aios_lane_view *v) {
    item *x=user;
    unsigned n=atomic_fetch_add(&x->runs,1);
    if(x->flags&AIOS_TASK_ORDERED)MUST(atomic_fetch_add(&running[x->context],1)==0);
    for(volatile int i=0;i<200;i++){}
    v->operations=1;
    if(x->flags&AIOS_TASK_ORDERED)atomic_fetch_sub(&running[x->context],1);
    if(n<x->defers)return x->flags&AIOS_TASK_DEFERRABLE?AIOS_TASK_DEFER:AIOS_TASK_YIELD;
    return x->result;
}
static void *produce(void *argument) {
    uint32_t p=(uint32_t)(uintptr_t)argument;
    uint64_t seed=p*7919+1;
    aios_request mine[RECENT];memset(mine,0,sizeof(mine));
    for(uint32_t i=0;i<PER_PRODUCER;) {
        /* One producer per context, so the order of submission is known. */
        uint32_t n=roll(&seed)%8==0?1+roll(&seed)%4:1;
        if(n>PER_PRODUCER-i)n=PER_PRODUCER-i;
        aios_request_spec q[4];memset(q,0,sizeof(q));
        for(uint32_t k=0;k<n;k++) {
            item *x=&items[p][i+k];
            x->context=p*(CONTEXTS/PRODUCERS)+roll(&seed)%(CONTEXTS/PRODUCERS);
            x->flags=(roll(&seed)%2?AIOS_TASK_ORDERED:0)|(roll(&seed)%8==0?AIOS_TASK_DEFERRABLE:0);
            x->defers=roll(&seed)%8==0?roll(&seed)%3:0;
            x->result=roll(&seed)%16==0?-5:0;
            if(x->flags&AIOS_TASK_ORDERED)x->sequence=atomic_fetch_add(&issued[x->context],1)+1;
            q[k].context=g.context[x->context];q[k].run=work;q[k].user=x;q[k].width=1;
            q[k].flags=x->flags;
            if(n==1 && mine[0].serial && roll(&seed)%8==0) {
                q[k].after_count=1+roll(&seed)%AIOS_REQUEST_AFTER;
                for(uint32_t d=0;d<q[k].after_count;d++) {
                    q[k].after[d]=mine[roll(&seed)%RECENT];
                    if(!q[k].after[d].serial)q[k].after[d]=mine[0];
                }
            }
        }
        aios_request r[4];
        int rc;
        while((rc=n==1?aios_async_submit(s,q,r):aios_async_submit_group(s,q,n,r))==AIOS_BUSY) {
            atomic_fetch_add(&refused_full,n);
            rig_nap();
        }
        MUST(rc==AIOS_OK);
        atomic_fetch_add(&accepted,n);
        MUST(pthread_mutex_lock(&recent_lock)==0);
        for(uint32_t k=0;k<n;k++)
            if(r[k].serial>recent[r[k].slot].serial)recent[r[k].slot]=r[k];
        MUST(pthread_mutex_unlock(&recent_lock)==0);
        mine[0]=r[0];
        for(uint32_t k=0;k<n;k++)mine[roll(&seed)%RECENT]=r[k];
        i+=n;
    }
    atomic_fetch_sub(&producing,1);
    return NULL;
}
static void seen(const aios_completion *c) {
    item *x=c->user;
    MUST(atomic_fetch_add(&x->ended,1)==0);
    MUST(c->outcome<3);
    MUST(c->context.slot==g.context[x->context].slot);
    if(c->outcome==AIOS_TASK_COMPLETED)MUST(c->code==0 && x->runs>x->defers && !x->result);
    if(c->outcome==AIOS_TASK_FAILED)MUST(c->code==-5 && x->result==-5);
    atomic_fetch_add(&by_outcome[c->outcome],1);
    atomic_fetch_add(&taken,1);
}
/* A slow and a fast consumer. The order is checked with takes made one at a time. */
static pthread_mutex_t take_lock=PTHREAD_MUTEX_INITIALIZER;
static uint64_t delivered[CONTEXTS];
static void *consume(void *argument) {
    int slow=argument!=NULL;
    aios_completion c[8];uint32_t n;
    for(;;) {
        MUST(pthread_mutex_lock(&take_lock)==0);
        int rc=aios_async_take(s,c,slow?1:8,2000000,&n);
        for(uint32_t i=0;i<n;i++) {
            item *x=c[i].user;
            if(!(x->flags&AIOS_TASK_ORDERED) || c[i].outcome==AIOS_TASK_CANCELLED)continue;
            MUST(x->sequence>delivered[x->context]);
            delivered[x->context]=x->sequence;
        }
        MUST(pthread_mutex_unlock(&take_lock)==0);
        for(uint32_t i=0;i<n;i++)seen(&c[i]);
        if(rc==AIOS_REFUSED)break;
        MUST(rc==AIOS_OK || rc==AIOS_BUSY);
        if(slow)rig_nap();
    }
    atomic_fetch_sub(&consuming,1);
    return NULL;
}
static atomic_uint direct,direct_refused;
static int touch(void *user,aios_lane_view *v){MUST(v->scratch!=NULL);*(char*)v->scratch=1;atomic_fetch_add((atomic_uint*)user,1);return AIOS_TASK_DONE;}
static void *interfere(void *argument) {
    uint64_t seed=(uint64_t)(uintptr_t)argument*104729+3;
    while(atomic_load(&consuming)) {
        MUST(pthread_mutex_lock(&recent_lock)==0);
        aios_request q=recent[roll(&seed)%CAPACITY];
        MUST(pthread_mutex_unlock(&recent_lock)==0);
        if(!q.serial){rig_nap();continue;}
        int rc;
        if(roll(&seed)%16==0) {
            rc=aios_async_cancel(s,q);
            if(rc==AIOS_OK)atomic_fetch_add(&successful_cancels,1);
            else MUST(rc==AIOS_BUSY || rc==AIOS_STALE || rc==AIOS_REFUSED);
        } else {
            rc=aios_async_resume(s,q);
            if(rc==AIOS_OK)atomic_fetch_add(&resumed,1);
            else MUST(rc==AIOS_STALE || rc==AIOS_REFUSED || rc==AIOS_INVALID || rc==AIOS_BUSY);
        }
        if(roll(&seed)%8==0) {                 /* work of its own, for the same lanes */
            aios_task t=rig_task(&g,roll(&seed)%CONTEXTS,touch,&direct);int code;
            rc=aios_pool_execute(g.pool,&t,&code);
            if(rc==AIOS_OK)MUST(!code);
            else {MUST(rc==AIOS_BUSY || rc==AIOS_REFUSED || rc==AIOS_NOMEM || rc==AIOS_STALE);atomic_fetch_add(&direct_refused,1);}
            rig_nap();
        }
    }
    return NULL;
}
static void churn(void) {
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=4;c.contexts=CONTEXTS;
    c.pool.queue_capacity=64;c.pool.deferrable_capacity=32;c.pool.scratch_bytes=1024;
    rig_open(&g,&c);rig_capacity(&g,4);
    aios_async_config a;memset(&a,0,sizeof(a));a.capacity=CAPACITY;
    CHECK(aios_async_create(&g.ops,&a,g.pool,&s)==AIOS_OK);
    CHECK(aios_pool_set_spin(g.pool,5000)==AIOS_OK && aios_async_set_spin(s,5000)==AIOS_OK);
    CHECK(aios_pool_set_lock(g.pool,aios_posix_lock_briefly)==AIOS_OK);
    pthread_t producer[PRODUCERS],consumer[2],other[2];
    atomic_store(&producing,PRODUCERS);atomic_store(&consuming,2);
    for(uintptr_t i=0;i<2;i++)MUST(pthread_create(&consumer[i],NULL,consume,(void*)i)==0);
    for(uintptr_t i=0;i<2;i++)MUST(pthread_create(&other[i],NULL,interfere,(void*)i)==0);
    for(uintptr_t i=0;i<PRODUCERS;i++)MUST(pthread_create(&producer[i],NULL,produce,(void*)i)==0);
    /* Capacity moves the whole time: zero, partial, full, and grants that expire. */
    uint32_t step=0,zeroes=0;
    while(atomic_load(&producing)) {
        uint32_t n=(uint32_t[]){4,1,0,3,2,0,4}[step++%7];
        rig_capacity(&g,n);zeroes+=!n;
        if(step%11==0)atomic_fetch_add(&rig_clock,g.validity+1);      /* expires */
        for(int i=0;i<5;i++)rig_nap();
    }
    for(int i=0;i<PRODUCERS;i++)MUST(pthread_join(producer[i],NULL)==0);
    rig_capacity(&g,4);
    int rc=aios_async_close(s,AIOS_POOL_DRAIN);
    CHECK(rc==AIOS_OK || rc==AIOS_BUSY);
    /* What still waits for a resume is cancelled; everything else has run. */
    for(int i=0;i<200;i++)rig_nap();
    rc=aios_async_close(s,AIOS_POOL_CANCEL);
    CHECK(rc==AIOS_OK || rc==AIOS_BUSY);
    for(int i=0;i<2;i++)MUST(pthread_join(consumer[i],NULL)==0);
    for(int i=0;i<2;i++)MUST(pthread_join(other[i],NULL)==0);
    aios_async_stats t;
    CHECK(aios_async_get_stats(s,&t)==AIOS_OK);
    CHECK(accepted==PRODUCERS*PER_PRODUCER && taken==accepted && t.accepted==accepted && t.taken==accepted);
    CHECK(t.completed==by_outcome[0] && t.failed==by_outcome[1] && t.cancelled==by_outcome[2]);
    CHECK(t.refused==refused_full && !t.duplicates && !t.pending && !t.ready && !t.waiting);
    CHECK(t.peak_pending<=CAPACITY && t.peak_ready<=CAPACITY && t.cancelled>=successful_cancels);
    for(uint32_t p=0;p<PRODUCERS;p++)for(uint32_t i=0;i<PER_PRODUCER;i++)MUST(items[p][i].ended==1);
    CHECK(zeroes>0);
    aios_pool_stats u=rig_stats(&g);
    CHECK(u.accepted==accepted && u.unfinished==0 && u.peak_running<=4 && !u.contract_violations);
    aios_pool_direct_stats d;
    CHECK(aios_pool_get_direct_stats(g.pool,&d)==AIOS_OK);
    CHECK(d.executed==direct && d.refused==direct_refused && !d.failed && direct>0);
    aios_lane_status lanes;
    CHECK(aios_authority_lanes(g.authority,&lanes)==AIOS_OK && lanes.peak<=4);
    CHECK(aios_async_destroy(s)==AIOS_OK);
    printf("COUNTERS async_churn accepted=%u completed=%" PRIu64 " failed=%" PRIu64 " cancelled=%" PRIu64
           " refused=%" PRIu64 " resumed=%u peak_pending=%u peak_ready=%u zeroes=%u runs=%" PRIu64 "\n",
           (unsigned)accepted,t.completed,t.failed,t.cancelled,t.refused,(unsigned)resumed,
           t.peak_pending,t.peak_ready,zeroes,u.runs);
    rig_finish(&g);rig_shut(&g);
}

/* Shutdown with everything outstanding, over and over. */
static atomic_uint finished;
static int brief(void *user,aios_lane_view *v){(void)user;v->operations=1;atomic_fetch_add(&finished,1);return AIOS_TASK_DONE;}
static void *closer(void *user){int rc=aios_async_close(user,AIOS_POOL_CANCEL);MUST(rc==AIOS_OK || rc==AIOS_BUSY);return NULL;}
static void shutdowns(void) {
    for(int round=0;round<60;round++) {
        rig_config c;memset(&c,0,sizeof(c));
        c.lanes=2;c.contexts=4;c.pool.queue_capacity=64;c.pool.deferrable_capacity=64;
        rig_open(&g,&c);rig_capacity(&g,round%3?2:0);
        aios_async_config a;memset(&a,0,sizeof(a));a.capacity=64;
        MUST(aios_async_create(&g.ops,&a,g.pool,&s)==AIOS_OK);
        MUST(aios_async_set_spin(s,round%2?100000:0)==AIOS_OK);
        atomic_store(&finished,0);
        aios_request r[48];
        for(uint32_t i=0;i<48;i++) {
            aios_request_spec q;memset(&q,0,sizeof(q));
            q.context=g.context[i%4];q.run=brief;q.width=1;q.flags=i%3?AIOS_TASK_ORDERED:0;
            if(i%5==4){q.after_count=1;q.after[0]=r[i-3];}
            MUST(aios_async_submit(s,&q,&r[i])==AIOS_OK);
        }
        pthread_t t[2];
        for(int i=0;i<2;i++)MUST(pthread_create(&t[i],NULL,closer,s)==0);
        uint32_t got=0,cancelled=0,n;aios_completion x[16];
        while(aios_async_take(s,x,16,AIOS_WAIT_FOREVER,&n)==AIOS_OK)
            for(uint32_t i=0;i<n;i++){got++;cancelled+=x[i].outcome==AIOS_TASK_CANCELLED;}
        for(int i=0;i<2;i++)MUST(pthread_join(t[i],NULL)==0);
        MUST(got==48 && cancelled+finished==48);
        MUST(aios_async_destroy(s)==AIOS_OK);
        rig_finish(&g);rig_shut(&g);
    }
    CHECK(rig_threads_created==rig_threads_joined);
}
int main(void) {
    churn();
    shutdowns();
    SUITE_END("async_stress");
    return 0;
}
