/* What an application keeps while it may not run, and that it needs no code for it.
 *
 * To take the capacity away on purpose, this one builds the runtime itself and puts a
 * switch of its own between the measurement of the host and the FMS: a laptop on battery, a
 * "pause" button, a scheduler of a larger system. With aios_instance_open the host alone
 * decides, and everything below holds just the same. */
#include <aios/async.h>
#include <aios/context.h>
#include <aios/control.h>
#include <aios/host.h>
#include <aios/memory.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define CONTEXTS 8
#define LANES 2
#define REQUESTS 256
#define STEPS 1000000                      /* about a millisecond */
#define MS UINT64_C(1000000)
#define SECOND (1000*MS)
#define MIB (UINT64_C(1)<<20)
#define NEED(call) do {int rc_=(call);if(rc_!=AIOS_OK){fprintf(stderr,#call ": status %d\n",rc_);return 1;}} while(0)

typedef struct {aios_host_sampler *host;atomic_int off;} gate;
static int measure(void *source,aios_resource_sample *s) {
    gate *g=source;
    int rc=aios_host_source(g->host,s);
    if(rc==AIOS_OK && atomic_load(&g->off))s->capacity_cores=0;    /* nothing for us */
    return rc;
}
/* Told of changes instead of asking for them; by a thread of the runtime. */
typedef struct {atomic_uint lanes,told;} news;
static void changed(void *user,const aios_entitlement *e) {
    news *n=user;atomic_store(&n->lanes,e->permitted?e->lane_ceiling:0);atomic_fetch_add(&n->told,1);
}
static int work(void *user,aios_lane_view *lane) {
    uint64_t *count=user;
    for(int i=0;i<STEPS;i++)*(volatile uint64_t*)count+=1;
    lane->operations=1;
    return AIOS_TASK_DONE;
}
int main(void) {
    aios_platform platform;aios_thread_ops threads;aios_memory_ops host_memory;
    NEED(aios_host_platform(&platform));NEED(aios_posix_threads(&threads));NEED(aios_posix_memory(&host_memory));
    aios_authority *authority;aios_registry *registry;aios_ledger *ledger;aios_memory *memory;
    NEED(aios_authority_create_lanes(&platform,LANES,&authority));
    NEED(aios_registry_create(&platform,CONTEXTS,&registry));NEED(aios_registry_bind(registry,authority));
    NEED(aios_ledger_create(&platform,64,32*MIB,&ledger));NEED(aios_ledger_bind(ledger,authority));
    NEED(aios_memory_create(&host_memory,&(aios_memory_config){4*MIB,64,0},authority,&memory));
    aios_fms_config policy={.governor={.memory_cap_bytes=32*MIB,.host_reserve_bytes=64*MIB,.state_bytes_per_drone=4096,.scratch_bytes_per_lane=4096,
        .max_drones=CONTEXTS,.max_lanes=LANES,.recovery_samples=1,.cores_per_lane=0.1,.max_batch=1},.max_sample_age_ns=2*SECOND};
    aios_fms *fms;NEED(aios_fms_create(&policy,authority,&fms));
    aios_pool *pool;NEED(aios_pool_create(&threads,&(aios_pool_config){.workers=LANES,.queue_capacity=REQUESTS},authority,&pool));
    aios_async *async;NEED(aios_async_create(&threads,&(aios_async_config){.capacity=REQUESTS},pool,&async));
    static gate g;
    NEED(aios_host_sampler_create(&platform,&(aios_host_config){.validity_ns=2*SECOND,.min_window_ns=50*MS},&g.host));
    aios_control *control;
    NEED(aios_control_create(&threads,&(aios_control_config){.interval_ns=60*MS,.sample=measure,.source=&g},fms,&control));
    static news n;aios_control_listener *listener;
    NEED(aios_control_listen(control,&(aios_control_listener_config){.changed=changed,.user=&n},&listener));
#define UNTIL(condition,seconds) do { \
    uint64_t from_,now_;NEED(platform.monotonic_ns(platform.context,&from_)); \
    while(!(condition)) { \
        aios_entitlement e_;NEED(aios_authority_snapshot(authority,&e_,NULL,NULL)); \
        NEED(platform.monotonic_ns(platform.context,&now_)); \
        if(now_-from_>(seconds)*SECOND){fprintf(stderr,"not within %d s: %s\n",(int)(seconds),#condition);return 1;} \
        (void)aios_pool_wait_idle(pool,MS); \
    } \
} while(0)

    static aios_drone context[CONTEXTS];uint64_t *count[CONTEXTS];
    for(int i=0;i<CONTEXTS;i++) {
        aios_block b;void *p;
        UNTIL(aios_context_admit(authority,&(aios_context_config){4096},&context[i])==AIOS_OK,30);
        NEED(aios_memory_allocate(memory,context[i],sizeof(uint64_t),0,&b,&p));
        count[i]=memset(p,0,sizeof(uint64_t));
    }
    UNTIL(atomic_load(&n.lanes)>0,30);
    for(int k=0;k<REQUESTS;k++) {
        aios_request id;aios_request_spec w={.context=context[k%CONTEXTS],.run=work,.user=count[k%CONTEXTS],.width=1,.flags=AIOS_TASK_ORDERED};
        NEED(aios_async_submit(async,&w,&id));
    }
    /* Off. What runs reaches the end of its callback; then nothing runs, and all is still there. */
    atomic_store(&g.off,1);NEED(aios_control_poke(control));
    UNTIL(!atomic_load(&n.lanes),10);
    aios_pool_stats p;
    do {(void)aios_pool_wait_idle(pool,MS);NEED(aios_pool_get_stats(pool,&p));} while(p.running);
    aios_async_stats s;NEED(aios_async_get_stats(async,&s));
    printf("paused: %u requests wait, %llu are done, 0 run\n",s.pending,(unsigned long long)s.completed);
    aios_drone late;aios_request id;
    if(aios_context_admit(authority,&(aios_context_config){0},&late)!=AIOS_REFUSED)return 1;      /* nothing new, */
    aios_request_spec more={.context=context[0],.run=work,.user=count[0],.width=1,.flags=AIOS_TASK_ORDERED};
    int accepted=0;                                                         /* but more work for what is there */
    aios_completion c[REQUESTS];uint32_t got;int taken=0;
    if(aios_async_take(async,c,REQUESTS,0,&got)==AIOS_OK){taken+=(int)got;NEED(aios_async_submit(async,&more,&id));accepted=1;}
    /* On again: it goes on by itself, from exactly where it was. */
    atomic_store(&g.off,0);NEED(aios_control_poke(control));
    while(taken<REQUESTS+accepted){NEED(aios_async_take(async,c,REQUESTS,30*SECOND,&got));taken+=(int)got;}
    uint64_t sum=0;for(int i=0;i<CONTEXTS;i++)sum+=*count[i];
    const int right=sum==(uint64_t)(REQUESTS+accepted)*STEPS;
    printf("resumed: %d requests completed, their results are %s; told of %u changes\n",taken,right?"complete":"WRONG",atomic_load(&n.told));

    NEED(aios_control_unlisten(listener));NEED(aios_control_destroy(control));NEED(aios_host_sampler_destroy(g.host));
    NEED(aios_async_close(async,AIOS_POOL_DRAIN));NEED(aios_async_destroy(async));
    NEED(aios_pool_close(pool,AIOS_POOL_DRAIN));NEED(aios_pool_destroy(pool));NEED(aios_fms_destroy(fms));
    for(int i=0;i<CONTEXTS;i++)NEED(aios_context_retire(authority,context[i]));
    NEED(aios_memory_destroy(memory));NEED(aios_ledger_destroy(ledger));NEED(aios_registry_destroy(registry));
    NEED(aios_authority_close(authority));NEED(aios_authority_destroy(authority));
    return !right;
}
