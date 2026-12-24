/* A complete embedding of the runtime: 8 contexts share 2 lanes, each doing
 * four ordered steps. Build target: aios_example. */
#define _POSIX_C_SOURCE 200809L
#include "aios/fms.h"
#include "aios/host.h"
#include "aios/ledger.h"
#include "aios/pool.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CONTEXTS 8
#define LANES 2
#define SECOND UINT64_C(1000000000)
#define MIB (UINT64_C(1)<<20)

/* Application state. The runtime only ever sees the pointer. */
typedef struct {uint64_t value;uint32_t steps;} session;

static int step(void *user,aios_lane_view *lane) {
    session *s=user;                      /* ordered tasks: no other step runs */
    uint64_t *scratch=lane->scratch;      /* ours until we return */
    size_t n=lane->scratch_bytes/sizeof(*scratch);
    for(size_t i=0;i<n;i++)scratch[i]=s->value+i;
    for(size_t i=0;i<n;i++)s->value=s->value*31+scratch[i];
    s->steps++;
    lane->operations=1;
    return AIOS_TASK_DONE;
}
#define TRY(call) do { \
    int rc_=(call); \
    if(rc_!=AIOS_OK){fprintf(stderr,"%s: status %d\n",#call,rc_);return 1;} \
} while(0)

/* The control thread's job: turn one host measurement into a publication. Call
   it well within the sample validity for as long as work should run. */
static int govern(aios_fms *f,aios_host_sampler *sampler,const aios_platform *p,aios_entitlement *e) {
    aios_resource_sample sample;uint64_t now;
    int rc=aios_host_sampler_sample(sampler,&sample,NULL);
    if(rc!=AIOS_OK)return rc;
    if(p->monotonic_ns(p->context,&now)!=0)return AIOS_INTERNAL;
    return aios_fms_tick(f,&sample,NULL,now,e);
}
int main(void) {
    aios_platform p;aios_thread_ops threads;
    TRY(aios_host_platform(&p));TRY(aios_posix_threads(&threads));

    aios_authority *authority;aios_registry *registry;aios_ledger *ledger;aios_fms *fms;aios_pool *pool;
    TRY(aios_authority_create_lanes(&p,LANES,&authority));
    TRY(aios_registry_create(&p,CONTEXTS,&registry));
    TRY(aios_registry_bind(registry,authority));
    TRY(aios_ledger_create(&p,64,256*MIB,&ledger));
    TRY(aios_ledger_bind(ledger,authority));
    aios_fms_config fc;memset(&fc,0,sizeof(fc));
    fc.governor=(aios_governor_config){.memory_cap_bytes=256*MIB,.host_reserve_bytes=64*MIB,
        .state_bytes_per_drone=4096,.scratch_bytes_per_lane=65536,.max_drones=CONTEXTS,
        .max_lanes=LANES,.recovery_samples=1,.cores_per_lane=0.25,.max_batch=1};
    fc.max_sample_age_ns=5*SECOND;
    TRY(aios_fms_create(&fc,authority,&fms));
    aios_fms_graduated graduated={SECOND,1,0};
    TRY(aios_fms_set_graduated(fms,&graduated));
    aios_pool_config pc;memset(&pc,0,sizeof(pc));
    pc.workers=LANES;pc.queue_capacity=64;pc.scratch_bytes=4096;
    TRY(aios_pool_create(&threads,&pc,authority,&pool));

    aios_host_config hc;memset(&hc,0,sizeof(hc));
    hc.validity_ns=5*SECOND;hc.min_window_ns=SECOND/10;
    aios_host_sampler *sampler;
    TRY(aios_host_sampler_create(&p,&hc,&sampler));

    /* Admit every context as soon as the host allows it, then submit. */
    static session sessions[CONTEXTS];
    aios_drone context[CONTEXTS];uint32_t admitted=0;
    aios_entitlement e;memset(&e,0,sizeof(e));
    for(int i=0;i<100 && !(admitted==CONTEXTS && e.permitted);i++) {
        (void)govern(fms,sampler,&p,&e);
        uint64_t now;
        while(admitted<CONTEXTS && p.monotonic_ns(p.context,&now)==0 &&
              aios_registry_admit_entitled(registry,now,&context[admitted])==AIOS_OK)admitted++;
        nanosleep(&(struct timespec){0,110000000},NULL);
    }
    printf("admitted %u contexts, %u lanes permitted\n",admitted,e.lane_ceiling);
    for(int s=0;s<4;s++)for(uint32_t i=0;i<admitted;i++) {
        aios_task t;memset(&t,0,sizeof(t));
        t.context=context[i];t.run=step;t.user=&sessions[i];t.width=1;t.flags=AIOS_TASK_ORDERED;
        aios_task_id id;
        TRY(aios_pool_submit(pool,&t,&id));
    }
    /* Under pressure this can take a while; keep governing, then give up. */
    int rc=AIOS_BUSY;
    for(int i=0;i<50 && rc==AIOS_BUSY;i++) {
        rc=aios_pool_wait_idle(pool,SECOND/5);
        (void)govern(fms,sampler,&p,&e);
    }
    if(aios_pool_close(pool,AIOS_POOL_CANCEL)==AIOS_BUSY)TRY(aios_pool_wait_idle(pool,AIOS_WAIT_FOREVER));
    aios_pool_stats st;TRY(aios_pool_get_stats(pool,&st));
    printf("completed %llu, cancelled %llu, most lanes at once %u\n",
           (unsigned long long)st.completed,(unsigned long long)st.cancelled,st.peak_running);

    TRY(aios_pool_destroy(pool));
    for(uint32_t i=0;i<admitted;i++)TRY(aios_registry_retire(registry,context[i]));
    TRY(aios_host_sampler_destroy(sampler));
    TRY(aios_fms_destroy(fms));TRY(aios_ledger_destroy(ledger));TRY(aios_registry_destroy(registry));
    TRY(aios_authority_close(authority));TRY(aios_authority_destroy(authority));
    return 0;
}
