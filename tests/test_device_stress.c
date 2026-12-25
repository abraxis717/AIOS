/* Devices under real threads: work of many contexts on several devices, while devices are
   revoked, lost and found again, operations cancelled and run out of time, and memory
   comes and goes. The simulation keeps accounts of its own; both have to agree. */
#define _POSIX_C_SOURCE 200809L
#include "support/aios_test.h"
#include "support/device_rig.h"
#include <pthread.h>
#include <string.h>

#define CONTEXTS 32
#define REQUESTS 3000
static devices_rig r;
static struct {
    atomic_uint begun,done,told;
    atomic_uint how[3],lost,expired,refused;
    atomic_uint_fast64_t held;
} seen;
static uint32_t draw(uint32_t *s){*s^=*s<<13;*s^=*s>>17;*s^=*s<<5;return *s;}

typedef struct {
    uint32_t seed,context;
    atomic_uint ends;                      /* of the operation */
    atomic_int submitted;
    aios_allocation memory;int kept;
} request;
static request *requests;
static pthread_rwlock_t handles=PTHREAD_RWLOCK_INITIALIZER;     /* r.device and what belongs to it */

static void operation_over(void *user,const aios_operation_result *o) {
    request *q=user;
    MUST(atomic_fetch_add(&q->ends,1)==0);
    MUST(o->over_ns>=o->begun_ns);
    atomic_fetch_add(&seen.told,1);
    if(o->outcome==AIOS_TASK_FAILED && o->code==AIOS_LOST)atomic_fetch_add(&seen.lost,1);
    if(o->outcome==AIOS_TASK_FAILED && o->code==AIOS_EXPIRED)atomic_fetch_add(&seen.expired,1);
}
#define NOT_NOW (-100)
static int run(void *user,aios_lane_view *v) {
    request *q=user;
    uint32_t s=q->seed+v->attempt*7919;
    if(aios_lane_cancel_requested(v))return NOT_NOW;
    MUST(pthread_rwlock_rdlock(&handles)==0);
    uint32_t i=q->seed%r.count;
    aios_queue queue=r.queue[i];aios_domain domain=r.memory[i];
    MUST(pthread_rwlock_unlock(&handles)==0);
    if(!q->memory.generation) {
        aios_allocation_spec a={.domain=domain,.bytes=1024+draw(&s)%65536,.owner=v->context,
            .purpose=draw(&s)%3?AIOS_ALLOCATION_PRIVATE:AIOS_ALLOCATION_SCRATCH};
        int rc=aios_allocation_create(r.d,&a,&q->memory);
        if(rc==AIOS_REFUSED || rc==AIOS_BUSY || rc==AIOS_NOMEM)return AIOS_TASK_YIELD;
        if(rc!=AIOS_OK)return NOT_NOW;
    }
    aios_allocation_use use={q->memory,AIOS_ACCESS_WRITE,0};
    aios_operation_spec o={.queue=queue,.context=v->context,.kind=AIOS_OPERATION_COMPUTE,.flags=AIOS_OPERATION_WAIT,
        .uses=&use,.use_count=1,.lane=v,.done=operation_over,.user=q};
    if(draw(&s)%16==0)o.timeout_ns=20000;
    aios_operation id;
    int rc=aios_operation_begin(r.d,&o,&id);
    if(rc==AIOS_BUSY)return AIOS_TASK_DEFER;
    if(rc==AIOS_OVERFLOW)return AIOS_TASK_YIELD;
    if(rc==AIOS_STALE && draw(&s)%2) {     /* the scratch was needed elsewhere, or the device is another one */
        memset(&q->memory,0,sizeof(q->memory));return AIOS_TASK_YIELD;
    }
    if(rc!=AIOS_OK){atomic_fetch_add(&seen.refused,1);return NOT_NOW;}
    atomic_fetch_add(&seen.begun,1);
    aios_queue_info info;aios_native memory,fence;
    MUST(aios_queue_describe(r.d,queue,&info)==AIOS_OK);
    rc=aios_allocation_native(r.d,q->memory,&memory);
    aios_simulated_work w={.duration_ns=draw(&s)%60000,.uses=&memory,.use_count=1,.code=draw(&s)%50?0:-50};
    if(rc==AIOS_OK)rc=aios_simulation_submit(r.sim,info.native,&w,&fence);
    if(rc!=AIOS_OK){MUST(aios_operation_withdraw(r.d,id,rc>0?NOT_NOW:rc)==AIOS_OK);return NOT_NOW;}
    /* Given back at once, now and then: it has to stay until the device is done. */
    if(draw(&s)%2){MUST(aios_allocation_release(r.d,&v->context,q->memory)==AIOS_OK);q->kept=0;}else q->kept=1;
    atomic_store(&q->submitted,1);
    uint32_t cancel=draw(&s)%16;
    if(cancel==1)(void)aios_operation_cancel(r.d,id,1);
    MUST(aios_operation_submitted(r.d,id,&fence,1)==AIOS_OK);
    if(cancel==2)(void)aios_operation_cancel(r.d,id,0);
    if(cancel==3)(void)aios_operation_cancel(r.d,id,1);
    return AIOS_TASK_SUBMITTED;
}
static void done(void *user,aios_task_id id,aios_task_outcome outcome,int code) {
    request *q=user;(void)id;(void)code;
    /* The task ends after the operation, never before. */
    MUST(!atomic_load(&q->submitted) || atomic_load(&q->ends)==1);
    /* Most give their memory back now, some leave it to the end of their context. */
    if(q->memory.generation && (q->kept || !atomic_load(&q->submitted)) && (q->seed%16 || q->seed%r.count==1)) {
        int rc=aios_allocation_release(r.d,&r.g.context[q->context],q->memory);
        MUST(rc==AIOS_OK || rc==AIOS_STALE);
    }
    atomic_fetch_add(&seen.how[outcome],1);atomic_fetch_add(&seen.done,1);
}
/* The host and the devices are measured, revoked and lost. */
static atomic_int stop;
static void *weather(void *user) {
    uint32_t s=*(uint32_t*)user;
    unsigned losses=0;
    while(!atomic_load(&stop)) {
        for(int k=0;k<4;k++){MUST(aios_devices_observe(r.d)==AIOS_OK);rig_nap();}
        uint32_t i=draw(&s)%r.count,what=draw(&s)%8;
        if(what<3)rig_condition(&r,i,AIOS_DEVICE_AVAILABLE,what==0?AIOS_PRESSURE_CRITICAL:what==1?AIOS_PRESSURE_WARNING:AIOS_PRESSURE_NORMAL);
        else for(uint32_t k=0;k<r.count;k++)rig_condition(&r,k,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_NORMAL);
        if(what!=7 || i!=1 || losses>=20)continue;
        /* The second device falls off and comes back. */
        losses++;
        if(draw(&s)%2)MUST(aios_device_report_lost(r.d,r.device[1])==AIOS_OK);
        rig_condition(&r,1,AIOS_DEVICE_GONE,AIOS_PRESSURE_NORMAL);
        MUST(aios_devices_observe(r.d)==AIOS_OK);
        rig_condition(&r,1,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_NORMAL);
        uint32_t found=0,n;aios_device all[16];
        MUST(aios_devices_scan(r.d,&found)==AIOS_OK && found==1);
        MUST(aios_devices_list(r.d,all,16,&n)==AIOS_OK && n<=16);
        aios_device old=r.device[1];aios_queue q=r.queue[1];
        for(uint32_t k=1;k<n;k++) {
            aios_device_status t;aios_device_info info;
            MUST(aios_device_get_status(r.d,all[k],&t)==AIOS_OK && aios_device_describe(r.d,all[k],&info)==AIOS_OK);
            if(t.state==AIOS_DEVICE_GONE || strcmp(info.name,"Second"))continue;
            aios_queue_spec on={all[k],0,8,0,0};aios_queue fresh;aios_domain m;
            MUST(aios_queue_create(r.d,&on,&fresh)==AIOS_OK && aios_device_domain(r.d,all[k],0,&m)==AIOS_OK);
            MUST(pthread_rwlock_wrlock(&handles)==0);
            r.device[1]=all[k];r.queue[1]=fresh;r.memory[1]=m;
            MUST(pthread_rwlock_unlock(&handles)==0);
        }
        MUST(r.device[1].slot!=old.slot || r.device[1].generation!=old.generation);
        AWAIT(aios_queue_destroy(r.d,q)==AIOS_OK);
        /* Whoever still has memory on one gives it back in time; then it can be forgotten. */
        for(uint32_t k=1;k<n;k++){int rc=aios_device_remove(r.d,all[k]);MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_REFUSED);}
    }
    for(uint32_t k=0;k<r.count;k++)rig_condition(&r,k,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_NORMAL);
    return NULL;
}
static void round_of(uint32_t offers,uint32_t seed) {
    memset(&seen,0,sizeof(seen));atomic_store(&stop,0);
    devices_rig_config c;memset(&c,0,sizeof(c));
    c.base.lanes=3;c.base.contexts=CONTEXTS;
    c.base.pool=(aios_pool_config){.workers=3,.queue_capacity=64,.deferrable_capacity=256};
    c.devices=3;c.threads=1;c.age_ns=UINT64_C(1000000000);c.offers=offers|AIOS_SIMULATED_CANCEL;
    aios_devices_defaults(&c.table);c.table.operations=96;
    unsigned threads=atomic_load(&rig_threads_created);
    rig_devices_open(&r,&c);
    CHECK(atomic_load(&rig_threads_created)-threads==3+3+1);           /* lanes, hardware, one observer */
    requests=calloc(REQUESTS,sizeof(*requests));MUST(requests);
    pthread_t w;
    MUST(pthread_create(&w,NULL,weather,&seed)==0);
    uint32_t s=seed;
    for(uint32_t i=0;i<REQUESTS;i++) {
        request *q=&requests[i];
        q->seed=draw(&s)|1;q->context=i%CONTEXTS;
        aios_task t=rig_task(&r.g,q->context,run,q);
        t.done=done;t.flags=AIOS_TASK_DEFERRABLE|AIOS_TASK_EXTERNAL;
        aios_task_id id;int rc;
        while((rc=aios_pool_submit(r.g.pool,&t,&id))==AIOS_BUSY)rig_nap();
        MUST(rc==AIOS_OK);
        if(draw(&s)%32==0)(void)aios_pool_cancel(r.g.pool,id);
        if(i%256==255)(void)rig_devices(&r);
    }
    while(atomic_load(&seen.done)<REQUESTS)rig_nap();
    atomic_store(&stop,1);MUST(pthread_join(w,NULL)==0);
    AWAIT(rig_devices(&r).outstanding==0);
    CHECK(aios_pool_wait_idle(r.g.pool,RIG_LIMIT_NS)==AIOS_OK);
    aios_devices_stats d=rig_devices(&r);
    aios_simulation_stats t=rig_simulation(&r);
    CHECK(atomic_load(&seen.done)==REQUESTS);
    CHECK(atomic_load(&seen.told)==atomic_load(&seen.begun) && d.begun==atomic_load(&seen.begun));
    CHECK(d.submitted==t.submitted && !d.submitting && !d.waiting && !d.granted && !t.outstanding);
    CHECK(d.duplicates==0 && d.peak_outstanding<=3*16);
    aios_pool_external_stats x;
    CHECK(aios_pool_get_external_stats(r.g.pool,&x)==AIOS_OK && x.submitted==x.finished && !x.outstanding);
    /* What is left belongs to contexts, and ends with them. */
    for(uint32_t i=0;i<CONTEXTS;i++)MUST(aios_context_retire(r.g.authority,r.g.context[i])==AIOS_OK);
    r.g.contexts=0;
    /* The observer may just be giving the last of it back to the adapter. */
    AWAIT(rig_devices(&r).allocations==0);
    d=rig_devices(&r);
    CHECK(!d.handles && d.allocated==d.freed && rig_simulation(&r).bytes==0 && rig_class(&r.g,AIOS_MEMORY_DEVICE).committed==0);
    printf("offers=%u begun=%u completed=%u failed=%u cancelled=%u lost=%u expired=%u refused=%u devices_lost=%" PRIu64
           " waits=%" PRIu64 " forsaken=%" PRIu64 " rounds=%" PRIu64 " queries=%" PRIu64 " sleeps=%" PRIu64 "\n",
           offers,atomic_load(&seen.begun),atomic_load(&seen.how[0]),atomic_load(&seen.how[1]),atomic_load(&seen.how[2]),
           atomic_load(&seen.lost),atomic_load(&seen.expired),atomic_load(&seen.refused),d.devices_lost,d.waits,d.forsaken,
           d.rounds,d.queries,d.sleeps);
    rig_devices_shut(&r);
    free(requests);
}
int main(int argc,char **argv) {
    atomic_store(&rig_live_clock,1);
    uint32_t seed=argc>1?(uint32_t)strtoul(argv[1],NULL,0):2463534242u;
    round_of(0,seed);
    round_of(AIOS_SIMULATED_WAIT,seed+1);
    round_of(AIOS_SIMULATED_NOTIFY,seed+2);
    SUITE_END("device_stress");
    return 0;
}
