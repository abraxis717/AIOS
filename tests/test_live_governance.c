/* Autonomous governance on a live Linux host. Nobody but the control service
 * ticks the FMS here. Two real disturbances come from other processes: helpers
 * that keep processors busy, and one that holds memory.
 *
 * Bounded by construction: helpers hold at most an eighth of the available memory
 * (1.5 GiB), spin at most a few seconds, and end with this process. The floors of
 * the FMS are placed just below what is available, so the machine itself never
 * comes under memory pressure. The operating system's own pressure signal is
 * observed, not provoked. */
#define _GNU_SOURCE                       /* sched_setaffinity */
#include "aios/context.h"
#include "aios/control.h"
#include "aios/host.h"
#include "aios/resource.h"
#include "support/aios_test.h"
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SECOND UINT64_C(1000000000)
#define MS UINT64_C(1000000)
#define CONTEXTS 8
#define MAX_LANES 4
#define CACHE (4*MIB)                     /* private block per context, given back on request */
#define BALLAST_MIN (384*MIB)
#define BALLAST_MAX (1536*MIB)

/* --- helpers, forked before there is any thread --------------------------- */
typedef struct {atomic_uint spinners;_Atomic uint64_t ballast,held;} commands;
static commands *shared;
static pid_t children[MAX_LANES+1];static unsigned child_count;
static uint64_t mono(void) {
    struct timespec t;MUST(clock_gettime(CLOCK_MONOTONIC,&t)==0);
    return (uint64_t)t.tv_sec*SECOND+(uint64_t)t.tv_nsec;
}
static void nap(uint64_t ns) {
    struct timespec t={(time_t)(ns/SECOND),(long)(ns%SECOND)};
    while(nanosleep(&t,&t)!=0 && errno==EINTR){}
}
static void spinner(unsigned index,pid_t parent) {
    uint64_t budget=30*SECOND;             /* of spinning, ever */
    while(getppid()==parent) {
        if(atomic_load(&shared->spinners)<=index || !budget){nap(5*MS);continue;}
        uint64_t t0=mono(),t;
        while((t=mono()-t0)<5*MS){}
        budget=budget>t?budget-t:0;
    }
    _exit(0);
}
static void holder(pid_t parent) {
    unsigned char *at=NULL;uint64_t size=0;
    while(getppid()==parent) {
        uint64_t want=atomic_load(&shared->ballast);
        if(want==size){nap(5*MS);continue;}
        if(at)munmap(at,size);
        at=NULL;size=0;
        if(want) {
            /* Filled by the kernel: a sanitizer would shadow our own writes. */
            at=mmap(NULL,want,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_POPULATE,-1,0);
            if(at==MAP_FAILED)_exit(1);
            size=want;
        }
        atomic_store(&shared->held,size);
    }
    _exit(0);
}
static void helpers(unsigned spinners) {
    shared=mmap(NULL,sizeof(*shared),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
    MUST(shared!=MAP_FAILED);
    pid_t me=getpid();
    fflush(NULL);
    for(unsigned i=0;i<=spinners;i++) {
        pid_t p=fork();MUST(p>=0);
        if(!p){if(i==spinners)holder(me);else spinner(i,me);}
        children[child_count++]=p;
    }
}
static void disturb(unsigned spinners,uint64_t ballast) {
    atomic_store(&shared->spinners,spinners);atomic_store(&shared->ballast,ballast);
    while(atomic_load(&shared->held)!=ballast)nap(MS);
}

/* --- the runtime under test ------------------------------------------------ */
static aios_platform platform;static aios_thread_ops ops;static aios_memory_ops pages;
static aios_authority *a;static aios_registry *r;static aios_ledger *l;static aios_memory *m;
static aios_fms *f;static aios_pool *p;static aios_control *c;static aios_host_sampler *sampler;
static uint32_t lanes;static double per_lane;
static aios_drone context[CONTEXTS];static aios_block cache[CONTEXTS];
typedef struct {uint64_t steps,check;atomic_uint done;} session;
static session sessions[CONTEXTS];
static atomic_int stop,abandoned;static atomic_uint inside,peak;
static _Atomic uint64_t sampled_at,first_run,service_cpu,service_calls;static atomic_int watching;
static _Atomic uint64_t available;static _Atomic double external,cores;static atomic_int pressure;
static atomic_int short_seen;            /* some sample did show a shortage */
static uint64_t warning_floor,critical_floor;
static atomic_uint signals_seen,asked,given;static atomic_int ready;

static uint64_t now(void){uint64_t t;MUST(platform.monotonic_ns(platform.context,&t)==0);return t;}
static int source(void *argument,aios_resource_sample *s) {
    uint32_t signals=0;
    int rc=aios_host_sampler_sample(argument,s,&signals);
    struct timespec t;MUST(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t)==0);
    atomic_store(&service_cpu,(uint64_t)t.tv_sec*SECOND+(uint64_t)t.tv_nsec);
    atomic_fetch_add(&service_calls,1);
    if(rc==AIOS_OK) {
        if(s->available_bytes<warning_floor || s->pressure!=AIOS_PRESSURE_NORMAL)atomic_store(&short_seen,1);
        atomic_store(&available,s->available_bytes);atomic_store(&external,s->external_busy_cores);
        atomic_store(&cores,s->capacity_cores);atomic_store(&pressure,(int)s->pressure);
        atomic_store(&sampled_at,s->timestamp_ns);atomic_fetch_or(&signals_seen,signals);
    }
    return rc;
}
/* The application's answer: each request gets two contexts' caches. A machine that is short of
   memory at once asks before there are any, while the contexts are still being made. */
static void reclaim(void *user,const aios_reclaim_request *q) {
    (void)user;(void)q;atomic_fetch_add(&asked,1);
    if(!atomic_load(&ready))return;
    for(int k=0;k<2;k++) {
        unsigned i=atomic_load(&given);
        if(i==CONTEXTS)return;
        if(aios_memory_free(m,context[i],cache[i])==AIOS_OK)atomic_store(&given,i+1);
    }
}
static int work(void *user,aios_lane_view *v) {
    session *s=user;(void)v;
    if(atomic_exchange(&watching,0))atomic_store(&first_run,now()-atomic_load(&sampled_at));
    unsigned n=atomic_fetch_add(&inside,1)+1;MUST(n<=lanes);
    if(n>atomic_load(&peak))atomic_store(&peak,n);
    MUST(s->check==s->steps*UINT64_C(2654435761));
    nap(MS);
    s->steps++;s->check=s->steps*UINT64_C(2654435761);
    atomic_fetch_sub(&inside,1);
    return atomic_load(&stop)?AIOS_TASK_DONE:AIOS_TASK_YIELD;
}
static void finished(void *user,aios_task_id id,aios_task_outcome o,int code) {
    (void)id;(void)code;MUST(o==AIOS_TASK_COMPLETED || (o==AIOS_TASK_CANCELLED && atomic_load(&abandoned)));
    MUST(atomic_fetch_add(&((session*)user)->done,1)==0);
}
static aios_control_stats stats(void) {
    aios_control_stats s;MUST(aios_control_get_stats(c,&s)==AIOS_OK);return s;
}
/* The ceiling the latest sample calls for. */
static uint32_t called_for(void) {
    uint64_t have=atomic_load(&available);int os=atomic_load(&pressure);
    if(have<critical_floor || os==AIOS_PRESSURE_CRITICAL || os==AIOS_PRESSURE_UNKNOWN)return 0;
    if(have<warning_floor || os==AIOS_PRESSURE_WARNING)return 1;
    double idle=(atomic_load(&cores)-atomic_load(&external))/per_lane;
    return idle<=0?0:idle>=lanes?lanes:(uint32_t)idle;
}
/* Waits for a ceiling in [low, high]. 0: the host never called for one, start
   over. If it does call for one and the runtime does not follow, that fails. */
static int until(const char *what,uint32_t low,uint32_t high) {
    uint64_t t0=mono(),owed=0;
    for(;;) {
        aios_control_stats s=stats();
        if(s.lanes>=low && s.lanes<=high)return 1;
        uint32_t want=called_for();
        /* Under a warning lanes are only ever taken away: from a critical moment
           before it there is no way back until the host is well. */
        int warned=atomic_load(&available)<warning_floor || atomic_load(&pressure)!=AIOS_PRESSURE_NORMAL;
        if(want<low || want>high || (warned && s.lanes<low))owed=0;
        else if(!owed)owed=mono();
        int fault=owed && mono()-owed>3*SECOND;      /* 30 samples */
        if(fault || mono()-t0>8*SECOND) {
            fprintf(stderr,"%s %s lanes=%u called_for=%u phase=%u available=%" PRIu64 " floors=%" PRIu64 "/%" PRIu64
                " external=%.2f of %.2f pressure=%d\n",fault?"RUNTIME_FAULT":"HOST_MOVED",what,s.lanes,want,s.phase,
                (uint64_t)atomic_load(&available),warning_floor,critical_floor,atomic_load(&external),
                atomic_load(&cores),atomic_load(&pressure));
            MUST(!fault);
            return 0;
        }
        nap(2*MS);
    }
}
static uint64_t process_cpu(void) {
    struct rusage u;MUST(getrusage(RUSAGE_SELF,&u)==0);
    return (uint64_t)(u.ru_utime.tv_sec+u.ru_stime.tv_sec)*SECOND+
        (uint64_t)(u.ru_utime.tv_usec+u.ru_stime.tv_usec)*1000u;
}
static uint64_t resident(void) {
    char text[128]={0};FILE *q=fopen("/proc/self/statm","r");unsigned long total,pages_in=0;
    MUST(q && fgets(text,sizeof(text),q) && sscanf(text,"%lu %lu",&total,&pages_in)==2);
    fclose(q);return (uint64_t)pages_in*(uint64_t)sysconf(_SC_PAGESIZE);
}
static void psi(const char *what) {
    const char *names[]={"memory","cpu"};
    for(int i=0;i<2;i++) {
        char path[64],line[160]={0};
        snprintf(path,sizeof(path),"/proc/pressure/%s",names[i]);
        FILE *q=fopen(path,"r");
        if(!q || !fgets(line,sizeof(line),q))snprintf(line,sizeof(line),"unavailable");
        if(q)fclose(q);
        line[strcspn(line,"\n")]=0;
        fprintf(stderr,"PSI %s %s: %s\n",what,names[i],line);
    }
}

/* One run of the whole story. 1: shown. 0: the host moved. */
static int scenario(uint32_t cpus) {
    memset(sessions,0,sizeof(sessions));
    atomic_store(&stop,0);atomic_store(&abandoned,0);atomic_store(&given,0);atomic_store(&asked,0);
    atomic_store(&watching,0);atomic_store(&peak,0);atomic_store(&short_seen,0);
    aios_host_config hc;memset(&hc,0,sizeof(hc));hc.validity_ns=2*SECOND;hc.min_window_ns=90*MS;
    CHECK(aios_host_sampler_create(&platform,&hc,&sampler)==AIOS_OK);
    aios_resource_sample s;CHECK(aios_host_sampler_sample(sampler,&s,NULL)==AIOS_OK);
    uint64_t size=s.available_bytes/8;
    size=size<BALLAST_MIN?BALLAST_MIN:size>BALLAST_MAX?BALLAST_MAX:size;
    size&=~(MIB-1);
    /* Half of the ballast lands between the floors, all of it below both. The
       arena's own caches are resident later and are allowed for. */
    warning_floor=s.available_bytes-CONTEXTS*CACHE-size/3;
    critical_floor=s.available_bytes-CONTEXTS*CACHE-size/3*2;
    aios_fms_config fc;memset(&fc,0,sizeof(fc));
    fc.governor=(aios_governor_config){.memory_cap_bytes=256*MIB,.host_reserve_bytes=64*MIB,
        .state_bytes_per_drone=4096,.scratch_bytes_per_lane=65536,.max_drones=CONTEXTS,
        .max_lanes=lanes,.recovery_samples=3,.cores_per_lane=per_lane,.max_batch=1};
    fc.max_sample_age_ns=2*SECOND;fc.warning_available_bytes=warning_floor;fc.critical_available_bytes=critical_floor;
    CHECK(aios_authority_create_lanes(&platform,lanes,&a)==AIOS_OK);
    CHECK(aios_registry_create(&platform,CONTEXTS,&r)==AIOS_OK && aios_registry_bind(r,a)==AIOS_OK);
    CHECK(aios_ledger_create(&platform,64,256*MIB,&l)==AIOS_OK && aios_ledger_bind(l,a)==AIOS_OK);
    aios_memory_config mc={64*MIB,64,0};
    CHECK(aios_memory_create(&pages,&mc,a,&m)==AIOS_OK && aios_fms_create(&fc,a,&f)==AIOS_OK);
    aios_fms_graduated gr={SECOND/5,1,0};CHECK(aios_fms_set_graduated(f,&gr)==AIOS_OK);
    aios_pool_config pc;memset(&pc,0,sizeof(pc));
    pc.workers=lanes;pc.queue_capacity=CONTEXTS;pc.scratch_bytes=65536;
    CHECK(aios_pool_create(&ops,&pc,a,&p)==AIOS_OK);
    aios_control_config cc={100*MS,source,sampler,reclaim,NULL};
    CHECK(aios_control_create(&ops,&cc,f,&c)==AIOS_OK);

    /* From nothing to work, by the service alone. */
    uint32_t n=0;uint64_t t0=mono();
    aios_context_config budget={2*CACHE};
    while(n<CONTEXTS && mono()-t0<8*SECOND) {
        if(aios_context_admit(a,&budget,&context[n])!=AIOS_OK){nap(5*MS);continue;}
        void *q;
        while(aios_memory_allocate(m,context[n],CACHE,0,&cache[n],&q)!=AIOS_OK)nap(5*MS);
        memset(q,1,CACHE);n++;
    }
    atomic_store(&ready,1);
    int shown=n==CONTEXTS;
    for(uint32_t i=0;i<n;i++) {
        aios_task t;memset(&t,0,sizeof(t));
        t.context=context[i];t.run=work;t.done=finished;t.user=&sessions[i];t.width=1;
        aios_task_id id;CHECK(aios_pool_submit(p,&t,&id)==AIOS_OK);
    }
    if(shown)shown=until("start",lanes,lanes);

    /* 1. Other processes take the processors, then leave. */
    uint64_t t1=0,busy=0,freed=0;double seen=0;
    if(shown) {
        psi("quiet");
        t1=mono();disturb(cpus-1,0);
        shown=until("cpu contention",0,lanes>2?2:1);
        busy=mono()-t1;seen=atomic_load(&external);
        if(shown) {
            /* Processors alone are no reason to ask for memory. */
            if(atomic_load(&asked) && atomic_load(&short_seen)) {
                shown=0;fprintf(stderr,"HOST_MOVED cpu contention: memory fell as well\n");
            } else CHECK(atomic_load(&asked)==0);
            nap(200*MS);psi("cpu contention");
        }
        t1=mono();disturb(0,0);
        if(shown)shown=until("cpu relief",lanes,lanes);
        freed=mono()-t1;
    }
    /* 2. Another process takes memory: fewer lanes, and a request that is met. */
    uint64_t warned=0,rss=0,rss_after=0;
    if(shown) {
        rss=resident();
        t1=mono();disturb(0,size/2);
        shown=until("memory warning",1,1);warned=mono()-t1;
        t1=mono();
        while(shown && (atomic_load(&given)<CONTEXTS || !stats().trimmed_bytes) && mono()-t1<4*SECOND)nap(5*MS);
        if(shown && atomic_load(&given)<CONTEXTS){shown=0;fprintf(stderr,"HOST_MOVED before every request came\n");}
        nap(150*MS);rss_after=resident();
    }
    /* 3. More of it: nothing may run, and nothing is lost. */
    uint64_t critical=0,idle_cpu=0,idle_wall=0,idle_service=0,relief=0;
    if(shown) {
        t1=mono();disturb(0,size);
        shown=until("memory critical",0,0);critical=mono()-t1;
        aios_control_stats q=stats();
        for(int i=0;shown && q.phase!=AIOS_CONTROL_CONTRACTED && q.lanes==0 && i<200;i++){nap(5*MS);q=stats();}
        if(shown && q.lanes==0) {
            aios_pool_stats b,e;CHECK(aios_pool_get_stats(p,&b)==AIOS_OK && b.unfinished==CONTEXTS);
            uint64_t cpu=process_cpu(),wall=mono(),service=atomic_load(&service_cpu);
            nap(600*MS);
            idle_cpu=process_cpu()-cpu;idle_wall=mono()-wall;idle_service=atomic_load(&service_cpu)-service;
            CHECK(aios_pool_get_stats(p,&e)==AIOS_OK && e.unfinished==CONTEXTS);
            if(stats().lanes==0 && stats().recoveries==q.recoveries) {
                CHECK(e.runs==b.runs && e.running==0 && e.scratch_total==0 && atomic_load(&inside)==0);
            } else shown=0;
            uint32_t residents=0;CHECK(aios_registry_count(r,&residents)==AIOS_OK && residents==CONTEXTS);
        }
        atomic_store(&watching,1);
        t1=mono();disturb(0,0);
        if(shown)shown=until("memory relief",lanes,lanes);
        relief=mono()-t1;
        for(int i=0;shown && atomic_load(&watching) && i<1000;i++)nap(MS);
    }
    disturb(0,0);
    atomic_store(&stop,1);
    if(shown)shown=aios_pool_wait_idle(p,10*SECOND)==AIOS_OK;
    if(!shown) {
        atomic_store(&abandoned,1);
        int rc=aios_pool_close(p,AIOS_POOL_CANCEL);
        CHECK((rc==AIOS_OK || rc==AIOS_BUSY) && aios_pool_wait_idle(p,30*SECOND)==AIOS_OK);
    }
    uint64_t steps=0;
    for(uint32_t i=0;i<n;i++) {
        CHECK(atomic_load(&sessions[i].done)==1 && sessions[i].check==sessions[i].steps*UINT64_C(2654435761));
        steps+=sessions[i].steps;
    }
    aios_pool_stats q;CHECK(aios_pool_get_stats(p,&q)==AIOS_OK && q.runs==steps && q.completed+q.cancelled==n);
    aios_control_stats k=stats();
    if(shown) {
        CHECK(k.contractions>=3 && k.recoveries>=3 && k.requests>=1 && k.failures==0 && k.publication_errors==0);
        CHECK(k.draining.count>=1 && k.trimmed_bytes>=CACHE);
        CHECK(rss_after+CONTEXTS*CACHE/2<rss);         /* the memory really left the process */
        printf("COUNTERS live_governance result=RUN lanes=%" PRIu32 " external_cores=%.2f cpu_contraction_ns=%" PRIu64
            " cpu_recovery_ns=%" PRIu64 " warning_ns=%" PRIu64 " critical_ns=%" PRIu64 " relief_ns=%" PRIu64
            " ballast_bytes=%" PRIu64 "\n",lanes,seen,busy,freed,warned,critical,relief,size);
        printf("COUNTERS live_control cycles=%" PRIu64 " samples=%" PRIu64 " waiting=%" PRIu64 " invalid=%" PRIu64
            " pending=%" PRIu64 " stale=%" PRIu64 " contractions=%" PRIu64 " recoveries=%" PRIu64 " requests=%" PRIu64
            " trimmed_bytes=%" PRIu64 " rss_before=%" PRIu64 " rss_after=%" PRIu64 " steps=%" PRIu64
            " max_outstanding=%" PRIu32 " signals=%u\n",k.cycles,k.samples,k.waiting,k.invalid,k.pending,k.stale,
            k.contractions,k.recoveries,k.requests,k.trimmed_bytes,rss,rss_after,steps,q.peak_unfinished,
            atomic_load(&signals_seen));
        printf("COUNTERS live_latency sampling_last_ns=%" PRIu64 " sampling_max_ns=%" PRIu64 " publishing_last_ns=%" PRIu64
            " publishing_max_ns=%" PRIu64 " reaction_last_ns=%" PRIu64 " reaction_max_ns=%" PRIu64 " draining_max_ns=%" PRIu64
            " reclaiming_max_ns=%" PRIu64 " recovery_first_run_ns=%" PRIu64 "\n",k.sampling.last_ns,k.sampling.max_ns,
            k.publishing.last_ns,k.publishing.max_ns,k.reaction.last_ns,k.reaction.max_ns,k.draining.max_ns,
            k.reclaiming.max_ns,(uint64_t)atomic_load(&first_run));
        printf("COUNTERS live_idle zero_entitlement_wall_ns=%" PRIu64 " process_cpu_ns=%" PRIu64 " service_cpu_ns=%" PRIu64
            " service_cpu_total_ns=%" PRIu64 " service_calls=%" PRIu64 "\n",idle_wall,idle_cpu,idle_service,
            (uint64_t)atomic_load(&service_cpu),(uint64_t)atomic_load(&service_calls));
    }
    CHECK(aios_control_destroy(c)==AIOS_OK);
    CHECK(aios_pool_close(p,AIOS_POOL_DRAIN)==AIOS_OK && aios_pool_destroy(p)==AIOS_OK);
    for(uint32_t i=0;i<n;i++)CHECK(aios_context_retire(a,context[i])==AIOS_OK);
    CHECK(aios_host_sampler_destroy(sampler)==AIOS_OK && aios_fms_destroy(f)==AIOS_OK);
    CHECK(aios_memory_destroy(m)==AIOS_OK && aios_ledger_destroy(l)==AIOS_OK && aios_registry_destroy(r)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_OK && aios_authority_destroy(a)==AIOS_OK);
    return shown;
}
/* On any host the story takes place on at most MAX_LANES processors: ours and the
   helpers' affinity, which is also what the collector measures. */
static void confine(void) {
    cpu_set_t all,some;CPU_ZERO(&some);
    if(sched_getaffinity(0,sizeof(all),&all)!=0)return;      /* very large host */
    for(int i=0,n=0;i<CPU_SETSIZE && n<MAX_LANES;i++)if(CPU_ISSET(i,&all)){CPU_SET(i,&some);n++;}
    MUST(sched_setaffinity(0,sizeof(some),&some)==0);
}
int main(void) {
    confine();
    aios_host_config hc;memset(&hc,0,sizeof(hc));hc.validity_ns=2*SECOND;hc.min_window_ns=90*MS;
    CHECK(aios_host_platform(&platform)==AIOS_OK && aios_posix_threads(&ops)==AIOS_OK && aios_posix_memory(&pages)==AIOS_OK);
    CHECK(aios_host_sampler_create(&platform,&hc,&sampler)==AIOS_OK);
    aios_resource_sample s;CHECK(aios_host_sampler_sample(sampler,&s,NULL)==AIOS_OK);
    CHECK(aios_host_sampler_destroy(sampler)==AIOS_OK);
    uint32_t cpus=(uint32_t)s.capacity_cores;
    if(s.available_bytes<2048*MIB || cpus<2 || cpus>MAX_LANES) {
        printf("COUNTERS live_governance result=NOT_RUN available_bytes=%" PRIu64 " cpus=%" PRIu32 "\n",s.available_bytes,cpus);
    } else {
        lanes=cpus;
        per_lane=0.6;          /* full ceiling with up to 40 % used by others */
        helpers(cpus-1);
        int attempts=1;
        while(!scenario(cpus))MUST(attempts++<5);
        psi("after");
        printf("COUNTERS live_governance_host attempts=%d\n",attempts);
        for(unsigned i=0;i<child_count;i++) {
            CHECK(kill(children[i],SIGKILL)==0 && waitpid(children[i],NULL,0)==children[i]);
        }
    }
    SUITE_END("live_governance");
    return 0;
}
