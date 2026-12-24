/* The runtime with all its services, started and stopped in the documented
 * order. Four contexts wait for jobs in their mailboxes without holding a thread
 * or a lane, look words up in one shared table, and complete when their mailbox
 * is closed. A control service governs capacity in the background.
 * Build target: aios_example_services. The smallest use is minimal_runtime.c. */
#define _POSIX_C_SOURCE 200809L
#include "aios/async.h"
#include "aios/context.h"
#include "aios/control.h"
#include "aios/exchange.h"
#include "aios/host.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CONTEXTS 4
#define LANES 2
#define JOBS 40u
#define WORDS 65536u
#define MS UINT64_C(1000000)
#define SECOND (1000*MS)
#define MIB (UINT64_C(1)<<20)
#define TRY(call) do { \
    int rc_=(call); \
    if(rc_!=AIOS_OK){fprintf(stderr,"%s: status %d\n",#call,rc_);return 1;} \
} while(0)

typedef struct {
    aios_exchange *exchange;aios_directory *directory;aios_async *async;
    aios_drone self;
    aios_port mailbox;
    aios_reference table;          /* shared by all, copied by none */
    aios_request request;
    uint64_t sum;uint32_t jobs;
} worker;

/* Runs when there may be mail. Reads until the box is empty, then waits by
   deferring; the notify of the box resumes it. */
static int serve(void *user,aios_lane_view *lane) {
    worker *w=user;
    const void *data;size_t bytes;
    if(aios_reference_data(w->directory,w->table,&data,&bytes)!=AIOS_OK)return -1;
    const uint32_t *table=data;
    uint32_t index;aios_message m;int rc;
    while((rc=aios_channel_receive(w->exchange,w->mailbox,&w->self,&index,sizeof(index),&m))==AIOS_OK) {
        w->sum+=table[index%WORDS];w->jobs++;
    }
    lane->operations=1;
    if(rc==AIOS_BUSY)return AIOS_TASK_DEFER;
    return rc==AIOS_REFUSED?AIOS_TASK_DONE:-1;    /* refused: closed and empty */
}
static void mail(void *user,aios_port port,uint32_t events) {
    worker *w=user;(void)port;(void)events;
    (void)aios_async_resume(w->async,w->request);
}
static void rest(void){nanosleep(&(struct timespec){0,1000000},NULL);}
int main(void) {
    /* 1. Adapters. Another platform supplies its own functions here. */
    aios_platform platform;aios_thread_ops threads;aios_memory_ops host_memory;
    TRY(aios_host_platform(&platform));TRY(aios_posix_threads(&threads));TRY(aios_posix_memory(&host_memory));

    /* 2. Authority, identities, accounts; then the arena on top of them. */
    aios_authority *authority;aios_registry *registry;aios_ledger *ledger;
    TRY(aios_authority_create_lanes(&platform,LANES,&authority));
    TRY(aios_registry_create(&platform,CONTEXTS,&registry));TRY(aios_registry_bind(registry,authority));
    TRY(aios_ledger_create(&platform,256,64*MIB,&ledger));TRY(aios_ledger_bind(ledger,authority));
    aios_memory *memory;aios_directory *directory;aios_exchange *exchange;
    TRY(aios_memory_create(&host_memory,&(aios_memory_config){8*MIB,256,0},authority,&memory));
    TRY(aios_directory_create(memory,&(aios_directory_config){16,64},&directory));
    TRY(aios_exchange_create(directory,&(aios_exchange_config){CONTEXTS,0},&exchange));

    /* 3. Policy, workers, completions. */
    aios_fms_config policy;memset(&policy,0,sizeof(policy));
    policy.governor=(aios_governor_config){.memory_cap_bytes=64*MIB,.host_reserve_bytes=64*MIB,
        .state_bytes_per_drone=65536,.scratch_bytes_per_lane=65536,.max_drones=CONTEXTS,
        .max_lanes=LANES,.recovery_samples=1,.cores_per_lane=0.25,.max_batch=1};
    policy.max_sample_age_ns=2*SECOND;
    aios_fms *fms;TRY(aios_fms_create(&policy,authority,&fms));
    aios_pool_config pc;memset(&pc,0,sizeof(pc));
    pc.workers=LANES;pc.queue_capacity=8;pc.deferrable_capacity=CONTEXTS;pc.scratch_bytes=4096;
    aios_pool *pool;TRY(aios_pool_create(&threads,&pc,authority,&pool));
    aios_async_config ac;memset(&ac,0,sizeof(ac));ac.capacity=CONTEXTS;
    aios_async *async;TRY(aios_async_create(&threads,&ac,pool,&async));

    /* 4. Governance, from here on without us. */
    aios_host_config hc;memset(&hc,0,sizeof(hc));hc.validity_ns=2*SECOND;hc.min_window_ns=100*MS;
    aios_host_sampler *sampler;TRY(aios_host_sampler_create(&platform,&hc,&sampler));
    aios_control_config cc;memset(&cc,0,sizeof(cc));
    cc.interval_ns=110*MS;cc.sample=aios_host_source;cc.source=sampler;
    aios_control *control;TRY(aios_control_create(&threads,&cc,fms,&control));

    /* 5. Contexts, once the first measurement allows them. A real application
       would do something else meanwhile; this one gives a busy host 20 s. */
    static worker workers[CONTEXTS];
    uint32_t admitted=0;uint64_t begin,now;
    TRY(platform.monotonic_ns(platform.context,&begin));now=begin;
    while(admitted<CONTEXTS && now-begin<20*SECOND) {
        int rc=aios_context_admit(authority,&(aios_context_config){65536},&workers[admitted].self);
        if(rc==AIOS_OK)admitted++;
        else if(rc==AIOS_REFUSED)rest();
        else TRY(rc);
        TRY(platform.monotonic_ns(platform.context,&now));
    }
    printf("admitted %u of %u contexts\n",admitted,CONTEXTS);

    /* 6. One table for everybody: written once, sealed, then only read. */
    aios_resource table;void *address;int shared=0;
    aios_resource_spec rs;memset(&rs,0,sizeof(rs));
    rs.bytes=WORDS*sizeof(uint32_t);rs.public_rights=AIOS_RIGHT_READ;
    if(admitted==CONTEXTS && aios_resource_create(directory,&rs,&table,&address)==AIOS_OK) {
        for(uint32_t i=0;i<WORDS;i++)((uint32_t*)address)[i]=i;
        TRY(aios_resource_seal(directory,NULL,table,NULL));shared=1;
    }
    for(uint32_t i=0;shared && i<CONTEXTS;i++) {
        worker *w=&workers[i];w->exchange=exchange;w->directory=directory;w->async=async;
        TRY(aios_resource_acquire(directory,table,&w->self,AIOS_RIGHT_READ,&w->table));
        aios_channel_config box;memset(&box,0,sizeof(box));
        box.owner=w->self;box.capacity=8;box.message_bytes=sizeof(uint32_t);box.notify=mail;box.user=w;
        TRY(aios_channel_create(exchange,&box,&w->mailbox));
        aios_request_spec r;memset(&r,0,sizeof(r));
        r.context=w->self;r.run=serve;r.user=w;r.width=1;r.flags=AIOS_TASK_DEFERRABLE;
        TRY(aios_async_submit(async,&r,&w->request));
    }
    /* 7. Work. A full mailbox is backpressure: here, wait and try the next one. */
    for(uint32_t job=0,to=0;shared && job<JOBS;to=(to+1)%CONTEXTS) {
        aios_message_spec m;memset(&m,0,sizeof(m));m.data=&job;m.bytes=sizeof(job);
        int rc=aios_channel_send(exchange,workers[to].mailbox,NULL,&m,NULL);
        if(rc==AIOS_OK)job++;
        else if(rc==AIOS_BUSY)rest();
        else TRY(rc);
    }
    for(uint32_t i=0;shared && i<CONTEXTS;i++)TRY(aios_port_close(exchange,&workers[i].self,workers[i].mailbox));
    uint64_t sum=0;uint32_t jobs=0;
    for(uint32_t i=0;shared && i<CONTEXTS;i++) {
        aios_completion done;uint32_t n;
        TRY(aios_async_take(async,&done,1,AIOS_WAIT_FOREVER,&n));
        const worker *w=done.user;
        if(done.outcome!=AIOS_TASK_COMPLETED)return 1;
        sum+=w->sum;jobs+=w->jobs;
    }
    printf("%u jobs done, sum %llu\n",jobs,(unsigned long long)sum);

    /* 8. The reverse. Retiring a context gives back all it had: mailbox, table
       reference, private memory. */
    TRY(aios_control_destroy(control));TRY(aios_host_sampler_destroy(sampler));
    TRY(aios_async_close(async,AIOS_POOL_DRAIN));TRY(aios_async_destroy(async));
    TRY(aios_pool_close(pool,AIOS_POOL_DRAIN));TRY(aios_pool_destroy(pool));TRY(aios_fms_destroy(fms));
    for(uint32_t i=0;i<admitted;i++)TRY(aios_context_retire(authority,workers[i].self));
    if(shared)TRY(aios_resource_retire(directory,NULL,table));
    TRY(aios_exchange_destroy(exchange));TRY(aios_directory_destroy(directory));TRY(aios_memory_destroy(memory));
    TRY(aios_ledger_destroy(ledger));TRY(aios_registry_destroy(registry));
    TRY(aios_authority_close(authority));TRY(aios_authority_destroy(authority));
    return !shared || (jobs==JOBS && sum==JOBS*(JOBS-1)/2)?0:1;
}
