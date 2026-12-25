/* The Metal adapter under the runtime that uses it, with an imitation of Metal. It tests what
 * the adapter decides (src/backends/metal/metal.c); nothing of Apple's is involved, and it is
 * no evidence for a Mac. That is qualification/metal. */
#define _POSIX_C_SOURCE 200809L
#include "support/aios_test.h"
#include "support/device_rig.h"
#include "aios/backends/metal.h"
#include "mock_metal.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static mock_metal_plan plan;
static void set(void){mock_metal_set(&plan);plan.fail_buffer=plan.fail_queue=plan.fail_blits=0;plan.error=0;}
static void fresh(void){plan.devices=0;set();plan=(mock_metal_plan){.devices=2};set();}
static mock_metal_state look(void) {
    mock_metal_state s=mock_metal_look();
    if(s.violations)(void)fprintf(stderr,"violation: %s\n",s.violation);
    MUST(!s.violations);return s;
}
typedef struct {devices_rig r;aios_metal *m;uint32_t n;aios_device device[2];aios_domain memory[2],near[2];aios_queue queue[2];} bench;
static void measure(bench *t){if(!atomic_load(&rig_live_clock))rig_pass(1);MUST(aios_devices_observe(t->r.d)==AIOS_OK);}
static void open_bench(bench *t,int threads,uint64_t budget) {
    memset(t,0,sizeof(*t));
    devices_rig_config n={.base={.lanes=2,.contexts=4,.pool={.queue_capacity=64,.deferrable_capacity=16}},.threads=threads};
    n.base.memory=(aios_memory_config){64*MIB,64,0};n.base.private_bytes=65536;
    rig_devices_open(&t->r,&n);
    aios_backend b;
    CHECK(aios_metal_create(NULL,&t->m,NULL,0)==AIOS_OK && aios_metal_backend(t->m,&b)==AIOS_OK);
    aios_device_limits l=RIG_LIMITS;l.max_sample_age_ns=UINT64_C(4000000000);l.memory_bytes=budget;l.unmeasured=1;
    CHECK(aios_devices_attach(t->r.d,&b,&l,&t->n)==AIOS_OK && t->n==plan.devices);
    aios_device all[3];uint32_t many=0;
    CHECK(aios_devices_list(t->r.d,all,3,&many)==AIOS_OK && many==t->n+1);
    measure(t);
    for(uint32_t i=0;i<t->n;i++) {
        t->device[i]=all[1+i];
        aios_queue_spec q={t->device[i],0,16,AIOS_QUEUE_ORDERED,0};
        CHECK(aios_device_domain(t->r.d,t->device[i],0,&t->memory[i])==AIOS_OK && aios_queue_create(t->r.d,&q,&t->queue[i])==AIOS_OK);
        t->near[i]=t->memory[i];
        if(i)CHECK(aios_device_domain(t->r.d,t->device[i],1,&t->near[i])==AIOS_OK);
    }
}
static void close_bench(bench *t) {
    for(uint32_t i=0;i<t->n;i++)CHECK(aios_queue_destroy(t->r.d,t->queue[i])==AIOS_OK);
    CHECK(aios_devices_detach(t->r.d,"metal")==AIOS_OK && aios_metal_destroy(t->m)==AIOS_OK);
    rig_devices_shut(&t->r);
    AWAIT(!look().objects && !look().bytes);             /* Metal lets go of a command buffer after its last call */
}
static aios_metal_device about(bench *t,uint32_t i){aios_metal_device d;MUST(aios_metal_describe(t->m,i,&d)==AIOS_OK);return d;}
static aios_allocation take(bench *t,aios_domain where,uint64_t bytes) {
    aios_allocation a;aios_allocation_spec s={.domain=where,.bytes=bytes,.purpose=AIOS_ALLOCATION_PRIVATE};
    MUST(aios_allocation_create(t->r.d,&s,&a)==AIOS_OK);return a;
}
typedef struct {atomic_int n;aios_operation_result last;} ends;
static void ended(void *user,const aios_operation_result *o){ends *e=user;e->last=*o;atomic_fetch_add(&e->n,1);}
static aios_transfer_end at(aios_allocation a,uint64_t offset){return (aios_transfer_end){.allocation=a,.offset=offset};}
static int copy(bench *t,uint32_t i,aios_transfer_direction way,aios_allocation a,uint64_t x,aios_allocation b,uint64_t y,uint64_t n,ends *e) {
    aios_operation o;aios_operation_spec s={.queue=t->queue[i],.done=ended,.user=e};aios_transfer c={at(a,x),at(b,y),n};
    return aios_operation_transfer(t->r.d,&s,way,&c,1,&o);
}
static void wait_for(bench *t,ends *e,int n){AWAIT(((void)(atomic_load(&rig_live_clock)?0:rig_step(&t->r)),atomic_load(&e->n)>=n));CHECK(atomic_load(&e->n)==n);}
static uint8_t *bytes_of(bench *t,aios_allocation a){void *p;MUST(aios_allocation_host(t->r.d,a,&p)==AIOS_OK && p);return p;}

static void test_discovery(void) {
    aios_metal *m;char why[64];aios_metal_config bad={.reserved=1};
    plan.devices=0;set();
    CHECK(aios_metal_create(NULL,&m,why,sizeof(why))==AIOS_REFUSED && !m && strstr(why,"no device") && aios_metal_create(&bad,&m,why,sizeof(why))==AIOS_INVALID);
    CHECK(aios_metal_destroy(NULL)==AIOS_INVALID);AWAIT(!look().objects);
    fresh();bench t;open_bench(&t,0,64*MIB);
    aios_device_info a,b;
    CHECK(aios_device_describe(t.r.d,t.device[0],&a)==AIOS_OK && aios_device_describe(t.r.d,t.device[1],&b)==AIOS_OK);
    CHECK(!strcmp(a.name,"Mock Metal integrated") && !strcmp(a.backend,"metal") && !(a.known&AIOS_KNOWN_IDENTITY) && a.unified==AIOS_SUPPORT_YES);
    CHECK(a.device_class==AIOS_DEVICE_INTEGRATED && a.domains==1 && a.domain[0].kind==AIOS_DOMAIN_UNIFIED && a.domain[0].host_access==AIOS_SUPPORT_YES);
    CHECK(b.device_class==AIOS_DEVICE_DISCRETE && b.domains==2 && b.domain[0].kind==AIOS_DOMAIN_DEVICE && b.domain[0].host_access==AIOS_SUPPORT_NO &&
        b.domain[1].kind==AIOS_DOMAIN_PINNED && !(b.domain[1].known&AIOS_KNOWN_TOTAL) && b.synchronization==(AIOS_SYNC_QUERY|AIOS_SYNC_NOTIFY));
    aios_metal_device d=about(&t,0);
    CHECK(d.registry_id==0x100000400 && d.unified && d.low_power && !d.removable && d.working_set_bytes==1536*MIB && d.queues==1 && d.page_bytes);
    /* Free memory is not known, and is not said to be nothing. */
    aios_device_status s;CHECK(aios_device_get_status(t.r.d,t.device[0],&s)==AIOS_OK && s.live && !s.sample.available_known);
    CHECK(aios_metal_destroy(t.m)==AIOS_BUSY);
    close_bench(&t);
}
static void test_copies(int inside) {
    fresh();plan.inside=inside;set();
    bench t;open_bench(&t,0,64*MIB);
    for(uint32_t i=0;i<2;i++) {
        ends e={0};
        aios_allocation in=take(&t,t.near[i],8192),mid=take(&t,t.memory[i],8192),out=take(&t,t.near[i],8192);
        uint8_t *a=bytes_of(&t,in),*z=bytes_of(&t,out);
        for(int k=0;k<8192;k++)a[k]=(uint8_t)(k*7);
        memset(z,0,8192);
        CHECK(copy(&t,i,i?AIOS_TRANSFER_TO_DEVICE:AIOS_TRANSFER_WITHIN,in,0,mid,4096,4096,&e)==AIOS_OK);
        CHECK(copy(&t,i,i?AIOS_TRANSFER_FROM_DEVICE:AIOS_TRANSFER_WITHIN,mid,4096,out,0,4096,&e)==AIOS_OK);
        wait_for(&t,&e,2);
        CHECK(e.last.outcome==AIOS_TASK_COMPLETED && !memcmp(a,z,4096) && !about(&t,i).submissions);
        /* macOS copies whole words, and buffers only. */
        CHECK(copy(&t,i,AIOS_TRANSFER_WITHIN,mid,0,mid,4097,4,&e)==AIOS_REFUSED && copy(&t,i,AIOS_TRANSFER_WITHIN,mid,0,mid,4096,6,&e)==AIOS_REFUSED);
        aios_operation o;aios_operation_spec s={.queue=t.queue[i],.done=ended,.user=&e};aios_transfer plain={{.address=a},at(mid,0),4096};
        CHECK(aios_operation_transfer(t.r.d,&s,AIOS_TRANSFER_TO_DEVICE,&plain,1,&o)==AIOS_REFUSED);
        /* Many at once, in one command buffer. */
        aios_transfer many[AIOS_TRANSFERS];const uint64_t before=look().copies;
        for(uint32_t k=0;k<AIOS_TRANSFERS;k++)many[k]=(aios_transfer){at(mid,k*64),at(mid,2048+k*64),64};
        CHECK(aios_operation_transfer(t.r.d,&s,AIOS_TRANSFER_WITHIN,many,AIOS_TRANSFERS,&o)==AIOS_OK);wait_for(&t,&e,3);
        CHECK(look().copies==before+AIOS_TRANSFERS);
        rig_release(&t.r,in,NULL);rig_release(&t.r,mid,NULL);rig_release(&t.r,out,NULL);
        CHECK(!about(&t,i).allocations);
    }
    close_bench(&t);
}
/* Command buffers, a queue, a buffer and host memory of the application's own. */
static int let_go;
static void own_buffer(void *user,aios_native memory,uint64_t bytes){(void)user;(void)bytes;let_go++;mock_metal_drop((void*)(uintptr_t)memory.word[0]);}
static void test_own(void) {
    fresh();bench t;open_bench(&t,0,64*MIB);
    void *d,*host,*other;CHECK(aios_metal_handle(t.m,0,&d)==AIOS_OK && aios_metal_handle(t.m,1,&other)==AIOS_OK);
    void *q=mock_metal_queue(d),*b=mock_metal_buffer(d,4096,&host),*wrong_queue=mock_metal_queue(other);
    aios_queue mine;aios_queue_spec qs={t.device[0],0,4,AIOS_QUEUE_ORDERED,0};
    CHECK(aios_queue_adopt(t.r.d,&qs,(aios_native){{(uintptr_t)q,0}},&mine)==AIOS_OK);
    aios_allocation a;aios_allocation_spec as={.domain=t.memory[0],.bytes=4096,.purpose=AIOS_ALLOCATION_PRIVATE};
    aios_foreign_memory f={{{(uintptr_t)b,0}},host,own_buffer,NULL};
    CHECK(aios_allocation_adopt(t.r.d,&as,&f,&a)==AIOS_OK);
    ends e={0};aios_operation o;aios_native n;aios_allocation_use use={a,AIOS_ACCESS_WRITE,0};
    aios_operation_spec s={.queue=mine,.kind=AIOS_OPERATION_COMPUTE,.uses=&use,.use_count=1,.done=ended,.user=&e};
    void *c=mock_metal_commands(q,b,4096,0x42);
    CHECK(aios_operation_begin(t.r.d,&s,&o)==AIOS_OK && aios_metal_watch(t.m,0,c,&n)==AIOS_OK);
    mock_metal_commit(c);
    CHECK(aios_operation_submitted(t.r.d,o,&n,1)==AIOS_OK);
    CHECK(aios_metal_watch(t.m,0,c,&n)==AIOS_INVALID);                               /* too late */
    mock_metal_drop(c);
    wait_for(&t,&e,1);
    CHECK(e.last.outcome==AIOS_TASK_COMPLETED && ((uint8_t*)host)[4095]==0x42);
    c=mock_metal_commands(wrong_queue,b,4096,0);CHECK(aios_metal_watch(t.m,0,c,&n)==AIOS_INVALID);mock_metal_commit(c);mock_metal_drop(c);
    CHECK(aios_queue_destroy(t.r.d,mine)==AIOS_OK && !let_go);
    rig_release(&t.r,a,NULL);CHECK(let_go==1);
    /* Memory of the host's, without a copy. */
    const size_t page=about(&t,0).page_bytes;void *raw=NULL;aios_foreign_memory m;
    MUST(posix_memalign(&raw,page,2*page)==0);memset(raw,0x17,2*page);
    CHECK(aios_metal_import_host(t.m,0,(uint8_t*)raw+64,page,&m)==AIOS_INVALID && aios_metal_import_host(t.m,0,raw,page-4,&m)==AIOS_INVALID);
    CHECK(aios_metal_import_host(t.m,0,raw,UINT64_C(2)<<30,&m)==AIOS_NOMEM);
    plan.fail_buffer=1;set();CHECK(aios_metal_import_host(t.m,0,raw,2*page,&m)==AIOS_NOMEM && aios_metal_import_host(t.m,0,raw,2*page,&m)==AIOS_OK && m.host==raw);
    as.bytes=2*page;CHECK(aios_allocation_adopt(t.r.d,&as,&m,&a)==AIOS_OK);
    aios_allocation z=take(&t,t.memory[0],page);
    CHECK(copy(&t,0,AIOS_TRANSFER_WITHIN,a,page,z,0,page,&e)==AIOS_OK);wait_for(&t,&e,2);
    CHECK(bytes_of(&t,z)[page-1]==0x17);
    rig_release(&t.r,z,NULL);rig_release(&t.r,a,NULL);CHECK(((uint8_t*)raw)[0]==0x17);free(raw);
    AWAIT(look().objects==4);                                                        /* two queues of the adapter's, two of mine */
    mock_metal_drop(q);mock_metal_drop(wrong_queue);
    close_bench(&t);
}
static void test_failures(void) {
    fresh();bench t;open_bench(&t,0,64*MIB);
    aios_backend b;aios_native n;void *h;aios_queue q;ends e={0};
    CHECK(aios_metal_backend(t.m,&b)==AIOS_OK);
    plan.fail_buffer=1;set();CHECK(b.allocate(b.context,0,0,4096,0,&n,&h)==AIOS_NOMEM && !about(&t,0).allocations);
    CHECK(b.allocate(b.context,0,0,UINT64_C(2)<<30,0,&n,&h)==AIOS_NOMEM && b.allocate(b.context,0,1,4096,0,&n,&h)==AIOS_INVALID);
    CHECK(b.allocate(b.context,1,0,4096,512,&n,&h)==AIOS_REFUSED && b.allocate(b.context,0,0,4096,UINT64_C(1)<<40,&n,&h)==AIOS_REFUSED);
    plan.fail_queue=1;set();aios_queue_spec qs={t.device[0],0,4,0,0};CHECK(aios_queue_create(t.r.d,&qs,&q)==AIOS_NOMEM && about(&t,0).queues==1);
    aios_allocation a=take(&t,t.memory[0],4096),z=take(&t,t.memory[0],4096);
    plan.fail_blits=1;set();CHECK(copy(&t,0,AIOS_TRANSFER_WITHIN,a,0,z,0,4096,&e)==AIOS_NOMEM && !about(&t,0).submissions);
    static const struct {int64_t error;int32_t code;} ways[]={{1,AIOS_METAL_ERROR(1)},{8,AIOS_METAL_ERROR(8)},{-5,AIOS_METAL_ERROR(-5)},{INT64_MIN+1,AIOS_METAL_ERROR(0)}};
    for(int k=0;k<4;k++) {
        plan.error=ways[k].error;set();CHECK(copy(&t,0,AIOS_TRANSFER_WITHIN,a,0,z,0,4096,&e)==AIOS_OK);wait_for(&t,&e,k+1);
        CHECK(e.last.outcome==AIOS_TASK_FAILED && e.last.code==ways[k].code && !about(&t,0).broken);
    }
    rig_release(&t.r,a,NULL);rig_release(&t.r,z,NULL);
    close_bench(&t);
}
static void test_loss(int later) {
    fresh();bench t;open_bench(&t,0,64*MIB);
    ends e={0},o={0};
    aios_allocation a=take(&t,t.memory[1],4096),b=take(&t,t.memory[1],4096),x=take(&t,t.memory[0],4096),y=take(&t,t.memory[0],4096);
    plan.hold=3;set();
    CHECK(copy(&t,1,AIOS_TRANSFER_WITHIN,a,0,b,0,4096,&e)==AIOS_OK && copy(&t,1,AIOS_TRANSFER_WITHIN,b,0,a,0,4096,&e)==AIOS_OK);
    CHECK(copy(&t,0,AIOS_TRANSFER_WITHIN,x,0,y,0,4096,&o)==AIOS_OK && !rig_step(&t.r));
    CHECK(aios_allocation_release(t.r.d,NULL,a)==AIOS_OK);
    mock_metal_remove(1,later);
    if(later){CHECK(!rig_step(&t.r) && about(&t,1).allocations==2);plan.hold=1;set();}
    wait_for(&t,&e,2);
    CHECK(e.last.outcome==AIOS_TASK_FAILED && e.last.code==AIOS_LOST && about(&t,1).broken && !atomic_load(&o.n));
    aios_device_status s;measure(&t);
    CHECK(aios_device_get_status(t.r.d,t.device[1],&s)==AIOS_OK && s.state==AIOS_DEVICE_GONE && !s.live);
    AWAIT(((void)rig_step(&t.r),about(&t,1).allocations==1));
    plan.hold=0;set();wait_for(&t,&o,1);CHECK(o.last.outcome==AIOS_TASK_COMPLETED);   /* the other goes on */
    rig_release(&t.r,b,NULL);rig_release(&t.r,x,NULL);rig_release(&t.r,y,NULL);
    close_bench(&t);
}
/* A budget of 16 MiB on memory that is the host's as well: it is kept, and nothing is lost by it. */
static void test_small(void) {
    fresh();plan.devices=1;set();
    bench t;open_bench(&t,0,16*MIB);
    aios_allocation a[4],more;ends e={0};
    aios_allocation_spec s={.domain=t.memory[0],.bytes=4*MIB,.purpose=AIOS_ALLOCATION_PRIVATE};
    for(int i=0;i<4;i++)CHECK(aios_allocation_create(t.r.d,&s,&a[i])==AIOS_OK);
    s.bytes=4;CHECK(aios_allocation_create(t.r.d,&s,&more)==AIOS_REFUSED);
    CHECK(about(&t,0).allocated_bytes==16*MIB);
    aios_domain_status d;CHECK(aios_domain_get_status(t.r.d,t.memory[0],&d)==AIOS_OK && d.committed_bytes==16*MIB);
    memset(bytes_of(&t,a[0]),0x5e,4*MIB);
    for(int i=0;i<3;i++)CHECK(copy(&t,0,AIOS_TRANSFER_WITHIN,a[i],0,a[i+1],0,4*MIB,&e)==AIOS_OK);
    wait_for(&t,&e,3);CHECK(bytes_of(&t,a[3])[4*MIB-1]==0x5e);
    for(int i=0;i<4;i++)rig_release(&t.r,a[i],NULL);
    s.bytes=4;CHECK(aios_allocation_create(t.r.d,&s,&more)==AIOS_OK);rig_release(&t.r,more,NULL);
    close_bench(&t);
}
/* The end is told by the driver's call, not found by asking. */
typedef struct {bench *t;uint32_t i;int failed;} worker_;
static void *work(void *p) {
    worker_ *w=p;bench *t=w->t;const uint32_t i=w->i&1;
    for(uint32_t round=0;round<100 && !w->failed;round++) {
        ends e={0};aios_allocation in=take(t,t->near[i],4096),mid=take(t,t->memory[i],4096),out=take(t,t->near[i],4096);int rc;
        memset(bytes_of(t,in),(int)(w->i*31+round),4096);
        while((rc=copy(t,i,i?AIOS_TRANSFER_TO_DEVICE:AIOS_TRANSFER_WITHIN,in,0,mid,0,4096,&e))==AIOS_BUSY)rig_nap();
        if(rc==AIOS_OK)while((rc=copy(t,i,i?AIOS_TRANSFER_FROM_DEVICE:AIOS_TRANSFER_WITHIN,mid,0,out,0,4096,&e))==AIOS_BUSY)rig_nap();
        if(rc!=AIOS_OK){w->failed=1;break;}
        while(atomic_load(&e.n)<2)rig_nap();
        if(bytes_of(t,out)[4095]!=(uint8_t)(w->i*31+round))w->failed=1;
        rig_release(&t->r,in,NULL);rig_release(&t->r,mid,NULL);rig_release(&t->r,out,NULL);
    }
    return NULL;
}
static void test_threads(void) {
    fresh();atomic_store(&rig_live_clock,1);
    bench t;open_bench(&t,1,64*MIB);
    pthread_t id[6];worker_ w[6];const uint64_t calls=look().calls;
    for(uint32_t k=0;k<6;k++){w[k]=(worker_){&t,k,0};MUST(pthread_create(&id[k],NULL,work,&w[k])==0);}
    for(uint32_t k=0;k<6;k++){MUST(pthread_join(id[k],NULL)==0);CHECK(!w[k].failed);}
    aios_devices_stats s=rig_devices(&t.r);
    CHECK(s.submitted==1200 && s.completed==1200 && !s.failed && !s.duplicates);
    AWAIT(look().calls==calls+1200);
    close_bench(&t);
    atomic_store(&rig_live_clock,0);
}
int main(void) {
    test_discovery();test_copies(0);mock_metal_stop();test_copies(1);test_own();test_failures();test_loss(0);test_loss(1);test_small();test_threads();
    mock_metal_stop();
    SUITE_END("metal");
}
