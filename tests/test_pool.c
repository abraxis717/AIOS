/* Worker pool semantics, one behaviour at a time. Callbacks block on gates, so
   the state each check looks at is forced rather than hoped for. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include <pthread.h>
#include <string.h>

typedef struct {
    atomic_uint entered,left,done;      /* runs begun, runs ended, completions */
    atomic_uint open;                   /* runs allowed to leave */
    atomic_int outcome,code;
    int result;                         /* what run returns */
    uint32_t operations;
    uint32_t lane,width;atomic_uint attempt;
    uint64_t lane_generation,ticket_serial;
    void *scratch;size_t scratch_bytes;
    atomic_uint saw_cancel;
} job;
#define LEAVE_ALL 1000000u
static void job_init(job *j,unsigned open) {
    memset(j,0,sizeof(*j));atomic_store(&j->open,open);atomic_store(&j->outcome,-1);
}
static int job_run(void *user,aios_lane_view *v) {
    job *j=user;
    j->lane=v->lane;j->width=v->width;j->lane_generation=v->lane_generation;
    j->ticket_serial=v->ticket_serial;j->scratch=v->scratch;j->scratch_bytes=v->scratch_bytes;
    if(v->scratch)memset(v->scratch,0xA5,v->scratch_bytes);
    v->operations=j->operations;
    atomic_store(&j->attempt,v->attempt);
    unsigned turn=atomic_fetch_add(&j->entered,1);
    AWAIT(atomic_load(&j->open)>turn);
    if(aios_lane_cancel_requested(v))atomic_fetch_add(&j->saw_cancel,1);
    int result=j->result;
    atomic_fetch_add(&j->left,1);
    return result;
}
static void job_done(void *user,aios_task_id id,aios_task_outcome outcome,int code) {
    job *j=user;
    MUST(id.serial);
    atomic_store(&j->outcome,(int)outcome);atomic_store(&j->code,code);
    MUST(atomic_fetch_add(&j->done,1)==0);         /* exactly once */
}
static aios_task_id submit(rig *g,uint32_t context,job *j,uint32_t flags) {
    aios_task t=rig_task(g,context,job_run,j);
    t.done=job_done;t.flags=flags;t.width=4;
    aios_task_id id;
    CHECK(aios_pool_submit(g->pool,&t,&id)==AIOS_OK && id.serial);
    return id;
}
static int state(rig *g,aios_task_id id) {
    aios_task_state s=(aios_task_state)0;
    int rc=aios_pool_task_state(g->pool,id,&s);
    return rc==AIOS_OK?(int)s:rc;
}
static void idle(rig *g){CHECK(aios_pool_wait_idle(g->pool,AIOS_WAIT_FOREVER)==AIOS_OK);}
static rig_config config(uint32_t lanes,uint32_t contexts) {
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=lanes;c.contexts=contexts;
    c.pool.queue_capacity=64;c.pool.deferrable_capacity=16;c.pool.scratch_bytes=4096;
    return c;
}
static atomic_uint touched[RIG_CONTEXTS];
static int touch(void *user,aios_lane_view *v){(void)v;atomic_fetch_add((atomic_uint*)user,1);return AIOS_TASK_DONE;}
static void finish(rig *g) {
    CHECK(aios_pool_close(g->pool,AIOS_POOL_DRAIN)==AIOS_OK);
    rig_shut(g);
}
static uint32_t executing(rig *g) {
    uint32_t n=99;CHECK(aios_authority_snapshot(g->authority,NULL,NULL,&n)==AIOS_OK);return n;
}
static uint64_t scratch_bytes(rig *g) {
    aios_ledger_usage u;CHECK(aios_ledger_get_usage(g->ledger,&u)==AIOS_OK);
    return u.committed[AIOS_MEMORY_LANE_SCRATCH]+u.reserved[AIOS_MEMORY_LANE_SCRATCH];
}

static void test_arguments(void) {
    rig g;rig_config c=config(2,1);
    rig_open_base(&g,&c);
    aios_pool_config p=c.pool;p.workers=2;
    aios_pool *q=(aios_pool*)1;
#define BAD(change) do { aios_pool_config b=p;change;q=(aios_pool*)1; \
        CHECK(aios_pool_create(&g.ops,&b,g.authority,&q)==AIOS_INVALID && q==NULL); } while(0)
    BAD(b.workers=0);BAD(b.workers=3);BAD(b.queue_capacity=0;b.deferrable_capacity=0);
    BAD(b.queue_capacity=UINT32_MAX);BAD(b.scratch_bytes=SIZE_MAX);
#undef BAD
    aios_thread_ops broken=g.ops;broken.cond_wait=NULL;
    CHECK(aios_pool_create(&broken,&p,g.authority,&q)==AIOS_INVALID);
    CHECK(aios_pool_create(&g.ops,NULL,g.authority,&q)==AIOS_INVALID);
    CHECK(aios_pool_create(&g.ops,&p,NULL,&q)==AIOS_INVALID);
    CHECK(aios_pool_create(&g.ops,&p,g.authority,NULL)==AIOS_INVALID);
    aios_authority *bare=NULL;                                   /* no registry */
    CHECK(aios_authority_create_lanes(&g.platform,2,&bare)==AIOS_OK);
    CHECK(aios_pool_create(&g.ops,&p,bare,&q)==AIOS_INVALID);
    CHECK(aios_authority_close(bare)==AIOS_OK);
    CHECK(aios_authority_destroy(bare)==AIOS_OK);
    CHECK(aios_posix_threads(NULL)==AIOS_INVALID);

    CHECK(aios_pool_create(&g.ops,&p,g.authority,&g.pool)==AIOS_OK);
    CHECK(aios_pool_create(&g.ops,&p,g.authority,&q)==AIOS_BUSY && q==NULL);
    job j;job_init(&j,LEAVE_ALL);
    aios_task t=rig_task(&g,0,job_run,&j);aios_task_id id;
    aios_task b=t;b.run=NULL;CHECK(aios_pool_submit(g.pool,&b,&id)==AIOS_INVALID);
    b=t;b.width=0;CHECK(aios_pool_submit(g.pool,&b,&id)==AIOS_INVALID);
    b=t;b.flags=4;CHECK(aios_pool_submit(g.pool,&b,&id)==AIOS_INVALID);
    b=t;b.context.generation++;CHECK(aios_pool_submit(g.pool,&b,&id)==AIOS_FOREIGN);
    b=t;b.context.registry_id++;CHECK(aios_pool_submit(g.pool,&b,&id)==AIOS_FOREIGN);
    CHECK(id.serial==0);
    /* Everything the pool depends on refuses to go first. */
    CHECK(aios_pool_destroy(g.pool)==AIOS_BUSY);                 /* not closed */
    CHECK(aios_ledger_destroy(g.ledger)==AIOS_BUSY);
    CHECK(aios_registry_destroy(g.registry)==AIOS_BUSY);
    CHECK(aios_authority_destroy(g.authority)==AIOS_BUSY);
    CHECK(rig_stats(&g).refused==2);
    finish(&g);
}
/* Many tasks, one worker: one thread and one scratch block serve them all. */
static void test_reuse(void) {
    unsigned before=atomic_load(&rig_threads_created);
    rig g;rig_config c=config(1,4);rig_open(&g,&c);
    rig_capacity(&g,1);
    static job j[2000];
    void *scratch=NULL;
    for(int i=0;i<2000;i++) {
        job_init(&j[i],LEAVE_ALL);j[i].operations=3;
        aios_task t=rig_task(&g,(uint32_t)i%4,job_run,&j[i]);
        t.done=job_done;t.width=4;
        aios_task_id id;int rc;
        while((rc=aios_pool_submit(g.pool,&t,&id))==AIOS_BUSY)rig_nap();
        MUST(rc==AIOS_OK);
    }
    idle(&g);
    for(int i=0;i<2000;i++) {
        CHECK(atomic_load(&j[i].entered)==1 && atomic_load(&j[i].done)==1);
        CHECK(atomic_load(&j[i].outcome)==AIOS_TASK_COMPLETED && j[i].lane==0 && j[i].width==4);
        if(!i)scratch=j[i].scratch;
        CHECK(j[i].scratch==scratch && j[i].scratch_bytes==4096 && (uintptr_t)scratch%16==0);
    }
    aios_pool_stats s=rig_stats(&g);
    CHECK(s.accepted==2000 && s.completed==2000 && s.runs==2000 && s.operations==6000);
    CHECK(s.scratch_created==1 && s.peak_running==1 && s.peak_unfinished<=64);
    CHECK(atomic_load(&rig_threads_created)-before==1);
    finish(&g);
}
/* 1 -> 2 -> 1 -> 0 -> 1 -> 2, with gated work observing each step. */
static void test_capacity(void) {
    rig g;rig_config c=config(2,8);rig_open(&g,&c);
    job j[8];
    for(int i=0;i<8;i++){job_init(&j[i],0);submit(&g,(uint32_t)i,&j[i],0);}
    aios_pool_stats s=rig_stats(&g);
    CHECK(s.ready==8 && s.running==0 && s.scratch_total==0);       /* prohibited */

    rig_capacity(&g,1);
    AWAIT(atomic_load(&j[0].entered));
    rig_nap();rig_nap();
    CHECK(executing(&g)==1 && !atomic_load(&j[1].entered));
    rig_capacity(&g,2);                                             /* 1 -> 2 */
    AWAIT(atomic_load(&j[1].entered));
    CHECK(executing(&g)==2 && j[0].lane!=j[1].lane && j[0].ticket_serial!=j[1].ticket_serial);
    CHECK(j[0].scratch!=j[1].scratch && scratch_bytes(&g)>=8192);
    rig_nap();CHECK(!atomic_load(&j[2].entered));

    rig_capacity(&g,1);                                 /* 2 -> 1, both running */
    atomic_store(&j[0].open,1);
    AWAIT(atomic_load(&j[0].done) && rig_stats(&g).running==1);
    rig_nap();rig_nap();
    CHECK(!atomic_load(&j[2].entered) && executing(&g)==1);  /* one still held */
    AWAIT(rig_stats(&g).scratch_total==1);              /* the excess is freed */
    atomic_store(&j[1].open,1);
    AWAIT(atomic_load(&j[2].entered));
    CHECK(executing(&g)==1 && !atomic_load(&j[3].entered));

    rig_capacity(&g,0);                                             /* 1 -> 0 */
    atomic_store(&j[2].open,1);                     /* outstanding work retires */
    AWAIT(atomic_load(&j[2].done) && rig_stats(&g).scratch_total==0);
    rig_wait_parked(&g);
    CHECK(executing(&g)==0 && scratch_bytes(&g)==0);
    s=rig_stats(&g);
    CHECK(s.ready==5 && s.completed==3 && !atomic_load(&j[3].entered)); /* conserved */
    uint32_t residents=0;
    CHECK(aios_registry_count(g.registry,&residents)==AIOS_OK && residents==8);

    rig_capacity(&g,1);AWAIT(atomic_load(&j[3].entered));       /* 0 -> 1 -> 2 */
    CHECK(!atomic_load(&j[4].entered));
    rig_capacity(&g,2);AWAIT(atomic_load(&j[4].entered));
    for(int i=3;i<8;i++)atomic_store(&j[i].open,1);
    idle(&g);
    for(int i=0;i<8;i++)CHECK(atomic_load(&j[i].entered)==1 && atomic_load(&j[i].done)==1);
    s=rig_stats(&g);
    CHECK(s.peak_running==2 && s.completed==8 && s.workers==2);
    finish(&g);
}
/* A worker with more to do stays on its lane, with a new ticket for each run; but
   once the pool is idle no ticket is outstanding. */
static void test_carried_lane(void) {
    rig g;rig_config c=config(2,2);rig_open(&g,&c);
    rig_capacity(&g,1);
    job j[6];
    for(int i=0;i<6;i++){job_init(&j[i],i?LEAVE_ALL:0);submit(&g,0,&j[i],0);}
    AWAIT(atomic_load(&j[0].entered));
    atomic_store(&j[0].open,1);
    idle(&g);
    CHECK(executing(&g)==0);
    for(int i=1;i<6;i++)
        CHECK(j[i].lane==j[0].lane && j[i].ticket_serial==j[i-1].ticket_serial+1 &&
              j[i].lane_generation==j[i-1].lane_generation+1);
    aios_counters k;
    CHECK(aios_authority_snapshot(g.authority,NULL,&k,NULL)==AIOS_OK && k.acquisitions==6 && k.retirements==6);
    rig_capacity(&g,2);
    for(int round=0;round<3000;round++) {
        for(uint32_t i=0;i<3;i++) {
            aios_task t=rig_task(&g,i&1,touch,&touched[0]);aios_task_id id;
            MUST(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
        }
        MUST(aios_pool_wait_idle(g.pool,AIOS_WAIT_FOREVER)==AIOS_OK);
        uint32_t n=99;
        MUST(aios_authority_snapshot(g.authority,NULL,NULL,&n)==AIOS_OK && n==0);
    }
    atomic_store(&touched[0],0);
    finish(&g);
}
/* The entitlement lapses with no new publication at all. */
static void test_expiry(void) {
    rig g;rig_config c=config(1,2);rig_open(&g,&c);
    g.validity=1000;
    aios_entitlement e=rig_capacity(&g,1);
    job j[2];job_init(&j[0],0);job_init(&j[1],LEAVE_ALL);
    submit(&g,0,&j[0],0);submit(&g,1,&j[1],0);
    AWAIT(atomic_load(&j[0].entered));
    atomic_store(&rig_clock,e.expires_ns);
    atomic_store(&j[0].open,1);
    AWAIT(atomic_load(&j[0].done) && rig_stats(&g).claims_refused==1);
    rig_wait_parked(&g);
    aios_pool_stats s=rig_stats(&g);
    CHECK(s.ready==1 && s.running==0 && s.scratch_total==0 && !atomic_load(&j[1].entered));
    CHECK(atomic_load(&j[0].outcome)==AIOS_TASK_COMPLETED && executing(&g)==0);
    rig_capacity(&g,1);
    idle(&g);
    CHECK(atomic_load(&j[1].done)==1);
    finish(&g);
}
/* The entitlement expires between a worker taking a task and asking for its
   lane: the task returns to its place, or ends if it was cancelled meanwhile. */
static void test_refused_claim(void) {
    for(int cancelled=0;cancelled<2;cancelled++) {
        rig g;rig_config c=config(1,1);rig_open(&g,&c);
        rig_wait_parked(&g);
        g.validity=1000;
        aios_entitlement e=rig_capacity(&g,1);
        job first,second;job_init(&first,0);job_init(&second,0);
        atomic_store(&rig_clock_gate,RIG_GATE_ARM);
        aios_task_id a=submit(&g,0,&first,0);
        AWAIT(atomic_load(&rig_clock_gate)==RIG_GATE_HELD);
        CHECK(state(&g,a)==AIOS_TASK_STATE_RUNNING);
        aios_task_id b=submit(&g,0,&second,0);
        if(cancelled)CHECK(aios_pool_cancel(g.pool,a)==AIOS_BUSY);
        atomic_store(&rig_clock,e.expires_ns);
        atomic_store(&rig_clock_gate,RIG_GATE_RELEASE);
        AWAIT(rig_stats(&g).claims_refused==1);
        rig_wait_parked(&g);
        CHECK(!atomic_load(&first.entered) && !atomic_load(&second.entered));
        CHECK(state(&g,b)==AIOS_TASK_STATE_READY);
        if(cancelled)CHECK(state(&g,a)==AIOS_STALE && atomic_load(&first.outcome)==AIOS_TASK_CANCELLED);
        else CHECK(state(&g,a)==AIOS_TASK_STATE_READY && rig_stats(&g).ready==2);
        rig_capacity(&g,1);
        if(!cancelled) {
            AWAIT(atomic_load(&first.entered));                /* still first */
            CHECK(!atomic_load(&second.entered));
            atomic_store(&first.open,1);
        }
        atomic_store(&second.open,1);
        idle(&g);
        CHECK(atomic_load(&first.done)==1 && atomic_load(&second.done)==1);
        finish(&g);
    }
}
/* One publication starts as many workers as it entitles. */
static void test_recovery_fans_out(void) {
    rig g;rig_config c=config(3,3);rig_open(&g,&c);
    job j[3];
    for(int i=0;i<3;i++){job_init(&j[i],0);submit(&g,(uint32_t)i,&j[i],0);}
    rig_wait_parked(&g);
    rig_capacity(&g,3);
    for(int i=0;i<3;i++)AWAIT(atomic_load(&j[i].entered));
    CHECK(executing(&g)==3);
    for(int i=0;i<3;i++)atomic_store(&j[i].open,1);
    idle(&g);finish(&g);
}
/* While execution is prohibited workers sleep: repeated revocations and new
   submissions wake nobody. */
static void test_prohibited_is_quiet(void) {
    rig g;rig_config c=config(2,4);rig_open(&g,&c);
    static job j[8];
    rig_wait_parked(&g);
    uint64_t wakeups=rig_stats(&g).wakeups;
    for(int i=0;i<8;i++){job_init(&j[i],LEAVE_ALL);submit(&g,(uint32_t)i%4,&j[i],0);}
    for(int i=0;i<500;i++)rig_capacity(&g,0);
    for(int i=0;i<200;i++)rig_nap();
    aios_pool_stats s=rig_stats(&g);
    /* A condition variable may wake on its own, so allow a few. */
    CHECK(s.wakeups-wakeups<=4 && s.claims_refused==0 && s.ready==8 && s.runs==0);
    rig_capacity(&g,2);idle(&g);
    /* An idle, permitted pool is quiet too. */
    rig_wait_parked(&g);
    wakeups=rig_stats(&g).wakeups;
    for(int i=0;i<500;i++)rig_capacity(&g,2);
    CHECK(rig_stats(&g).wakeups-wakeups<=4);
    CHECK(rig_stats(&g).scratch_total>=1);
    CHECK(aios_pool_trim(g.pool)==AIOS_OK && rig_stats(&g).scratch_total==0 && scratch_bytes(&g)==0);
    finish(&g);
}
static void test_backpressure(void) {
    rig g;rig_config c=config(1,3);
    c.pool.queue_capacity=4;c.pool.deferrable_capacity=2;c.pool.context_capacity=3;
    rig_open(&g,&c);
    static job j[16];
    for(int i=0;i<16;i++)job_init(&j[i],LEAVE_ALL);
    for(int i=0;i<3;i++)submit(&g,0,&j[i],0);
    aios_task t=rig_task(&g,0,job_run,&j[10]);t.done=job_done;aios_task_id id;
    CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_BUSY);          /* context full */
    t.context=g.context[1];
    submit(&g,1,&j[3],0);
    CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_BUSY && !id.serial);  /* queue full */
    /* Deferrable seats are separate: neither kind can starve the other. */
    submit(&g,2,&j[4],AIOS_TASK_DEFERRABLE);submit(&g,2,&j[5],AIOS_TASK_DEFERRABLE);
    t.context=g.context[2];t.flags=AIOS_TASK_DEFERRABLE;
    CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_BUSY);
    aios_pool_stats s=rig_stats(&g);
    CHECK(s.submitted==9 && s.accepted==6 && s.refused==3 && s.peak_unfinished==6);
    rig_capacity(&g,1);idle(&g);
    CHECK(atomic_load(&j[10].entered)==0 && atomic_load(&j[10].done)==0);
    CHECK(rig_stats(&g).completed==6);
    finish(&g);
}
/* A deferred context holds back its own ordered work and nothing else. */
static void test_independent_progress(void) {
    rig g;rig_config c=config(2,3);rig_open(&g,&c);
    rig_capacity(&g,2);
    job blocked,after,plain,other[20];
    job_init(&blocked,LEAVE_ALL);blocked.result=AIOS_TASK_DEFER;
    job_init(&after,LEAVE_ALL);job_init(&plain,LEAVE_ALL);
    aios_task_id b=submit(&g,0,&blocked,AIOS_TASK_ORDERED|AIOS_TASK_DEFERRABLE);
    aios_task_id a=submit(&g,0,&after,AIOS_TASK_ORDERED);
    AWAIT(state(&g,b)==AIOS_TASK_STATE_DEFERRED);
    CHECK(state(&g,a)==AIOS_TASK_STATE_HELD);
    submit(&g,0,&plain,0);                 /* same context, no ordering asked */
    for(int i=0;i<20;i++){job_init(&other[i],LEAVE_ALL);submit(&g,1+(uint32_t)i%2,&other[i],AIOS_TASK_ORDERED);}
    AWAIT(rig_stats(&g).completed==21);
    rig_wait_parked(&g);                      /* deferred work does not spin */
    aios_pool_stats s=rig_stats(&g);
    CHECK(s.deferred==1 && s.held==1 && s.unfinished==2 && s.deferrals==1);
    CHECK(atomic_load(&plain.done)==1 && !atomic_load(&after.entered));
    CHECK(atomic_load(&blocked.done)==0 && executing(&g)==0);
    /* Contraction and recovery keep a deferred task deferred. */
    rig_capacity(&g,0);rig_capacity(&g,2);
    CHECK(state(&g,b)==AIOS_TASK_STATE_DEFERRED && state(&g,a)==AIOS_TASK_STATE_HELD);
    blocked.result=AIOS_TASK_DONE;
    CHECK(aios_pool_resume(g.pool,b)==AIOS_OK);
    idle(&g);
    CHECK(atomic_load(&blocked.attempt)==2 && atomic_load(&blocked.done)==1);
    CHECK(atomic_load(&after.done)==1);
    CHECK(aios_pool_resume(g.pool,b)==AIOS_STALE);
    finish(&g);
}
/* A resume that arrives before the task has deferred is not lost. */
static void test_resume_race(void) {
    rig g;rig_config c=config(1,1);rig_open(&g,&c);
    rig_capacity(&g,1);
    job j,plain;job_init(&j,0);j.result=AIOS_TASK_DEFER;
    aios_task_id id=submit(&g,0,&j,AIOS_TASK_DEFERRABLE);
    AWAIT(atomic_load(&j.entered)==1);
    CHECK(aios_pool_resume(g.pool,id)==AIOS_OK && aios_pool_resume(g.pool,id)==AIOS_OK);
    atomic_store(&j.open,1);
    AWAIT(atomic_load(&j.entered)==2);                  /* ran again by itself */
    atomic_store(&j.open,2);
    AWAIT(state(&g,id)==AIOS_TASK_STATE_DEFERRED);      /* two resumes, one use */
    CHECK(rig_stats(&g).deferrals==2 && rig_stats(&g).resumes==2);
    CHECK(aios_pool_cancel(g.pool,id)==AIOS_OK);
    CHECK(atomic_load(&j.done)==1 && atomic_load(&j.outcome)==AIOS_TASK_CANCELLED);
    job_init(&plain,0);
    id=submit(&g,0,&plain,0);
    AWAIT(atomic_load(&plain.entered));
    CHECK(aios_pool_resume(g.pool,id)==AIOS_INVALID);           /* not deferrable */
    atomic_store(&plain.open,1);
    idle(&g);
    finish(&g);
}
static atomic_uint sequence;
typedef struct {uint32_t expected;atomic_uint *cursor,*inside;} link_t;
static int ordered_run(void *user,aios_lane_view *v) {
    link_t *l=user;(void)v;
    MUST(atomic_fetch_add(l->inside,1)==0);        /* one at a time per context */
    MUST(atomic_load(l->cursor)==l->expected);
    if(v->attempt==1 && l->expected%3==0){atomic_fetch_sub(l->inside,1);return AIOS_TASK_YIELD;}
    atomic_fetch_add(l->cursor,1);atomic_fetch_add(&sequence,1);
    atomic_fetch_sub(l->inside,1);
    return AIOS_TASK_DONE;
}
/* Submission order holds per context across lanes and yields. */
static void test_ordering(void) {
    rig g;rig_config c=config(3,4);rig_open(&g,&c);
    rig_capacity(&g,3);
    static link_t l[4][100];static atomic_uint cursor[4],inside[4];
    for(uint32_t i=0;i<100;i++)for(uint32_t k=0;k<4;k++) {
        l[k][i]=(link_t){i,&cursor[k],&inside[k]};
        aios_task t=rig_task(&g,k,ordered_run,&l[k][i]);t.flags=AIOS_TASK_ORDERED;
        aios_task_id id;int rc;
        while((rc=aios_pool_submit(g.pool,&t,&id))==AIOS_BUSY)rig_nap();
        MUST(rc==AIOS_OK);
    }
    idle(&g);
    for(int k=0;k<4;k++)CHECK(atomic_load(&cursor[k])==100);
    CHECK(rig_stats(&g).yields==4*34 && rig_stats(&g).runs==400+4*34);
    finish(&g);
}
static void test_cancel(void) {
    rig g;rig_config c=config(1,3);rig_open(&g,&c);
    job j[6];
    for(int i=0;i<6;i++)job_init(&j[i],0);
    /* Revoked: queued work can be cancelled, from the middle of a stream too. */
    aios_task_id a=submit(&g,0,&j[0],AIOS_TASK_ORDERED);
    aios_task_id b=submit(&g,0,&j[1],AIOS_TASK_ORDERED);
    aios_task_id d=submit(&g,0,&j[2],AIOS_TASK_ORDERED);
    CHECK(state(&g,a)==AIOS_TASK_STATE_READY && state(&g,b)==AIOS_TASK_STATE_HELD);
    CHECK(aios_pool_cancel(g.pool,b)==AIOS_OK && atomic_load(&j[1].outcome)==AIOS_TASK_CANCELLED);
    CHECK(aios_pool_cancel(g.pool,b)==AIOS_STALE && state(&g,b)==AIOS_STALE);
    CHECK(state(&g,d)==AIOS_TASK_STATE_HELD);
    CHECK(aios_pool_cancel(g.pool,a)==AIOS_OK && state(&g,d)==AIOS_TASK_STATE_READY);
    CHECK(rig_stats(&g).runs==0 && rig_stats(&g).cancelled==2);
    CHECK(aios_registry_retire(g.registry,g.context[0])==AIOS_BUSY);  /* d is queued */

    /* Running: asked to stop, finished at the callback's own boundary. */
    rig_capacity(&g,1);
    AWAIT(atomic_load(&j[2].entered));
    CHECK(state(&g,d)==AIOS_TASK_STATE_RUNNING && aios_pool_cancel(g.pool,d)==AIOS_BUSY);
    j[2].result=AIOS_TASK_YIELD;atomic_store(&j[2].open,1);
    CHECK(aios_pool_wait(g.pool,d,AIOS_WAIT_FOREVER)==AIOS_OK);
    CHECK(atomic_load(&j[2].saw_cancel)==1 && atomic_load(&j[2].outcome)==AIOS_TASK_CANCELLED);
    /* A callback that completes anyway has completed. */
    aios_task_id e=submit(&g,1,&j[3],0);
    AWAIT(atomic_load(&j[3].entered));
    CHECK(aios_pool_cancel(g.pool,e)==AIOS_BUSY && aios_pool_cancel(g.pool,e)==AIOS_BUSY);
    atomic_store(&j[3].open,1);
    idle(&g);
    CHECK(atomic_load(&j[3].outcome)==AIOS_TASK_COMPLETED);
    /* Foreign and altered identities. */
    aios_task_id bad=e;bad.pool_id++;CHECK(aios_pool_cancel(g.pool,bad)==AIOS_FOREIGN);
    bad=e;bad.serial+=100;CHECK(aios_pool_cancel(g.pool,bad)==AIOS_FOREIGN);
    bad=e;bad.slot=UINT32_MAX;CHECK(aios_pool_wait(g.pool,bad,0)==AIOS_FOREIGN);
    memset(&bad,0,sizeof(bad));CHECK(aios_pool_resume(g.pool,bad)==AIOS_FOREIGN);
    finish(&g);
}
static void test_contract_violations(void) {
    rig g;rig_config c=config(1,1);c.pool.scratch_bytes=0;rig_open(&g,&c);
    rig_capacity(&g,1);
    static const struct {int result;uint32_t operations;int outcome,code;} k[]={
        {AIOS_TASK_DONE,5,AIOS_TASK_COMPLETED,0},          /* over-reported, clamped */
        {AIOS_TASK_DEFER,0,AIOS_TASK_FAILED,AIOS_INVALID}, /* not deferrable */
        {77,0,AIOS_TASK_FAILED,AIOS_INVALID},
        {-42,2,AIOS_TASK_FAILED,-42}};                     /* an ordinary failure */
    for(int i=0;i<4;i++) {
        job j;job_init(&j,LEAVE_ALL);j.result=k[i].result;j.operations=k[i].operations;
        submit(&g,0,&j,0);idle(&g);
        CHECK(atomic_load(&j.done)==1 && atomic_load(&j.outcome)==k[i].outcome);
        CHECK(atomic_load(&j.code)==k[i].code && j.scratch==NULL && j.scratch_bytes==0);
    }
    aios_pool_stats s=rig_stats(&g);
    CHECK(s.contract_violations==3 && s.failed==3 && s.completed==1 && s.operations==6);
    aios_counters n;CHECK(aios_authority_snapshot(g.authority,NULL,&n,NULL)==AIOS_OK);
    CHECK(n.invalid_retirements==0 && n.operations==6);
    finish(&g);
}
/* A lane the application holds directly is not available to the pool, and
   giving it back wakes the pool. */
static void test_shared_authority(void) {
    rig g;rig_config c=config(1,1);rig_open(&g,&c);
    aios_entitlement e=rig_capacity(&g,1);
    aios_ticket t;job j;job_init(&j,LEAVE_ALL);
    CHECK(aios_authority_acquire(g.authority,atomic_load(&rig_clock),1,&t)==AIOS_OK && e.permitted);
    submit(&g,0,&j,0);
    AWAIT(rig_stats(&g).claims_refused==1);
    rig_wait_parked(&g);
    CHECK(!atomic_load(&j.entered));
    CHECK(aios_authority_retire(g.authority,&t,1)==AIOS_OK);
    idle(&g);
    CHECK(atomic_load(&j.done)==1 && rig_stats(&g).claims_refused==1);
    finish(&g);
}
/* With one of two lanes held outside, a second worker is refused; the pool's own
   next retirement must let the queue move again. */
static void test_lane_shared_and_contended(void) {
    rig g;rig_config c=config(2,2);rig_open(&g,&c);
    rig_capacity(&g,2);
    aios_ticket t;
    CHECK(aios_authority_acquire(g.authority,atomic_load(&rig_clock),1,&t)==AIOS_OK);
    job a,b;job_init(&a,0);job_init(&b,LEAVE_ALL);
    submit(&g,0,&a,0);AWAIT(atomic_load(&a.entered));
    submit(&g,1,&b,0);AWAIT(rig_stats(&g).claims_refused>=1);
    AWAIT(rig_stats(&g).workers_parked==1);
    CHECK(!atomic_load(&b.entered));
    atomic_store(&a.open,1);
    AWAIT(atomic_load(&b.done));
    idle(&g);
    CHECK(aios_authority_retire(g.authority,&t,1)==AIOS_OK);
    finish(&g);
}
static void test_wait_timeout(void) {
    rig g;rig_config c=config(1,1);rig_open(&g,&c);
    job j;job_init(&j,LEAVE_ALL);
    aios_task_id id=submit(&g,0,&j,0);
    uint64_t t0=rig_real_ns();
    CHECK(aios_pool_wait(g.pool,id,20000000)==AIOS_BUSY);
    CHECK(rig_real_ns()-t0>=19000000);
    CHECK(aios_pool_wait(g.pool,id,0)==AIOS_BUSY && aios_pool_wait_idle(g.pool,1000)==AIOS_BUSY);
    rig_capacity(&g,1);
    CHECK(aios_pool_wait(g.pool,id,RIG_LIMIT_NS)==AIOS_OK && atomic_load(&j.done)==1);
    CHECK(aios_pool_wait(g.pool,id,0)==AIOS_OK && aios_pool_wait_idle(g.pool,0)==AIOS_OK);
    finish(&g);
}
/* Callbacks may use the pool they run on. */
typedef struct {rig *g;atomic_uint runs,dones;} chain;
static void chain_done(void *user,aios_task_id id,aios_task_outcome outcome,int code) {
    chain *c=user;(void)id;(void)code;
    MUST(outcome==AIOS_TASK_COMPLETED);
    atomic_fetch_add(&c->dones,1);
}
static int chain_run(void *user,aios_lane_view *v) {
    chain *c=user;
    MUST(aios_pool_resume(c->g->pool,v->task)==AIOS_INVALID);
    if(atomic_fetch_add(&c->runs,1)<99) {
        aios_task t=rig_task(c->g,0,chain_run,c);t.done=chain_done;
        aios_task_id id;
        MUST(aios_pool_submit(c->g->pool,&t,&id)==AIOS_OK);
    }
    return AIOS_TASK_DONE;
}
static void test_reentrancy(void) {
    rig g;rig_config c=config(2,1);rig_open(&g,&c);
    rig_capacity(&g,1);
    chain k;k.g=&g;atomic_init(&k.runs,0);atomic_init(&k.dones,0);
    aios_task t=rig_task(&g,0,chain_run,&k);t.done=chain_done;aios_task_id id;
    CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
    idle(&g);
    CHECK(atomic_load(&k.runs)==100 && atomic_load(&k.dones)==100);
    finish(&g);
}
/* Far more contexts than lanes: each progresses, none owns a thread. */
static void test_many_contexts(void) {
    unsigned before=atomic_load(&rig_threads_created);
    rig g;rig_config c=config(2,RIG_CONTEXTS);
    c.pool.queue_capacity=4*RIG_CONTEXTS;rig_open(&g,&c);
    for(int round=0;round<4;round++)for(uint32_t i=0;i<RIG_CONTEXTS;i++) {
        aios_task t=rig_task(&g,i,touch,&touched[i]);t.flags=AIOS_TASK_ORDERED;aios_task_id id;
        CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
    }
    rig_capacity(&g,2);idle(&g);
    for(int i=0;i<RIG_CONTEXTS;i++)CHECK(atomic_load(&touched[i])==4);
    CHECK(atomic_load(&rig_threads_created)-before==2 && rig_stats(&g).peak_running<=2);
    finish(&g);
}
/* Shutdown while contracted, with work in every state. */
static void test_shutdown(void) {
    rig g;rig_config c=config(2,3);rig_open(&g,&c);
    rig_capacity(&g,2);
    job running,deferred,held,queued,late;
    job_init(&running,0);running.result=AIOS_TASK_YIELD;
    job_init(&deferred,LEAVE_ALL);deferred.result=AIOS_TASK_DEFER;
    job_init(&held,LEAVE_ALL);job_init(&queued,LEAVE_ALL);job_init(&late,LEAVE_ALL);
    aios_task_id d=submit(&g,1,&deferred,AIOS_TASK_ORDERED|AIOS_TASK_DEFERRABLE);
    AWAIT(state(&g,d)==AIOS_TASK_STATE_DEFERRED);
    submit(&g,1,&held,AIOS_TASK_ORDERED);
    submit(&g,0,&running,0);
    AWAIT(atomic_load(&running.entered));
    rig_capacity(&g,0);
    submit(&g,2,&queued,0);
    CHECK(aios_pool_close(g.pool,AIOS_POOL_DRAIN)==AIOS_BUSY);
    aios_task t=rig_task(&g,2,job_run,&late);aios_task_id id;
    CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_REFUSED);
    CHECK(aios_pool_destroy(g.pool)==AIOS_BUSY);
    CHECK(aios_pool_close(g.pool,(aios_pool_close_mode)7)==AIOS_INVALID);
    CHECK(aios_pool_close(g.pool,AIOS_POOL_CANCEL)==AIOS_BUSY);     /* one running */
    CHECK(atomic_load(&deferred.outcome)==AIOS_TASK_CANCELLED);
    CHECK(atomic_load(&held.outcome)==AIOS_TASK_CANCELLED && !atomic_load(&held.entered));
    CHECK(atomic_load(&queued.outcome)==AIOS_TASK_CANCELLED && !atomic_load(&queued.entered));
    CHECK(atomic_load(&running.done)==0);
    atomic_store(&running.open,1);
    idle(&g);
    CHECK(atomic_load(&running.outcome)==AIOS_TASK_CANCELLED && atomic_load(&running.saw_cancel)==1);
    CHECK(rig_stats(&g).cancelled==4 && atomic_load(&late.entered)==0);
    rig_shut(&g);
    /* A pool that never ran anything, and one without a ledger. */
    c.no_ledger=1;rig_open(&g,&c);finish(&g);
    rig_open(&g,&c);rig_capacity(&g,2);
    job j;job_init(&j,LEAVE_ALL);submit(&g,0,&j,0);idle(&g);finish(&g);
    CHECK(j.scratch_bytes==4096);
}
/* Tasks whose work goes on somewhere else: they end when that says so, and only then. */
static void test_external(void) {
    rig g;rig_config c=config(2,4);rig_open(&g,&c);
    rig_capacity(&g,2);
    aios_pool_external_stats x;
    static job j[6];
    for(int i=0;i<6;i++){job_init(&j[i],LEAVE_ALL);j[i].result=AIOS_TASK_SUBMITTED;}
    /* Not without having said so. */
    aios_task_id plain=submit(&g,0,&j[0],0);(void)plain;idle(&g);
    CHECK(atomic_load(&j[0].outcome)==AIOS_TASK_FAILED && atomic_load(&j[0].code)==AIOS_INVALID);
    aios_task_id a=submit(&g,0,&j[1],AIOS_TASK_EXTERNAL|AIOS_TASK_ORDERED);
    AWAIT(state(&g,a)==AIOS_TASK_STATE_SUBMITTED);
    job after;job_init(&after,LEAVE_ALL);
    aios_task_id b=submit(&g,0,&after,AIOS_TASK_ORDERED);
    CHECK(rig_stats(&g).running==0 && executing(&g)==0 && state(&g,b)==AIOS_TASK_STATE_HELD);     /* no lane is held */
    CHECK(aios_pool_resume(g.pool,a)==AIOS_BUSY || aios_pool_resume(g.pool,a)==AIOS_INVALID);
    CHECK(aios_pool_cancel(g.pool,a)==AIOS_BUSY && atomic_load(&j[1].done)==0);
    CHECK(aios_registry_retire(g.registry,g.context[0])==AIOS_BUSY);
    CHECK(aios_pool_finish(g.pool,a,(aios_task_outcome)3,0)==AIOS_INVALID && aios_pool_finish(g.pool,b,AIOS_TASK_COMPLETED,0)==AIOS_INVALID);
    CHECK(aios_pool_finish(g.pool,a,AIOS_TASK_FAILED,-9)==AIOS_OK);
    CHECK(atomic_load(&j[1].done)==1 && atomic_load(&j[1].outcome)==AIOS_TASK_FAILED && atomic_load(&j[1].code)==-9);
    CHECK(aios_pool_finish(g.pool,a,AIOS_TASK_COMPLETED,0)==AIOS_STALE);
    idle(&g);
    CHECK(atomic_load(&after.outcome)==AIOS_TASK_COMPLETED);          /* it had been waiting for the first */
    /* The end comes before the callback has returned: once, and after the callback. */
    job_init(&j[2],0);j[2].result=AIOS_TASK_SUBMITTED;
    a=submit(&g,1,&j[2],AIOS_TASK_EXTERNAL);
    AWAIT(atomic_load(&j[2].entered)==1);
    CHECK(aios_pool_finish(g.pool,a,AIOS_TASK_COMPLETED,0)==AIOS_OK && atomic_load(&j[2].done)==0);
    CHECK(aios_pool_finish(g.pool,a,AIOS_TASK_COMPLETED,0)==AIOS_BUSY);
    atomic_store(&j[2].open,1);
    idle(&g);
    CHECK(atomic_load(&j[2].done)==1 && atomic_load(&j[2].outcome)==AIOS_TASK_COMPLETED);
    /* Told for a run that then did something else: forgotten with that run. */
    job_init(&j[3],0);j[3].result=AIOS_TASK_DEFER;
    a=submit(&g,1,&j[3],AIOS_TASK_EXTERNAL|AIOS_TASK_DEFERRABLE);
    AWAIT(atomic_load(&j[3].entered)==1);
    CHECK(aios_pool_finish(g.pool,a,AIOS_TASK_COMPLETED,0)==AIOS_OK);
    atomic_store(&j[3].open,1);
    AWAIT(state(&g,a)==AIOS_TASK_STATE_DEFERRED);
    CHECK(atomic_load(&j[3].done)==0 && aios_pool_finish(g.pool,a,AIOS_TASK_COMPLETED,0)==AIOS_BUSY);
    j[3].result=AIOS_TASK_SUBMITTED;atomic_store(&j[3].open,LEAVE_ALL);
    CHECK(aios_pool_resume(g.pool,a)==AIOS_OK);
    AWAIT(state(&g,a)==AIOS_TASK_STATE_SUBMITTED);
    CHECK(atomic_load(&j[3].done)==0 && aios_pool_finish(g.pool,a,AIOS_TASK_CANCELLED,0)==AIOS_OK);
    CHECK(atomic_load(&j[3].outcome)==AIOS_TASK_CANCELLED);
    /* Closing the pool does not end what somebody else is doing. */
    a=submit(&g,2,&j[4],AIOS_TASK_EXTERNAL);b=submit(&g,3,&j[5],AIOS_TASK_EXTERNAL);
    AWAIT(state(&g,a)==AIOS_TASK_STATE_SUBMITTED && state(&g,b)==AIOS_TASK_STATE_SUBMITTED);
    CHECK(aios_pool_get_external_stats(g.pool,&x)==AIOS_OK && x.outstanding==2 && x.submitted==x.finished+2 && x.peak==2);
    CHECK(aios_pool_close(g.pool,AIOS_POOL_CANCEL)==AIOS_BUSY && aios_pool_wait_idle(g.pool,1000000)==AIOS_BUSY);
    CHECK(aios_pool_destroy(g.pool)==AIOS_BUSY);
    CHECK(aios_pool_finish(g.pool,b,AIOS_TASK_COMPLETED,0)==AIOS_OK && aios_pool_finish(g.pool,a,AIOS_TASK_COMPLETED,0)==AIOS_OK);
    CHECK(atomic_load(&j[4].outcome)==AIOS_TASK_COMPLETED && atomic_load(&j[5].outcome)==AIOS_TASK_COMPLETED);
    CHECK(aios_pool_get_external_stats(g.pool,&x)==AIOS_OK && !x.outstanding && x.submitted==x.finished);
    CHECK(aios_pool_finish(NULL,a,AIOS_TASK_COMPLETED,0)==AIOS_INVALID && aios_pool_get_external_stats(g.pool,NULL)==AIOS_INVALID);
    finish(&g);
}
int main(void) {
    test_external();
    test_arguments();test_reuse();test_capacity();test_carried_lane();test_expiry();test_refused_claim();test_recovery_fans_out();
    test_prohibited_is_quiet();
    test_backpressure();test_independent_progress();test_resume_race();test_ordering();
    test_cancel();test_contract_violations();test_shared_authority();
    test_lane_shared_and_contended();test_wait_timeout();
    test_reentrancy();test_many_contexts();test_shutdown();
    SUITE_END("pool");
    return 0;
}
