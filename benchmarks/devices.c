/* What the runtime adds to work on devices: the bookkeeping, not the devices. Simulated ones
 * stand in for them and compute nothing, so nothing here says how fast any hardware is.
 *
 * Prints "M name value" lines as aios_bench does. p50 to max include two clock reads. The
 * calls are measured without any thread but this one, the latencies with the threads that
 * an application has: one observer, and one for each simulated device in the place of the
 * hardware and its driver. */
#include "bench.h"
#include "aios/device.h"
#include "aios/simulated.h"
#include <sched.h>
#include <stdatomic.h>

#define N 50000
static uint64_t v[8][N];
static bench b;
static aios_simulation *sim;static aios_devices *d;
static aios_device device[2];static aios_domain memory[2];static aios_queue queue[2];static aios_native native[2];
static aios_device_limits limits;
#define TIME(at,call) do {uint64_t t_=ns();call;(at)=ns()-t_;} while(0)

static void devices_open(uint32_t lanes,uint32_t offers,int threads) {
    bench_config c={.lanes=lanes?lanes:1,.contexts=8,.arena=MIB,.blocks=16,.resources=8,.references=8,.private_bytes=65536};
    if(lanes){c.workers=lanes;c.queue=256;c.deferrable=128;c.async=128;}
    bench_open(&b,&c);
    /* Before the contexts: what is to hear of their end has to exist before they do. */
    aios_devices_config t;aios_devices_defaults(&t);t.poll_min_ns=20000;t.poll_max_ns=1000000;
    OK(aios_devices_create(threads?&b.ops:NULL,&t,b.fms,&d));
    bench_admit(&b,8);bench_lanes(&b,c.lanes);
    static aios_simulated_device s[2];memset(s,0,sizeof(s));
    for(int i=0;i<2;i++) {
        aios_device_info *f=&s[i].info;
        f->device_class=AIOS_DEVICE_SIMULATED;f->known=AIOS_KNOWN_IDENTITY;f->identity[0]=(uint8_t)(i+1);
        f->peer_transfers=AIOS_SUPPORT_YES;f->domains=f->engines=1;
        (void)snprintf(f->name,sizeof(f->name),"Simulated %d",i);
        f->domain[0]=(aios_domain_info){.kind=AIOS_DOMAIN_DEVICE,.known=AIOS_KNOWN_TOTAL|AIOS_KNOWN_ALIGNMENT,.total_bytes=UINT64_C(1)<<30,.alignment=256};
        f->engine[0]=(aios_engine_info){AIOS_QUEUE_COMPUTE|AIOS_QUEUE_TRANSFER,0};
        s[i].unordered=1;
    }
    aios_simulation_config sc={.name="bench",.device=s,.devices=2,.allocations=256,.queues=8,.operations=256,
        .offers=offers|AIOS_SIMULATED_PEER,.threads=threads?&b.ops:NULL};
    aios_backend a;uint32_t n=0;aios_device all[3];
    OK(aios_simulation_create(&b.platform,&sc,&sim));OK(aios_simulation_backend(sim,&a));
    aios_device_limits_defaults(&limits);limits.memory_bytes=UINT64_C(1)<<29;limits.recovery_samples=1;limits.operations=128;
    limits.max_sample_age_ns=UINT64_C(3600000000000);limits.interval_ns=1;
    OK(aios_devices_attach(d,&a,&limits,&n));MUST(n==2);
    OK(aios_devices_list(d,all,3,&n));MUST(n==3);
    for(int i=0;i<2;i++) {
        device[i]=all[i+1];OK(aios_device_domain(d,device[i],0,&memory[i]));
        aios_queue_spec q={device[i],0,128,0,0};aios_queue_info qi;
        OK(aios_queue_create(d,&q,&queue[i]));OK(aios_queue_describe(d,queue[i],&qi));native[i]=qi.native;
    }
    for(int k=0;k<2;k++){pause_ns(1000);OK(aios_devices_observe(d));}
}
static void devices_shut(void) {
    if(b.async){(void)aios_async_close(b.async,AIOS_POOL_DRAIN);OK(aios_async_destroy(b.async));b.async=NULL;}
    if(b.pool)OK(aios_pool_wait_idle(b.pool,AIOS_WAIT_FOREVER));
    for(int i=0;i<2;i++)OK(aios_queue_destroy(d,queue[i]));
    aios_devices_stats s;OK(aios_devices_get_stats(d,&s));MUST(!s.duplicates && !s.outstanding && !s.allocations);
    OK(aios_devices_detach(d,"bench"));
    aios_simulation_stats t;OK(aios_simulation_get_stats(sim,&t));MUST(!t.premature && !t.violations);
    OK(aios_simulation_destroy(sim));
    /* The devices go before what they are bound to; the rest as ever. */
    if(b.pool)OK(aios_pool_close(b.pool,AIOS_POOL_DRAIN));
    for(uint32_t i=0;i<b.admitted;i++)OK(aios_context_retire(b.authority,b.context[i]));
    b.admitted=0;
    OK(aios_devices_destroy(d));
    bench_close(&b);
}

/* --- processors, with nothing, with an idle and with a busy device ------------------------ */
static void pair(uint64_t *a,uint64_t *z) {
    aios_ticket k;uint64_t now=ns();
    TIME(*a,OK(aios_authority_acquire(b.authority,now,1,&k)));TIME(*z,OK(aios_authority_retire(b.authority,&k,1)));
}
static void processor(const char *name) {
    char n[64];
    for(int r=0;r<2;r++)for(int i=0;i<N;i++)pair(&v[0][i],&v[1][i]);
    (void)snprintf(n,sizeof(n),"processor_authorize_%s",name);distribution(n,v[0],N);
    (void)snprintf(n,sizeof(n),"processor_retire_%s",name);distribution(n,v[1],N);
}
static void authorization(void) {
    bench_open(&b,&(bench_config){.lanes=1,.contexts=8});bench_admit(&b,8);bench_lanes(&b,1);
    processor("without");bench_close(&b);
    devices_open(0,0,0);processor("with_devices");
    aios_operation_spec s;memset(&s,0,sizeof(s));s.queue=queue[0];s.kind=AIOS_OPERATION_COMPUTE;
    aios_operation id[64];aios_simulated_work w={.duration_ns=1};aios_native f;
    for(int i=0;i<64;i++){OK(aios_operation_begin(d,&s,&id[i]));OK(aios_simulation_submit(sim,native[0],&w,&f));OK(aios_operation_submitted(d,id[i],&f,1));}
    processor("with_64_outstanding");
    pause_ns(1000);uint32_t over=0,n=0;while(over<64){OK(aios_devices_step(d,&n));over+=n;}
    devices_shut();
}
/* --- the calls -------------------------------------------------------------------------- */
static uint32_t told;
static void tell(void *user,const aios_operation_result *r){(void)user;(void)r;told++;}
static void calls(uint32_t uses,const char *name) {
    char n[64];aios_allocation m[4];aios_allocation_use u[4];
    for(uint32_t i=0;i<4;i++) {
        aios_allocation_spec a={.domain=memory[0],.bytes=65536,.purpose=AIOS_ALLOCATION_PRIVATE,.owner=b.context[0]};
        OK(aios_allocation_create(d,&a,&m[i]));u[i]=(aios_allocation_use){m[i],AIOS_ACCESS_WRITE,0};
    }
    aios_operation_spec s;memset(&s,0,sizeof(s));
    s.queue=queue[0];s.kind=AIOS_OPERATION_COMPUTE;s.context=b.context[0];s.uses=u;s.use_count=uses;s.done=tell;
    aios_simulated_work w={.duration_ns=1};
    for(int i=0;i<N;i++) {
        aios_operation id;aios_native f;uint32_t over;
        TIME(v[0][i],OK(aios_operation_begin(d,&s,&id)));
        TIME(v[1][i],OK(aios_simulation_submit(sim,native[0],&w,&f)));
        TIME(v[2][i],OK(aios_operation_submitted(d,id,&f,1)));
        while(aios_simulation_advance(sim,&over)==AIOS_OK && !over){}
        const uint32_t before=told;
        TIME(v[3][i],OK(aios_devices_step(d,&over)));MUST(over==1 && told==before+1);
    }
    const char *const what[]={"begin","native_submit","submitted","end"};
    for(int k=0;k<4;k++){(void)snprintf(n,sizeof(n),"device_%s_%s",what[k],name);distribution(n,v[k],N);}
    for(uint32_t i=0;i<4;i++)OK(aios_allocation_release(d,&b.context[0],m[i]));
}
static void bookkeeping(void) {
    devices_open(0,0,0);
    calls(0,"0_uses");calls(4,"4_uses");
    /* Refused, because the device is full: the answer costs no more than a yes. */
    for(int i=0;i<N;i++) {
        aios_allocation_spec a={.domain=memory[0],.bytes=4096,.purpose=AIOS_ALLOCATION_PRIVATE};aios_allocation m;
        aios_foreign_memory f={.memory={{UINT64_C(0x1000),0}}};
        TIME(v[0][i],OK(aios_allocation_create(d,&a,&m)));TIME(v[1][i],OK(aios_allocation_release(d,NULL,m)));
        TIME(v[2][i],OK(aios_allocation_adopt(d,&a,&f,&m)));TIME(v[3][i],OK(aios_allocation_release(d,NULL,m)));
        aios_fence e;aios_fence_result r;
        OK(aios_fence_create(d,&e));TIME(v[4][i],OK(aios_fence_signal(d,e,0)));
        TIME(v[5][i],OK(aios_fence_query(d,e,&r)));OK(aios_fence_release(d,e));
        TIME(v[6][i],OK(aios_devices_observe(d)));
    }
    const char *const what[]={"memory_allocate","memory_release","memory_register","memory_unregister","fence_signal","fence_query","observe_2_devices"};
    for(int k=0;k<7;k++)distribution(what[k],v[k],N);
    /* A transfer: all of it, and the part that is the adapter's. */
    aios_allocation m;aios_allocation_spec a={.domain=memory[0],.bytes=4096,.purpose=AIOS_ALLOCATION_PRIVATE};OK(aios_allocation_create(d,&a,&m));
    static char host[64];
    aios_operation_spec s;memset(&s,0,sizeof(s));s.queue=queue[0];
    aios_transfer t={{.address=host},{.allocation=m},sizeof(host)};
    for(int i=0;i<N;i++) {
        aios_operation id;uint32_t over=0;
        TIME(v[0][i],OK(aios_operation_transfer(d,&s,AIOS_TRANSFER_TO_DEVICE,&t,1,&id)));
        while(!over){OK(aios_simulation_advance(sim,NULL));OK(aios_devices_step(d,&over));}
    }
    distribution("transfer_64_bytes",v[0],N);OK(aios_allocation_release(d,NULL,m));
    devices_shut();
}
/* --- the ends, with threads ------------------------------------------------------------- */
static _Atomic uint64_t ran,heard;static atomic_uint ends;
static int device_runs(void *user,aios_simulation *x){(void)user;(void)x;atomic_store(&ran,ns());return 0;}
static void hear(void *user,const aios_operation_result *r){(void)user;MUST(r->outcome==AIOS_TASK_COMPLETED);atomic_store(&heard,ns());atomic_fetch_add(&ends,1);}
static void observe(uint32_t offers,const char *name) {
    enum {ROUNDS=2000};char n[64];
    devices_open(0,offers,1);atomic_store(&ends,0);
    aios_operation_spec s;memset(&s,0,sizeof(s));s.queue=queue[0];s.kind=AIOS_OPERATION_COMPUTE;s.done=hear;
    aios_simulated_work w={.run=device_runs,.duration_ns=100000};
    for(unsigned i=0;i<ROUNDS;i++) {
        aios_operation id;aios_native f;
        OK(aios_operation_begin(d,&s,&id));OK(aios_simulation_submit(sim,native[0],&w,&f));OK(aios_operation_submitted(d,id,&f,1));
        while(atomic_load(&ends)<=i)pause_ns(20000);
        v[0][i]=atomic_load(&heard)-atomic_load(&ran);
    }
    (void)snprintf(n,sizeof(n),"end_seen_by_%s",name);distribution(n,v[0],ROUNDS);
    devices_shut();
}
/* One device waits for another: the end of the work on the first, a callback on a lane, and
   the submission to the second. */
typedef struct {uint32_t device;_Atomic uint64_t begun,submitted;} leg;
static int walk(void *user,aios_lane_view *lane) {
    leg *l=user;atomic_store(&l->begun,ns());
    aios_operation_spec s;memset(&s,0,sizeof(s));aios_operation id;aios_native f;
    s.queue=queue[l->device];s.kind=AIOS_OPERATION_COMPUTE;s.lane=lane;s.context=lane->context;
    aios_simulated_work w={.run=device_runs,.duration_ns=100000};
    OK(aios_operation_begin(d,&s,&id));OK(aios_simulation_submit(sim,native[l->device],&w,&f));OK(aios_operation_submitted(d,id,&f,1));
    atomic_store(&l->submitted,ns());return AIOS_TASK_SUBMITTED;
}
static void across(void) {
    enum {ROUNDS=2000};
    devices_open(2,AIOS_SIMULATED_NOTIFY,1);
    static leg l[ROUNDS+1];uint64_t before=0;aios_request last;
    for(uint32_t i=0;i<=ROUNDS;i++) {
        aios_request_spec q;memset(&q,0,sizeof(q));
        l[i].device=i&1;q.context=b.context[0];q.run=walk;q.user=&l[i];q.width=1;q.flags=AIOS_TASK_EXTERNAL|AIOS_TASK_DEFERRABLE;
        if(i){q.after_count=1;q.after[0]=last;}
        OK(aios_async_submit(b.async,&q,&last));
        if(!i)continue;
        aios_completion c;uint32_t n;OK(aios_async_take(b.async,&c,1,UINT64_C(10000000000),&n));
        MUST(c.user==&l[i-1] && c.outcome==AIOS_TASK_COMPLETED);
        before=atomic_load(&ran);
        while(!atomic_load(&l[i].submitted))sched_yield();
        v[0][i-1]=atomic_load(&l[i].begun)-before;v[1][i-1]=atomic_load(&l[i].submitted)-before;
    }
    aios_completion c;uint32_t n;OK(aios_async_take(b.async,&c,1,UINT64_C(10000000000),&n));
    distribution("dependent_callback_begins",v[0],ROUNDS);distribution("dependent_device_submitted",v[1],ROUNDS);
    devices_shut();
}
/* --- the entitlement changes while work is outstanding -------------------------------------- */
static void contraction(void) {
    enum {ROUNDS=2000};
    devices_open(1,AIOS_SIMULATED_NOTIFY,1);
    aios_simulated_condition low,high;
    OK(aios_simulation_get_condition(sim,0,&high));low=high;low.pressure=AIOS_PRESSURE_CRITICAL;
    for(int i=0;i<ROUNDS;i++) {
        aios_operation_spec s;memset(&s,0,sizeof(s));s.queue=queue[0];s.kind=AIOS_OPERATION_COMPUTE;s.done=hear;
        aios_operation id,no;aios_native f;aios_simulated_work w={.run=device_runs,.duration_ns=50000};
        const unsigned before=atomic_load(&ends);
        OK(aios_operation_begin(d,&s,&id));OK(aios_simulation_submit(sim,native[0],&w,&f));OK(aios_operation_submitted(d,id,&f,1));
        OK(aios_simulation_set_condition(sim,0,&low));uint64_t t=ns();
        OK(aios_devices_observe(d));MUST(aios_operation_begin(d,&s,&no)==AIOS_REFUSED);v[0][i]=ns()-t;
        while(atomic_load(&ends)==before)sched_yield();
        v[1][i]=atomic_load(&heard)-t;
        /* A task waits for the device to be entitled again. */
        leg l;memset(&l,0,sizeof(l));aios_request_spec q;memset(&q,0,sizeof(q));aios_request r;
        extern int patient(void *,aios_lane_view *);
        q.context=b.context[0];q.run=patient;q.user=&l;q.width=1;q.flags=AIOS_TASK_EXTERNAL|AIOS_TASK_DEFERRABLE;
        OK(aios_async_submit(b.async,&q,&r));
        while(bench_stats(&b).deferred<1)pause_ns(5000);
        OK(aios_simulation_set_condition(sim,0,&high));t=ns();OK(aios_devices_observe(d));
        aios_completion c;uint32_t n;OK(aios_async_take(b.async,&c,1,UINT64_C(10000000000),&n));MUST(c.outcome==AIOS_TASK_COMPLETED);
        v[2][i]=atomic_load(&l.submitted)-t;
        pause_ns(20000);
    }
    distribution("contraction_effective",v[0],ROUNDS);distribution("contraction_last_end",v[1],ROUNDS);
    distribution("recovery_first_submission",v[2],ROUNDS);
    devices_shut();
}
int patient(void *user,aios_lane_view *lane);
int patient(void *user,aios_lane_view *lane) {
    leg *l=user;aios_operation_spec s;memset(&s,0,sizeof(s));aios_operation id;aios_native f;
    s.queue=queue[0];s.kind=AIOS_OPERATION_COMPUTE;s.lane=lane;s.context=lane->context;s.flags=AIOS_OPERATION_WAIT;
    int rc=aios_operation_begin(d,&s,&id);
    if(rc==AIOS_BUSY)return AIOS_TASK_DEFER;
    aios_simulated_work w={.duration_ns=1000};
    OK(rc);OK(aios_simulation_submit(sim,native[0],&w,&f));OK(aios_operation_submitted(d,id,&f,1));
    atomic_store(&l->submitted,ns());return AIOS_TASK_SUBMITTED;
}
int main(int argc,char **argv) {
    const char *k=argc>1?argv[1]:"";
    if(!strcmp(k,"authorization"))authorization();
    else if(!strcmp(k,"calls"))bookkeeping();
    else if(!strcmp(k,"ends")){observe(AIOS_SIMULATED_NOTIFY,"a_call");observe(AIOS_SIMULATED_WAIT,"a_native_wait");observe(0,"asking");}
    else if(!strcmp(k,"across"))across();
    else if(!strcmp(k,"contraction"))contraction();
    else {fprintf(stderr,"usage: aios_devices authorization|calls|ends|across|contraction\n");return 2;}
    return 0;
}
