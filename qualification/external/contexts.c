/* S9D: contexts that have nothing to do with each other, except what they share on purpose. */
#include "fixture.h"

#define N 64
static host h;static table t;static actor a[N];
static uint32_t resident(void){uint32_t n;OK(aios_registry_count(h.registry,&n));return n;}
static void submit(actor *x,uint32_t flags,aios_request *r) {
    int rc;const aios_request_spec w={.context=x->context,.run=actor_step,.user=x,.width=1,.flags=AIOS_TASK_ORDERED|flags};
    while((rc=aios_async_submit(h.async,&w,r))==AIOS_BUSY)rest_ns(20000);
    OK(rc);
}
static uint32_t outcome(aios_request r){aios_completion c;OK(aios_async_wait(h.async,r,PATIENCE,&c));return c.outcome;}
/* n steps for each of some contexts, all in flight at once. */
static void everybody(uint32_t from,uint32_t to,uint32_t n) {
    static aios_request r[N][8];NEED(n<=8);
    for(uint32_t k=0;k<n;k++)for(uint32_t i=from;i<to;i++)submit(&a[i],0,&r[i][k]);
    for(uint32_t i=from;i<to;i++)for(uint32_t k=0;k<n;k++)NEED(outcome(r[i][k])==AIOS_TASK_COMPLETED);
}
/* --- one that waits, inside or outside a callback -------------------------- */
typedef struct {actor *x;atomic_uint entered,open,runs;} door;
static int inside(void *user,aios_lane_view *lane) {
    door *d=user;atomic_store(&d->entered,1);
    while(!atomic_load(&d->open) && !aios_lane_cancel_requested(lane))rest_ns(50000);
    return actor_step(d->x,lane);
}
static int outside(void *user,aios_lane_view *lane) {
    /* Counted once it has looked: who opens after that has to continue it. */
    door *d=user;const unsigned open=atomic_load(&d->open);atomic_fetch_add(&d->runs,1);
    return open?actor_step(d->x,lane):AIOS_TASK_DEFER;
}
static void progress(void) {
    door in={.x=&a[0]},off={.x=&a[1]};aios_request busy,parked,behind;
    state before;memcpy(&before,a[1].s,sizeof(before));
    OK(aios_async_submit(h.async,&(aios_request_spec){.context=a[0].context,.run=inside,.user=&in,.width=1,.flags=AIOS_TASK_ORDERED},&busy));
    OK(aios_async_submit(h.async,&(aios_request_spec){.context=a[1].context,.run=outside,.user=&off,.width=1,
        .flags=AIOS_TASK_ORDERED|AIOS_TASK_DEFERRABLE},&parked));
    submit(&a[1],0,&behind);                           /* waits for the one before it, and only that */
    AWAIT(atomic_load(&in.entered) && atomic_load(&off.runs));
    for(int k=0;k<8;k++)everybody(2,N,8);              /* 64 steps each beside the two */
    for(uint32_t i=2;i<N;i++)NEED(actor_agrees(&a[i],i,64));
    checks+=N-2;
    /* A suspended context is one whose work waits: nothing of it runs, everything of it stays. */
    aios_context_status s;OK(aios_context_get_status(h.authority,a[1].context,&s));
    CHECK(atomic_load(&off.runs)==1 && !memcmp(&before,a[1].s,sizeof(before)) && s.blocks==1 && s.references==1);
    CHECK(aios_context_retire(h.authority,a[1].context)==AIOS_BUSY);
    atomic_store(&off.open,1);OK(aios_async_resume(h.async,parked));
    CHECK(outcome(parked)==AIOS_TASK_COMPLETED && outcome(behind)==AIOS_TASK_COMPLETED && actor_agrees(&a[1],1,2));
    CHECK(atomic_load(&off.runs)==2 && actor_agrees(&a[0],0,0));
    atomic_store(&in.open,1);
    CHECK(outcome(busy)==AIOS_TASK_COMPLETED && actor_agrees(&a[0],0,1));
}
/* --- ends: in good order, and with work left ------------------------------- */
static void leave(void) {
    aios_reference owned[2];void *w;aios_resource r;
    /* The table of the application and a resource of context 2 outlive those who used them. */
    OK(aios_resource_create(h.directory,&(aios_resource_spec){.type=3,.bytes=4096,.owner=a[2].context,.public_rights=AIOS_RIGHT_READ},&r,&w));
    memset(w,0x5a,4096);OK(aios_resource_seal(h.directory,&a[2].context,r,NULL));
    OK(aios_resource_acquire(h.directory,r,&a[3].context,AIOS_RIGHT_READ,&owned[0]));
    door d={.x=&a[4]};aios_request q[3];uint32_t left=0;
    OK(aios_async_submit(h.async,&(aios_request_spec){.context=a[4].context,.run=outside,.user=&d,.width=1,
        .flags=AIOS_TASK_ORDERED|AIOS_TASK_DEFERRABLE},&q[0]));
    submit(&a[4],0,&q[1]);submit(&a[5],0,&q[2]);
    AWAIT(atomic_load(&d.runs));
    CHECK(aios_context_retire(h.authority,a[4].context)==AIOS_BUSY);
    /* Its end concerns its own requests, not the one of context 5. */
    CHECK(aios_async_end_context(h.async,a[4].context,AIOS_POOL_CANCEL,&left)==AIOS_BUSY && left==2);
    CHECK(outcome(q[0])==AIOS_TASK_CANCELLED && outcome(q[1])==AIOS_TASK_CANCELLED && outcome(q[2])==AIOS_TASK_COMPLETED);
    OK(aios_async_end_context(h.async,a[4].context,AIOS_POOL_CANCEL,&left));CHECK(!left);
    const aios_drone old=a[4].context;const uint32_t n=resident();
    OK(aios_context_retire(h.authority,a[4].context));OK(aios_context_retire(h.authority,a[2].context));
    CHECK(resident()==n-2);
    const void *p;size_t bytes;void *z;aios_request x;
    OK(aios_reference_data(h.directory,owned[0],&p,&bytes));CHECK(p==w && ((const uint8_t*)p)[4095]==0x5a);
    /* The handle is dead for good, also when the place has a new tenant. */
    actor_open(&a[2],&h,t.resource,2);actor_open(&a[4],&h,t.resource,4);
    CHECK(aios_context_get_state(h.authority,old,&z)==AIOS_STALE && aios_context_retire(h.authority,old)==AIOS_STALE);
    CHECK(aios_async_submit(h.async,&(aios_request_spec){.context=old,.run=actor_step,.user=&a[4],.width=1},&x)==AIOS_STALE);
    aios_block b;CHECK(aios_memory_allocate(h.memory,old,64,0,&b,&z)==AIOS_FOREIGN);      /* has no budget */
    CHECK(actor_agrees(&a[5],5,65) && actor_agrees(&a[4],4,0) && actor_agrees(&a[63],63,64));
    OK(aios_reference_release(h.directory,&a[3].context,owned[0]));
}
/* --- every condition a request and a context can be in, as the runtime names it -- */
static void conditions(void) {
    aios_async_stats s;aios_pool_stats p;aios_lane_status l;
    host_lanes(&h,1);
    door in={.x=&a[10]},off={.x=&a[11]};aios_request r[5];
    OK(aios_async_submit(h.async,&(aios_request_spec){.context=a[11].context,.run=outside,.user=&off,.width=1,.flags=AIOS_TASK_DEFERRABLE},&r[0]));
    AWAIT(atomic_load(&off.runs) && aios_pool_get_stats(h.pool,&p)==AIOS_OK && p.deferred==1);
    OK(aios_async_submit(h.async,&(aios_request_spec){.context=a[10].context,.run=inside,.user=&in,.width=1,.flags=AIOS_TASK_ORDERED},&r[1]));
    AWAIT(atomic_load(&in.entered));
    submit(&a[10],0,&r[2]);submit(&a[12],0,&r[3]);
    OK(aios_async_submit(h.async,&(aios_request_spec){.context=a[13].context,.run=actor_step,.user=&a[13],.width=1,.after_count=1,.after={r[3]}},&r[4]));
    OK(aios_pool_get_stats(h.pool,&p));OK(aios_async_get_stats(h.async,&s));OK(aios_authority_lanes(h.authority,&l));
    /* running, held behind its own context, ready without a lane, waiting for another, deferred */
    CHECK(p.running==1 && p.held==1 && p.ready==1 && p.deferred==2 && p.unfinished==5);
    CHECK(s.pending==5 && s.waiting==1 && !s.ready && l.executing==1);
    CHECK(aios_async_cancel(h.async,r[0])==AIOS_OK);
    CHECK(aios_async_cancel(h.async,r[1])==AIOS_BUSY);          /* asked, and heeds it by finishing its step */
    OK(aios_async_get_stats(h.async,&s));CHECK(s.ready>=1);
    CHECK(outcome(r[0])==AIOS_TASK_CANCELLED);
    for(int i=1;i<5;i++)CHECK(outcome(r[i])==AIOS_TASK_COMPLETED);
    CHECK(aios_async_cancel(h.async,r[3])==AIOS_STALE);
    aios_completion c;CHECK(aios_async_wait(h.async,r[3],0,&c)==AIOS_STALE);
    host_lanes(&h,4);
}
/* --- contexts, workers, lanes, requests and width are numbers of their own ---- */
static atomic_uint now_inside,most_inside,widest;
static int wide(void *user,aios_lane_view *lane) {
    (void)user;uint32_t n=atomic_fetch_add(&now_inside,1)+1,m=atomic_load(&most_inside);
    while(n>m && !atomic_compare_exchange_weak(&most_inside,&m,n)){}
    m=atomic_load(&widest);while(lane->width>m && !atomic_compare_exchange_weak(&widest,&m,lane->width)){}
    rest_ns(200000);lane->operations=lane->width;atomic_fetch_sub(&now_inside,1);
    return AIOS_TASK_DONE;
}
static void numbers(void) {
    static const uint32_t lanes[]={4,1,3,2,4};
    for(size_t k=0;k<sizeof(lanes)/sizeof(*lanes);k++) {
        host_lanes(&h,lanes[k]);
        AWAIT(!atomic_load(&now_inside));atomic_store(&most_inside,0);
        aios_request r[128];
        for(uint32_t i=0;i<128;i++)OK(aios_async_submit(h.async,&(aios_request_spec){.context=a[i%N].context,.run=wide,.width=1+i%8},&r[i]));
        for(uint32_t i=0;i<128;i++)NEED(outcome(r[i])==AIOS_TASK_COMPLETED);
        aios_pool_stats p;OK(aios_pool_get_stats(h.pool,&p));
        CHECK(atomic_load(&most_inside)<=lanes[k] && resident()==N && p.workers==4);
    }
    CHECK(atomic_load(&widest)==8);            /* one callback on one lane, however wide */
}
/* --- ports, for those who want them ------------------------------------------ */
static void talk(void) {
    aios_port box,news;aios_exchange_stats e;
    OK(aios_channel_create(h.exchange,&(aios_channel_config){.owner=a[20].context,.capacity=4,.message_bytes=16},&box));
    OK(aios_publication_create(h.exchange,&(aios_publication_config){.owner=a[21].context,.retain=1,.rights=AIOS_RIGHT_READ},&news));
    aios_reference seen[2];uint64_t version;const void *p,*q;size_t bytes;
    for(uint32_t v=0;v<2;v++) {
        aios_resource r;aios_reference mine;void *w;
        OK(aios_resource_create(h.directory,&(aios_resource_spec){.type=v,.bytes=256,.owner=a[21].context,.flags=AIOS_RESOURCE_TRANSIENT},&r,&w));
        memset(w,(int)v+1,256);OK(aios_resource_seal(h.directory,&a[21].context,r,&mine));
        OK(aios_publication_publish(h.exchange,news,&a[21].context,mine,&version));
        CHECK(aios_reference_data(h.directory,mine,&p,&bytes)==AIOS_STALE);          /* it moved */
        OK(aios_publication_acquire(h.exchange,news,&a[22+v].context,0,&seen[v],&version));CHECK(version==v+1);
    }
    /* Whoever holds the old version keeps it, unchanged, beside the new one. */
    OK(aios_reference_data(h.directory,seen[0],&p,&bytes));OK(aios_reference_data(h.directory,seen[1],&q,&bytes));
    CHECK(p!=q && ((const uint8_t*)p)[255]==1 && ((const uint8_t*)q)[255]==2);
    for(uint64_t i=0;i<4;i++)OK(aios_channel_send(h.exchange,box,&a[22].context,&(aios_message_spec){.data=&i,.bytes=sizeof(i),.tag=i},NULL));
    CHECK(aios_channel_send(h.exchange,box,&a[22].context,&(aios_message_spec){.tag=9},NULL)==AIOS_BUSY);
    aios_message m;uint64_t v;
    CHECK(aios_channel_receive(h.exchange,box,&a[23].context,&v,sizeof(v),&m)==AIOS_FOREIGN);
    for(uint64_t i=0;i<3;i++){OK(aios_channel_receive(h.exchange,box,&a[20].context,&v,sizeof(v),&m));CHECK(v==i && m.tag==i);}
    /* The end of an owner ends its ports; what others hold of them stays. */
    OK(aios_context_retire(h.authority,a[20].context));OK(aios_context_retire(h.authority,a[21].context));
    OK(aios_reference_data(h.directory,seen[1],&q,&bytes));CHECK(((const uint8_t*)q)[0]==2);
    CHECK(aios_channel_send(h.exchange,box,&a[22].context,&(aios_message_spec){.tag=9},NULL)==AIOS_STALE);
    OK(aios_exchange_get_stats(h.exchange,&e));
    CHECK(e.messages_accepted==4 && e.messages_delivered==3 && e.messages_discarded==1 && !e.messages_queued);
    CHECK(e.versions_published==2 && e.versions_discarded==2 && !e.versions_retained && !e.ports);
    for(int i=0;i<2;i++)OK(aios_reference_release(h.directory,&a[22+i].context,seen[i]));
    actor_open(&a[20],&h,t.resource,20);actor_open(&a[21],&h,t.resource,21);
}
void stage_contexts(void) {
    host_open(&h,&(host_options){.lanes=4,.contexts=N,.requests=8*N,.private_bytes=MIB});
    table_open(&t,&h,TABLE_WORDS);
    for(uint32_t i=0;i<N;i++)actor_open(&a[i],&h,t.resource,i);
    host_lanes(&h,4);
    progress();leave();conditions();numbers();talk();
    aios_async_stats s;OK(aios_async_get_stats(h.async,&s));
    CHECK(s.accepted==s.completed+s.failed+s.cancelled && s.taken==s.accepted && !s.failed && !s.duplicates);
    for(uint32_t i=0;i<N;i++)OK(aios_context_retire(h.authority,a[i].context));
    table_close(&t,&h);host_close(&h);
}
