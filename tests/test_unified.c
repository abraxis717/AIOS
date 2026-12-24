/* Everything at once. Sessions run as deferrable requests that read their
 * mailbox, check their private memory, a large shared resource and the latest
 * published version, use lane scratch and write to each other, by value and by
 * reference. Meanwhile capacity goes from full to partial to zero and back under
 * the control service, contexts are admitted and retired, and the main thread
 * executes work of its own. The runtime is never rebuilt within a configuration.
 *
 * Telemetry is injected, so that the same transitions happen on every host; for
 * the live counterpart see test_live_governance.c. Latencies are reported, not
 * thresholded; configurations with more lanes than processors are marked and
 * only show correctness. */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "aios/async.h"
#include "aios/control.h"
#include "aios/exchange.h"
#include <pthread.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#define SHARED_BYTES (8*MIB)
#define PRIVATE_BYTES 16384u
#define CYCLES 4
#define MS UINT64_C(1000000)
static rig g;static aios_exchange *x;static aios_async *requests;static aios_control *control;
static aios_resource model;static aios_port news;
static uint32_t sessions,lanes;

/* --- the host, as told --------------------------------------------------- */
static atomic_uint cores;static atomic_int pressure;static _Atomic uint64_t available;
static atomic_uint asked;
static int source(void *user,aios_resource_sample *s) {
    (void)user;
    uint64_t t=rig_real_ns();
    *s=(aios_resource_sample){t,t+g.validity,atomic_load(&available),atomic_load(&cores),0.0,
        (aios_pressure)atomic_load(&pressure),AIOS_SAMPLE_FRESH};
    return AIOS_OK;
}
static void reclaim(void *user,const aios_reclaim_request *r){(void)user;(void)r;atomic_fetch_add(&asked,1);}
static void host(uint32_t n,uint64_t bytes,aios_pressure p) {
    atomic_store(&available,bytes);atomic_store(&cores,n);atomic_store(&pressure,(int)p);
}

/* --- sessions ------------------------------------------------------------- */
typedef struct {
    aios_request request;
    aios_port box;
    aios_block block;unsigned char *memory;
    aios_reference model;
    uint64_t steps,seed,version;
    uint32_t sent;
    atomic_int inside;
} session;
static session sessions_[RIG_CONTEXTS];
static uint32_t heard[RIG_CONTEXTS][RIG_CONTEXTS];     /* last number, by receiver and sender */
static atomic_int finishing;
static atomic_uint running,peak_running;
static _Atomic uint64_t steps,callback_ns,sent,received,sent_reference,full,first_run,versions_read;
static atomic_int watching;
typedef struct {uint32_t sender,number;} note;

static uint32_t roll(uint64_t *s){*s^=*s<<13;*s^=*s>>7;*s^=*s<<17;return (uint32_t)(*s>>32);}
static int make(const aios_drone *owner,size_t bytes,int value,aios_reference *f) {
    aios_resource_spec s;memset(&s,0,sizeof(s));s.bytes=bytes;s.flags=AIOS_RESOURCE_TRANSIENT;s.owner=*owner;
    aios_resource r;void *p;
    if(aios_resource_create(g.directory,&s,&r,&p)!=AIOS_OK)return 0;   /* not entitled, or full */
    memset(p,value,bytes);
    MUST(aios_resource_seal(g.directory,owner,r,f)==AIOS_OK);
    return 1;
}
static void whole(aios_reference f,int value) {
    const void *p;size_t n;
    MUST(aios_reference_data(g.directory,f,&p,&n)==AIOS_OK);
    const unsigned char *b=p;
    MUST(b[0]==(unsigned char)value && b[n/2]==(unsigned char)value && b[n-1]==(unsigned char)value);
}
static void read_box(uint32_t me) {
    session *s=&sessions_[me];const aios_drone *self=&g.context[me];
    note n;aios_message m;int rc;
    while((rc=aios_channel_receive(x,s->box,self,&n,sizeof(n),&m))==AIOS_OK) {
        MUST(m.bytes==sizeof(n) && n.sender<sessions && n.number>heard[me][n.sender]);
        heard[me][n.sender]=n.number;
        if(m.reference.serial) {
            whole(m.reference,(int)(n.number&255));
            MUST(aios_reference_release(g.directory,self,m.reference)==AIOS_OK);
        }
        atomic_fetch_add(&received,1);
    }
    MUST(rc==AIOS_BUSY);
}
/* 1: it is in the box of to. */
static int write_to(uint32_t me,uint32_t to,int large) {
    session *s=&sessions_[me];const aios_drone *self=&g.context[me];
    note n={me,s->sent+1};
    aios_message_spec m;memset(&m,0,sizeof(m));m.data=&n;m.bytes=sizeof(n);
    aios_reference f;
    if(large && make(self,8192,(int)(n.number&255),&f)){m.reference=&f;m.rights=AIOS_RIGHT_READ;}
    int rc=aios_channel_send(x,sessions_[to].box,self,&m,NULL);
    if(rc==AIOS_OK) {
        s->sent++;atomic_fetch_add(&sent,1);if(m.reference)atomic_fetch_add(&sent_reference,1);
        return 1;
    }
    MUST(rc==AIOS_BUSY);atomic_fetch_add(&full,1);
    if(m.reference)MUST(aios_reference_release(g.directory,self,f)==AIOS_OK);
    return 0;
}
static int live(void *user,aios_lane_view *v) {
    uint64_t t0=rig_real_ns();
    if(atomic_load(&watching)){uint64_t zero=0;atomic_compare_exchange_strong(&first_run,&zero,t0);}
    session *s=user;uint32_t me=(uint32_t)(s-sessions_);
    MUST(!atomic_exchange(&s->inside,1) && v->context.slot==g.context[me].slot);
    uint32_t now=atomic_fetch_add(&running,1)+1,seen=atomic_load(&peak_running);
    while(now>seen && !atomic_compare_exchange_weak(&peak_running,&seen,now)){}
    MUST(now<=lanes);

    read_box(me);
    /* Private memory is as this session left it. */
    for(uint32_t i=0;i<PRIVATE_BYTES/2;i+=512)MUST(s->memory[i]==(unsigned char)(me+s->steps));
    memset(v->scratch,(int)me,v->scratch_bytes);
    for(uint32_t i=0;i<PRIVATE_BYTES/2;i+=512)s->memory[i]=(unsigned char)(me+s->steps+1);
    const void *p;size_t n;
    MUST(aios_reference_data(g.directory,s->model,&p,&n)==AIOS_OK && n==SHARED_BYTES);
    size_t at=roll(&s->seed)%n;
    MUST(((const unsigned char*)p)[at]==(unsigned char)(at/4096));
    if(s->steps%8==0) {
        aios_reference f;uint64_t version;
        int rc=aios_publication_acquire(x,news,&g.context[me],s->version,&f,&version);
        if(rc==AIOS_OK) {
            whole(f,(int)(version&255));s->version=version;atomic_fetch_add(&versions_read,1);
            MUST(aios_reference_release(g.directory,&g.context[me],f)==AIOS_OK);
        } else MUST(rc==AIOS_BUSY);
    }
    (void)write_to(me,roll(&s->seed)%sessions,s->steps%16==3);
    for(size_t i=0;i<v->scratch_bytes;i+=1024)MUST(((unsigned char*)v->scratch)[i]==(unsigned char)me);
    s->steps++;v->operations=1;atomic_fetch_add(&steps,1);
    int result=atomic_load(&finishing)?AIOS_TASK_DONE:AIOS_TASK_YIELD;
    /* Now and then it waits for its own message, holding neither lane nor worker. */
    if(result==AIOS_TASK_YIELD && s->steps%5==0 && write_to(me,me,0))result=AIOS_TASK_DEFER;
    atomic_fetch_sub(&running,1);atomic_store(&s->inside,0);
    atomic_fetch_add(&callback_ns,rig_real_ns()-t0);
    return result;
}
static void wake(void *user,aios_port port,uint32_t events) {
    (void)port;(void)events;
    int rc=aios_async_resume(requests,((session*)user)->request);
    MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_REFUSED || rc==AIOS_STALE);
}

/* --- everything else ------------------------------------------------------- */
static atomic_int helper_stop;static atomic_uint visits,executed,published,left_behind;
static int own_work(void *user,aios_lane_view *v){(void)user;memset(v->scratch,0xEE,v->scratch_bytes);v->operations=1;return AIOS_TASK_DONE;}
/* Publishes versions, executes immediately, and lives through whole contexts. */
static void *helper(void *user) {
    (void)user;
    uint64_t version=0;
    aios_drone *visitor=sessions<g.contexts?&g.context[g.contexts-1]:NULL;
    while(!atomic_load(&helper_stop)) {
        aios_reference f;
        if(make(&g.context[0],65536,(int)((version+1)&255),&f)) {
            uint64_t v;MUST(aios_publication_publish(x,news,&g.context[0],f,&v)==AIOS_OK && v==version+1);
            version=v;atomic_fetch_add(&published,1);
        }
        aios_task t=rig_task(&g,0,own_work,NULL);int code;
        int rc=aios_pool_execute(g.pool,&t,&code);
        MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_REFUSED || rc==AIOS_NOMEM);
        if(rc==AIOS_OK)atomic_fetch_add(&executed,1);
        if(visitor) {
            aios_channel_config c;memset(&c,0,sizeof(c));c.owner=*visitor;c.capacity=4;
            aios_port p;aios_block b;void *q;aios_message_spec m;memset(&m,0,sizeof(m));
            if(aios_channel_create(x,&c,&p)==AIOS_OK) {          /* never read: goes with it */
                MUST(aios_channel_send(x,p,NULL,&m,NULL)==AIOS_OK);atomic_fetch_add(&left_behind,1);
            }
            (void)aios_memory_allocate(g.memory,*visitor,1000,0,&b,&q);
            MUST(aios_context_retire(g.authority,*visitor)==AIOS_OK);
            while(aios_context_admit(g.authority,&(aios_context_config){PRIVATE_BYTES},visitor)!=AIOS_OK)rig_nap();
            atomic_fetch_add(&visits,1);
        }
        rig_nap();
    }
    return NULL;
}
static aios_control_stats watch(void){aios_control_stats c;MUST(aios_control_get_stats(control,&c)==AIOS_OK);return c;}
static aios_exchange_stats traffic(void){aios_exchange_stats s;MUST(aios_exchange_get_stats(x,&s)==AIOS_OK);return s;}
static aios_async_stats pending(void){aios_async_stats s;MUST(aios_async_get_stats(requests,&s)==AIOS_OK);return s;}

static uint64_t worst_contraction,worst_recovery,total_accepted,total_completed,total_messages,total_delivered,
    total_discarded,total_steps,total_visits,peaks[AIOS_MEMORY_CLASS_COUNT+1],peak_reserved,peak_arena,arena_bytes,
    total_allocations,total_releases,worst_external,worst_internal;
static uint32_t most_lanes;
static uint64_t contractions[128],recoveries[128];static size_t samples;
static int order(const void *a,const void *b) {
    uint64_t p=*(const uint64_t*)a,q=*(const uint64_t*)b;return p<q?-1:p>q;
}
static void report(const char *name,uint64_t *t,size_t n) {
    qsort(t,n,sizeof(t[0]),order);
    printf("TIMING name=%s n=%zu p50_ns=%" PRIu64 " p95_ns=%" PRIu64 " p99_ns=%" PRIu64 "\n",
           name,n,t[n/2],t[n*95/100],t[n*99/100]);
}

static void run(uint32_t want_lanes,uint32_t contexts,uint32_t processors) {
    lanes=want_lanes<contexts?want_lanes:contexts;
    sessions=contexts>1?contexts-1:1;
    memset(sessions_,0,sizeof(sessions_));memset(heard,0,sizeof(heard));
    atomic_store(&steps,0);atomic_store(&callback_ns,0);atomic_store(&sent,0);atomic_store(&received,0);
    atomic_store(&sent_reference,0);atomic_store(&full,0);atomic_store(&versions_read,0);
    atomic_store(&running,0);atomic_store(&peak_running,0);atomic_store(&finishing,0);atomic_store(&watching,0);
    atomic_store(&helper_stop,0);atomic_store(&visits,0);atomic_store(&executed,0);atomic_store(&published,0);
    atomic_store(&asked,0);atomic_store(&left_behind,0);
    unsigned created=atomic_load(&rig_threads_created);
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=lanes;c.contexts=contexts;c.private_bytes=PRIVATE_BYTES;
    c.pool.queue_capacity=8;c.pool.deferrable_capacity=contexts;c.pool.scratch_bytes=16384;
    c.memory=(aios_memory_config){48*MIB,8192,0};c.directory=(aios_directory_config){1024,2048};
    rig_open(&g,&c);
    aios_exchange_config e={contexts+8,0};CHECK(aios_exchange_create(g.directory,&e,&x)==AIOS_OK);
    aios_async_config a;memset(&a,0,sizeof(a));a.capacity=contexts;
    CHECK(aios_async_create(&g.ops,&a,g.pool,&requests)==AIOS_OK);
    host(lanes,2048*MIB,AIOS_PRESSURE_NORMAL);
    aios_control_config k;memset(&k,0,sizeof(k));k.interval_ns=MS;k.sample=source;k.reclaim=reclaim;
    CHECK(aios_control_create(&g.ops,&k,g.fms,&control)==AIOS_OK);
    AWAIT(watch().lanes==lanes);
    /* Threads: one per lane and the service, however many contexts there are. */
    CHECK(atomic_load(&rig_threads_created)-created==lanes+1);

    aios_resource_spec s;memset(&s,0,sizeof(s));s.bytes=SHARED_BYTES;s.public_rights=AIOS_RIGHT_READ;
    void *w;CHECK(aios_resource_create(g.directory,&s,&model,&w)==AIOS_OK);
    for(size_t i=0;i<SHARED_BYTES;i++)((unsigned char*)w)[i]=(unsigned char)(i/4096);
    CHECK(aios_resource_seal(g.directory,NULL,model,NULL)==AIOS_OK);
    aios_publication_config q;memset(&q,0,sizeof(q));q.owner=g.context[0];q.retain=2;q.rights=AIOS_RIGHT_READ;
    CHECK(aios_publication_create(x,&q,&news)==AIOS_OK);
    for(uint32_t i=0;i<sessions;i++) {
        session *t=&sessions_[i];t->seed=i*2654435761u+1;
        aios_channel_config h;memset(&h,0,sizeof(h));
        h.owner=g.context[i];h.capacity=8;h.message_bytes=sizeof(note);h.notify=wake;h.user=t;
        MUST(aios_channel_create(x,&h,&t->box)==AIOS_OK);
        MUST(aios_memory_allocate(g.memory,g.context[i],PRIVATE_BYTES/2,0,&t->block,&w)==AIOS_OK);
        t->memory=w;memset(w,(int)i,PRIVATE_BYTES/2);
        MUST(aios_resource_acquire(g.directory,model,&g.context[i],AIOS_RIGHT_READ,&t->model)==AIOS_OK);
    }
    /* Submitted at zero, so that nobody is woken before his request is known. */
    host(lanes,2048*MIB,AIOS_PRESSURE_CRITICAL);AWAIT(watch().lanes==0);
    for(uint32_t i=0;i<sessions;i++) {
        aios_request_spec r;memset(&r,0,sizeof(r));
        r.context=g.context[i];r.run=live;r.user=&sessions_[i];r.width=1;r.flags=AIOS_TASK_ORDERED|AIOS_TASK_DEFERRABLE;
        aios_request id;MUST(aios_async_submit(requests,&r,&id)==AIOS_OK);
        sessions_[i].request=id;
    }
    host(lanes,2048*MIB,AIOS_PRESSURE_NORMAL);
    uint64_t begun=rig_real_ns();
    pthread_t h;MUST(pthread_create(&h,NULL,helper,NULL)==0);

    uint64_t contraction=0,recovery=0;
    for(int cycle=0;cycle<CYCLES;cycle++) {
        uint64_t before=atomic_load(&steps);
        AWAIT(atomic_load(&steps)>before+2*(uint64_t)sessions);
        /* Down to one lane, for lack of processors or of memory. The policy of the
           rig keeps 64 MiB in reserve and expects each context to grow to 1 MiB;
           what is left is scratch for one lane and a half. */
        if(lanes>1) {
            if(cycle%2)host(lanes,(64+contexts)*MIB-rig_class(&g,AIOS_MEMORY_PRIVATE_CONTEXT).committed+MIB*3/2,
                            AIOS_PRESSURE_NORMAL);
            else host(1,2048*MIB,AIOS_PRESSURE_NORMAL);
            AWAIT(watch().lanes==1 && rig_stats(&g).running<=1);
            before=atomic_load(&steps);AWAIT(atomic_load(&steps)>before+16);
        }
        /* Zero, for a while: nothing runs, and nothing is lost. */
        uint64_t t0=rig_real_ns();
        host(lanes,2048*MIB,AIOS_PRESSURE_CRITICAL);
        AWAIT(watch().lanes==0 && atomic_load(&running)==0 && rig_stats(&g).running==0);
        uint64_t t1=rig_real_ns(),down=t1-t0;
        if(down>contraction)contraction=down;
        AWAIT(rig_stats(&g).scratch_total==0);
        uint64_t frozen=atomic_load(&steps);
        aios_exchange_stats m0=traffic();aios_async_stats p0=pending();
        uint32_t residents=0;MUST(aios_registry_count(g.registry,&residents)==AIOS_OK);
        for(int i=0;i<40;i++)rig_nap();
        aios_exchange_stats m1=traffic();aios_async_stats p1=pending();
        CHECK(atomic_load(&steps)==frozen && p1.pending==sessions && p0.pending==sessions && !p1.ready);
        CHECK(m1.messages_delivered==m0.messages_delivered && residents>=sessions);
        for(uint32_t i=0;i<sessions;i++)MUST(sessions_[i].memory[0]==(unsigned char)(i+sessions_[i].steps));
        /* And back, with the same workers, requests, messages and memory. */
        atomic_store(&first_run,0);atomic_store(&watching,1);
        t0=rig_real_ns();
        host(lanes,2048*MIB,AIOS_PRESSURE_NORMAL);
        AWAIT(atomic_load(&first_run)!=0);
        atomic_store(&watching,0);
        MUST(samples<128);contractions[samples]=down;
        t1=atomic_load(&first_run)-t0;if(t1>recovery)recovery=t1;
        recoveries[samples++]=t1;
        AWAIT(watch().lanes==lanes);
    }
    uint64_t wall=rig_real_ns()-begun,in_callbacks=atomic_load(&callback_ns);
    /* End: every session finishes its current step and completes once. */
    atomic_store(&helper_stop,1);MUST(pthread_join(h,NULL)==0);
    atomic_store(&finishing,1);
    for(uint32_t i=0;i<sessions;i++) {
        int rc=aios_async_resume(requests,sessions_[i].request);
        MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_REFUSED);
    }
    for(uint32_t i=0;i<sessions;i++) {
        aios_completion d;uint32_t n;
        MUST(aios_async_take(requests,&d,1,RIG_LIMIT_NS,&n)==AIOS_OK && n==1 && d.outcome==AIOS_TASK_COMPLETED);
        session *t=d.user;MUST(t->steps>0 && t->memory[512]==(unsigned char)((uint32_t)(t-sessions_)+t->steps));
        t->steps=0;                                                  /* once each */
    }
    aios_pool_stats ps=rig_stats(&g);aios_pool_direct_stats ds;MUST(aios_pool_get_direct_stats(g.pool,&ds)==AIOS_OK);
    aios_async_stats as=pending();aios_control_stats cs=watch();
    CHECK(as.accepted==sessions && as.completed==sessions && !as.failed && !as.cancelled && !as.duplicates);
    CHECK(ps.runs==atomic_load(&steps) && ds.executed==atomic_load(&executed) && !ps.contract_violations);
    CHECK(ps.workers==lanes && cs.publication_errors==0 && cs.requests==atomic_load(&asked) && asked>0);
    aios_lane_status ls;CHECK(aios_authority_lanes(g.authority,&ls)==AIOS_OK && ls.peak<=lanes);
    aios_exchange_stats m=traffic();
    CHECK(m.messages_accepted==atomic_load(&sent)+atomic_load(&left_behind));
    CHECK(m.messages_delivered==atomic_load(&received) && m.versions_published==atomic_load(&published));
    aios_memory_stats ms;CHECK(aios_memory_get_stats(g.memory,&ms)==AIOS_OK);

    /* Shutdown while capacity is zero, in the documented order. */
    host(lanes,2048*MIB,AIOS_PRESSURE_CRITICAL);AWAIT(watch().lanes==0 && rig_stats(&g).scratch_total==0);
    CHECK(aios_control_destroy(control)==AIOS_OK);
    CHECK(aios_async_close(requests,AIOS_POOL_CANCEL)==AIOS_OK && aios_async_destroy(requests)==AIOS_OK);
    uint64_t left=traffic().messages_queued;
    for(uint32_t i=0;i<sessions;i++)MUST(aios_context_retire(g.authority,g.context[i])==AIOS_OK);
    m=traffic();
    CHECK(m.ports<=1 && m.messages_accepted==m.messages_delivered+m.messages_discarded && left>=m.messages_queued);
    if(sessions<contexts)CHECK(aios_context_retire(g.authority,g.context[contexts-1])==AIOS_OK);
    m=traffic();CHECK(!m.ports && !m.messages_queued && !m.versions_retained && !m.storage_bytes);
    CHECK(rig_class(&g,AIOS_MEMORY_PRIVATE_CONTEXT).committed==0 && rig_class(&g,AIOS_MEMORY_PRIVATE_CONTEXT).reserved==0);
    CHECK(rig_class(&g,AIOS_MEMORY_COMMUNICATION).committed==0);
    CHECK(rig_directory(&g).references==0 && aios_resource_retire(g.directory,NULL,model)==AIOS_OK);
    CHECK(aios_exchange_destroy(x)==AIOS_OK);
    for(unsigned i=0;i<=AIOS_MEMORY_CLASS_COUNT;i++) {
        aios_ledger_class v=rig_class(&g,i<AIOS_MEMORY_CLASS_COUNT?i:AIOS_MEMORY_ALL);
        if(v.peak_committed>peaks[i])peaks[i]=v.peak_committed;
        if(i==AIOS_MEMORY_CLASS_COUNT && v.peak_reserved>peak_reserved)peak_reserved=v.peak_reserved;
    }
    /* Nothing is left in the arena, while the runtime still stands. */
    aios_memory_stats last;CHECK(aios_memory_get_stats(g.memory,&last)==AIOS_OK);
    CHECK(last.blocks==0 && last.allocated_bytes==0 && last.allocations==last.releases);
    total_allocations+=last.allocations;total_releases+=last.releases;
    g.contexts=0;                                  /* all retired above */
    rig_finish(&g);rig_shut(&g);
    CHECK(atomic_load(&rig_threads_created)==atomic_load(&rig_threads_joined));

    printf("COUNTERS unified lanes=%u contexts=%u oversubscribed=%d workers=%u steps=%" PRIu64 " peak_running=%u"
           " messages=%" PRIu64 " by_reference=%" PRIu64 " full=%" PRIu64 " versions=%u reads=%" PRIu64
           " executed=%u visits=%u contraction_max_ns=%" PRIu64 " recovery_max_ns=%" PRIu64
           " publish_max_ns=%" PRIu64 " wall_ns=%" PRIu64 " callback_ns=%" PRIu64 " deferrals=%" PRIu64 "\n",
           lanes,contexts,lanes>processors,ps.workers,(uint64_t)atomic_load(&steps),(unsigned)peak_running,
           (uint64_t)sent,(uint64_t)sent_reference,(uint64_t)full,(unsigned)published,(uint64_t)versions_read,
           (unsigned)executed,(unsigned)visits,contraction,recovery,cs.publishing.max_ns,wall,in_callbacks,ps.deferrals);
    if(contraction>worst_contraction)worst_contraction=contraction;
    if(recovery>worst_recovery)worst_recovery=recovery;
    if(ls.peak>most_lanes)most_lanes=ls.peak;
    if(ms.peak_allocated_bytes>peak_arena)peak_arena=ms.peak_allocated_bytes;
    if(ms.external_permille>worst_external)worst_external=ms.external_permille;
    if(ms.internal_permille>worst_internal)worst_internal=ms.internal_permille;
    arena_bytes=ms.capacity_bytes;
    total_accepted+=as.accepted+ds.executed;total_completed+=as.completed+ds.executed;total_steps+=ps.runs+ds.executed;
    total_messages+=m.messages_accepted;total_delivered+=m.messages_delivered;total_discarded+=m.messages_discarded;
    total_visits+=atomic_load(&visits);
}
int main(void) {
    long n=sysconf(_SC_NPROCESSORS_ONLN);
    uint32_t processors=n>0?(uint32_t)n:1;
    atomic_store(&rig_live_clock,1);
    static const uint32_t with[]={1,2,4,8},of[]={1,8,32,128,256};
    for(size_t i=0;i<4;i++)for(size_t k=0;k<5;k++) {
        if(with[i]>of[k] && with[i]>1)continue;            /* a lane per context at most */
        run(with[i],of[k],processors);
    }
    CHECK(total_accepted==total_completed && total_messages==total_delivered+total_discarded);
    CHECK(total_allocations==total_releases);
    /* With a measurement every millisecond: half of it is waiting for the next. */
    report("contraction_to_zero",contractions,samples);report("recovery_to_first_run",recoveries,samples);
    struct rusage u;CHECK(getrusage(RUSAGE_SELF,&u)==0);
    uint64_t rss=(uint64_t)u.ru_maxrss;
#ifndef __APPLE__
    rss*=1024;
#endif
    printf("COUNTERS unified_total workers_created=%u workers_joined=%u most_lanes=%u accepted=%" PRIu64
           " completed=%" PRIu64 " runs=%" PRIu64 " messages=%" PRIu64 " delivered=%" PRIu64 " discarded=%" PRIu64
           " visits=%" PRIu64 " contraction_max_ns=%" PRIu64 " recovery_max_ns=%" PRIu64 "\n",
           (unsigned)rig_threads_created,(unsigned)rig_threads_joined,most_lanes,total_accepted,total_completed,total_steps,
           total_messages,total_delivered,total_discarded,total_visits,worst_contraction,worst_recovery);
    printf("COUNTERS unified_memory arena_bytes=%" PRIu64 " peak_arena=%" PRIu64 " peak_reserved=%" PRIu64
           " peak_committed=%" PRIu64 " peak_shared=%" PRIu64 " peak_private=%" PRIu64 " peak_scratch=%" PRIu64
           " peak_metadata=%" PRIu64 " peak_communication=%" PRIu64 " peak_rss=%" PRIu64 " allocations=%" PRIu64
           " releases=%" PRIu64 " internal_permille=%" PRIu64 " external_permille=%" PRIu64 "\n",
           arena_bytes,peak_arena,peak_reserved,peaks[AIOS_MEMORY_CLASS_COUNT],peaks[AIOS_MEMORY_SHARED_IMMUTABLE],
           peaks[AIOS_MEMORY_PRIVATE_CONTEXT],peaks[AIOS_MEMORY_LANE_SCRATCH],peaks[AIOS_MEMORY_RUNTIME_METADATA],
           peaks[AIOS_MEMORY_COMMUNICATION],rss,total_allocations,total_releases,worst_internal,worst_external);
    SUITE_END("unified");
    return 0;
}
