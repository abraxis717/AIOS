/* The CUDA adapter with an imitation of the driver (tests/mocks/mock_cuda.c), under the
 * runtime that uses it. It shows that the adapter keeps to the documented rules of the
 * interface and that failures are told. It shows nothing about NVIDIA hardware. */
#include "support/aios_test.h"
#include "support/device_rig.h"
#include "aios/backends/cuda.h"
#include "mock_cuda.h"
#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define GIB (UINT64_C(1)<<30)
static const mock_cuda_calls *mock;
static const aios_cuda_config MOCK={MOCK_CUDA_LIBRARY,MOCK_CUDA_LIBRARY};
static mock_cuda_plan plan;
static void set(void){mock->plan(&plan);}
static void fresh(int devices){plan=(mock_cuda_plan){.devices=devices,.fail_copies_after=-1};set();}
/* Nothing forbidden was done, and no context was left current. */
static mock_cuda_state look(void) {
    mock_cuda_state s;mock->state(&s);
    if(s.violations)(void)fprintf(stderr,"violation: %s\n",s.violation);
    MUST(!s.violations && mock->depth()==0);
    return s;
}
static void nothing_left(void) {
    mock_cuda_state s=look();
    CHECK(!s.streams && !s.events && !s.allocations && !s.retained && !s.contexts && !s.allocated_bytes);
}

/* --- without a driver, or with one that does not work -------------------------------- */
static void test_absence(void) {
    aios_cuda *c=(aios_cuda*)&plan;char why[160];
    fresh(2);
    CHECK(aios_cuda_create(&(aios_cuda_config){"libaios-no-such-library.so.1",NULL},&c,why,sizeof(why))==AIOS_REFUSED && !c);
    CHECK(strstr(why,"libaios-no-such-library.so.1 cannot be loaded"));
    CHECK(aios_cuda_create(&(aios_cuda_config){"libm.so.6",NULL},&c,why,sizeof(why))==AIOS_REFUSED && strstr(why,"no cuInit"));
    plan.init_error=803;set();
    CHECK(aios_cuda_create(&MOCK,&c,why,sizeof(why))==AIOS_REFUSED);
    CHECK(strstr(why,"does not start: CUDA_ERROR_SYSTEM_DRIVER_MISMATCH (803)"));
    char small[8];CHECK(aios_cuda_create(&MOCK,&c,small,sizeof(small))==AIOS_REFUSED && strlen(small)==7);
    CHECK(aios_cuda_create(&MOCK,&c,NULL,0)==AIOS_REFUSED && aios_cuda_create(&MOCK,NULL,NULL,0)==AIOS_INVALID);
    fresh(0);
    CHECK(aios_cuda_create(&MOCK,&c,why,sizeof(why))==AIOS_REFUSED && strstr(why,"no device"));
    /* The real driver is not on this machine, or it is: either is told. */
    int rc=aios_cuda_create(NULL,&c,why,sizeof(why));
    CHECK(rc==AIOS_OK?c!=NULL && !*why:rc==AIOS_REFUSED && !c && *why);
    if(c)CHECK(aios_cuda_destroy(c)==AIOS_OK);
    CHECK(aios_cuda_destroy(NULL)==AIOS_INVALID);
    /* And the runtime without any of it. */
    devices_rig r;devices_rig_config n={.base={.lanes=1,.contexts=1,.pool={.queue_capacity=8}}};
    rig_devices_open(&r,&n);
    CHECK(rig_devices(&r).devices==1);
    rig_devices_shut(&r);
}

/* --- with two unequal devices --------------------------------------------------------- */
typedef struct {devices_rig r;aios_cuda *c;aios_backend b;uint32_t n;aios_device device[MOCK_DEVICES];
    aios_domain memory[MOCK_DEVICES],pinned[MOCK_DEVICES];aios_queue queue[MOCK_DEVICES];} bench;
static void measure(bench *t){if(!atomic_load(&rig_live_clock))rig_pass(1);MUST(aios_devices_observe(t->r.d)==AIOS_OK);}
static void open_bench(bench *t,int devices,int threads) {
    memset(t,0,sizeof(*t));
    devices_rig_config n={.base={.lanes=2,.contexts=4,.pool={.queue_capacity=64,.deferrable_capacity=16}},.threads=threads};
    n.base.memory=(aios_memory_config){MIB,64,0};n.base.private_bytes=65536;
    fresh(devices);
    rig_devices_open(&t->r,&n);
    char why[160];
    CHECK(aios_cuda_create(&MOCK,&t->c,why,sizeof(why))==AIOS_OK && !*why && aios_cuda_backend(t->c,&t->b)==AIOS_OK);
    aios_device_limits l=RIG_LIMITS;l.max_sample_age_ns=UINT64_C(4000000000);l.memory_bytes=GIB;
    CHECK(aios_devices_attach(t->r.d,&t->b,&l,&t->n)==AIOS_OK && t->n==(uint32_t)devices);
    aios_device all[8];uint32_t many=0;
    CHECK(aios_devices_list(t->r.d,all,8,&many)==AIOS_OK && many==t->n+1);
    for(uint32_t i=0;i<t->n;i++) {
        t->device[i]=all[i+1];
        CHECK(aios_device_domain(t->r.d,t->device[i],0,&t->memory[i])==AIOS_OK && aios_device_domain(t->r.d,t->device[i],1,&t->pinned[i])==AIOS_OK);
    }
    measure(t);
    /* Looking and measuring has made no context. */
    mock_cuda_state s=look();CHECK(!s.retained && !s.contexts);
}
static void queues(bench *t) {
    for(uint32_t i=0;i<t->n;i++) {
        aios_queue_spec q={t->device[i],0,16,AIOS_QUEUE_ORDERED,0};
        CHECK(aios_queue_create(t->r.d,&q,&t->queue[i])==AIOS_OK);
    }
}
static void close_bench(bench *t) {
    for(uint32_t i=0;i<t->n;i++)if(t->queue[i].generation)CHECK(aios_queue_destroy(t->r.d,t->queue[i])==AIOS_OK);
    CHECK(aios_devices_detach(t->r.d,"cuda")==AIOS_OK && aios_cuda_destroy(t->c)==AIOS_OK);
    rig_devices_shut(&t->r);
    nothing_left();
}
static aios_allocation take(bench *t,aios_domain where,uint64_t bytes) {
    aios_allocation a;aios_allocation_spec s={.domain=where,.bytes=bytes,.purpose=AIOS_ALLOCATION_PRIVATE};
    MUST(aios_allocation_create(t->r.d,&s,&a)==AIOS_OK);return a;
}
typedef struct {atomic_int n;aios_operation_result last;} ends;
static void ended(void *user,const aios_operation_result *o){ends *e=user;e->last=*o;atomic_fetch_add(&e->n,1);}
static aios_transfer_end host(void *p){return (aios_transfer_end){.address=p};}
static aios_transfer_end at(aios_allocation a,uint64_t offset){return (aios_transfer_end){.allocation=a,.offset=offset};}
static int copy(bench *t,uint32_t queue,aios_transfer_direction way,const aios_transfer *what,uint32_t n,ends *e,aios_operation *id) {
    aios_operation o;aios_operation_spec s={.queue=t->queue[queue],.done=ended,.user=e};
    return aios_operation_transfer(t->r.d,&s,way,what,n,id?id:&o);
}
static uint32_t step(bench *t){return rig_step(&t->r);}
static aios_cuda_device about(bench *t,uint32_t i){aios_cuda_device d;MUST(aios_cuda_describe(t->c,i,&d)==AIOS_OK);return d;}
static aios_device_status status(bench *t,uint32_t i){aios_device_status s;MUST(aios_device_get_status(t->r.d,t->device[i],&s)==AIOS_OK);return s;}

static void test_discovery(void) {
    bench t;open_bench(&t,3,0);
    aios_device_info a,b,c;
    CHECK(aios_device_describe(t.r.d,t.device[0],&a)==AIOS_OK && aios_device_describe(t.r.d,t.device[1],&b)==AIOS_OK);
    CHECK(aios_device_describe(t.r.d,t.device[2],&c)==AIOS_OK);
    CHECK(!strcmp(a.name,"Mock accelerator A") && !strcmp(a.backend,"cuda") && a.device_class==AIOS_DEVICE_DISCRETE);
    CHECK(a.unified==AIOS_SUPPORT_NO && a.cancellation==AIOS_SUPPORT_NO && a.peer_transfers==AIOS_SUPPORT_NO);
    CHECK(a.known==(AIOS_KNOWN_IDENTITY|AIOS_KNOWN_VENDOR) && a.vendor_id==0x10de && a.product_id==0x2c31 && b.product_id==0x1e81);
    CHECK(memcmp(a.identity,b.identity,16) && a.synchronization==AIOS_SYNC_QUERY && a.engines==1 && a.engine[0].kinds==3);
    /* Nothing is added up, and nothing is taken to be alike. */
    CHECK(a.domains==2 && a.domain[0].kind==AIOS_DOMAIN_DEVICE && a.domain[0].total_bytes==24*GIB && b.domain[0].total_bytes==8*GIB);
    CHECK(a.domain[0].host_access==AIOS_SUPPORT_NO && a.domain[1].kind==AIOS_DOMAIN_PINNED && a.domain[1].host_access==AIOS_SUPPORT_YES);
    CHECK(c.device_class==AIOS_DEVICE_INTEGRATED && c.unified==AIOS_SUPPORT_YES && c.domain[0].kind==AIOS_DOMAIN_UNIFIED);
    aios_cuda_device x=about(&t,0),y=about(&t,1);
    CHECK(x.compute_major==12 && y.compute_major==7 && y.compute_minor==5 && x.driver_version==13050 && x.measured && !x.active && !x.lent);
    CHECK(x.handle==0 && y.handle==1 && aios_cuda_describe(t.c,3,&x)==AIOS_INVALID);
    aios_device_status s=status(&t,1);
    CHECK(s.sample.available_known==1 && s.sample.available_bytes[0]==8*GIB-GIB/2 && s.sample.load_permille==500 && s.health==AIOS_HEALTH_GOOD);
    CHECK(s.live && s.entitlement.operations==16);
    CHECK(rig_devices(&t.r).devices==4);
    close_bench(&t);
    /* Without the management library: known, and not measured before there is a context. */
    for(int how=0;how<3;how++) {
        aios_cuda *q;aios_backend k;aios_device_sample p;aios_native m;void *h;
        fresh(2);
        if(how==1)plan.management_error=9;
        if(how==2)plan.unknown_to_management=1;
        set();
        CHECK(aios_cuda_create(&(aios_cuda_config){MOCK_CUDA_LIBRARY,how?MOCK_CUDA_LIBRARY:""},&q,NULL,0)==AIOS_OK && aios_cuda_backend(q,&k)==AIOS_OK);
        CHECK(k.describe(q,0,&a)==AIOS_OK && a.known==AIOS_KNOWN_IDENTITY && !a.vendor_id);
        CHECK(k.sample(q,0,&p)==AIOS_OK && p.state==AIOS_DEVICE_AVAILABLE && !p.available_known && !p.known && !p.health);
        CHECK(k.sample(q,1,&p)==AIOS_OK && p.available_known==(how==2));
        CHECK(!look().retained && k.allocate(q,0,0,GIB,256,&m,&h)==AIOS_OK && !h && look().retained==1);
        CHECK(k.sample(q,0,&p)==AIOS_OK && p.available_known==1 && p.available_bytes[0]==23*GIB);
        CHECK(aios_cuda_destroy(q)==AIOS_BUSY);
        k.free(q,0,0,m,GIB);
        CHECK(aios_cuda_destroy(q)==AIOS_OK);
        nothing_left();
    }
}
static void test_copies(void) {
    bench t;open_bench(&t,2,0);queues(&t);
    static uint8_t in[65536],out[65536];
    for(size_t i=0;i<sizeof(in);i++)in[i]=(uint8_t)(i*7+(i>>8));
    ends e={0};aios_allocation a=take(&t,t.memory[0],65536),b=take(&t,t.memory[0],65536),p=take(&t,t.pinned[0],65536);
    void *seen=NULL;
    CHECK(aios_allocation_host(t.r.d,a,&seen)==AIOS_REFUSED && aios_allocation_host(t.r.d,p,&seen)==AIOS_OK && seen);
    mock_cuda_state s=look();
    CHECK(s.retained==2 && s.allocations==3 && about(&t,0).allocations==3 && about(&t,0).streams==1 && about(&t,0).active);
    plan.hold=1;set();
    aios_transfer up[2]={{host(in),at(a,0),32768},{host(in+32768),at(a,32768),32768}};
    CHECK(copy(&t,0,AIOS_TRANSFER_TO_DEVICE,up,2,&e,NULL)==AIOS_OK);
    aios_transfer over={at(a,0),at(b,0),65536};CHECK(copy(&t,0,AIOS_TRANSFER_WITHIN,&over,1,&e,NULL)==AIOS_OK);
    aios_transfer down={at(b,0),at(p,0),65536};CHECK(copy(&t,0,AIOS_TRANSFER_FROM_DEVICE,&down,1,&e,NULL)==AIOS_OK);
    aios_transfer back={at(b,0),host(out),65536};CHECK(copy(&t,0,AIOS_TRANSFER_FROM_DEVICE,&back,1,&e,NULL)==AIOS_OK);
    /* Submitted is not done: nothing has been told, nothing is given back. */
    CHECK(step(&t)==0 && !atomic_load(&e.n) && status(&t,0).outstanding==4 && look().events==4 && look().copies==5);
    CHECK(aios_allocation_release(t.r.d,NULL,b)==AIOS_OK && look().allocations==3);
    CHECK(aios_queue_destroy(t.r.d,t.queue[0])==AIOS_BUSY);
    plan.hold=0;set();
    CHECK(step(&t)==4 && atomic_load(&e.n)==4 && e.last.outcome==AIOS_TASK_COMPLETED);
    CHECK(!memcmp(in,out,sizeof(in)) && !memcmp(in,seen,sizeof(in)) && look().events==0 && look().allocations==2);
    CHECK(aios_queue_destroy(t.r.d,t.queue[0])==AIOS_OK);t.queue[0].generation=0;
    rig_release(&t.r,a,NULL);rig_release(&t.r,p,NULL);
    close_bench(&t);
}
/* Between two devices: only where the driver says they can. */
static void test_peers(void) {
    static uint8_t in[4096],out[4096];
    for(int peers=0;peers<2;peers++) {
        bench t;open_bench(&t,2,0);queues(&t);
        plan.peers=peers;set();
        memset(in,0x5a+peers,sizeof(in));
        ends e={0};aios_allocation a=take(&t,t.memory[0],4096),b=take(&t,t.memory[1],4096);
        aios_transfer up={host(in),at(a,0),4096},over={at(a,0),at(b,0),4096},down={at(b,0),host(out),4096};
        CHECK(copy(&t,0,AIOS_TRANSFER_TO_DEVICE,&up,1,&e,NULL)==AIOS_OK && step(&t)==1);
        const uint64_t before=look().copies;
        int rc=copy(&t,1,AIOS_TRANSFER_BETWEEN_DEVICES,&over,1,&e,NULL);
        if(peers) {
            CHECK(rc==AIOS_OK && step(&t)==1 && copy(&t,1,AIOS_TRANSFER_FROM_DEVICE,&down,1,&e,NULL)==AIOS_OK && step(&t)==1);
            CHECK(!memcmp(in,out,sizeof(in)));
        } else CHECK(rc==AIOS_REFUSED && look().copies==before && !step(&t) && atomic_load(&e.n)==1);
        /* Asked past the runtime, the adapter itself does not go through the host either. */
        aios_native x,y,q,f;CHECK(aios_allocation_native(t.r.d,a,&x)==AIOS_OK && aios_allocation_native(t.r.d,b,&y)==AIOS_OK);
        aios_queue_info i;CHECK(aios_queue_describe(t.r.d,t.queue[1],&i)==AIOS_OK);q=i.native;
        aios_backend_copy k={{x,NULL,0,0,0},{y,NULL,0,1,0},4096};
        rc=t.b.copy(t.b.context,1,q,&k,1,&f);
        CHECK(rc==(peers?AIOS_OK:AIOS_REFUSED));
        if(!rc){CHECK(t.b.fence_query(t.b.context,1,f)==AIOS_OK);t.b.fence_free(t.b.context,1,f);}
        rig_release(&t.r,a,NULL);rig_release(&t.r,b,NULL);
        close_bench(&t);
    }
}
/* A native context, stream, event and memory of the application's: used, never destroyed. */
static uint64_t given_back;
static void take_back(void *user,aios_native m,uint64_t bytes){given_back+=bytes;mock->memory_destroy(user,m.word[0]);}
static void test_borrowed(void) {
    bench t;open_bench(&t,2,0);
    void *mine=mock->context_create(1),*other=mock->context_create(1),*wrong=mock->context_create(0),*x;
    CHECK(aios_cuda_lend_context(t.c,1,wrong)==AIOS_REFUSED && aios_cuda_lend_context(t.c,1,NULL)==AIOS_INVALID);
    CHECK(aios_cuda_lend_context(t.c,1,mine)==AIOS_OK && about(&t,1).lent && aios_cuda_context(t.c,1,&x)==AIOS_OK && x==mine);
    CHECK(!look().retained);
    queues(&t);CHECK(look().retained==1);                                         /* that of the other device */
    CHECK(aios_cuda_lend_context(t.c,1,other)==AIOS_BUSY);                          /* a stream is in the first */
    /* The thread has a context of its own current: it stays so. */
    static uint8_t in[4096];memset(in,0x31,sizeof(in));
    void *stream=mock->stream_create(other);uint64_t raw=mock->memory_create(other,4096);
    aios_queue q;aios_queue_spec qs={t.device[1],0,4,AIOS_QUEUE_ORDERED,0};
    CHECK(aios_queue_adopt(t.r.d,&qs,(aios_native){{(uintptr_t)stream,0}},&q)==AIOS_OK);
    aios_allocation a;aios_allocation_spec as={.domain=t.memory[1],.bytes=4096,.purpose=AIOS_ALLOCATION_PRIVATE};
    aios_foreign_memory fm={.memory={{raw,0}},.release=take_back,.user=other};
    CHECK(aios_allocation_adopt(t.r.d,&as,&fm,&a)==AIOS_OK);
    aios_domain_status d;CHECK(aios_domain_get_status(t.r.d,t.memory[1],&d)==AIOS_OK && d.registered_bytes==4096 && !d.committed_bytes);
    ends e={0};aios_operation id;aios_native mark;
    aios_operation_spec s={.queue=q,.kind=AIOS_OPERATION_COMPUTE,.done=ended,.user=&e};
    aios_transfer up={host(in),at(a,0),4096};
    aios_operation_spec c=s;c.kind=0;
    CHECK(aios_operation_transfer(t.r.d,&c,AIOS_TRANSFER_TO_DEVICE,&up,1,&id)==AIOS_OK);
    /* Its own work with its own calls, then a mark. */
    plan.hold=2;set();
    aios_allocation_use use={a,AIOS_ACCESS_READ|AIOS_ACCESS_WRITE,0};s.uses=&use;s.use_count=1;
    CHECK(aios_operation_begin(t.r.d,&s,&id)==AIOS_OK);
    mock->work(stream,1000);
    CHECK(aios_cuda_mark(t.c,1,(aios_native){{(uintptr_t)stream,0}},&mark)==AIOS_OK && aios_operation_submitted(t.r.d,id,&mark,1)==AIOS_OK);
    CHECK(aios_allocation_release(t.r.d,NULL,a)==AIOS_OK && !given_back);
    /* Or with an event of its own, which stays its own. */
    void *event=mock->event_create(other);aios_operation_spec s2=s;s2.uses=NULL;s2.use_count=0;
    CHECK(aios_operation_begin(t.r.d,&s2,&id)==AIOS_OK);
    mock->work(stream,1000);mock->event_record(event,stream);
    aios_native own={{(uintptr_t)event,0}};CHECK(aios_operation_submitted(t.r.d,id,&own,0)==AIOS_OK);
    CHECK(atomic_load(&e.n)<=1 && look().events>=2);
    plan.hold=0;set();
    AWAIT((step(&t),atomic_load(&e.n)==3));
    CHECK(given_back==4096 && look().events==1 && about(&t,1).events==0);
    mock->event_destroy(event);
    CHECK(aios_queue_destroy(t.r.d,q)==AIOS_OK && look().streams==3);
    mock->stream_destroy(stream);
    for(uint32_t i=0;i<2;i++){CHECK(aios_queue_destroy(t.r.d,t.queue[i])==AIOS_OK);t.queue[i].generation=0;}
    CHECK(aios_cuda_lend_context(t.c,1,other)==AIOS_OK);
    CHECK(aios_devices_detach(t.r.d,"cuda")==AIOS_OK && aios_cuda_destroy(t.c)==AIOS_OK);
    rig_devices_shut(&t.r);
    CHECK(look().contexts==3);                                                    /* none was destroyed */
    mock->context_destroy(mine);mock->context_destroy(other);mock->context_destroy(wrong);
    nothing_left();
}
/* Failures of single calls. */
static void test_failures(void) {
    bench t;open_bench(&t,2,0);queues(&t);
    static uint8_t in[8192],out[8192];memset(in,0x77,sizeof(in));memset(out,0,sizeof(out));
    ends e={0};aios_allocation a=take(&t,t.memory[0],8192),b;
    aios_native m;void *h;
    CHECK(t.b.allocate(t.b.context,1,0,9*GIB,256,&m,&h)==AIOS_NOMEM && t.b.allocate(t.b.context,1,2,1,1,&m,&h)==AIOS_INVALID);
    CHECK(t.b.allocate(t.b.context,5,0,1,1,&m,&h)==AIOS_INVALID && t.b.allocate(t.b.context,1,0,0,1,&m,&h)==AIOS_CUDA_ERROR(1));
    /* More than the driver promises: asked for, looked at, given back. */
    int refused=0;
    for(int i=0;i<8;i++) {
        int rc=t.b.allocate(t.b.context,1,0,600,UINT64_C(1)<<30,&m,&h);
        CHECK(rc==AIOS_REFUSED || rc==AIOS_OK);refused+=rc==AIOS_REFUSED;
        if(rc==AIOS_OK)t.b.free(t.b.context,1,0,m,600);
    }
    CHECK(refused && look().allocations==1);
    /* The first copy of a batch cannot be submitted: nothing has happened. */
    aios_transfer two[2]={{host(in),at(a,0),4096},{host(in+4096),at(a,4096),4096}};
    plan.fail_copies_after=0;set();
    CHECK(copy(&t,0,AIOS_TRANSFER_TO_DEVICE,two,2,&e,NULL)==AIOS_REFUSED && !step(&t) && !atomic_load(&e.n) && !look().events);
    /* The second cannot: the first is on its way and has to end before the failure is told. */
    plan.fail_copies_after=1;plan.hold=1;set();
    aios_operation id;
    CHECK(copy(&t,0,AIOS_TRANSFER_TO_DEVICE,two,2,&e,&id)==AIOS_OK && !step(&t));
    CHECK(aios_allocation_release(t.r.d,NULL,a)==AIOS_OK && look().allocations==1);
    plan.hold=0;set();
    CHECK(step(&t)==1 && atomic_load(&e.n)==1 && e.last.outcome==AIOS_TASK_FAILED && e.last.code==AIOS_CUDA_ERROR(801) && !look().allocations);
    /* No event can be had for copies that are under way: the stream itself is asked. */
    b=take(&t,t.memory[0],8192);
    aios_transfer up={host(in),at(b,0),8192},down={at(b,0),host(out),8192};
    plan.fail_records=1;plan.fail_copies_after=-1;plan.hold=1;set();
    CHECK(copy(&t,0,AIOS_TRANSFER_TO_DEVICE,&up,1,&e,NULL)==AIOS_OK && !step(&t) && !look().events);
    plan.hold=0;plan.fail_records=0;set();
    CHECK(step(&t)==1 && e.last.outcome==AIOS_TASK_COMPLETED && copy(&t,0,AIOS_TRANSFER_FROM_DEVICE,&down,1,&e,NULL)==AIOS_OK && step(&t)==1);
    CHECK(!memcmp(in,out,sizeof(in)));
    plan.fail_records=1;set();
    aios_queue_info i;aios_native f;CHECK(aios_queue_describe(t.r.d,t.queue[0],&i)==AIOS_OK);
    CHECK(aios_cuda_mark(t.c,0,i.native,&f)==AIOS_NOMEM && !look().events);
    rig_release(&t.r,b,NULL);
    close_bench(&t);
}
/* A context that breaks takes everything that was in it along, and nothing else. */
static void test_loss(void) {
    bench t;open_bench(&t,2,0);queues(&t);
    static uint8_t in[4096],out[4096];memset(in,0x44,sizeof(in));
    ends e={0},o={0};aios_allocation a=take(&t,t.memory[0],4096),b=take(&t,t.memory[1],4096);
    aios_transfer up={host(in),at(a,0),4096},second={host(in),at(b,0),4096},down={at(b,0),host(out),4096};
    plan.hold=3;set();
    CHECK(copy(&t,0,AIOS_TRANSFER_TO_DEVICE,&up,1,&e,NULL)==AIOS_OK && copy(&t,1,AIOS_TRANSFER_TO_DEVICE,&second,1,&o,NULL)==AIOS_OK && !step(&t));
    mock->breaks(0,719);
    CHECK(step(&t)==1 && atomic_load(&e.n)==1 && e.last.outcome==AIOS_TASK_FAILED && e.last.code==AIOS_LOST && !atomic_load(&o.n));
    aios_device_status s=status(&t,0);
    CHECK(s.state==AIOS_DEVICE_GONE && !s.entitlement.operations && s.reason==AIOS_FMS_LOST && about(&t,0).broken);
    CHECK(copy(&t,0,AIOS_TRANSFER_TO_DEVICE,&up,1,&e,NULL)==AIOS_LOST);
    aios_native n;CHECK(aios_allocation_native(t.r.d,a,&n)==AIOS_LOST);
    /* The other device goes on as if nothing had happened. */
    plan.hold=0;set();measure(&t);
    CHECK(step(&t)==1 && atomic_load(&o.n)==1 && o.last.outcome==AIOS_TASK_COMPLETED && status(&t,1).live);
    CHECK(copy(&t,1,AIOS_TRANSFER_FROM_DEVICE,&down,1,&o,NULL)==AIOS_OK && step(&t)==1 && !memcmp(in,out,sizeof(in)));
    rig_release(&t.r,a,NULL);rig_release(&t.r,b,NULL);
    CHECK(aios_queue_destroy(t.r.d,t.queue[0])==AIOS_OK);
    CHECK(!about(&t,0).allocations && !about(&t,0).streams && !about(&t,0).events);
    /* A primary context stays broken. With one of the application's it is another device. */
    uint32_t found=7;aios_device all[8];
    CHECK(aios_devices_scan(t.r.d,&found)==AIOS_OK && !found);
    void *mine=mock->context_create(0);
    CHECK(aios_cuda_lend_context(t.c,0,mine)==AIOS_OK && aios_devices_scan(t.r.d,&found)==AIOS_OK && found==1);
    CHECK(aios_device_remove(t.r.d,t.device[0])==AIOS_OK && aios_devices_list(t.r.d,all,8,&found)==AIOS_OK && found==3);
    for(uint32_t i=1;i<3;i++)if(all[i].slot!=t.device[1].slot)t.device[0]=all[i];
    aios_device_limits l=RIG_LIMITS;l.max_sample_age_ns=UINT64_C(4000000000);
    CHECK(aios_device_set_limits(t.r.d,t.device[0],&l)==AIOS_OK);
    measure(&t);measure(&t);
    aios_queue_spec q={t.device[0],0,4,AIOS_QUEUE_ORDERED,0};
    CHECK(status(&t,0).live && aios_queue_create(t.r.d,&q,&t.queue[0])==AIOS_OK && aios_device_domain(t.r.d,t.device[0],0,&t.memory[0])==AIOS_OK);
    a=take(&t,t.memory[0],4096);up.to=at(a,0);
    CHECK(copy(&t,0,AIOS_TRANSFER_TO_DEVICE,&up,1,&e,NULL)==AIOS_OK && step(&t)==1 && e.last.outcome==AIOS_TASK_COMPLETED);
    rig_release(&t.r,a,NULL);
    /* The application destroys its context although it had lent it. */
    CHECK(aios_queue_destroy(t.r.d,t.queue[0])==AIOS_OK);t.queue[0].generation=0;
    mock->context_destroy(mine);
    CHECK(t.b.queue_create(t.b.context,0,0,&n)==AIOS_LOST && about(&t,0).broken);
    measure(&t);CHECK(status(&t,0).state==AIOS_DEVICE_GONE);
    /* The management library says that the second has fallen off the bus. */
    plan.gone=2;set();mock->breaks(1,999);measure(&t);
    CHECK(status(&t,1).state==AIOS_DEVICE_GONE && !status(&t,1).live);
    for(uint32_t i=0;i<2;i++)if(t.queue[i].generation)CHECK(aios_queue_destroy(t.r.d,t.queue[i])==AIOS_OK);
    CHECK(aios_devices_detach(t.r.d,"cuda")==AIOS_OK && aios_cuda_destroy(t.c)==AIOS_OK);
    rig_devices_shut(&t.r);
    nothing_left();
}
/* Many threads, both devices, and the observer; every thread keeps its own current context. */
typedef struct {bench *t;uint32_t which;void *context;int failed;} worker_;
static void *work(void *p) {
    worker_ *w=p;bench *t=w->t;
    uint8_t in[2048],out[2048];
    for(uint32_t round=0;round<40;round++) {
        const uint32_t d=(w->which+round)%2;
        aios_native m;void *h;ends e={0};
        for(size_t i=0;i<sizeof(in);i++)in[i]=(uint8_t)(w->which*31+round+i);
        aios_allocation a;aios_allocation_spec s={.domain=t->memory[d],.bytes=2048,.purpose=AIOS_ALLOCATION_PRIVATE};
        if(aios_allocation_create(t->r.d,&s,&a)!=AIOS_OK){w->failed=1;break;}
        aios_transfer up={host(in),at(a,0),2048},down={at(a,0),host(out),2048};
        int rc;
        while((rc=copy(t,d,AIOS_TRANSFER_TO_DEVICE,&up,1,&e,NULL))==AIOS_BUSY)rig_nap();
        if(rc!=AIOS_OK){w->failed=2;break;}
        while((rc=copy(t,d,AIOS_TRANSFER_FROM_DEVICE,&down,1,&e,NULL))==AIOS_BUSY)rig_nap();
        if(rc!=AIOS_OK){w->failed=3;break;}
        while(atomic_load(&e.n)<2)rig_nap();
        if(memcmp(in,out,sizeof(in)))w->failed=4;
        if(aios_allocation_release(t->r.d,NULL,a)!=AIOS_OK)w->failed=5;
        if(t->b.allocate(t->b.context,d,1,64,1,&m,&h)!=AIOS_OK || !h)w->failed=6;else t->b.free(t->b.context,d,1,m,64);
        if(mock->depth())w->failed=7;
    }
    return NULL;
}
static void test_threads(void) {
    atomic_store(&rig_live_clock,1);
    bench t;open_bench(&t,2,1);
    AWAIT((measure(&t),status(&t,0).live && status(&t,1).live));
    queues(&t);plan.copy_ns=20000;set();
    pthread_t id[8];worker_ w[8];
    for(uint32_t i=0;i<8;i++){w[i]=(worker_){&t,i,NULL,0};MUST(pthread_create(&id[i],NULL,work,&w[i])==0);}
    for(uint32_t i=0;i<8;i++){MUST(pthread_join(id[i],NULL)==0);CHECK(!w[i].failed);}
    aios_devices_stats s=rig_devices(&t.r);
    CHECK(s.submitted==640 && s.completed==640 && !s.failed && !s.duplicates && s.threads==1);
    CHECK(look().copies>=640);
    AWAIT(rig_devices(&t.r).allocations==0);
    close_bench(&t);
    atomic_store(&rig_live_clock,0);
}
int main(void) {
    void *l=dlopen(MOCK_CUDA_LIBRARY,RTLD_NOW|RTLD_LOCAL);
    if(!l){(void)fprintf(stderr,"%s\n",dlerror());return 1;}
    void *f=dlsym(l,"mock_cuda_control");const mock_cuda_calls *(*control)(void);
    memcpy(&control,&f,sizeof(f));MUST(f!=NULL);mock=control();
    test_absence();test_discovery();test_copies();test_peers();test_borrowed();test_failures();test_loss();test_threads();
    SUITE_END("cuda");
}
