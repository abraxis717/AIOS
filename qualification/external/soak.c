/* S9I: for as long as one likes. One runtime lives all the time and is used at random by two
 * threads of the application; beside it every stage runs again and again with runtimes and
 * processes of its own. After each round everything stops and is counted. */
#include "fixture.h"
#include <dirent.h>
#include <signal.h>

#define N 64
#define DRIVERS 2
#define PLACES 48
static host h;static table t;
static actor a[N];static uint64_t steps[N];                 /* each belongs to one driver */
static atomic_uint wanted,resting;                          /* a stop, and who has come to rest */
static atomic_int over;
static atomic_uint_fast64_t done_steps,cancelled,renewed,passes;

static int hesitant(void *user,aios_lane_view *lane) {      /* thinks it over once */
    return lane->attempt==1?AIOS_TASK_DEFER:lane->attempt==2?AIOS_TASK_YIELD:actor_step(user,lane);
}
static void renew(uint32_t i) {
    OK(aios_context_retire(h.authority,a[i].context));actor_open(&a[i],&h,t.resource,i);steps[i]=0;atomic_fetch_add(&renewed,1);
}
static void *drive(void *user) {
    const uint32_t me=(uint32_t)(uintptr_t)user;uint32_t seed=me+11,pause=0;
    while(!atomic_load(&over)) {
        aios_request r[PLACES];uint32_t n=0;
        while(n<PLACES) {
            const uint32_t i=next_random(&seed)%(N/DRIVERS)*DRIVERS+me,how=next_random(&seed)%8;
            aios_request_spec q={.context=a[i].context,.run=how<3?hesitant:actor_step,.user=&a[i],.width=1,
                .flags=AIOS_TASK_ORDERED|(how<3?AIOS_TASK_DEFERRABLE:0u)};
            if(n && how==5){q.after[0]=r[next_random(&seed)%n];q.after_count=1;}
            const int rc=aios_async_submit(h.async,&q,&r[n]);
            if(rc==AIOS_BUSY)break;
            OK(rc);n++;
        }
        for(uint32_t k=0;k<n;k++) {
            const int rc=next_random(&seed)%16?aios_async_resume(h.async,r[k]):aios_async_cancel(h.async,r[k]);
            NEED(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_INVALID || rc==AIOS_REFUSED);
        }
        for(uint32_t k=0;k<n;k++) {
            aios_completion c;int rc;
            while((rc=aios_async_wait(h.async,r[k],20*MS,&c))==AIOS_BUSY)(void)aios_async_resume(h.async,r[k]);
            OK(rc);actor *x=c.user;
            if(c.outcome==AIOS_TASK_COMPLETED){steps[x-a]++;atomic_fetch_add(&done_steps,1);}
            else {NEED(c.outcome==AIOS_TASK_CANCELLED);atomic_fetch_add(&cancelled,1);}
        }
        const uint32_t i=next_random(&seed)%(N/DRIVERS)*DRIVERS+me;
        if(steps[i]>1000 || !(next_random(&seed)%16)){NEED(actor_agrees(&a[i],i,steps[i]));renew(i);}
        atomic_fetch_add(&passes,1);
        rest_ns(MS);                                        /* the stages want some of the machine as well */
        if(atomic_load(&wanted)!=pause) {
            atomic_fetch_add(&resting,1);
            while(atomic_load(&wanted)%2)rest_ns(MS);
            pause=atomic_load(&wanted);
        }
    }
    return NULL;
}
static uint32_t entries(const char *path) {
    DIR *d=opendir(path);uint32_t n=0;NEED(d);
    while(readdir(d))n++;
    (void)closedir(d);return n;
}
static uint64_t private_bytes;                              /* at the first stop */
/* Nothing under way, nothing more than there should be. */
static void count(uint32_t threads,uint32_t descriptors) {
    aios_async_stats s;aios_pool_stats p;aios_memory_stats m;aios_resource_info i;aios_ledger_usage l;uint32_t n;
    atomic_store(&resting,0);atomic_fetch_add(&wanted,1);
    AWAIT(atomic_load(&resting)==DRIVERS);
    OK(aios_async_get_stats(h.async,&s));
    CHECK(!s.pending && !s.ready && s.accepted==s.completed+s.cancelled && s.taken==s.accepted && !s.failed && !s.duplicates);
    CHECK(s.completed==atomic_load(&done_steps) && s.cancelled==atomic_load(&cancelled));
    AWAIT(aios_pool_get_stats(h.pool,&p)==AIOS_OK && !p.unfinished && !p.running);
    OK(aios_memory_get_stats(h.memory,&m));OK(aios_ledger_get_usage(h.ledger,&l));
    OK(aios_resource_describe(h.directory,t.resource,&i));OK(aios_registry_count(h.registry,&n));
    CHECK(n==N && i.references==N && !atomic_load(&t.returned));
    /* What belongs to contexts and what they share. Scratch comes and goes with the lanes. */
    if(!private_bytes)private_bytes=l.reserved[AIOS_MEMORY_PRIVATE_CONTEXT]+l.committed[AIOS_MEMORY_PRIVATE_CONTEXT];
    CHECK(m.blocks>=N && l.reserved[AIOS_MEMORY_PRIVATE_CONTEXT]+l.committed[AIOS_MEMORY_PRIVATE_CONTEXT]==private_bytes &&
        !l.committed[AIOS_MEMORY_SHARED_IMMUTABLE]);
    for(uint32_t k=0;k<N;k++)NEED(actor_agrees(&a[k],k,steps[k]));
    checks+=N;
    AWAIT(entries("/proc/self/task")==threads);         /* the system may count a joined one a moment longer */
    CHECK(entries("/proc/self/fd")==descriptors);
    atomic_fetch_add(&wanted,1);
}
/* Ends it after the round, in order. */
static volatile sig_atomic_t enough;
static void stop(int s){(void)s;enough=1;}
void stage_soak(uint32_t seconds) {
    static void (*const stages[])(void)={stage_resources,stage_contexts,stage_dependencies,stage_governance,stage_service,stage_matrix};
    host_open(&h,&(host_options){.lanes=4,.contexts=N,.requests=256,.private_bytes=MIB});table_open(&t,&h,TABLE_WORDS);
    for(uint32_t i=0;i<N;i++)actor_open(&a[i],&h,t.resource,i);
    host_lanes(&h,4);
    pthread_t driver[DRIVERS];
    for(uintptr_t i=0;i<DRIVERS;i++)NEED(!pthread_create(&driver[i],NULL,drive,(void*)i));
    const uint64_t begin=now_ns();uint32_t rounds=0,seed=5;footprint first={0,0,0},last={0,0,0};
    const uint32_t threads=entries("/proc/self/task"),descriptors=entries("/proc/self/fd");
    quiet=1;(void)signal(SIGINT,stop);(void)signal(SIGTERM,stop);
    for(;;) {
        stages[rounds%6]();rounds++;
        host_lanes(&h,next_random(&seed)%5);                 /* what the next round finds here */
        rest_ns(20*MS);host_lanes(&h,1+next_random(&seed)%4);
        count(threads,descriptors);
        last=measure();
        if(rounds<=12)first=last;                            /* every stage has been here twice */
        if(enough || (now_ns()-begin>=seconds*SECOND && rounds>=18))break;
    }
    quiet=0;(void)signal(SIGINT,SIG_DFL);(void)signal(SIGTERM,SIG_DFL);
    atomic_store(&over,1);for(int i=0;i<DRIVERS;i++)NEED(!pthread_join(driver[i],NULL));
    const int64_t growth=(int64_t)last.pss-(int64_t)first.pss;
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)     /* they keep what was freed */
    CHECK(growth<(int64_t)(8*MIB));
#endif
    say("  %u rounds: %" PRIuFAST64 " steps, %" PRIuFAST64 " cancelled, %" PRIuFAST64 " contexts renewed; %" PRIi64 " KiB more than after the 12th\n",
        rounds,atomic_load(&done_steps),atomic_load(&cancelled),atomic_load(&renewed),growth/(int64_t)KIB);
    report("\"rounds\": %u, \"steps\": %" PRIuFAST64 ", \"cancelled\": %" PRIuFAST64 ", \"renewed\": %" PRIuFAST64 ", \"pss_growth\": %" PRIi64 ", \"pss\": %" PRIu64 ", ",
        rounds,atomic_load(&done_steps),atomic_load(&cancelled),atomic_load(&renewed),growth,last.pss);
    for(uint32_t i=0;i<N;i++)OK(aios_context_retire(h.authority,a[i].context));
    table_close(&t,&h);host_close(&h);
}
