/* Asynchronous requests and the pool's other execution modes, one behaviour at a
   time. Callbacks block on gates, so every state looked at is forced. */
#define _POSIX_C_SOURCE 200809L
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "aios/async.h"
#include <pthread.h>
#include <string.h>
#include <time.h>

typedef struct {
    atomic_uint entered,open;      /* runs begun; runs allowed to leave */
    int defers;                    /* runs that defer before the last */
    int yields,result;
    atomic_uint order;             /* position among all first runs */
} job;
#define OPEN 1000000u
static atomic_uint turn;
static job closed_job(void){job j;memset(&j,0,sizeof(j));return j;}
static job open_job(void){job j=closed_job();atomic_store(&j.open,OPEN);return j;}
static int job_run(void *user,aios_lane_view *v) {
    job *j=user;
    unsigned n=atomic_fetch_add(&j->entered,1);
    if(!n)atomic_store(&j->order,atomic_fetch_add(&turn,1)+1);
    AWAIT(atomic_load(&j->open)>n);
    v->operations=1;
    if((int)n<j->defers)return AIOS_TASK_DEFER;
    if((int)n<j->yields)return AIOS_TASK_YIELD;
    return j->result;
}
static rig_config config(uint32_t lanes,uint32_t contexts) {
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=lanes;c.contexts=contexts;
    c.pool.queue_capacity=64;c.pool.deferrable_capacity=16;c.pool.scratch_bytes=4096;
    return c;
}
static uint64_t look;                      /* how long takers look before they sleep */
static aios_async *service(rig *g,uint32_t capacity) {
    aios_async_config c;memset(&c,0,sizeof(c));c.capacity=capacity;
    aios_async *s=NULL;
    CHECK(aios_async_create(&g->ops,&c,g->pool,&s)==AIOS_OK && s);
    CHECK(aios_async_set_spin(s,look)==AIOS_OK);
    return s;
}
static aios_request_spec spec(const rig *g,uint32_t context,job *j,uint32_t flags) {
    aios_request_spec q;memset(&q,0,sizeof(q));
    q.context=g->context[context];q.run=job_run;q.user=j;q.width=1;q.flags=flags;
    return q;
}
static aios_request submit(aios_async *s,const aios_request_spec *q) {
    aios_request r;
    CHECK(aios_async_submit(s,q,&r)==AIOS_OK && r.serial);
    return r;
}
/* The figures always add up. Not counted: it is also asked while waiting. */
static aios_async_stats stats(aios_async *s) {
    aios_async_stats x;
    MUST(aios_async_get_stats(s,&x)==AIOS_OK);
    uint64_t terminal=x.completed+x.failed+x.cancelled;
    MUST(x.submitted==x.accepted+x.refused && x.accepted==terminal+x.pending &&
          terminal==x.taken+x.ready && !x.duplicates && x.waiting<=x.pending &&
          x.pending+x.ready<=x.capacity);
    return x;
}
static aios_completion one(aios_async *s) {
    aios_completion c;uint32_t n=0;
    CHECK(aios_async_take(s,&c,1,AIOS_WAIT_FOREVER,&n)==AIOS_OK && n==1);
    return c;
}
static void none(aios_async *s) {
    aios_completion c;uint32_t n=9;
    CHECK(aios_async_take(s,&c,1,0,&n)==AIOS_BUSY && n==0);
}
static void shut(rig *g,aios_async *s) {
    CHECK(aios_async_close(s,AIOS_POOL_DRAIN)==AIOS_OK);
    aios_completion c;uint32_t n;
    CHECK(aios_async_take(s,&c,1,AIOS_WAIT_FOREVER,&n)==AIOS_REFUSED && !n);
    CHECK(aios_pool_close(g->pool,AIOS_POOL_DRAIN)==AIOS_OK);
    CHECK(aios_pool_destroy(g->pool)==AIOS_BUSY);              /* the service first */
    CHECK(aios_async_destroy(s)==AIOS_OK);
    rig_shut(g);
}

static void test_arguments(void) {
    rig g;rig_config c=config(2,2);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_async *s=(aios_async*)1;
    aios_async_config a;memset(&a,0,sizeof(a));a.capacity=4;
#define BAD(change) do { aios_async_config b=a;change;s=(aios_async*)1; \
        CHECK(aios_async_create(&g.ops,&b,g.pool,&s)==AIOS_INVALID && !s); } while(0)
    BAD(b.capacity=0);BAD(b.capacity=(1u<<20)+1);BAD(b.reserved=1);
#undef BAD
    aios_thread_ops o=g.ops;o.cond_wait=NULL;
    CHECK(aios_async_create(&o,&a,g.pool,&s)==AIOS_INVALID);
    CHECK(aios_async_create(&g.ops,&a,NULL,&s)==AIOS_INVALID);
    CHECK(aios_async_create(&g.ops,&a,g.pool,NULL)==AIOS_INVALID);
    s=service(&g,4);
    job j=open_job();
    aios_request_spec q=spec(&g,0,&j,0),b;
    aios_request r,rs[2];
    b=q;b.run=NULL;CHECK(aios_async_submit(s,&b,&r)==AIOS_INVALID);
    b=q;b.width=0;CHECK(aios_async_submit(s,&b,&r)==AIOS_INVALID);
    b=q;b.flags=AIOS_TASK_PARKED;CHECK(aios_async_submit(s,&b,&r)==AIOS_INVALID);
    b=q;b.flags=0x100;CHECK(aios_async_submit(s,&b,&r)==AIOS_INVALID);
    b=q;b.after_count=5;CHECK(aios_async_submit(s,&b,&r)==AIOS_INVALID);
    b=q;b.after_count=1;CHECK(aios_async_submit(s,&b,&r)==AIOS_FOREIGN);    /* never issued */
    b=q;b.context.generation++;CHECK(aios_async_submit(s,&b,&r)==AIOS_FOREIGN && !r.serial);
    CHECK(aios_async_submit(NULL,&q,&r)==AIOS_INVALID && aios_async_submit(s,NULL,&r)==AIOS_INVALID);
    CHECK(aios_async_submit(s,&q,NULL)==AIOS_INVALID);
    CHECK(aios_async_submit_group(s,&q,0,rs)==AIOS_INVALID);
    CHECK(aios_async_submit_group(s,&q,AIOS_POOL_GROUP+1,rs)==AIOS_INVALID);
    aios_completion x;uint32_t n;
    CHECK(aios_async_take(s,&x,0,0,&n)==AIOS_INVALID && aios_async_take(s,NULL,1,0,&n)==AIOS_INVALID);
    CHECK(aios_async_take(s,&x,1,0,NULL)==AIOS_INVALID && aios_async_wait(s,r,0,NULL)==AIOS_INVALID);
    CHECK(aios_async_wait(s,r,0,&x)==AIOS_FOREIGN && aios_async_cancel(s,r)==AIOS_FOREIGN);
    CHECK(aios_async_close(s,(aios_pool_close_mode)9)==AIOS_INVALID);
    CHECK(aios_async_destroy(s)==AIOS_BUSY);                            /* not closed */
    aios_async_stats t=stats(s);
    CHECK(t.accepted==0 && t.refused==2 && t.capacity==4 && !j.entered);
    shut(&g,s);
}

/* Success, failure and both kinds of completion taking. */
static void test_completion(void) {
    rig g;rig_config c=config(2,2);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_async *s=service(&g,8);
    job good=open_job(),bad=open_job(),wrong=open_job();
    bad.result=-7;wrong.defers=1;                         /* defers without the flag */
    aios_request_spec q=spec(&g,0,&good,0);
    aios_request r=submit(s,&q);
    aios_completion x=one(s);
    CHECK(x.request.serial==r.serial && x.request.slot==r.slot && x.user==&good);
    CHECK(x.outcome==AIOS_TASK_COMPLETED && !x.code && x.context.slot==g.context[0].slot);
    CHECK(aios_async_wait(s,r,0,&x)==AIOS_STALE && aios_async_cancel(s,r)==AIOS_STALE);
    CHECK(aios_async_resume(s,r)==AIOS_STALE);
    q=spec(&g,1,&bad,0);r=submit(s,&q);
    CHECK(aios_async_wait(s,r,AIOS_WAIT_FOREVER,&x)==AIOS_OK);
    CHECK(x.outcome==AIOS_TASK_FAILED && x.code==-7 && x.user==&bad);
    q=spec(&g,1,&wrong,0);r=submit(s,&q);
    x=one(s);CHECK(x.outcome==AIOS_TASK_FAILED && x.code==AIOS_INVALID);
    none(s);
    /* Taken from the middle of the queue. */
    job three[3];aios_request rs[3];
    for(int i=0;i<3;i++) {
        three[i]=open_job();q=spec(&g,0,&three[i],0);rs[i]=submit(s,&q);
        AWAIT(stats(s).ready==(uint32_t)i+1);
    }
    CHECK(aios_async_wait(s,rs[1],0,&x)==AIOS_OK && x.user==&three[1]);
    aios_completion many[4];uint32_t n;
    CHECK(aios_async_take(s,many,4,0,&n)==AIOS_OK && n==2);
    CHECK(many[0].user==&three[0] && many[1].user==&three[2]);
    aios_async_stats t=stats(s);
    CHECK(t.completed==4 && t.failed==2 && t.taken==6 && t.peak_ready==3);
    /* A bounded wait ends. */
    CHECK(aios_async_take(s,many,4,1000000,&n)==AIOS_BUSY && !n);
    CHECK(rig_stats(&g).accepted==6);
    shut(&g,s);
}

/* An untaken completion keeps its place: the producer is stopped, not the memory. */
static void test_backpressure(void) {
    rig g;rig_config c=config(1,2);c.pool.queue_capacity=3;
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_async *s=service(&g,4);
    job j[6];aios_request r;aios_request_spec q;
    for(int i=0;i<6;i++)j[i]=open_job();
    for(uint32_t i=0;i<4;i++) {
        q=spec(&g,i%2,&j[i],0);(void)submit(s,&q);
        AWAIT(stats(s).ready==i+1);
    }
    q=spec(&g,0,&j[4],0);
    CHECK(aios_async_submit(s,&q,&r)==AIOS_BUSY && !r.serial && !j[4].entered);
    CHECK(rig_stats(&g).unfinished==0);                   /* the pool itself has room */
    CHECK(one(s).user==&j[0]);
    (void)submit(s,&q);
    AWAIT(stats(s).ready==4);
    CHECK(aios_async_submit(s,&q,&r)==AIOS_BUSY);
    aios_completion x[4];uint32_t n;
    CHECK(aios_async_take(s,x,4,0,&n)==AIOS_OK && n==4 && x[3].user==&j[4]);
    /* A full pool is passed on, and the record comes back. */
    atomic_store(&j[5].open,0);atomic_store(&j[5].entered,0);
    aios_request rs[3];
    q=spec(&g,0,&j[5],0);
    for(int i=0;i<3;i++)rs[i]=submit(s,&q);
    CHECK(aios_async_submit(s,&q,&r)==AIOS_BUSY && stats(s).pending==3);
    atomic_store(&j[5].open,OPEN);
    for(int i=0;i<3;i++)CHECK(aios_async_wait(s,rs[i],AIOS_WAIT_FOREVER,x)==AIOS_OK);
    CHECK(stats(s).refused==3);
    shut(&g,s);
}

static void test_cancellation(void) {
    rig g;rig_config c=config(1,1);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_async *s=service(&g,8);
    job running=closed_job(),queued=open_job();
    running.yields=2;
    aios_request_spec q=spec(&g,0,&running,0);
    aios_request a=submit(s,&q);
    AWAIT(atomic_load(&running.entered)==1);
    q=spec(&g,0,&queued,0);
    aios_request b=submit(s,&q);
    CHECK(aios_async_cancel(s,b)==AIOS_OK);
    aios_completion x=one(s);
    CHECK(x.outcome==AIOS_TASK_CANCELLED && x.user==&queued && !queued.entered);
    CHECK(aios_async_cancel(s,a)==AIOS_BUSY);             /* asked to stop */
    atomic_store(&running.open,OPEN);
    x=one(s);CHECK(x.outcome==AIOS_TASK_CANCELLED && running.entered==1);
    job over=open_job();q=spec(&g,0,&over,0);a=submit(s,&q);
    AWAIT(stats(s).ready==1);
    CHECK(aios_async_cancel(s,a)==AIOS_REFUSED);           /* its outcome stands */
    CHECK(one(s).outcome==AIOS_TASK_COMPLETED);
    CHECK(stats(s).cancelled==2);
    shut(&g,s);
}

/* Deferral: parked without a worker, others go on, retries are bounded. */
static void test_deferred(void) {
    rig g;rig_config c=config(1,3);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_async *s=service(&g,8);
    job d=open_job();d.defers=1;
    aios_request_spec q=spec(&g,0,&d,AIOS_TASK_DEFERRABLE);
    aios_request r=submit(s,&q);
    AWAIT(rig_stats(&g).deferred==1);
    rig_wait_parked(&g);
    uint64_t claims=rig_stats(&g).runs;
    for(uint32_t i=1;i<3;i++) {                            /* the other contexts */
        job j=open_job();q=spec(&g,i,&j,0);aios_request o=submit(s,&q);
        aios_completion x;CHECK(aios_async_wait(s,o,AIOS_WAIT_FOREVER,&x)==AIOS_OK);
    }
    CHECK(d.entered==1 && rig_stats(&g).runs==claims+2);
    CHECK(aios_async_resume(s,r)==AIOS_OK);
    CHECK(one(s).outcome==AIOS_TASK_COMPLETED && d.entered==2);
    /* Not deferrable, or already over. */
    job g1=closed_job();q=spec(&g,0,&g1,0);r=submit(s,&q);
    CHECK(aios_async_resume(s,r)==AIOS_INVALID);
    atomic_store(&g1.open,OPEN);CHECK(one(s).user==&g1);
    job e=open_job();q=spec(&g,0,&e,AIOS_TASK_DEFERRABLE);r=submit(s,&q);
    AWAIT(stats(s).ready==1);
    CHECK(aios_async_resume(s,r)==AIOS_REFUSED);CHECK(one(s).user==&e);
    /* The bound on attempts, for yields and for defers. */
    job y=open_job();y.yields=1000;
    q=spec(&g,0,&y,0);q.max_attempts=3;(void)submit(s,&q);
    aios_completion x=one(s);
    CHECK(x.outcome==AIOS_TASK_FAILED && x.code==AIOS_OVERFLOW && y.entered==3);
    job z=open_job();z.defers=1000;
    q=spec(&g,0,&z,AIOS_TASK_DEFERRABLE);q.max_attempts=2;r=submit(s,&q);
    AWAIT(rig_stats(&g).deferred==1);
    CHECK(aios_async_resume(s,r)==AIOS_OK);
    x=one(s);CHECK(x.code==AIOS_OVERFLOW && z.entered==2);
    /* A deferred request can be cancelled. */
    job w=open_job();w.defers=1000;
    q=spec(&g,0,&w,AIOS_TASK_DEFERRABLE);r=submit(s,&q);
    AWAIT(rig_stats(&g).deferred==1);
    CHECK(aios_async_cancel(s,r)==AIOS_OK && one(s).outcome==AIOS_TASK_CANCELLED);
    CHECK(stats(s).pending==0 && rig_stats(&g).deferred==0);
    shut(&g,s);
}

static void test_dependencies(void) {
    rig g;rig_config c=config(2,4);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_async *s=service(&g,16);
    job a=closed_job(),b=closed_job(),d=open_job();
    b.result=-1;                                    /* a failure also counts */
    aios_request_spec q=spec(&g,0,&a,0);
    aios_request ra=submit(s,&q),rb,rd,re;
    q=spec(&g,1,&b,0);rb=submit(s,&q);
    q=spec(&g,2,&d,0);q.after_count=3;q.after[0]=ra;q.after[1]=rb;q.after[2]=ra;  /* named twice */
    rd=submit(s,&q);
    CHECK(stats(s).waiting==1 && rig_stats(&g).deferred==1);
    /* Something that waits for the waiter, and is resumed before it can start. */
    job e=open_job();e.defers=1;
    q=spec(&g,3,&e,AIOS_TASK_DEFERRABLE);q.after_count=1;q.after[0]=rd;re=submit(s,&q);
    CHECK(aios_async_resume(s,re)==AIOS_OK && aios_async_resume(s,rd)==AIOS_INVALID);
    CHECK(stats(s).waiting==2 && !e.entered);
    atomic_store(&a.open,OPEN);
    aios_completion x;
    CHECK(aios_async_wait(s,ra,AIOS_WAIT_FOREVER,&x)==AIOS_OK);
    CHECK(stats(s).waiting==2 && !d.entered);
    atomic_store(&b.open,OPEN);
    CHECK(aios_async_wait(s,re,AIOS_WAIT_FOREVER,&x)==AIOS_OK && x.outcome==AIOS_TASK_COMPLETED);
    CHECK(e.entered==2 && d.order<e.order);         /* the early resume was kept */
    CHECK(aios_async_wait(s,rd,0,&x)==AIOS_OK && aios_async_wait(s,rb,0,&x)==AIOS_OK);
    CHECK(x.outcome==AIOS_TASK_FAILED && !stats(s).waiting);
    /* Taken and merely completed prerequisites do not hold anything up. */
    job f=open_job(),h=open_job();
    q=spec(&g,0,&f,0);aios_request rf=submit(s,&q);
    AWAIT(stats(s).ready==1);
    q=spec(&g,0,&h,0);q.after_count=2;q.after[0]=ra;q.after[1]=rf;(void)submit(s,&q);
    AWAIT(stats(s).ready==2);
    CHECK(one(s).user==&f && one(s).user==&h);
    /* Cancelling the waiter leaves the prerequisite alone; cancelling the
       prerequisite lets the waiter go. */
    job k=closed_job(),m=open_job(),n=open_job();
    q=spec(&g,0,&k,0);aios_request rk=submit(s,&q);
    q=spec(&g,1,&m,0);q.after_count=1;q.after[0]=rk;aios_request rm=submit(s,&q);
    q=spec(&g,2,&n,0);q.after_count=1;q.after[0]=rm;(void)submit(s,&q);
    CHECK(stats(s).waiting==2 && aios_async_cancel(s,rm)==AIOS_OK);
    x=one(s);CHECK(x.user==&m && x.outcome==AIOS_TASK_CANCELLED && !m.entered);
    CHECK(one(s).user==&n && n.entered==1 && !stats(s).waiting);
    atomic_store(&k.open,OPEN);CHECK(one(s).user==&k);
    shut(&g,s);
}

/* Ordered requests of one context never overtake, also around a waiting one. */
static void test_ordering(void) {
    rig g;rig_config c=config(4,4);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_async *s=service(&g,32);
    job gate=closed_job(),j[8],free_one=open_job();
    aios_request_spec q=spec(&g,1,&gate,0);
    aios_request rg=submit(s,&q);
    for(int i=0;i<8;i++) {
        j[i]=open_job();q=spec(&g,0,&j[i],AIOS_TASK_ORDERED);
        if(i==3){q.after_count=1;q.after[0]=rg;}
        (void)submit(s,&q);
    }
    q=spec(&g,2,&free_one,0);aios_request rf=submit(s,&q);
    aios_completion x;
    CHECK(aios_async_wait(s,rf,AIOS_WAIT_FOREVER,&x)==AIOS_OK);      /* unaffected */
    for(int i=0;i<3;i++)CHECK(one(s).user==&j[i]);
    CHECK(!j[3].entered && !j[4].entered && stats(s).pending==6);
    atomic_store(&gate.open,OPEN);
    CHECK(aios_async_wait(s,rg,AIOS_WAIT_FOREVER,&x)==AIOS_OK);
    for(int i=3;i<8;i++)CHECK(one(s).user==&j[i]);
    for(int i=1;i<8;i++)CHECK(j[i].order>j[i-1].order);
    shut(&g,s);
}

static void test_groups(void) {
    rig g;rig_config c=config(2,2);c.pool.queue_capacity=6;c.pool.context_capacity=5;
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_async *s=service(&g,16);
    job j[8];aios_request_spec q[8];aios_request r[8];
    for(uint32_t i=0;i<8;i++){j[i]=open_job();q[i]=spec(&g,0,&j[i],AIOS_TASK_ORDERED);}
    CHECK(aios_async_submit_group(s,q,5,r)==AIOS_OK && r[0].serial && r[4].serial==r[0].serial+4);
    for(int i=0;i<5;i++)CHECK(one(s).user==&j[i]);        /* in their order */
    /* All or none, at each limit: pool, context, service, and a bad member. */
    CHECK(aios_async_submit_group(s,q,7,r)==AIOS_BUSY && !r[0].serial);
    CHECK(aios_async_submit_group(s,q,6,r)==AIOS_BUSY);
    q[4].context=g.context[1];q[4].context.generation++;
    CHECK(aios_async_submit_group(s,q,5,r)==AIOS_FOREIGN);
    q[4].after_count=1;CHECK(aios_async_submit_group(s,q,5,r)==AIOS_INVALID);
    aios_pool_stats p=rig_stats(&g);
    CHECK(p.unfinished==0 && p.accepted==5 && p.refused==18);
    CHECK(stats(s).refused==18 && stats(s).pending==0);
    CHECK(aios_registry_retire(g.registry,g.context[1])==AIOS_OK);     /* no pin was left */
    g.contexts=1;
    shut(&g,s);
}

static atomic_uint notified;
static aios_async *notify_service;
static void on_ready(void *user) {
    MUST(user==&notified);
    /* The place and the lane are already free, so it can carry on from here. */
    aios_async_stats x;MUST(aios_async_get_stats(notify_service,&x)==AIOS_OK);
    atomic_fetch_add(&notified,1);
}
static void test_notification(void) {
    rig g;rig_config c=config(1,1);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    atomic_store(&notified,0);
    aios_async_config a={8,0,on_ready,&notified};
    aios_async *s=NULL;
    CHECK(aios_async_create(&g.ops,&a,g.pool,&s)==AIOS_OK && aios_async_set_spin(s,look)==AIOS_OK);
    notify_service=s;
    job gate=closed_job(),j[3];
    aios_request_spec q=spec(&g,0,&gate,0);(void)submit(s,&q);
    for(int i=0;i<3;i++){j[i]=open_job();q=spec(&g,0,&j[i],0);(void)submit(s,&q);}
    CHECK(!notified);
    atomic_store(&gate.open,OPEN);
    AWAIT(stats(s).ready==4);
    AWAIT(atomic_load(&notified)==1);                    /* once for all four */
    aios_completion x[4];uint32_t n;
    CHECK(aios_async_take(s,x,4,0,&n)==AIOS_OK && n==4);
    q=spec(&g,0,&j[0],0);(void)submit(s,&q);
    AWAIT(atomic_load(&notified)==2);
    CHECK(aios_async_take(s,x,4,0,&n)==AIOS_OK && n==1 && stats(s).notifications==2);
    AWAIT(rig_stats(&g).workers_parked==1);
    shut(&g,s);
}

/* Two services on a pool do not see each other's completions, and nothing is
   lost while capacity falls to zero and returns. */
static void test_zero_and_close(void) {
    rig g;rig_config c=config(2,2);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_async *s=service(&g,16),*other=service(&g,2);
    CHECK(rig_capacity(&g,0).drain);
    job j[6],o=open_job();aios_request_spec q;aios_request r[6];
    for(uint32_t i=0;i<6;i++) {
        j[i]=open_job();
        q=spec(&g,i%2,&j[i],i==5?AIOS_TASK_DEFERRABLE:0);
        if(i==5){q.after_count=1;q.after[0]=r[0];}
        r[i]=submit(s,&q);
    }
    q=spec(&g,0,&o,0);(void)submit(other,&q);
    rig_wait_parked(&g);
    none(s);CHECK(stats(s).pending==6 && stats(s).waiting==1 && !j[0].entered);
    CHECK(aios_async_cancel(s,r[2])==AIOS_OK && one(s).user==&j[2]);  /* also at zero */
    rig_capacity(&g,2);
    for(int i=0;i<5;i++)CHECK(one(s).outcome==AIOS_TASK_COMPLETED);
    none(s);
    CHECK(one(other).user==&o);
    /* CANCEL finishes the queued and waiting ones; completions stay to be taken. */
    CHECK(rig_capacity(&g,0).drain);
    for(uint32_t i=0;i<3;i++) {
        q=spec(&g,0,&j[i],0);if(i==2){q.after_count=1;q.after[0]=r[0];}
        r[i]=submit(s,&q);
    }
    CHECK(aios_async_close(s,AIOS_POOL_CANCEL)==AIOS_BUSY);          /* untaken */
    CHECK(stats(s).pending==0 && stats(s).ready==3 && aios_async_destroy(s)==AIOS_BUSY);
    aios_request x;CHECK(aios_async_submit(s,&q,&x)==AIOS_REFUSED);
    for(int i=0;i<3;i++)CHECK(one(s).outcome==AIOS_TASK_CANCELLED);
    CHECK(aios_async_close(s,AIOS_POOL_CANCEL)==AIOS_OK && aios_async_destroy(s)==AIOS_OK);
    /* The other one still works. */
    rig_capacity(&g,1);
    q=spec(&g,1,&o,0);(void)submit(other,&q);CHECK(one(other).user==&o);
    /* If the pool is closed first, the service reports it. */
    CHECK(aios_pool_close(g.pool,AIOS_POOL_DRAIN)==AIOS_OK);
    CHECK(aios_async_submit(other,&q,&x)==AIOS_REFUSED);
    aios_async_config a;memset(&a,0,sizeof(a));a.capacity=1;
    CHECK(aios_async_create(&g.ops,&a,g.pool,&s)==AIOS_REFUSED && !s);
    shut(&g,other);
}

/* --- the pool's own modes ------------------------------------------------- */
static void test_parked_tasks(void) {
    rig g;rig_config c=config(1,1);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    job j=open_job(),k=open_job(),m=open_job();
    aios_task t=rig_task(&g,0,job_run,&j);aios_task_id id,second,third;
    t.flags=AIOS_TASK_PARKED;CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_INVALID);
    t.flags=AIOS_TASK_PARKED|AIOS_TASK_DEFERRABLE|AIOS_TASK_ORDERED;
    CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
    t.user=&k;CHECK(aios_pool_submit(g.pool,&t,&second)==AIOS_OK);      /* held, then parked */
    t.user=&m;CHECK(aios_pool_submit(g.pool,&t,&third)==AIOS_OK);
    CHECK(aios_pool_resume(g.pool,third)==AIOS_OK);                     /* before its turn */
    aios_pool_stats p=rig_stats(&g);
    CHECK(p.deferred==1 && p.held==2 && p.runs==0);
    CHECK(aios_pool_resume(g.pool,id)==AIOS_OK);
    CHECK(aios_pool_wait(g.pool,id,AIOS_WAIT_FOREVER)==AIOS_OK && j.entered==1);
    CHECK(rig_stats(&g).deferred==1 && !k.entered);
    CHECK(aios_pool_resume(g.pool,second)==AIOS_OK);
    CHECK(aios_pool_wait_idle(g.pool,AIOS_WAIT_FOREVER)==AIOS_OK && k.entered==1 && m.entered==1);
    rig_finish(&g);rig_shut(&g);
}
static int direct_run(void *user,aios_lane_view *v) {
    MUST(v->scratch && v->scratch_bytes==4096 && v->attempt==1 && !aios_lane_cancel_requested(v));
    memset(v->scratch,1,v->scratch_bytes);
    v->operations=v->width;
    return *(int*)user;
}
static void test_execute(void) {
    rig g;rig_config c=config(2,2);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    int result=0,code=5;
    aios_task t=rig_task(&g,0,direct_run,&result),b;t.width=3;
    CHECK(aios_pool_execute(g.pool,&t,&code)==AIOS_OK && code==0);
    result=-4;CHECK(aios_pool_execute(g.pool,&t,&code)==AIOS_OK && code==-4);
    result=AIOS_TASK_YIELD;CHECK(aios_pool_execute(g.pool,&t,&code)==AIOS_OK && code==AIOS_INVALID);
    result=0;
    b=t;b.flags=AIOS_TASK_ORDERED;CHECK(aios_pool_execute(g.pool,&b,&code)==AIOS_INVALID);
    b=t;b.width=0;CHECK(aios_pool_execute(g.pool,&b,&code)==AIOS_INVALID);
    b=t;b.context.generation++;CHECK(aios_pool_execute(g.pool,&b,&code)==AIOS_FOREIGN);
    CHECK(aios_pool_execute(g.pool,&t,NULL)==AIOS_INVALID);
    aios_pool_direct_stats d;
    CHECK(aios_pool_get_direct_stats(g.pool,&d)==AIOS_OK);
    CHECK(d.executed==1 && d.failed==2 && d.refused==1 && d.operations==9 && !d.spins);
    CHECK(rig_stats(&g).accepted==0 && rig_stats(&g).scratch_total==1);
    /* It holds a lane like any other run. */
    job hold[2]={closed_job(),closed_job()};
    aios_task h=rig_task(&g,0,job_run,&hold[0]);aios_task_id id;
    CHECK(aios_pool_submit(g.pool,&h,&id)==AIOS_OK);AWAIT(atomic_load(&hold[0].entered)==1);
    CHECK(aios_pool_execute(g.pool,&t,&code)==AIOS_OK);
    h.user=&hold[1];CHECK(aios_pool_submit(g.pool,&h,&id)==AIOS_OK);AWAIT(atomic_load(&hold[1].entered)==1);
    CHECK(aios_pool_execute(g.pool,&t,&code)==AIOS_BUSY && !code);
    atomic_store(&hold[0].open,OPEN);atomic_store(&hold[1].open,OPEN);
    CHECK(aios_pool_wait_idle(g.pool,AIOS_WAIT_FOREVER)==AIOS_OK);
    CHECK(rig_capacity(&g,0).drain);
    CHECK(aios_pool_execute(g.pool,&t,&code)==AIOS_REFUSED);
    AWAIT(rig_stats(&g).scratch_total==0);
    uint32_t outstanding=9;
    CHECK(aios_authority_snapshot(g.authority,NULL,NULL,&outstanding)==AIOS_OK && !outstanding);
    rig_finish(&g);
    CHECK(aios_pool_execute(g.pool,&t,&code)==AIOS_REFUSED);
    rig_shut(&g);
}
/* Bounded: at most one worker spins, never at zero, and a stopped clock does not
   make it spin for ever. */
static void test_spin(void) {
    rig g;rig_config c=config(2,2);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_pool_direct_stats d;
    CHECK(aios_pool_set_spin(g.pool,AIOS_POOL_SPIN_MAX+1)==AIOS_INVALID);
    CHECK(aios_pool_set_spin(NULL,0)==AIOS_INVALID);
    CHECK(aios_pool_set_spin(g.pool,20000)==AIOS_OK);
    job j=open_job();
    aios_task t=rig_task(&g,0,job_run,&j);aios_task_id id;
    for(int i=0;i<100;i++) {
        CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
        CHECK(aios_pool_wait(g.pool,id,AIOS_WAIT_FOREVER)==AIOS_OK);
    }
    rig_wait_parked(&g);                                   /* the rig's clock stands still */
    CHECK(aios_pool_get_direct_stats(g.pool,&d)==AIOS_OK);
    CHECK(d.spins>=1 && d.spins<=100 && d.spin_hits<=d.spins);
    /* None while no lane is open, although a worker just ran. */
    job last=closed_job();t.user=&last;
    CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);AWAIT(atomic_load(&last.entered)==1);
    CHECK(rig_capacity(&g,0).drain);
    uint64_t spins=d.spins;
    atomic_store(&last.open,OPEN);
    rig_wait_parked(&g);
    CHECK(aios_pool_get_direct_stats(g.pool,&d)==AIOS_OK && d.spins==spins);
    /* Shutdown does not wait for a spinner. */
    rig_capacity(&g,2);
    CHECK(aios_pool_set_spin(g.pool,AIOS_POOL_SPIN_MAX)==AIOS_OK);
    t.user=&j;CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
    rig_finish(&g);rig_shut(&g);
}
/* Work that never comes while the worker looks for it is looked for ever less. */
static void test_spin_backoff(void) {
    rig g;rig_config c=config(1,1);
    rig_open(&g,&c);rig_capacity(&g,1);
    CHECK(aios_pool_set_spin(g.pool,1000)==AIOS_OK);
    job j=open_job();
    aios_task t=rig_task(&g,0,job_run,&j);aios_task_id id;
    aios_pool_direct_stats d;
    rig_wait_parked(&g);
    for(int i=0;i<375;i++) {
        CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
        CHECK(aios_pool_wait(g.pool,id,AIOS_WAIT_FOREVER)==AIOS_OK);
        rig_wait_parked(&g);
    }
    CHECK(aios_pool_get_direct_stats(g.pool,&d)==AIOS_OK);
    CHECK(d.spins==9 && !d.spin_hits);              /* 1+1+3+7+15+31+63+127+127 */
    CHECK(aios_pool_set_spin(g.pool,1000)==AIOS_OK);              /* starts afresh */
    CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
    CHECK(aios_pool_wait(g.pool,id,AIOS_WAIT_FOREVER)==AIOS_OK);
    rig_wait_parked(&g);
    CHECK(aios_pool_get_direct_stats(g.pool,&d)==AIOS_OK && d.spins==10);
    rig_finish(&g);rig_shut(&g);
}
/* The pool takes its mutex the way it is told to, also while its workers run. */
static atomic_uint taken;
static int counting_lock(void *context,void *mutex) {
    atomic_fetch_add(&taken,1);
    return aios_posix_lock_briefly(context,mutex);
}
static void test_lock(void) {
    rig g;rig_config c=config(2,2);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    CHECK(aios_pool_set_lock(NULL,counting_lock)==AIOS_INVALID);
    job j=open_job();
    aios_task t=rig_task(&g,0,job_run,&j);aios_task_id id;
    static const aios_pool_lock ways[]={counting_lock,aios_posix_lock_briefly,NULL};
    for(int i=0;i<300;i++) {
        CHECK(aios_pool_set_lock(g.pool,ways[i%3])==AIOS_OK);
        CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
        CHECK(aios_pool_wait(g.pool,id,AIOS_WAIT_FOREVER)==AIOS_OK);
    }
    CHECK(atomic_load(&j.entered)==300);
    rig_wait_parked(&g);
    /* NULL has brought back the platform's own: nothing is counted any more. */
    unsigned before=atomic_load(&taken);
    CHECK(before>=200);                       /* two calls at least in each of its rounds */
    CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
    CHECK(aios_pool_wait(g.pool,id,AIOS_WAIT_FOREVER)==AIOS_OK && atomic_load(&taken)==before);
    rig_finish(&g);rig_shut(&g);
}
/* Somebody else holds the mutex for longer than the brief look: it sleeps, and gets it. */
static atomic_int held;
static void *hold(void *mutex) {
    struct timespec t={0,3000000};
    MUST(pthread_mutex_lock(mutex)==0);atomic_store(&held,1);
    nanosleep(&t,NULL);
    atomic_store(&held,0);MUST(pthread_mutex_unlock(mutex)==0);
    return NULL;
}
static void test_lock_briefly(void) {
    aios_platform p;void *m=NULL;pthread_t other;
    CHECK(aios_posix_platform(&p)==AIOS_OK && p.mutex_create(p.context,&m)==0);
    CHECK(aios_posix_lock_briefly(p.context,m)==0 && p.mutex_unlock(p.context,m)==0);
    MUST(pthread_create(&other,NULL,hold,m)==0);
    AWAIT(atomic_load(&held));
    CHECK(aios_posix_lock_briefly(p.context,m)==0);
    CHECK(!atomic_load(&held) && p.mutex_unlock(p.context,m)==0);
    MUST(pthread_join(other,NULL)==0);
    p.mutex_destroy(p.context,m);
}
/* What a taker spares itself and the worker by looking first. */
static aios_thread_ops plain;static atomic_uint sleeps;
static int asleep(void *c,void *cond,void *mutex){atomic_fetch_add(&sleeps,1);return plain.cond_wait(c,cond,mutex);}
static int asleep_for(void *c,void *cond,void *mutex,uint64_t n){atomic_fetch_add(&sleeps,1);return plain.cond_timedwait(c,cond,mutex,n);}
static void test_look(void) {
    rig g;rig_config c=config(2,2);
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_thread_ops counted=plain=g.ops;counted.cond_wait=asleep;counted.cond_timedwait=asleep_for;
    aios_async_config a;memset(&a,0,sizeof(a));a.capacity=16;aios_async *s;
    CHECK(aios_async_create(&counted,&a,g.pool,&s)==AIOS_OK);
    CHECK(aios_async_set_spin(NULL,0)==AIOS_INVALID && aios_async_set_spin(s,AIOS_POOL_SPIN_MAX+1)==AIOS_INVALID);
    CHECK(aios_async_set_spin(s,AIOS_POOL_SPIN_MAX)==AIOS_OK);
    job j=open_job();aios_request_spec q=spec(&g,0,&j,0);aios_completion d;uint32_t n;
    for(int i=0;i<2000;i++) {
        aios_request r=submit(s,&q);
        if(i%2)MUST(aios_async_wait(s,r,AIOS_WAIT_FOREVER,&d)==AIOS_OK);
        else MUST(aios_async_take(s,&d,1,AIOS_WAIT_FOREVER,&n)==AIOS_OK && n==1);
        MUST(d.request.serial==r.serial);
    }
    CHECK(atomic_load(&sleeps)<2000);
    /* Nothing comes: the time given is what counts, and a look is taken ever more rarely. */
    unsigned before=atomic_load(&sleeps);
    CHECK(aios_async_take(s,&d,1,0,&n)==AIOS_BUSY && atomic_load(&sleeps)==before);
    for(int i=0;i<20;i++)MUST(aios_async_take(s,&d,1,1000,&n)==AIOS_BUSY && !n);
    CHECK(atomic_load(&sleeps)>=before+15);
    /* Somebody else's completion is no reason to go home. */
    job shut=closed_job();aios_request_spec w=spec(&g,1,&shut,0);
    aios_request first=submit(s,&w),other=submit(s,&q);
    atomic_store(&shut.open,OPEN);
    CHECK(aios_async_wait(s,first,AIOS_WAIT_FOREVER,&d)==AIOS_OK && d.request.serial==first.serial);
    CHECK(aios_async_wait(s,other,AIOS_WAIT_FOREVER,&d)==AIOS_OK && d.request.serial==other.serial);
    CHECK(aios_async_close(s,AIOS_POOL_DRAIN)==AIOS_OK && aios_async_take(s,&d,1,AIOS_WAIT_FOREVER,&n)==AIOS_REFUSED);
    CHECK(aios_async_destroy(s)==AIOS_OK);
    rig_finish(&g);rig_shut(&g);
}
static void functional(void) {
    test_completion();
    test_backpressure();
    test_cancellation();
    test_deferred();
    test_dependencies();
    test_ordering();
    test_groups();
    test_notification();
    test_zero_and_close();
}
/* The last completion is taken while the call that announced it is still on its way back:
   everything asked of the caller is done, so destroying succeeds, once that has returned. */
static atomic_int slow_open,slow_in,slow_out;
static void slow_notify(void *user) {
    (void)user;
    atomic_store(&slow_in,1);
    while(!atomic_load(&slow_open))rig_nap();
    atomic_store(&slow_out,1);
}
static int nothing(void *user,aios_lane_view *v){(void)user;(void)v;return AIOS_TASK_DONE;}
static void *let_go(void *user) {
    (void)user;
    for(int i=0;i<200;i++)rig_nap();
    atomic_store(&slow_open,1);
    return NULL;
}
static void test_slow_notify(void) {
    rig g;rig_config c=config(1,1);
    rig_open(&g,&c);rig_capacity(&g,1);
    aios_async *s;aios_request q;aios_completion o;uint32_t n=0;pthread_t t;
    CHECK(aios_async_create(&g.ops,&(aios_async_config){.capacity=2,.notify=slow_notify},g.pool,&s)==AIOS_OK);
    aios_request_spec spec={.context=g.context[0],.run=nothing,.width=1};
    CHECK(aios_async_submit(s,&spec,&q)==AIOS_OK);
    AWAIT(atomic_load(&slow_in));
    CHECK(aios_async_take(s,&o,1,0,&n)==AIOS_OK && n==1 && aios_async_close(s,AIOS_POOL_DRAIN)==AIOS_OK);
    MUST(pthread_create(&t,NULL,let_go,NULL)==0);
    CHECK(!atomic_load(&slow_out) && aios_async_destroy(s)==AIOS_OK && atomic_load(&slow_out));
    MUST(pthread_join(t,NULL)==0);
    rig_finish(&g);rig_shut(&g);
}
int main(void) {
    test_arguments();
    test_slow_notify();
    functional();
    look=AIOS_POOL_SPIN_MAX;functional();
    test_look();
    test_parked_tasks();
    test_execute();
    test_spin();
    test_spin_backoff();
    test_lock();
    test_lock_briefly();
    SUITE_END("async");
    return 0;
}
