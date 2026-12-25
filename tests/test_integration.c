/* The runtime as the substrate of an application that has its own state, its own
 * order of things and its own idea of what is ready: state found from a context, the
 * end of a context, suspension, listening, and dependency graphs whose results must be
 * those of a serial calculation, also with capacity taken away in the middle. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "aios/async.h"
#include "aios/control.h"
#include <string.h>

#define CONTEXTS 8
static rig g;static aios_async *s;
static void open_all(uint32_t lanes,uint32_t capacity) {
    rig_config c={.lanes=lanes,.contexts=CONTEXTS,.memory={4*MIB,256,0},.private_bytes=65536,.directory={16,64}};
    c.pool.queue_capacity=256;c.pool.deferrable_capacity=256;c.pool.scratch_bytes=4096;
    rig_open(&g,&c);
    CHECK(aios_async_create(&g.ops,&(aios_async_config){.capacity=capacity},g.pool,&s)==AIOS_OK);
    rig_capacity(&g,lanes);
}
static aios_async_stats stats(void) {
    aios_async_stats x;
    MUST(aios_async_get_stats(s,&x)==AIOS_OK && !x.duplicates);
    MUST(x.accepted==x.completed+x.failed+x.cancelled+x.pending && x.completed+x.failed+x.cancelled==x.taken+x.ready);
    return x;
}
static void shut_all(void) {
    aios_async_stats x=stats();
    CHECK(!x.pending && !x.ready && x.accepted==x.taken);
    CHECK(aios_async_close(s,AIOS_POOL_DRAIN)==AIOS_OK && aios_async_destroy(s)==AIOS_OK);
    rig_finish(&g);rig_shut(&g);
}
static aios_request_spec spec(uint32_t context,aios_task_run run,void *user,uint32_t flags) {
    return (aios_request_spec){.context=g.context[context],.run=run,.user=user,.width=1,.flags=flags};
}
static aios_request submit(const aios_request_spec *q) {
    aios_request r;MUST(aios_async_submit(s,q,&r)==AIOS_OK);return r;
}
static aios_completion one(void) {
    aios_completion c;uint32_t n;MUST(aios_async_take(s,&c,1,RIG_LIMIT_NS,&n)==AIOS_OK && n==1);return c;
}

/* --- state and end of a context ------------------------------------------ */
typedef struct {atomic_uint runs;uint32_t number;} own;
static int find_state(void *user,aios_lane_view *v) {
    void *p=NULL;(void)user;
    if(aios_context_get_state(g.authority,v->context,&p)!=AIOS_OK || !p)return -1;
    atomic_fetch_add(&((own*)p)->runs,1);
    return AIOS_TASK_DONE;
}
static int until_cancelled(void *user,aios_lane_view *v) {
    atomic_store((atomic_int*)user,1);
    AWAIT(aios_lane_cancel_requested(v));
    return -7;
}
static void contexts(void) {
    open_all(2,64);
    own mine[CONTEXTS];void *p=&p;
    memset(mine,0,sizeof(mine));
    CHECK(aios_context_get_state(g.authority,g.context[0],&p)==AIOS_OK && !p);
    CHECK(aios_context_set_state(NULL,g.context[0],mine)==AIOS_INVALID && aios_context_get_state(g.authority,g.context[0],NULL)==AIOS_INVALID);
    aios_drone wrong=g.context[0];wrong.registry_id++;
    CHECK(aios_context_set_state(g.authority,wrong,mine)==AIOS_FOREIGN && aios_context_get_state(g.authority,(aios_drone){0},&p)==AIOS_FOREIGN);
    for(uint32_t i=0;i<CONTEXTS;i++)CHECK(aios_context_set_state(g.authority,g.context[i],&mine[i])==AIOS_OK);
    for(uint32_t i=0;i<40;i++) {
        aios_request_spec q=spec(i%CONTEXTS,find_state,NULL,0);(void)submit(&q);
        CHECK(one().outcome==AIOS_TASK_COMPLETED);
    }
    for(uint32_t i=0;i<CONTEXTS;i++)CHECK(atomic_load(&mine[i].runs)==5);
    /* An old handle does not reach the state of whoever has its place now. */
    aios_drone old=g.context[3];
    CHECK(aios_context_retire(g.authority,old)==AIOS_OK);
    CHECK(aios_context_get_state(g.authority,old,&p)==AIOS_STALE && !p && aios_context_set_state(g.authority,old,mine)==AIOS_STALE);
    CHECK(aios_context_admit(g.authority,&(aios_context_config){65536},&g.context[3])==AIOS_OK && g.context[3].slot==old.slot);
    CHECK(aios_context_get_state(g.authority,g.context[3],&p)==AIOS_OK && !p);

    /* Ending one context: one request running, one behind it, one deferred for good, one
       waiting for that, one completed. The others keep theirs. */
    uint32_t left=9;
    CHECK(aios_async_end_context(NULL,g.context[0],AIOS_POOL_DRAIN,&left)==AIOS_INVALID && !left);
    CHECK(aios_async_end_context(s,g.context[0],(aios_pool_close_mode)7,&left)==AIOS_INVALID);
    CHECK(aios_async_end_context(s,g.context[0],AIOS_POOL_CANCEL,&left)==AIOS_OK && !left);
    aios_request_spec q=spec(0,find_state,NULL,0);(void)submit(&q);
    AWAIT(stats().ready==1);
    atomic_int running;atomic_init(&running,0);
    q=spec(0,until_cancelled,&running,AIOS_TASK_ORDERED);aios_request r=submit(&q);
    q=spec(0,find_state,NULL,AIOS_TASK_ORDERED);(void)submit(&q);
    q=spec(0,find_state,NULL,0);q.after[0]=r;q.after_count=1;(void)submit(&q);
    q=spec(1,find_state,NULL,0);q.after[0]=r;q.after_count=1;(void)submit(&q);
    AWAIT(atomic_load(&running));
    CHECK(aios_async_end_context(s,g.context[0],AIOS_POOL_DRAIN,&left)==AIOS_BUSY && left==4 && stats().cancelled==0);
    CHECK(aios_context_retire(g.authority,g.context[0])==AIOS_BUSY);
    CHECK(aios_async_end_context(s,g.context[0],AIOS_POOL_CANCEL,NULL)==AIOS_BUSY);
    uint32_t outcome[2][3]={{0}};
    for(int i=0;i<5;i++) {
        aios_completion c=one();
        MUST(c.outcome<3);outcome[c.context.slot==g.context[1].slot][c.outcome]++;
        if(c.outcome==AIOS_TASK_FAILED)CHECK(c.code==-7);
    }
    CHECK(outcome[0][AIOS_TASK_COMPLETED]==1 && outcome[0][AIOS_TASK_FAILED]==1 && outcome[0][AIOS_TASK_CANCELLED]==2);
    CHECK(outcome[1][AIOS_TASK_COMPLETED]==1 && atomic_load(&mine[1].runs)==6);
    CHECK(aios_async_end_context(s,g.context[0],AIOS_POOL_CANCEL,&left)==AIOS_OK && !left);
    CHECK(aios_context_retire(g.authority,g.context[0])==AIOS_OK);
    CHECK(aios_async_end_context(s,g.context[0],AIOS_POOL_DRAIN,&left)==AIOS_OK && !left);
    CHECK(aios_context_admit(g.authority,&(aios_context_config){65536},&g.context[0])==AIOS_OK);
    shut_all();
}

/* --- suspension with what there is ---------------------------------------- */
static int count(void *user,aios_lane_view *v){(void)v;atomic_fetch_add((atomic_uint*)user,1);return AIOS_TASK_DONE;}
typedef struct {atomic_int go;atomic_uint tries;} gate;
static int pass(void *user,aios_lane_view *v) {
    gate *x=user;(void)v;
    atomic_fetch_add(&x->tries,1);
    return atomic_load(&x->go)?AIOS_TASK_DONE:AIOS_TASK_DEFER;
}
/* What waits for a cancelled request is free to start, unless it is being cancelled as well. */
static int park(void *user,aios_lane_view *l){(void)user;(void)l;return AIOS_TASK_DEFER;}
static int count_run(void *user,aios_lane_view *l){(void)l;atomic_fetch_add((atomic_uint*)user,1);return AIOS_TASK_DONE;}
static void ending(void) {
    open_all(4,128);
    atomic_uint theirs,others;atomic_init(&theirs,0);atomic_init(&others,0);
    for(int round=0;round<200;round++) {
        aios_async *t=s;aios_completion c[64];uint32_t n=0;const int whole=round%2;
        if(whole)CHECK(aios_async_create(&g.ops,&(aios_async_config){.capacity=64},g.pool,&t)==AIOS_OK);
        aios_request first,r;
        aios_request_spec q=spec(0,park,NULL,AIOS_TASK_ORDERED|AIOS_TASK_DEFERRABLE);
        MUST(aios_async_submit(t,&q,&first)==AIOS_OK);
        r=first;
        for(uint32_t i=0;i<40;i++) {           /* a chain of either kind behind it */
            q=spec(0,count_run,&theirs,i%2?0:AIOS_TASK_ORDERED);
            if(i%2){q.after[0]=r;q.after_count=1;}
            aios_request x;MUST(aios_async_submit(t,&q,&x)==AIOS_OK);
            if(i%2)r=x;
        }
        q=spec(1,count_run,&others,0);q.after[0]=first;q.after_count=1;
        MUST(aios_async_submit(t,&q,&r)==AIOS_OK);
        MUST((whole?aios_async_close(t,AIOS_POOL_CANCEL):aios_async_end_context(t,g.context[0],AIOS_POOL_CANCEL,NULL))==AIOS_BUSY);
        uint32_t cancelled=0;
        for(uint32_t left=42;left;left-=n) {
            MUST(aios_async_take(t,c,64,RIG_LIMIT_NS,&n)==AIOS_OK);
            for(uint32_t i=0;i<n;i++)cancelled+=c[i].outcome==AIOS_TASK_CANCELLED;
        }
        CHECK(cancelled==(whole?42u:41u));
        if(whole)CHECK(aios_async_destroy(t)==AIOS_OK);
    }
    CHECK(!atomic_load(&theirs) && atomic_load(&others)==100);
    shut_all();
}

static void suspension(void) {
    open_all(2,128);
    atomic_uint runs[CONTEXTS];gate x;
    for(int i=0;i<CONTEXTS;i++)atomic_init(&runs[i],0);
    atomic_init(&x.go,0);atomic_init(&x.tries,0);
    aios_block block;void *memory;
    CHECK(aios_memory_allocate(g.memory,g.context[0],4096,0,&block,&memory)==AIOS_OK);
    memset(memory,0x5a,4096);
    /* Work already described waits in its order behind a gate; other contexts go on. */
    aios_request_spec q=spec(0,pass,&x,AIOS_TASK_ORDERED|AIOS_TASK_DEFERRABLE);
    aios_request held=submit(&q);
    for(int i=0;i<10;i++){q=spec(0,count,&runs[0],AIOS_TASK_ORDERED);(void)submit(&q);}
    AWAIT(rig_stats(&g).deferred==1);
    for(int k=0;k<30;k++){q=spec(1+(uint32_t)k%3,count,&runs[1+k%3],AIOS_TASK_ORDERED);(void)submit(&q);CHECK(one().outcome==AIOS_TASK_COMPLETED);}
    CHECK(!atomic_load(&runs[0]) && atomic_load(&runs[1])==10 && atomic_load(&runs[2])==10 && atomic_load(&runs[3])==10);
    /* The end of another context changes nothing for it either. */
    CHECK(aios_context_retire(g.authority,g.context[3])==AIOS_OK);
    CHECK(aios_context_admit(g.authority,&(aios_context_config){65536},&g.context[3])==AIOS_OK);
    /* Nor does zero entitlement, during which it is resumed. */
    rig_capacity(&g,0);
    atomic_store(&x.go,1);
    CHECK(aios_async_resume(s,held)==AIOS_OK);
    rig_wait_parked(&g);
    CHECK(!atomic_load(&runs[0]) && atomic_load(&x.tries)==1 && stats().pending==11);
    aios_context_status now;
    CHECK(aios_context_get_status(g.authority,g.context[0],&now)==AIOS_OK && now.private_used_bytes==4096);
    rig_capacity(&g,2);
    CHECK(one().request.serial==held.serial);
    for(int i=0;i<10;i++)CHECK(one().outcome==AIOS_TASK_COMPLETED);
    CHECK(atomic_load(&runs[0])==10 && atomic_load(&x.tries)==2);
    for(int i=0;i<4096;i++)MUST(((unsigned char*)memory)[i]==0x5a);
    /* A context with nothing submitted needs no worker: they all sleep. */
    rig_wait_parked(&g);
    CHECK(aios_memory_free(g.memory,g.context[0],block)==AIOS_OK);
    shut_all();
}

/* --- listening ------------------------------------------------------------ */
typedef struct {
    aios_control *control;aios_control_listener *self,*other;
    uint32_t changes,requests,lanes,cause;int drain;
    int leave;                                 /* what it does when called */
} ear;
static void changed(void *user,const aios_entitlement *e) {
    ear *x=user;
    x->changes++;x->lanes=e->permitted?e->lane_ceiling:0;x->drain=(int)e->drain;
    if(x->leave==1){MUST(aios_control_unlisten(x->self)==AIOS_BUSY);}
    if(x->leave==2 && x->other){MUST(aios_control_unlisten(x->other)==AIOS_OK);x->other=NULL;}
}
static void asked(void *user,const aios_reclaim_request *r){ear *x=user;x->requests++;x->cause=r->cause;}
static double cores;static aios_pressure pressure;
static int source(void *user,aios_resource_sample *out) {
    (void)user;uint64_t t=atomic_fetch_add(&rig_clock,1)+1;
    *out=(aios_resource_sample){t,t+1000000,2048*MIB,cores,0,pressure,AIOS_SAMPLE_FRESH};
    return AIOS_OK;
}
static void listening(void) {
    open_all(4,16);
    aios_control *c;
    cores=4;pressure=AIOS_PRESSURE_NORMAL;
    CHECK(aios_control_create(NULL,&(aios_control_config){.interval_ns=1000,.sample=source},g.fms,&c)==AIOS_OK);
    ear a,b;memset(&a,0,sizeof(a));memset(&b,0,sizeof(b));
    aios_control_listener *l;
    CHECK(aios_control_listen(c,&(aios_control_listener_config){0},&l)==AIOS_INVALID && !l);
    CHECK(aios_control_listen(NULL,&(aios_control_listener_config){.changed=changed},&l)==AIOS_INVALID);
    CHECK(aios_control_listen(c,&(aios_control_listener_config){.changed=changed},NULL)==AIOS_INVALID && aios_control_unlisten(NULL)==AIOS_INVALID);
    CHECK(aios_control_listen(c,&(aios_control_listener_config){asked,changed,&a},&a.self)==AIOS_OK);
    CHECK(aios_control_step(c)==AIOS_OK && a.changes==1 && a.lanes==4 && !a.drain);
    /* Only changes, and the state once for somebody new. */
    CHECK(aios_control_step(c)==AIOS_OK && a.changes==1);
    CHECK(aios_control_listen(c,&(aios_control_listener_config){.changed=changed,.user=&b},&b.self)==AIOS_OK);
    CHECK(aios_control_step(c)==AIOS_OK && a.changes==1 && b.changes==1 && b.lanes==4);
    cores=2;CHECK(aios_control_step(c)==AIOS_OK && a.lanes==2 && b.lanes==2 && a.changes==2 && !a.requests);
    pressure=AIOS_PRESSURE_CRITICAL;
    CHECK(aios_control_step(c)==AIOS_OK && !a.lanes && a.drain && a.requests==1 && a.cause==AIOS_RECLAIM_CRITICAL && b.changes==3 && !b.requests);
    aios_control_stats t;
    CHECK(aios_control_get_stats(c,&t)==AIOS_OK && t.requests==1);
    pressure=AIOS_PRESSURE_NORMAL;
    /* One cannot end itself, but another one, also the one after it. */
    b.leave=1;a.leave=2;a.other=b.self;
    b.other=NULL;
    CHECK(aios_control_step(c)==AIOS_OK && a.lanes>0 && !a.other);
    uint32_t heard=b.changes;
    cores=1;CHECK(aios_control_step(c)==AIOS_OK && b.changes==heard && a.lanes==1);
    CHECK(aios_control_destroy(c)==AIOS_BUSY);
    aios_control_listener *many[AIOS_CONTROL_LISTENERS];
    for(int i=0;i<AIOS_CONTROL_LISTENERS-1;i++)CHECK(aios_control_listen(c,&(aios_control_listener_config){.reclaim=asked,.user=&b},&many[i])==AIOS_OK);
    CHECK(aios_control_listen(c,&(aios_control_listener_config){.reclaim=asked,.user=&b},&l)==AIOS_REFUSED && !l);
    pressure=AIOS_PRESSURE_WARNING;b.requests=0;
    CHECK(aios_control_step(c)==AIOS_OK && a.requests==2 && b.requests==AIOS_CONTROL_LISTENERS-1);
    for(int i=0;i<AIOS_CONTROL_LISTENERS-1;i++)CHECK(aios_control_unlisten(many[i])==AIOS_OK);
    CHECK(aios_control_unlisten(a.self)==AIOS_OK && aios_control_destroy(c)==AIOS_OK);
    rig_capacity(&g,4);
    shut_all();
}

/* --- dependency graphs ---------------------------------------------------- */
#define NODES 1500
typedef struct {
    uint32_t id,context,flags,preds,pred[AIOS_REQUEST_AFTER];
    atomic_int *open;                          /* also waits for this, by deferring */
    uint64_t value;uint32_t runs;aios_request request;int state;    /* 1: submitted, 2: over */
} node;
static node graph[NODES],serial[NODES];
static uint64_t chained[CONTEXTS],chained_serial[CONTEXTS];     /* of the ordered nodes */
static uint64_t shared_words[256];
static uint64_t mix(uint64_t x){x^=x>>30;x*=0xbf58476d1ce4e5b9u;x^=x>>27;x*=0x94d049bb133111ebu;return x^(x>>31);}
/* What the application does with a node; the runtime knows nothing of it. */
static void calculate(node *all,node *n,uint64_t *chain) {
    uint64_t v=mix(n->id+1)^shared_words[n->id%256];
    for(uint32_t i=0;i<n->preds;i++)v=mix(v*31+all[n->pred[i]].value);
    if(n->flags&AIOS_TASK_ORDERED){chain[n->context]=mix(chain[n->context]*3+v);v^=chain[n->context];}
    n->value=v;n->runs++;
}
static int run_node(void *user,aios_lane_view *v) {
    node *n=user;
    if(n->open && !atomic_load(n->open))return AIOS_TASK_DEFER;
    calculate(graph,n,chained);
    v->operations=1;return AIOS_TASK_DONE;
}
static uint64_t seed;
static uint32_t pick(uint32_t n){seed=mix(seed+0x9e3779b97f4a7c15u);return (uint32_t)(seed%n);}
static void reset(void) {
    memset(graph,0,sizeof(graph));memset(chained,0,sizeof(chained));memset(chained_serial,0,sizeof(chained_serial));
    for(uint32_t i=0;i<NODES;i++)graph[i].id=i;
    for(uint32_t i=0;i<256;i++)shared_words[i]=mix(i+77);
}
static void depend(uint32_t n,uint32_t on){MUST(on<n && graph[n].preds<AIOS_REQUEST_AFTER);graph[n].pred[graph[n].preds++]=on;}
static int submit_node(uint32_t i) {
    node *n=&graph[i];
    aios_request_spec q=spec(n->context,run_node,n,n->flags|(n->open?AIOS_TASK_DEFERRABLE:0));
    q.after_count=n->preds;
    for(uint32_t k=0;k<n->preds;k++)q.after[k]=graph[n->pred[k]].request;
    int rc=aios_async_submit(s,&q,&n->request);
    if(rc==AIOS_OK)n->state=1;else MUST(rc==AIOS_BUSY);
    return rc==AIOS_OK;
}
static void consume(const aios_completion *c) {
    node *n=c->user;
    MUST(n->state==1 && n->request.serial==c->request.serial);      /* once each */
    n->state=2;
}
/* Submits in an order the application is free to choose and takes completions as they
   come. storm: every so many completions capacity goes and comes back. */
static void execute(uint32_t count,uint32_t storm) {
    uint32_t sent=0,over=0,since=0;
    while(over<count) {
        while(sent<count && submit_node(sent))sent++;
        aios_completion c[16];uint32_t n;
        MUST(aios_async_take(s,c,16,RIG_LIMIT_NS,&n)==AIOS_OK);
        for(uint32_t i=0;i<n;i++)consume(&c[i]);
        over+=n;since+=n;
        if(storm && since>=storm) {
            since=0;
            rig_capacity(&g,0);
            rig_wait_parked(&g);
            aios_async_stats a=stats();
            rig_nap();
            aios_async_stats b=stats();
            MUST(a.pending==b.pending && a.completed==b.completed);   /* nothing moves, nothing is lost */
            rig_capacity(&g,1+pick(4));
        }
    }
}
static void compare(uint32_t count) {
    memcpy(serial,graph,sizeof(serial));
    for(uint32_t i=0;i<count;i++){MUST(graph[i].runs==1 && graph[i].state==2);serial[i].runs=0;serial[i].value=0;}
    for(uint32_t i=0;i<count;i++)calculate(serial,&serial[i],chained_serial);
    for(uint32_t i=0;i<count;i++)MUST(serial[i].value==graph[i].value);
    CHECK(!memcmp(chained,chained_serial,sizeof(chained)));
}
static void graphs(void) {
    open_all(4,400);
    /* A chain; two chains in two contexts; a branch that joins again. */
    reset();
    for(uint32_t i=1;i<300;i++)depend(i,i-1);
    execute(300,0);compare(300);
    reset();
    for(uint32_t i=0;i<600;i++){graph[i].context=i%2;if(i>1)depend(i,i-2);}
    execute(600,0);compare(600);
    reset();
    for(uint32_t i=0;i<100;i++) {
        uint32_t b=i*5;
        if(i)depend(b,b-1);
        for(uint32_t k=1;k<4;k++){graph[b+k].context=k;depend(b+k,b);depend(b+4,b+k);}
    }
    execute(500,0);compare(500);
    /* Any graph, some of it ordered within its context, without and with interruptions. */
    for(uint32_t round=0;round<6;round++) {
        reset();seed=round;
        for(uint32_t i=0;i<NODES;i++) {
            graph[i].context=pick(CONTEXTS);graph[i].flags=pick(3)?0:AIOS_TASK_ORDERED;
            for(uint32_t k=i?pick(5):0;k>0;k--)depend(i,i-1-pick(i<40?i:40));
        }
        execute(NODES,round<2?0:40*round);compare(NODES);
        rig_capacity(&g,4);
    }
    shut_all();
}
static void waiting(void) {
    open_all(4,400);
    atomic_int open,never;atomic_init(&open,0);atomic_init(&never,0);
    /* 0..99 a chain that meets a delayed step at 50; 100..199 an unrelated one; 200 never
       becomes ready, 201 waits for it, 202 for both chains. */
    reset();
    for(uint32_t i=1;i<200;i++)if(i!=100)depend(i,i-1);
    for(uint32_t i=100;i<200;i++)graph[i].context=1;
    graph[50].open=&open;
    graph[200].open=&never;graph[200].context=2;
    graph[201].context=2;depend(201,200);
    graph[202].context=3;depend(202,99);depend(202,199);
    for(uint32_t i=0;i<203;i++)MUST(submit_node(i));
    for(int i=0;i<150;i++){aios_completion c=one();consume(&c);}
    for(uint32_t i=0;i<203;i++)CHECK((graph[i].state==2)==(i<50 || (i>=100 && i<200)));
    rig_wait_parked(&g);
    aios_async_stats a=stats();
    CHECK(a.pending==53 && !a.ready);
    rig_capacity(&g,0);
    atomic_store(&open,1);
    CHECK(aios_async_resume(s,graph[50].request)==AIOS_OK);
    rig_capacity(&g,2);
    for(int i=0;i<51;i++){aios_completion c=one();consume(&c);}
    CHECK(graph[99].state==2 && graph[202].state==2 && graph[200].state==1 && graph[201].state==1);
    /* What waits for good can be cancelled; what comes after it runs, and it is up to the
       application what it makes of that. */
    CHECK(aios_async_cancel(s,graph[200].request)==AIOS_OK);
    aios_completion c=one();CHECK(c.user==&graph[200] && c.outcome==AIOS_TASK_CANCELLED && !graph[200].runs);consume(&c);
    c=one();CHECK(c.user==&graph[201] && c.outcome==AIOS_TASK_COMPLETED);consume(&c);
    /* Groups, joined by a tree since a request waits for at most four. */
    reset();
    aios_request_spec q[64];aios_request r[64];
    for(uint32_t i=0;i<64;i++){graph[i].context=i%CONTEXTS;q[i]=spec(graph[i].context,run_node,&graph[i],0);}
    CHECK(aios_async_submit_group(s,q,64,r)==AIOS_OK);
    for(uint32_t i=0;i<64;i++){graph[i].request=r[i];graph[i].state=1;}
    uint32_t next=64;
    for(uint32_t from=0,width=64;width>1;from+=width,width/=4)
        for(uint32_t i=0;i<width/4;i++,next++){for(uint32_t k=0;k<4;k++)depend(next,from+4*i+k);MUST(submit_node(next));}
    CHECK(next==85);
    for(uint32_t i=0;i<next;i++){c=one();consume(&c);}
    compare(next);
    shut_all();
}

int main(void) {
    contexts();
    ending();
    suspension();
    listening();
    graphs();
    waiting();
    SUITE_END("integration");
    return 0;
}
