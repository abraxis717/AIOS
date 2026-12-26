/* Queues, operations, fences and transfers; and tasks of the pool that go on on a device. */
#include "support/aios_test.h"
#include "support/device_rig.h"
#include <string.h>

static devices_rig_config config(uint32_t devices) {
    devices_rig_config c;memset(&c,0,sizeof(c));
    c.base.lanes=2;c.base.contexts=8;c.base.pool.queue_capacity=64;c.base.pool.deferrable_capacity=32;
    c.base.memory=(aios_memory_config){MIB,64,0};c.base.private_bytes=65536;
    c.base.directory=(aios_directory_config){8,16};
    c.devices=devices;
    c.offers=AIOS_SIMULATED_CANCEL|AIOS_SIMULATED_PEER;
    return c;
}
/* What was told, in order. */
typedef struct {uint32_t n;aios_operation_result how[64];} log_;
static void heard(void *user,const aios_operation_result *o) {
    log_ *l=user;
    MUST(l->n<64);l->how[l->n++]=*o;
}
static int is(const aios_operation_result *o,aios_operation id,uint32_t outcome,int32_t code) {
    return o->operation.slot==id.slot && o->operation.generation==id.generation && o->outcome==outcome && o->code==code;
}
static aios_operation_spec spec(devices_rig *r,uint32_t device,log_ *l) {
    aios_operation_spec s;memset(&s,0,sizeof(s));
    s.queue=r->queue[device];s.kind=AIOS_OPERATION_COMPUTE;
    if(l){s.done=heard;s.user=l;}
    return s;
}

static void test_queues(void) {
    devices_rig r;devices_rig_config c=config(2);c.no_queues=1;
    rig_devices_open(&r,&c);
    aios_queue q,x;aios_queue_info i;
    aios_queue_spec s={r.device[0],0,2,AIOS_QUEUE_ORDERED,0};
#define BAD(change) do { aios_queue_spec t=s;change; \
        CHECK(aios_queue_create(r.d,&t,&q)==AIOS_INVALID && !q.generation); } while(0)
    BAD(t.capacity=0);BAD(t.engine=2);BAD(t.flags=2);BAD(t.reserved=1);
#undef BAD
    CHECK(aios_queue_create(r.d,&s,&q)==AIOS_OK && aios_queue_describe(r.d,q,&i)==AIOS_OK);
    CHECK(i.capacity==2 && i.flags==AIOS_QUEUE_ORDERED && !i.adopted && !i.closing && i.kinds==3 && i.device.slot==1);
    s.engine=1;CHECK(aios_queue_create(r.d,&s,&x)==AIOS_OK);
    /* The transfer engine does not compute. */
    aios_operation_spec o={.queue=x,.kind=AIOS_OPERATION_COMPUTE};aios_operation id;
    CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_INVALID);
    CHECK(aios_queue_destroy(r.d,x)==AIOS_OK && aios_queue_destroy(r.d,x)==AIOS_STALE);
    CHECK(aios_simulation_fail(r.sim,0,AIOS_SIMULATED_QUEUE,0,1,AIOS_REFUSED)==AIOS_OK);
    CHECK(aios_queue_create(r.d,&s,&x)==AIOS_REFUSED && !x.generation && rig_devices(&r).queues==1);
    /* Of somebody else: never destroyed here. */
    aios_native own;
    CHECK(r.backend.queue_create(r.backend.context,0,0,&own)==AIOS_OK);
    s.engine=0;CHECK(aios_queue_adopt(r.d,&s,own,&x)==AIOS_OK);
    CHECK(aios_queue_describe(r.d,x,&i)==AIOS_OK && i.adopted && i.native.word[1]==own.word[1]);
    CHECK(aios_queue_destroy(r.d,x)==AIOS_OK && rig_simulation(&r).queues==2);
    r.backend.queue_destroy(r.backend.context,0,own);
    /* A queue ends when what is on it has. */
    r.queue[0]=q;
    aios_operation first=rig_work(&r,0,100,NULL);
    CHECK(aios_queue_destroy(r.d,q)==AIOS_BUSY);
    CHECK(aios_queue_describe(r.d,q,&i)==AIOS_OK && i.closing && i.outstanding==1);
    o.queue=q;CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_REFUSED);
    rig_pass(100);CHECK(rig_step(&r)==1);
    aios_operation_info oi;CHECK(aios_operation_describe(r.d,first,&oi)==AIOS_STALE);
    rig_devices_shut(&r);
}
/* The stages of one operation, and what each call answers in each. */
static void test_stages(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    log_ l;memset(&l,0,sizeof(l));
    aios_operation_spec s=spec(&r,0,&l);
    aios_operation id,x;aios_operation_info i;aios_native f;aios_queue_info q;
#define BAD(change) do { aios_operation_spec t=s;change; \
        CHECK(aios_operation_begin(r.d,&t,&x)==AIOS_INVALID && !x.generation); } while(0)
    BAD(t.kind=0);BAD(t.kind=3);BAD(t.flags=2);BAD(t.flags=AIOS_OPERATION_WAIT);BAD(t.use_count=9);BAD(t.use_count=1);
    BAD(t.reference_count=1);BAD(t.block_count=1);BAD(t.reserved=1);
#undef BAD
    CHECK(aios_operation_begin(r.d,&s,&id)==AIOS_OK);
    CHECK(aios_operation_describe(r.d,id,&i)==AIOS_OK && i.state==AIOS_OPERATION_SUBMITTING && !i.submitted_ns);
    CHECK(rig_devices(&r).submitting==1 && rig_device(&r,0).outstanding==1 && rig_step(&r)==0);
    rig_pass(50);
    CHECK(aios_queue_describe(r.d,s.queue,&q)==AIOS_OK);
    aios_simulated_work w={.duration_ns=500};
    CHECK(aios_simulation_submit(r.sim,q.native,&w,&f)==AIOS_OK && aios_operation_submitted(r.d,id,&f,1)==AIOS_OK);
    CHECK(aios_operation_submitted(r.d,id,&f,1)==AIOS_STALE && aios_operation_withdraw(r.d,id,0)==AIOS_STALE);
    CHECK(aios_operation_complete(r.d,id,0)==AIOS_INVALID);                      /* its fence says when */
    CHECK(aios_operation_describe(r.d,id,&i)==AIOS_OK && i.state==AIOS_OPERATION_OUTSTANDING && i.submitted_ns==i.begun_ns+50);
    rig_pass(499);CHECK(rig_step(&r)==0 && !l.n);
    rig_pass(1);CHECK(rig_step(&r)==1 && l.n==1 && is(&l.how[0],id,AIOS_TASK_COMPLETED,0));
    CHECK(!l.how[0].outstanding && l.how[0].over_ns-l.how[0].submitted_ns==500 && rig_step(&r)==0 && l.n==1);
    CHECK(aios_operation_complete(r.d,id,0)==AIOS_STALE && aios_operation_cancel(r.d,id,1)==AIOS_STALE);
    /* The submission failed: nothing is on the device, and the code is told. */
    CHECK(aios_operation_begin(r.d,&s,&id)==AIOS_OK);
    CHECK(aios_simulation_fail(r.sim,0,AIOS_SIMULATED_SUBMIT,0,1,AIOS_NOMEM)==AIOS_OK);
    CHECK(aios_simulation_submit(r.sim,q.native,&w,&f)==AIOS_NOMEM && aios_operation_withdraw(r.d,id,AIOS_NOMEM)==AIOS_OK);
    CHECK(l.n==2 && is(&l.how[1],id,AIOS_TASK_FAILED,AIOS_NOMEM) && !l.how[1].submitted_ns);
    CHECK(aios_operation_begin(r.d,&s,&id)==AIOS_OK && aios_operation_withdraw(r.d,id,0)==AIOS_OK);
    CHECK(l.n==3 && is(&l.how[2],id,AIOS_TASK_CANCELLED,0));
    /* The work ended in an error. */
    CHECK(aios_simulation_fail(r.sim,0,AIOS_SIMULATED_COMPLETE,0,1,-77)==AIOS_OK);
    id=rig_work(&r,0,10,&s);rig_pass(10);
    CHECK(rig_step(&r)==1 && is(&l.how[3],id,AIOS_TASK_FAILED,-77));
    aios_device_status d=rig_device(&r,0);
    CHECK(d.begun==4 && d.submitted==2 && d.completed==1 && d.failed==1 && rig_devices(&r).withdrawn==2);
    rig_devices_shut(&r);
}
/* Between the permission and the report of the submission the entitlement goes. What was
   permitted may still be submitted, or taken back; nothing else begins, and all of it is told. */
static void test_between(void) {
    devices_rig r;devices_rig_config c=config(2);
    rig_devices_open(&r,&c);
    log_ l;memset(&l,0,sizeof(l));
    aios_operation_spec s=spec(&r,0,&l);aios_operation a,b,x;aios_queue_info q;aios_native f;
    CHECK(aios_operation_begin(r.d,&s,&a)==AIOS_OK && aios_operation_begin(r.d,&s,&b)==AIOS_OK);
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_CRITICAL);rig_devices_observe(&r);
    CHECK(!rig_device(&r,0).entitlement.permitted && rig_devices(&r).submitting==2);
    CHECK(aios_operation_begin(r.d,&s,&x)==AIOS_REFUSED && rig_device(&r,1).entitlement.permitted);
    CHECK(aios_queue_describe(r.d,s.queue,&q)==AIOS_OK);
    aios_simulated_work w={.duration_ns=100};
    CHECK(aios_simulation_submit(r.sim,q.native,&w,&f)==AIOS_OK && aios_operation_submitted(r.d,a,&f,1)==AIOS_OK);
    CHECK(aios_operation_withdraw(r.d,b,0)==AIOS_OK && l.n==1 && is(&l.how[0],b,AIOS_TASK_CANCELLED,0));
    CHECK(aios_queue_destroy(r.d,s.queue)==AIOS_BUSY);                            /* and it ends with its work */
    rig_pass(100);CHECK(rig_step(&r)==1 && l.n==2 && is(&l.how[1],a,AIOS_TASK_COMPLETED,0));
    aios_devices_stats t=rig_devices(&r);
    CHECK(t.begun==t.withdrawn+t.submitted && t.submitted==1 && t.completed==1 && !t.duplicates);
    rig_devices_shut(&r);
}
/* Work whose end the application tells, as from the callback of a driver. */
static void test_told(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    log_ l;memset(&l,0,sizeof(l));
    aios_operation_spec s=spec(&r,0,&l);
    aios_operation a,b,e;
    CHECK(aios_operation_begin(r.d,&s,&a)==AIOS_OK && aios_operation_begin(r.d,&s,&b)==AIOS_OK && aios_operation_begin(r.d,&s,&e)==AIOS_OK);
    CHECK(aios_operation_submitted(r.d,a,NULL,0)==AIOS_OK && aios_operation_submitted(r.d,b,NULL,0)==AIOS_OK);
    CHECK(rig_step(&r)==0);
    CHECK(aios_operation_complete(r.d,b,0)==AIOS_OK && l.n==1 && is(&l.how[0],b,AIOS_TASK_COMPLETED,0));
    CHECK(aios_operation_complete(r.d,b,0)==AIOS_STALE && l.n==1);                /* the driver says it twice */
    CHECK(aios_operation_complete(r.d,a,-5)==AIOS_OK && is(&l.how[1],a,AIOS_TASK_FAILED,-5));
    /* Quicker than the report of its submission. */
    CHECK(aios_operation_complete(r.d,e,0)==AIOS_OK && l.n==2 && aios_operation_complete(r.d,e,0)==AIOS_STALE);
    aios_native f={{1,1}};
    CHECK(aios_operation_submitted(r.d,e,&f,0)==AIOS_INVALID && aios_operation_withdraw(r.d,e,0)==AIOS_STALE);
    CHECK(aios_operation_submitted(r.d,e,NULL,0)==AIOS_OK && l.n==3 && is(&l.how[2],e,AIOS_TASK_COMPLETED,0));
    CHECK(rig_devices(&r).duplicates==2);
    /* Lost with the device: the report that comes too late is dropped. */
    CHECK(aios_operation_begin(r.d,&s,&a)==AIOS_OK && aios_operation_submitted(r.d,a,NULL,0)==AIOS_OK);
    CHECK(aios_device_report_lost(r.d,r.device[0])==AIOS_OK && l.n==4 && is(&l.how[3],a,AIOS_TASK_FAILED,AIOS_LOST));
    CHECK(!l.how[3].outstanding && aios_operation_complete(r.d,a,0)==AIOS_STALE);
    rig_devices_shut(&r);
}
static void test_order(void) {
    devices_rig r;devices_rig_config c=config(4);
    rig_devices_open(&r,&c);
    log_ l;memset(&l,0,sizeof(l));
    aios_operation_spec s=spec(&r,0,&l);
    /* Independent queues, and one that keeps no order: ends come as the work does. */
    aios_operation a=rig_work(&r,0,300,&s),b=rig_work(&r,0,100,&s),e=rig_work(&r,1,200,&s);
    rig_pass(100);CHECK(rig_step(&r)==1 && is(&l.how[0],b,AIOS_TASK_COMPLETED,0));
    rig_pass(100);CHECK(rig_step(&r)==1 && is(&l.how[1],e,AIOS_TASK_COMPLETED,0));
    rig_pass(100);CHECK(rig_step(&r)==1 && is(&l.how[2],a,AIOS_TASK_COMPLETED,0));
    /* An ordered queue: only the first is asked about, and those that are over follow. */
    l.n=0;
    aios_operation o[5];
    for(int i=0;i<5;i++)o[i]=rig_work(&r,RIG_LONER,100,&s);
    uint64_t asked=rig_devices(&r).queries;
    CHECK(rig_step(&r)==0 && rig_devices(&r).queries==asked+1);
    rig_pass(300);
    CHECK(rig_step(&r)==3 && l.n==3);
    for(int i=0;i<3;i++)CHECK(is(&l.how[i],o[i],AIOS_TASK_COMPLETED,0));
    rig_pass(200);CHECK(rig_step(&r)==2 && is(&l.how[4],o[4],AIOS_TASK_COMPLETED,0));
    rig_devices_shut(&r);
}
static void test_limits(void) {
    devices_rig r;devices_rig_config c=config(2);c.queue_capacity=3;
    rig_devices_open(&r,&c);
    aios_operation_spec s=spec(&r,0,NULL);aios_operation id;
    for(int i=0;i<3;i++)rig_work(&r,0,100,NULL);
    CHECK(aios_operation_begin(r.d,&s,&id)==AIOS_BUSY);                          /* the queue */
    s.queue=r.queue[1];
    CHECK(aios_operation_begin(r.d,&s,&id)==AIOS_OK && aios_operation_withdraw(r.d,id,0)==AIOS_OK);   /* the other device */
    aios_queue_spec more={r.device[0],0,32,0,0};aios_queue wide;
    CHECK(aios_queue_create(r.d,&more,&wide)==AIOS_OK);
    aios_queue narrow=r.queue[0];r.queue[0]=wide;
    for(int i=0;i<13;i++)rig_work(&r,0,100,NULL);
    s.queue=wide;CHECK(aios_operation_begin(r.d,&s,&id)==AIOS_BUSY);              /* the device: sixteen */
    CHECK(rig_devices(&r).refused==2 && rig_devices(&r).peak_outstanding==16);
    rig_pass(100);CHECK(rig_step(&r)==16);
    CHECK(aios_queue_destroy(r.d,narrow)==AIOS_OK);
    /* Bytes in flight. */
    aios_device_limits l=RIG_LIMITS;l.transfer_bytes=1000;
    CHECK(aios_device_set_limits(r.d,r.device[0],&l)==AIOS_OK);
    rig_devices_observe(&r);
    CHECK(rig_device(&r,0).entitlement.transfer_bytes==1000);
    s.kind=AIOS_OPERATION_TRANSFER;s.transfer_bytes=600;
    aios_operation a,b;
    CHECK(aios_operation_begin(r.d,&s,&a)==AIOS_OK && aios_operation_begin(r.d,&s,&b)==AIOS_BUSY);
    s.transfer_bytes=400;CHECK(aios_operation_begin(r.d,&s,&b)==AIOS_OK && rig_device(&r,0).transfer_bytes==1000);
    CHECK(aios_operation_withdraw(r.d,a,0)==AIOS_OK && aios_operation_withdraw(r.d,b,0)==AIOS_OK);
    s.transfer_bytes=5000;                                                       /* more than ever fits: alone */
    CHECK(aios_operation_begin(r.d,&s,&a)==AIOS_OK && aios_operation_begin(r.d,&s,&b)==AIOS_BUSY);
    CHECK(aios_operation_withdraw(r.d,a,0)==AIOS_OK);
    /* No record left. */
    rig_devices_shut(&r);
    c=config(1);aios_devices_defaults(&c.table);c.table.operations=2;c.table.fences=1;c.table.queues=1;c.table.allocations=1;
    rig_devices_open(&r,&c);
    s=spec(&r,0,NULL);
    CHECK(aios_operation_begin(r.d,&s,&a)==AIOS_OK && aios_operation_begin(r.d,&s,&b)==AIOS_OK);
    CHECK(aios_operation_begin(r.d,&s,&id)==AIOS_BUSY);
    CHECK(aios_operation_withdraw(r.d,a,0)==AIOS_OK && aios_operation_withdraw(r.d,b,0)==AIOS_OK);
    aios_fence f,g;CHECK(aios_fence_create(r.d,&f)==AIOS_OK && aios_fence_create(r.d,&g)==AIOS_BUSY && aios_fence_release(r.d,f)==AIOS_OK);
    aios_queue q;aios_queue_spec on={r.device[0],0,1,0,0};CHECK(aios_queue_create(r.d,&on,&q)==AIOS_BUSY);
    aios_allocation h=rig_allocate(&r,r.memory[0],1,AIOS_ALLOCATION_SHARED,NULL),k;
    aios_allocation_spec want={.domain=r.memory[0],.bytes=1,.purpose=AIOS_ALLOCATION_PRIVATE};
    CHECK(aios_allocation_create(r.d,&want,&k)==AIOS_BUSY && aios_allocation_share(r.d,NULL,h,NULL,&k)==AIOS_BUSY);
    rig_release(&r,h,NULL);
    rig_devices_shut(&r);
}
static void test_fences(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    aios_fence f,g;aios_fence_result how;
    CHECK(aios_fence_create(r.d,&f)==AIOS_OK && aios_fence_query(r.d,f,&how)==AIOS_BUSY);
    CHECK(aios_fence_wait(r.d,f,0,&how)==AIOS_INVALID);                           /* there are no threads */
    CHECK(aios_fence_signal(r.d,f,0)==AIOS_OK && aios_fence_signal(r.d,f,0)==AIOS_REFUSED);
    CHECK(aios_fence_query(r.d,f,&how)==AIOS_OK && how.outcome==AIOS_TASK_COMPLETED && !how.code);
    aios_operation_spec s=spec(&r,0,NULL);aios_operation id;
    s.fence=f;CHECK(aios_operation_begin(r.d,&s,&id)==AIOS_REFUSED);              /* over already */
    CHECK(aios_fence_release(r.d,f)==AIOS_OK && aios_fence_query(r.d,f,&how)==AIOS_STALE && aios_operation_begin(r.d,&s,&id)==AIOS_STALE);
    f.devices_id++;CHECK(aios_fence_query(r.d,f,&how)==AIOS_FOREIGN);
    CHECK(aios_fence_create(r.d,&f)==AIOS_OK);
    s.fence=f;rig_work(&r,0,100,&s);
    CHECK(aios_fence_signal(r.d,f,0)==AIOS_REFUSED && aios_fence_release(r.d,f)==AIOS_BUSY && aios_operation_begin(r.d,&s,&id)==AIOS_REFUSED);
    rig_pass(100);rig_step(&r);
    CHECK(aios_fence_query(r.d,f,&how)==AIOS_OK && how.outcome==AIOS_TASK_COMPLETED && aios_fence_release(r.d,f)==AIOS_OK);
    /* A native fence of the application's own work. */
    aios_queue_info q;CHECK(aios_queue_describe(r.d,r.queue[0],&q)==AIOS_OK);
    aios_simulated_work w={.duration_ns=50,.code=-9};aios_native n;
    CHECK(aios_simulation_submit(r.sim,q.native,&w,&n)==AIOS_OK && aios_fence_import(r.d,r.device[0],n,1,&f)==AIOS_OK);
    CHECK(aios_fence_import(r.d,(aios_device){0,0,0},n,1,&g)==AIOS_FOREIGN);
    CHECK(rig_step(&r)==0 && aios_fence_release(r.d,f)==AIOS_BUSY && aios_devices_detach(r.d,"simulated")==AIOS_BUSY);
    rig_pass(50);CHECK(rig_step(&r)==1 && aios_fence_query(r.d,f,&how)==AIOS_OK && how.code==-9);
    CHECK(aios_fence_release(r.d,f)==AIOS_OK && rig_simulation(&r).fences==0);
    /* On a device that is given up: told now, released when it is really over. */
    w.code=0;
    CHECK(aios_simulation_submit(r.sim,q.native,&w,&n)==AIOS_OK && aios_fence_import(r.d,r.device[0],n,1,&f)==AIOS_OK);
    CHECK(aios_device_report_lost(r.d,r.device[0])==AIOS_OK);
    CHECK(aios_fence_query(r.d,f,&how)==AIOS_OK && how.code==AIOS_LOST && aios_fence_release(r.d,f)==AIOS_BUSY);
    rig_pass(50);CHECK(rig_step(&r)==1 && aios_fence_query(r.d,f,&how)==AIOS_OK && how.code==AIOS_LOST);
    CHECK(aios_fence_release(r.d,f)==AIOS_OK);
    rig_devices_shut(&r);
}
static void test_cancel(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    log_ l;memset(&l,0,sizeof(l));
    aios_operation_spec s=spec(&r,0,&l);
    /* The device drops it. */
    aios_operation a=rig_work(&r,0,1000,&s);
    CHECK(aios_operation_cancel(r.d,a,0)==AIOS_BUSY && !l.n);
    CHECK(rig_step(&r)==1 && is(&l.how[0],a,AIOS_TASK_CANCELLED,0) && rig_simulation(&r).dropped==1);
    /* Too late: it is done, and that is what is told. */
    a=rig_work(&r,0,10,&s);rig_pass(10);
    CHECK(rig_step(&r)==1 && aios_operation_cancel(r.d,a,0)==AIOS_STALE && is(&l.how[1],a,AIOS_TASK_COMPLETED,0));
    /* At once: told now, and what it uses stays until the device has let go. */
    aios_allocation m=rig_allocate(&r,r.memory[0],4096,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation_use use={m,AIOS_ACCESS_WRITE,0};
    aios_fence f;CHECK(aios_fence_create(r.d,&f)==AIOS_OK);
    s.uses=&use;s.use_count=1;s.fence=f;
    a=rig_work(&r,0,1000,&s);
    CHECK(aios_operation_cancel(r.d,a,1)==AIOS_OK && l.n==3 && is(&l.how[2],a,AIOS_TASK_CANCELLED,0) && l.how[2].outstanding);
    aios_fence_result how;aios_operation_info i;
    CHECK(aios_fence_query(r.d,f,&how)==AIOS_OK && how.outcome==AIOS_TASK_CANCELLED);
    CHECK(aios_operation_describe(r.d,a,&i)==AIOS_OK && i.state==AIOS_OPERATION_DETACHED && aios_operation_cancel(r.d,a,1)==AIOS_STALE);
    rig_release(&r,m,NULL);
    CHECK(rig_simulation(&r).allocations==1 && rig_device(&r,0).outstanding==1);
    CHECK(rig_step(&r)==1 && l.n==3 && rig_simulation(&r).allocations==0 && !rig_device(&r,0).outstanding);
    CHECK(rig_devices(&r).cancelled==1 && aios_fence_release(r.d,f)==AIOS_OK);
    /* Before it has been submitted: remembered. */
    s=spec(&r,0,&l);
    aios_queue_info q;aios_native n;aios_simulated_work w={.duration_ns=1000};
    CHECK(aios_queue_describe(r.d,r.queue[0],&q)==AIOS_OK && aios_operation_begin(r.d,&s,&a)==AIOS_OK);
    CHECK(aios_operation_cancel(r.d,a,1)==AIOS_BUSY && l.n==3);
    CHECK(aios_simulation_submit(r.sim,q.native,&w,&n)==AIOS_OK && aios_operation_submitted(r.d,a,&n,1)==AIOS_OK);
    CHECK(l.n==4 && is(&l.how[3],a,AIOS_TASK_CANCELLED,0) && rig_step(&r)==1);
    rig_devices_shut(&r);
    /* A device that cannot drop anything goes on, and says how it went. */
    c.offers=0;l.n=0;
    rig_devices_open(&r,&c);
    s=spec(&r,0,&l);
    a=rig_work(&r,0,1000,&s);
    CHECK(aios_operation_cancel(r.d,a,0)==AIOS_BUSY && rig_step(&r)==0 && !l.n);
    rig_pass(1000);CHECK(rig_step(&r)==1 && is(&l.how[0],a,AIOS_TASK_COMPLETED,0));
    rig_devices_shut(&r);
}
static void test_timeout(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    log_ l;memset(&l,0,sizeof(l));
    aios_allocation m=rig_allocate(&r,r.memory[0],4096,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation_use use={m,AIOS_ACCESS_WRITE,0};
    aios_operation_spec s=spec(&r,0,&l);s.timeout_ns=500;s.uses=&use;s.use_count=1;
    aios_operation a=rig_work(&r,0,1000,&s);
    rig_pass(499);CHECK(rig_step(&r)==0);
    rig_pass(1);CHECK(rig_step(&r)==1 && l.n==1 && is(&l.how[0],a,AIOS_TASK_FAILED,AIOS_EXPIRED) && l.how[0].outstanding);
    rig_release(&r,m,NULL);
    CHECK(rig_simulation(&r).allocations==1 && rig_step(&r)==0 && rig_devices(&r).expired==1);
    rig_pass(500);CHECK(rig_step(&r)==1 && l.n==1 && rig_simulation(&r).allocations==0 && rig_device(&r,0).completed==1);
    s.use_count=0;a=rig_work(&r,0,100,&s);rig_pass(100);
    CHECK(rig_step(&r)==1 && is(&l.how[1],a,AIOS_TASK_COMPLETED,0));
    rig_devices_shut(&r);
}
/* What the host lends is held as well. */
static void test_host_side(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    const aios_drone *who=&r.g.context[0];
    aios_block b;void *at;aios_resource made;aios_reference ref;
    CHECK(aios_memory_allocate(r.g.memory,*who,1000,64,&b,&at)==AIOS_OK);
    aios_resource_spec rs={.type=1,.bytes=100,.owner=*who};
    CHECK(aios_resource_create(r.g.directory,&rs,&made,&at)==AIOS_OK && aios_resource_seal(r.g.directory,who,made,&ref)==AIOS_OK);
    aios_operation_spec s=spec(&r,0,NULL);
    s.context=*who;s.blocks=&b;s.block_count=1;s.references=&ref;s.reference_count=1;
    aios_operation a=rig_work(&r,0,100,&s),x;
    aios_operation_info i;CHECK(aios_operation_describe(r.d,a,&i)==AIOS_OK && i.context.slot==who->slot);
    CHECK(aios_context_retire(r.g.authority,*who)==AIOS_BUSY);                    /* it is still working */
    CHECK(aios_memory_free(r.g.memory,*who,b)==AIOS_BUSY && aios_reference_release(r.g.directory,who,ref)==AIOS_BUSY);
    rig_pass(100);CHECK(rig_step(&r)==1);
    CHECK(aios_memory_free(r.g.memory,*who,b)==AIOS_OK);
    /* One of the things is gone: nothing begins, and nothing is held by half. */
    CHECK(aios_operation_begin(r.d,&s,&x)==AIOS_STALE && rig_device(&r,0).outstanding==0);
    CHECK(aios_reference_release(r.g.directory,who,ref)==AIOS_OK && aios_resource_retire(r.g.directory,who,made)==AIOS_OK);
    s.block_count=0;CHECK(aios_operation_begin(r.d,&s,&x)==AIOS_STALE);
    rig_devices_shut(&r);
}

/* --- transfers ------------------------------------------------------------------------ */
static void test_transfers(void) {
    devices_rig r;devices_rig_config c=config(4);
    rig_devices_open(&r,&c);
    unsigned char in[256],out[256];
    for(int i=0;i<256;i++)in[i]=(unsigned char)(i*7);
    aios_allocation a=rig_allocate(&r,r.memory[0],256,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation b=rig_allocate(&r,r.memory[1],256,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation a2=rig_allocate(&r,r.memory[0],256,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation p=rig_allocate(&r,r.pinned[0],256,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation far=rig_allocate(&r,r.memory[RIG_LONER],256,AIOS_ALLOCATION_PRIVATE,NULL);
    log_ l;memset(&l,0,sizeof(l));
    aios_operation_spec s=spec(&r,0,&l);s.kind=0;
    aios_operation id;
    aios_transfer t={{.address=in},{.allocation=a},256};
    /* The direction is said and has to be right: no copy happens by mistake. */
    CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_FROM_DEVICE,&t,1,&id)==AIOS_INVALID);
    CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_WITHIN,&t,1,&id)==AIOS_INVALID);
    CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_BETWEEN_DEVICES,&t,1,&id)==AIOS_INVALID);
    CHECK(aios_operation_transfer(r.d,&s,(aios_transfer_direction)5,&t,1,&id)==AIOS_INVALID);
    CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_TO_DEVICE,&t,0,&id)==AIOS_INVALID);
    aios_transfer bad=t;bad.bytes=257;CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_TO_DEVICE,&bad,1,&id)==AIOS_INVALID);
    bad=t;bad.to.offset=1;CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_TO_DEVICE,&bad,1,&id)==AIOS_INVALID);
    bad=t;bad.to.offset=UINT64_MAX;CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_TO_DEVICE,&bad,1,&id)==AIOS_INVALID);
    bad=t;bad.to.allocation=b;CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_TO_DEVICE,&bad,1,&id)==AIOS_INVALID);
    bad=t;bad.from.allocation=a2;CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_TO_DEVICE,&bad,1,&id)==AIOS_INVALID);
    bad=t;bad.from.address=NULL;CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_TO_DEVICE,&bad,1,&id)==AIOS_INVALID);
    bad=(aios_transfer){{.allocation=a},{.allocation=a,.offset=100},101};CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_WITHIN,&bad,1,&id)==AIOS_INVALID);
    bad=(aios_transfer){{.allocation=a,.offset=100},{.allocation=a},101};CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_WITHIN,&bad,1,&id)==AIOS_INVALID);
    CHECK(rig_simulation(&r).copies==0 && !l.n);
    /* To the device, within it, to another one, and back. */
#define NOW(direction,which) do { \
        CHECK(aios_operation_transfer(r.d,&s,direction,which,1,&id)==AIOS_OK); \
        CHECK(rig_device(&r,s.queue.slot==r.queue[0].slot?0:1).transfer_bytes==256); \
        rig_pass(1000);CHECK(rig_step(&r)==1 && l.how[l.n-1].outcome==AIOS_TASK_COMPLETED); } while(0)
    NOW(AIOS_TRANSFER_TO_DEVICE,&t);
    aios_transfer within={{.allocation=a},{.allocation=a2},256};
    NOW(AIOS_TRANSFER_WITHIN,&within);
    aios_transfer across={{.allocation=a2},{.allocation=b},256};
    NOW(AIOS_TRANSFER_BETWEEN_DEVICES,&across);
    s.queue=r.queue[1];
    aios_transfer home={{.allocation=b},{.address=out},256};
    NOW(AIOS_TRANSFER_FROM_DEVICE,&home);
    CHECK(!memcmp(in,out,256) && rig_simulation(&r).copies==4 && rig_simulation(&r).copied_bytes==1024);
    /* Pinned memory is the host's side; several pieces are one operation. */
    s.queue=r.queue[0];
    void *host;CHECK(aios_allocation_host(r.d,p,&host)==AIOS_OK);
    aios_transfer pieces[2]={{{.allocation=a,.offset=0},{.allocation=p,.offset=128},128},{{.allocation=a,.offset=128},{.allocation=p},128}};
    CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_FROM_DEVICE,pieces,2,&id)==AIOS_OK);
    rig_pass(1000);CHECK(rig_step(&r)==1 && !memcmp(host,in+128,128) && !memcmp((char*)host+128,in,128));
    /* Two devices that cannot reach each other: refused, not detoured. */
    across.to.allocation=far;
    CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_BETWEEN_DEVICES,&across,1,&id)==AIOS_REFUSED);
    /* The adapter refuses: nothing was copied, and nobody is told of anything. */
    uint32_t told=l.n;
    aios_fence f;CHECK(aios_fence_create(r.d,&f)==AIOS_OK);s.fence=f;
    CHECK(aios_simulation_fail(r.sim,0,AIOS_SIMULATED_SUBMIT,0,1,AIOS_NOMEM)==AIOS_OK);
    CHECK(aios_operation_transfer(r.d,&s,AIOS_TRANSFER_TO_DEVICE,&t,1,&id)==AIOS_NOMEM && l.n==told && !id.generation);
    CHECK(aios_fence_query(r.d,f,NULL)==AIOS_BUSY && rig_device(&r,0).outstanding==0);
    NOW(AIOS_TRANSFER_TO_DEVICE,&t);                                              /* the fence is still good */
    CHECK(aios_fence_query(r.d,f,NULL)==AIOS_OK && aios_fence_release(r.d,f)==AIOS_OK);
#undef NOW
    rig_release(&r,a,NULL);rig_release(&r,b,NULL);rig_release(&r,a2,NULL);rig_release(&r,p,NULL);rig_release(&r,far,NULL);
    rig_devices_shut(&r);
}

/* --- tasks ------------------------------------------------------------------------------ */
typedef struct {
    devices_rig *r;uint32_t device;uint64_t duration;
    atomic_uint runs,done;atomic_int outcome,code,begun;
    int no_submit;                 /* comes back for nothing */
    aios_task_id id;
} request;
#define NOT_ALLOWED (-100)           /* AIOS_REFUSED as a result would mean AIOS_TASK_DEFER */
static int begin_and_submit(void *user,aios_lane_view *v) {
    request *q=user;devices_rig *r=q->r;
    atomic_fetch_add(&q->runs,1);
    if(q->no_submit && atomic_load(&q->runs)>1)return AIOS_TASK_DONE;
    aios_operation_spec s;memset(&s,0,sizeof(s));
    s.queue=r->queue[q->device];s.kind=AIOS_OPERATION_COMPUTE;s.flags=AIOS_OPERATION_WAIT;s.lane=v;s.context=v->context;
    aios_operation o;aios_queue_info i;aios_native f;
    int rc=aios_operation_begin(r->d,&s,&o);
    if(rc==AIOS_BUSY)return AIOS_TASK_DEFER;
    if(rc!=AIOS_OK)return rc==AIOS_REFUSED?NOT_ALLOWED:rc;
    MUST(aios_queue_describe(r->d,s.queue,&i)==AIOS_OK);
    aios_simulated_work w={.duration_ns=q->duration};
    MUST(aios_simulation_submit(r->sim,i.native,&w,&f)==AIOS_OK);
    atomic_store(&q->begun,1);
    MUST(aios_operation_submitted(r->d,o,&f,1)==AIOS_OK);
    return AIOS_TASK_SUBMITTED;
}
static void over(void *user,aios_task_id id,aios_task_outcome outcome,int code) {
    request *q=user;(void)id;
    atomic_store(&q->outcome,(int)outcome);atomic_store(&q->code,code);
    MUST(atomic_fetch_add(&q->done,1)==0);
}
static void ask(devices_rig *r,request *q,uint32_t context,uint32_t device,uint64_t duration) {
    memset(q,0,sizeof(*q));
    q->r=r;q->device=device;q->duration=duration;
    aios_task t=rig_task(&r->g,context,begin_and_submit,q);
    t.done=over;t.flags=AIOS_TASK_DEFERRABLE|AIOS_TASK_EXTERNAL;
    CHECK(aios_pool_submit(r->g.pool,&t,&q->id)==AIOS_OK);
}
static uint32_t running(devices_rig *r){return rig_device(r,0).outstanding;}
/* The callback has returned as well: from now on the end of the work is that of the task. */
static int gone_on(devices_rig *r,const request *q) {
    aios_task_state st;
    return aios_pool_task_state(r->g.pool,q->id,&st)==AIOS_OK && st==AIOS_TASK_STATE_SUBMITTED;
}
/* More tasks than places: they wait in line without a lane, and each ends with its work. */
static void test_line(void) {
    devices_rig r;devices_rig_config c=config(1);c.queue_capacity=2;
    rig_devices_open(&r,&c);
    static request q[8];
    for(uint32_t i=0;i<8;i++){ask(&r,&q[i],i,0,100);AWAIT(rig_devices(&r).waiting==(i<2?0:i-1) && running(&r)==(i<1?1:2));}
    rig_wait_parked(&r.g);
    aios_pool_stats p=rig_stats(&r.g);
    CHECK(p.unfinished==8 && !p.running && p.deferred==6);                        /* no lane waits for a device */
    for(uint32_t i=0;i<8;i+=2) {
        CHECK(!atomic_load(&q[i].done) && !atomic_load(&q[i+1].done));
        rig_pass(100);
        CHECK(rig_step(&r)==2);
        CHECK(atomic_load(&q[i].done)==1 && atomic_load(&q[i+1].done)==1);        /* first come, first served */
        CHECK(atomic_load(&q[i].outcome)==AIOS_TASK_COMPLETED);
        if(i<6)AWAIT(gone_on(&r,&q[i+2]) && gone_on(&r,&q[i+3]));
    }
    aios_devices_stats s=rig_devices(&r);
    CHECK(s.waits==6 && s.grants==6 && !s.forsaken && s.peak_waiting==6 && s.peak_outstanding==2);
    aios_pool_external_stats x;
    /* Two operations at most, but up to four tasks: the next ones may have submitted before
       those whose places they got are told. */
    CHECK(aios_pool_get_external_stats(r.g.pool,&x)==AIOS_OK && x.submitted==8 && x.finished==8 && !x.outstanding);
    CHECK(x.peak>=2 && x.peak<=4);
    for(int i=0;i<8;i++)CHECK(atomic_load(&q[i].runs)==(i<2?1u:2u));
    rig_devices_shut(&r);
}
/* Tasks that end while they wait, or come back wanting something else, do not keep a place. */
static void test_forsaken(void) {
    devices_rig r;devices_rig_config c=config(1);c.queue_capacity=1;
    rig_devices_open(&r,&c);
    static request q[5];
    for(uint32_t i=0;i<5;i++){ask(&r,&q[i],i,0,100);AWAIT(rig_devices(&r).waiting==i && (i || gone_on(&r,&q[0])));}
    rig_wait_parked(&r.g);
    CHECK(aios_pool_cancel(r.g.pool,q[1].id)==AIOS_OK && atomic_load(&q[1].outcome)==AIOS_TASK_CANCELLED);
    q[2].no_submit=1;
    rig_pass(100);CHECK(rig_step(&r)==1);                                        /* 1 is over: 2 is next */
    AWAIT(atomic_load(&q[2].done)==1);                                           /* and does not want it any more */
    AWAIT(rig_step(&r)==0 && gone_on(&r,&q[3]));
    CHECK(rig_devices(&r).forsaken==2);
    /* The end of the queue: whoever waits hears of it. */
    CHECK(aios_queue_destroy(r.d,r.queue[0])==AIOS_BUSY);
    AWAIT(atomic_load(&q[4].done)==1);
    CHECK(atomic_load(&q[4].outcome)==AIOS_TASK_FAILED && atomic_load(&q[4].code)==NOT_ALLOWED);
    rig_pass(100);CHECK(rig_step(&r)==1 && atomic_load(&q[3].outcome)==AIOS_TASK_COMPLETED);
    rig_devices_shut(&r);
}
/* Work on a device outlives the cancellation of its task and the end of the pool. */
static void test_task_ends(void) {
    devices_rig r;devices_rig_config c=config(2);
    rig_devices_open(&r,&c);
    static request a,b;
    ask(&r,&a,0,0,100);AWAIT(running(&r)==1);
    rig_wait_parked(&r.g);
    aios_task_state st;
    CHECK(aios_pool_task_state(r.g.pool,a.id,&st)==AIOS_OK && st==AIOS_TASK_STATE_SUBMITTED);
    CHECK(aios_pool_cancel(r.g.pool,a.id)==AIOS_BUSY && !atomic_load(&a.done));
    CHECK(aios_context_retire(r.g.authority,r.g.context[0])==AIOS_BUSY);
    ask(&r,&b,1,1,100);AWAIT(gone_on(&r,&b));
    CHECK(aios_device_report_lost(r.d,r.device[1])==AIOS_OK && atomic_load(&b.done)==1 && atomic_load(&b.code)==AIOS_LOST);
    CHECK(aios_pool_close(r.g.pool,AIOS_POOL_CANCEL)==AIOS_BUSY && !atomic_load(&a.done));
    rig_pass(100);CHECK(rig_step(&r)==2 && atomic_load(&a.done)==1 && atomic_load(&a.outcome)==AIOS_TASK_COMPLETED);
    rig_devices_shut(&r);
}
/* A task waits for a fence without a lane. */
static devices_rig *awaiting;static aios_fence awaited;
static int await(void *user,aios_lane_view *v) {
    request *q=user;
    atomic_fetch_add(&q->runs,1);
    int rc=aios_fence_await(awaiting->d,awaited,v);
    if(rc==AIOS_BUSY && atomic_load(&q->runs)==1)MUST(aios_fence_await(awaiting->d,awaited,v)==AIOS_BUSY);   /* once is enough */
    return rc==AIOS_BUSY?AIOS_TASK_DEFER:rc;
}
static void test_await(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    CHECK(aios_fence_create(r.d,&awaited)==AIOS_OK);awaiting=&r;
    static request q[4];
    for(uint32_t i=0;i<4;i++) {
        memset(&q[i],0,sizeof(q[i]));
        aios_task t=rig_task(&r.g,i,await,&q[i]);t.done=over;t.flags=i<3?AIOS_TASK_DEFERRABLE:0;
        CHECK(aios_pool_submit(r.g.pool,&t,&q[i].id)==AIOS_OK);
    }
    AWAIT(atomic_load(&q[3].done)==1 && rig_stats(&r.g).deferred==3);
    CHECK(atomic_load(&q[3].code)==AIOS_INVALID);                                 /* it could not have waited */
    CHECK(aios_fence_release(r.d,awaited)==AIOS_BUSY && aios_pool_cancel(r.g.pool,q[0].id)==AIOS_OK);
    aios_operation_spec s=spec(&r,0,NULL);s.fence=awaited;
    rig_work(&r,0,100,&s);rig_pass(100);CHECK(rig_step(&r)==1);
    AWAIT(atomic_load(&q[1].done)==1 && atomic_load(&q[2].done)==1);
    CHECK(atomic_load(&q[1].runs)==2 && atomic_load(&q[1].outcome)==AIOS_TASK_COMPLETED);
    CHECK(aios_fence_release(r.d,awaited)==AIOS_OK);
    rig_devices_shut(&r);
}
/* The device is not entitled: tasks wait, and go on when it is. */
static void test_revoked(void) {
    devices_rig r;devices_rig_config c=config(2);
    rig_devices_open(&r,&c);
    static request a,b,e;
    ask(&r,&a,0,0,100);AWAIT(gone_on(&r,&a));
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_CRITICAL);rig_devices_observe(&r);
    CHECK(!rig_device(&r,0).entitlement.permitted && rig_device(&r,0).outstanding==1);
    aios_operation_spec s=spec(&r,0,NULL);aios_operation x;
    CHECK(aios_operation_begin(r.d,&s,&x)==AIOS_REFUSED);
    ask(&r,&b,1,0,100);AWAIT(rig_devices(&r).waiting==1);
    ask(&r,&e,2,1,50);AWAIT(gone_on(&r,&e));                    /* the other one goes on */
    rig_pass(100);CHECK(rig_step(&r)==2 && atomic_load(&a.done)==1 && atomic_load(&e.done)==1 && !atomic_load(&b.done));
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_NORMAL);
    rig_devices_observe(&r);CHECK(rig_devices(&r).waiting==1);                    /* one good sample is none */
    rig_devices_observe(&r);AWAIT(gone_on(&r,&b));
    rig_pass(100);CHECK(rig_step(&r)==1 && atomic_load(&b.done)==1 && rig_device(&r,0).recoveries==1);
    rig_devices_shut(&r);
}
int main(void) {
    test_queues();
    test_stages();
    test_between();
    test_told();
    test_order();
    test_limits();
    test_fences();
    test_cancel();
    test_timeout();
    test_host_side();
    test_transfers();
    test_line();
    test_forsaken();
    test_task_ends();
    test_await();
    test_revoked();
    SUITE_END("device_queue");
    return 0;
}
