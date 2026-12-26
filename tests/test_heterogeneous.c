/* Requests that depend on each other across processors, devices, transfers and fences: what
   may run while something else does, and what may not. The clock is the test's, so whatever
   has not happened when it is looked at was not going to happen. */
#include "support/aios_test.h"
#include "support/device_rig.h"
#include "aios/async.h"
#include <string.h>

static devices_rig r;static aios_async *as;
enum {CPU=-1};
enum {COMPUTE,COPY};
typedef struct {
    int where;                             /* CPU, or a device */
    int what;uint64_t duration;
    aios_transfer_direction way;aios_transfer copy;
    aios_fence fence;                      /* ended by this, or awaited before if of a CPU step */
    aios_queue queue;                      /* generation 0: that of the device */
    int (*work)(void *);void *user;
    atomic_int runs,submitted;
    aios_request id;
    uint32_t order,outcome;int32_t code;   /* of the completion; order 0: not taken yet */
} step;
static uint32_t taken;
static int run(void *user,aios_lane_view *v) {
    step *s=user;atomic_fetch_add(&s->runs,1);
    if(s->where==CPU) {
        if(s->fence.generation) {
            int rc=aios_fence_await(r.d,s->fence,v);
            if(rc==AIOS_BUSY)return AIOS_TASK_DEFER;
            if(rc!=AIOS_OK)return -1;
        }
        v->operations=1;return s->work?s->work(s->user):AIOS_TASK_DONE;
    }
    aios_operation_spec o;aios_operation id;aios_queue_info q;aios_native f;memset(&o,0,sizeof(o));
    o.queue=s->queue.generation?s->queue:r.queue[s->where];o.kind=AIOS_OPERATION_COMPUTE;o.flags=AIOS_OPERATION_WAIT;
    o.context=v->context;o.lane=v;o.fence=s->fence;
    int rc=s->what==COPY?aios_operation_transfer(r.d,&o,s->way,&s->copy,1,&id):aios_operation_begin(r.d,&o,&id);
    if(rc==AIOS_BUSY)return AIOS_TASK_DEFER;
    if(rc!=AIOS_OK)return rc<0?rc:-2;
    if(s->what!=COPY) {
        aios_simulated_work w={.duration_ns=s->duration};
        MUST(aios_queue_describe(r.d,o.queue,&q)==AIOS_OK && aios_simulation_submit(r.sim,q.native,&w,&f)==AIOS_OK);
        MUST(aios_operation_submitted(r.d,id,&f,1)==AIOS_OK);
    }
    atomic_store(&s->submitted,1);
    return AIOS_TASK_SUBMITTED;
}
/* A step for a context, after up to two others. */
static void ask(step *s,uint32_t context,const step *a,const step *b) {
    aios_request_spec q;memset(&q,0,sizeof(q));
    q.context=r.g.context[context];q.run=run;q.user=s;q.width=1;q.flags=AIOS_TASK_DEFERRABLE|AIOS_TASK_EXTERNAL;
    if(a)q.after[q.after_count++]=a->id;
    if(b)q.after[q.after_count++]=b->id;
    MUST(aios_async_submit(as,&q,&s->id)==AIOS_OK);
}
static void take(void) {
    aios_completion c[16];uint32_t n=0;
    while(aios_async_take(as,c,16,0,&n)==AIOS_OK)for(uint32_t i=0;i<n;i++) {
        step *s=c[i].user;MUST(!s->order);s->order=++taken;s->outcome=c[i].outcome;s->code=c[i].code;
    }
}
static int over(step *s){take();return s->order!=0;}
static aios_async_stats requests(void){aios_async_stats s;MUST(aios_async_get_stats(as,&s)==AIOS_OK);return s;}
/* Everything that can happen without the clock has happened. */
static void settle(void) {
    for(int k=0;k<3;k++){rig_nap();rig_wait_parked(&r.g);}
    take();
}
static void open_all(uint32_t lanes,uint32_t devices) {
    devices_rig_config c;memset(&c,0,sizeof(c));
    c.base.lanes=lanes;c.base.contexts=8;c.base.pool.queue_capacity=256;c.base.pool.deferrable_capacity=128;
    c.base.memory=(aios_memory_config){MIB,64,0};c.base.private_bytes=65536;
    c.devices=devices;c.offers=AIOS_SIMULATED_CANCEL|AIOS_SIMULATED_PEER;
    rig_devices_open(&r,&c);
    aios_async_config a;memset(&a,0,sizeof(a));a.capacity=256;
    MUST(aios_async_create(&r.g.ops,&a,r.g.pool,&as)==AIOS_OK);taken=0;
}
static void shut_all(void) {
    take();aios_async_stats s=requests();
    CHECK(s.accepted==s.completed+s.failed+s.cancelled && s.accepted==s.taken && !s.duplicates && !s.pending);
    CHECK(aios_async_close(as,AIOS_POOL_DRAIN)==AIOS_OK);AWAIT(aios_async_destroy(as)==AIOS_OK);
    rig_devices_shut(&r);
}
static uint32_t *seen(aios_allocation a) {
    aios_native n;MUST(aios_allocation_native(r.d,a,&n)==AIOS_OK);
    void *p=aios_simulation_memory(r.sim,n);MUST(p);return p;
}

/* host -> device -> its computation -> host -> host: each only after the end of the one before. */
static uint32_t host_in[256],host_out[256];
static int prepare(void *p){(void)p;for(uint32_t i=0;i<256;i++)host_in[i]=i*i;return 0;}
static int judge(void *p){*(int*)p=!memcmp(host_in,host_out,sizeof(host_in));return 0;}
static void test_chain(void) {
    open_all(2,1);
    aios_allocation m=rig_allocate(&r,r.memory[0],4096,AIOS_ALLOCATION_PRIVATE,NULL);
    int same=-1;
    step a={.where=CPU,.work=prepare},c={.where=0,.duration=300},e={.where=CPU,.work=judge,.user=&same};
    step b={.where=0,.what=COPY,.way=AIOS_TRANSFER_TO_DEVICE,.copy={{.address=host_in},{.allocation=m},1024}};
    step d={.where=0,.what=COPY,.way=AIOS_TRANSFER_FROM_DEVICE,.copy={{.allocation=m},{.address=host_out},1024}};
    ask(&a,0,NULL,NULL);ask(&b,0,&a,NULL);ask(&c,0,&b,NULL);ask(&d,0,&c,NULL);ask(&e,0,&d,NULL);
    step *const chain[]={&b,&c,&d,&e};
    AWAIT(over(&a));
    for(int i=0;i<3;i++) {
        /* It was handed over and its callback has returned. That is no reason for the next one. */
        AWAIT(atomic_load(&chain[i]->submitted));settle();
        CHECK(!atomic_load(&chain[i+1]->runs) && !over(chain[i]) && requests().waiting==(uint32_t)(3-i));
        CHECK(rig_step(&r)==0 && rig_stats(&r.g).running==0);
        for(int k=0;k<100 && !over(chain[i]);k++){rig_pass(100);(void)rig_step(&r);settle();}
        CHECK(over(chain[i]) && chain[i]->outcome==AIOS_TASK_COMPLETED);
    }
    AWAIT(over(&e));
    CHECK(same==1 && atomic_load(&e.runs)==1 && a.order<b.order && b.order<c.order && c.order<d.order && d.order<e.order);
    rig_release(&r,m,NULL);
    shut_all();
}
/* From one device to another, directly where the pair can and otherwise through the host, and
   a result that needs both. */
static void test_across(void) {
    open_all(2,4);
    aios_allocation a=rig_allocate(&r,r.memory[RIG_DISCRETE],4096,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation b=rig_allocate(&r,r.memory[RIG_SECOND],4096,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation c=rig_allocate(&r,r.memory[RIG_LONER],4096,AIOS_ALLOCATION_PRIVATE,NULL);
    for(uint32_t i=0;i<256;i++)seen(a)[i]=7*i+1;
    static uint32_t through[256];memset(through,0,sizeof(through));
    step first={.where=RIG_DISCRETE,.duration=1000};
    step peer={.where=RIG_SECOND,.what=COPY,.way=AIOS_TRANSFER_BETWEEN_DEVICES,.copy={{.allocation=a},{.allocation=b},1024}};
    step out={.where=RIG_DISCRETE,.what=COPY,.way=AIOS_TRANSFER_FROM_DEVICE,.copy={{.allocation=a},{.address=through},1024}};
    step in={.where=RIG_LONER,.what=COPY,.way=AIOS_TRANSFER_TO_DEVICE,.copy={{.address=through},{.allocation=c},1024}};
    step join={.where=CPU};
    ask(&first,0,NULL,NULL);ask(&peer,1,&first,NULL);ask(&out,0,&first,NULL);ask(&in,2,&out,NULL);ask(&join,3,&peer,&in);
    AWAIT(atomic_load(&first.submitted));settle();
    CHECK(!atomic_load(&peer.runs) && !atomic_load(&out.runs) && !atomic_load(&in.runs) && !seen(b)[1] && !through[1]);
    rig_pass(1000);CHECK(rig_step(&r)==1);
    AWAIT(atomic_load(&peer.submitted) && atomic_load(&out.submitted));settle();
    CHECK(!atomic_load(&in.runs) && !atomic_load(&join.runs));
    for(int k=0;k<100 && !over(&join);k++){rig_pass(1000);(void)rig_step(&r);settle();}
    CHECK(over(&join) && join.order==5 && !memcmp(seen(a),seen(b),1024) && !memcmp(seen(a),seen(c),1024));
    /* This pair cannot. The answer is no, not a copy by another way. */
    const uint64_t copies=rig_simulation(&r).copies;
    step never={.where=RIG_LONER,.what=COPY,.way=AIOS_TRANSFER_BETWEEN_DEVICES,.copy={{.allocation=a},{.allocation=c},1024}};
    ask(&never,0,NULL,NULL);AWAIT(over(&never));
    CHECK(never.outcome==AIOS_TASK_FAILED && never.code==-2 && rig_simulation(&r).copies==copies);
    rig_release(&r,a,NULL);rig_release(&r,b,NULL);rig_release(&r,c,NULL);
    shut_all();
}
/* With one lane: work on processors goes on while devices work, one device while another
   stands still, and one queue while another one of the same device is busy. */
static void test_progress(void) {
    open_all(1,2);
    static step cpu[100],a[20],q[4];memset(cpu,0,sizeof(cpu));memset(a,0,sizeof(a));memset(q,0,sizeof(q));
    step slow={.where=1,.duration=100};
    ask(&slow,0,NULL,NULL);AWAIT(atomic_load(&slow.submitted));
    aios_simulated_condition c;
    MUST(aios_simulation_get_condition(r.sim,1,&c)==AIOS_OK);c.held=1;MUST(aios_simulation_set_condition(r.sim,1,&c)==AIOS_OK);
    for(int i=0;i<100;i++){cpu[i].where=CPU;ask(&cpu[i],(uint32_t)i%4,i>=4?&cpu[i-4]:NULL,NULL);}
    for(int i=0;i<100;i++)AWAIT(over(&cpu[i]));
    CHECK(taken==100 && !slow.order && rig_device(&r,1).outstanding==1);
    for(int i=0;i<20;i++){a[i].where=0;a[i].duration=50;ask(&a[i],4+(uint32_t)i%2,i>=2?&a[i-2]:NULL,NULL);}
    for(int k=0;k<100 && taken<120;k++){settle();rig_pass(50);(void)rig_step(&r);}
    CHECK(taken==120 && !over(&slow) && rig_device(&r,0).completed==20 && rig_device(&r,1).completed==0);
    c.held=0;MUST(aios_simulation_set_condition(r.sim,1,&c)==AIOS_OK);
    CHECK(rig_step(&r)==1);AWAIT(over(&slow));CHECK(slow.order==121);
    /* Two more queues on the first device: what is short does not wait for what is long. */
    aios_queue extra[2];aios_queue_spec s={r.device[0],0,8,0,0};
    for(int i=0;i<2;i++)MUST(aios_queue_create(r.d,&s,&extra[i])==AIOS_OK);
    for(int i=0;i<4;i++){q[i].where=0;q[i].queue=extra[i&1];q[i].duration=i&1?10:100000;ask(&q[i],(uint32_t)i,NULL,NULL);AWAIT(atomic_load(&q[i].submitted));}
    for(int k=0;k<4;k++){rig_pass(10);(void)rig_step(&r);}
    AWAIT(over(&q[1]) && over(&q[3]));CHECK(!over(&q[0]) && !over(&q[2]));
    rig_pass(200000);CHECK(rig_step(&r)>=1);rig_pass(200000);(void)rig_step(&r);AWAIT(over(&q[0]) && over(&q[2]));
    for(int i=0;i<2;i++)CHECK(aios_queue_destroy(r.d,extra[i])==AIOS_OK);
    shut_all();
}
/* A context ends when what it has on a device has, and nobody else notices. */
static void test_retirement(void) {
    open_all(2,2);
    aios_allocation m=rig_allocate(&r,r.memory[0],4096,AIOS_ALLOCATION_PRIVATE,&r.g.context[0]);(void)m;
    step a={.where=0,.duration=1000},after={.where=CPU},b={.where=1,.duration=10},c={.where=CPU};
    ask(&a,0,NULL,NULL);ask(&after,0,&a,NULL);AWAIT(atomic_load(&a.submitted));
    uint32_t left=0;
    CHECK(aios_context_retire(r.g.authority,r.g.context[0])==AIOS_BUSY);
    CHECK(aios_async_end_context(as,r.g.context[0],AIOS_POOL_CANCEL,&left)==AIOS_BUSY && left==2);
    settle();CHECK(after.order && after.outcome==AIOS_TASK_CANCELLED && !atomic_load(&after.runs));   /* it never starts */
    CHECK(!a.order && rig_device(&r,0).outstanding==1 && rig_domain(&r,r.memory[0]).committed_bytes==4096);
    ask(&b,1,NULL,NULL);ask(&c,1,&b,NULL);AWAIT(atomic_load(&b.submitted));
    rig_pass(10);CHECK(rig_step(&r)==1);AWAIT(over(&c) && over(&b));                                  /* the others go on */
    CHECK(aios_context_retire(r.g.authority,r.g.context[1])==AIOS_OK);
    CHECK(aios_context_retire(r.g.authority,r.g.context[0])==AIOS_BUSY);
    rig_pass(1000);CHECK(rig_step(&r)==1);AWAIT(over(&a));
    CHECK(aios_async_end_context(as,r.g.context[0],AIOS_POOL_DRAIN,&left)==AIOS_OK && !left);
    CHECK(aios_context_retire(r.g.authority,r.g.context[0])==AIOS_OK);
    CHECK(rig_domain(&r,r.memory[0]).committed_bytes==0);                                            /* its memory went with it */
    r.g.contexts-=2;memmove(r.g.context,r.g.context+2,r.g.contexts*sizeof(r.g.context[0]));
    shut_all();
}
/* The host and a device lose their entitlement while work runs on it, and get it back. What
   was running ends, what depends on it waits for its own kind of room, and what the
   application had in memory is still there under the same names. */
static void test_contraction(void) {
    open_all(2,2);
    aios_allocation m=rig_allocate(&r,r.memory[0],4096,AIOS_ALLOCATION_PRIVATE,&r.g.context[0]);
    for(uint32_t i=0;i<1024;i++)seen(m)[i]=~i;
    step a={.where=0,.duration=1000},b={.where=CPU},c={.where=0,.duration=10},d={.where=1,.duration=10};
    ask(&a,0,NULL,NULL);ask(&b,0,&a,NULL);ask(&c,0,&b,NULL);
    AWAIT(atomic_load(&a.submitted));
    (void)rig_capacity(&r.g,0);                                       /* no lane left */
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_CRITICAL);rig_devices_observe(&r);
    CHECK(!rig_device(&r,0).entitlement.permitted && rig_device(&r,0).outstanding==1);
    rig_pass(1000);CHECK(rig_step(&r)==1);AWAIT(over(&a));            /* its end needs neither */
    ask(&d,1,NULL,NULL);settle();CHECK(!atomic_load(&b.runs) && !atomic_load(&d.runs));
    (void)rig_capacity(&r.g,2);(void)rig_capacity(&r.g,2);
    AWAIT(over(&b) && atomic_load(&d.submitted) && atomic_load(&c.runs)==1);settle();
    CHECK(!atomic_load(&c.submitted) && rig_device(&r,0).begun==1);   /* the device still says no, and nobody else does it */
    rig_pass(10);CHECK(rig_step(&r)==1);AWAIT(over(&d));CHECK(rig_device(&r,1).begun==1);
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_NORMAL);rig_devices_observe(&r);rig_devices_observe(&r);
    AWAIT(atomic_load(&c.submitted));rig_pass(10);CHECK(rig_step(&r)==1);AWAIT(over(&c));
    int same=1;for(uint32_t i=0;i<1024;i++)same&=seen(m)[i]==~i;
    CHECK(same && atomic_load(&c.runs)==2 && rig_device(&r,0).recoveries==1 && rig_device(&r,1).recoveries==0);
    rig_release(&r,m,&r.g.context[0]);
    shut_all();
}
/* A device is lost: what was on it fails, with the reason, and what depended on it decides
   for itself. The rest of the graph does not know. */
static uint32_t noticed;
static int decide(void *p){noticed=((step*)p)->outcome==AIOS_TASK_COMPLETED?1:2;return 0;}
static void test_loss(void) {
    open_all(2,2);noticed=0;
    step a={.where=0,.duration=1000},x={.where=CPU,.work=decide,.user=&a},b={.where=1,.duration=1000},y={.where=CPU},again={.where=0,.duration=1};
    ask(&a,0,NULL,NULL);ask(&b,1,NULL,NULL);AWAIT(atomic_load(&a.submitted) && atomic_load(&b.submitted));
    CHECK(aios_device_report_lost(r.d,r.device[0])==AIOS_OK);
    AWAIT(over(&a));CHECK(a.outcome==AIOS_TASK_FAILED && a.code==AIOS_LOST);
    ask(&x,0,&a,NULL);ask(&y,1,&b,NULL);AWAIT(over(&x));CHECK(noticed==2);
    ask(&again,0,NULL,NULL);AWAIT(over(&again));CHECK(again.code==AIOS_LOST && rig_device(&r,1).begun==1);
    rig_condition(&r,0,AIOS_DEVICE_GONE,AIOS_PRESSURE_NORMAL);
    settle();CHECK(!atomic_load(&y.runs));
    rig_pass(1000);(void)rig_step(&r);AWAIT(over(&y) && over(&b));CHECK(b.outcome==AIOS_TASK_COMPLETED);
    shut_all();
}
/* Fences join what is not a request: an operation outside of any task, and the application. */
static void test_fences(void) {
    open_all(1,2);
    aios_fence f[2];
    for(int i=0;i<2;i++)MUST(aios_fence_create(r.d,&f[i])==AIOS_OK);
    step a={.where=CPU,.fence=f[0]},b={.where=CPU,.fence=f[1]},c={.where=1,.duration=20,.fence=f[1]},free_lane={.where=CPU};
    ask(&a,0,NULL,NULL);ask(&b,1,&a,NULL);AWAIT(atomic_load(&a.runs)==1);
    ask(&free_lane,2,NULL,NULL);AWAIT(over(&free_lane));                 /* waiting takes no lane */
    aios_operation_spec s;memset(&s,0,sizeof(s));s.queue=r.queue[0];s.kind=AIOS_OPERATION_COMPUTE;s.fence=f[0];
    (void)rig_work(&r,0,50,&s);settle();CHECK(!a.order && atomic_load(&a.runs)==1);
    ask(&c,3,NULL,NULL);AWAIT(atomic_load(&c.submitted));
    rig_pass(20);CHECK(rig_step(&r)==1);AWAIT(over(&c));settle();CHECK(!atomic_load(&b.runs));   /* it still waits for a */
    rig_pass(30);CHECK(rig_step(&r)==1);AWAIT(over(&a) && over(&b));
    CHECK(atomic_load(&a.runs)==2 && atomic_load(&b.runs)==1);
    for(int i=0;i<2;i++)CHECK(aios_fence_release(r.d,f[i])==AIOS_OK);
    shut_all();
}
/* The same applications without any device: nothing of this exists for them. */
static void test_processor_alone(void) {
    open_all(2,1);
    const aios_devices_stats before=rig_devices(&r);
    static step s[64];memset(s,0,sizeof(s));
    for(int i=0;i<64;i++){s[i].where=CPU;ask(&s[i],(uint32_t)i%8,i?&s[i-1]:NULL,NULL);}
    for(int i=0;i<64;i++)AWAIT(over(&s[i]));
    const aios_devices_stats after=rig_devices(&r);
    CHECK(!memcmp(&before,&after,sizeof(before)));                       /* not even asked */
    shut_all();
}
int main(void) {
    test_chain();
    test_across();
    test_progress();
    test_retirement();
    test_contraction();
    test_loss();
    test_fences();
    test_processor_alone();
    SUITE_END("heterogeneous");
    return 0;
}
