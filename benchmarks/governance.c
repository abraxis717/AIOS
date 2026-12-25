/* Where the time goes between memory running short and fewer lanes, and back.
 *
 * Another process takes memory; the floors lie just below what is available, so
 * the machine itself never comes under pressure (at most 768 MiB are taken, and
 * nothing is taken with less than 3 GiB available). An observer thread, which has
 * nothing to do with the runtime, notes when the shortage can be read from the
 * kernel. Everything is measured from that moment, not from when the other
 * process began.
 *
 *   governance <interval ms> <rounds>          compiled with -DPACED: with looks
 *
 * 0 rounds: only the service's processor time, with the floor far away. */
#define _GNU_SOURCE
#include "bench.h"
#include "aios/context.h"
#include "aios/control.h"
#include "aios/host.h"
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MS UINT64_C(1000000)
#define CONTEXTS 8
#define LANES 4
#define ROUNDS_MAX 200
#define BALLAST (768*MIB)          /* the usual size, half of it below the threshold; never more than three times */
#define OK(x) MUST((x)==AIOS_OK)
static uint64_t mono(void){struct timespec t;clock_gettime(CLOCK_BOOTTIME,&t);return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec;}
static void nap(uint64_t ns){struct timespec t={(time_t)(ns/1000000000u),(long)(ns%1000000000u)};nanosleep(&t,NULL);}

typedef struct {_Atomic uint64_t want,held;} order;
static order *shared;
static void holder(pid_t parent) {
    char *at=NULL;uint64_t size=0;
    while(getppid()==parent) {
        uint64_t want=atomic_load(&shared->want);
        if(want==size){nap(MS);continue;}
        if(at)munmap(at,size);
        at=NULL;size=0;
        if(want) {
            at=mmap(NULL,want,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_POPULATE,-1,0);
            if(at==MAP_FAILED)_exit(1);
            size=want;
        }
        atomic_store(&shared->held,size);
    }
    _exit(0);
}
static aios_platform platform;static aios_thread_ops ops;static aios_memory_ops pages;
static aios_authority *a;static aios_registry *r;static aios_ledger *l;static aios_memory *m;
static aios_fms *f;static aios_pool *p;static aios_control *c;static aios_host_sampler *sampler;
static uint64_t warning;
static atomic_int stop;
/* Written by the observer: when it first saw the state change, and the ceiling. */
static _Atomic uint64_t short_at,well_at,low_at,high_at;
static uint64_t available_now(int fd) {
    char t[2048];ssize_t n=pread(fd,t,sizeof(t)-1,0);MUST(n>0);t[n]=0;
    char *k=strstr(t,"MemAvailable:");MUST(k);
    return strtoull(k+13,NULL,10)*1024;
}
static void *observer(void *unused) {
    (void)unused;int fd=open("/proc/meminfo",O_RDONLY);MUST(fd>=0);
    while(!atomic_load(&stop)) {
        uint64_t have=available_now(fd),t=mono();
        if(have<warning){if(!atomic_load(&short_at))atomic_store(&short_at,t);}
        else if(atomic_load(&short_at) && !atomic_load(&shared->want) && !atomic_load(&well_at))atomic_store(&well_at,t);
        aios_entitlement e;OK(aios_authority_snapshot(a,&e,NULL,NULL));
        uint32_t lanes=e.permitted?e.lane_ceiling:0;t=mono();
        if(lanes<LANES){if(!atomic_load(&low_at))atomic_store(&low_at,t);}
        else if(atomic_load(&low_at) && !atomic_load(&high_at))atomic_store(&high_at,t);
        nap(300000);
    }
    close(fd);return NULL;
}
static _Atomic uint64_t service_cpu,first_short;
static int source(void *argument,aios_resource_sample *s) {
    int rc=aios_host_sampler_sample(argument,s,NULL);
    if(rc==AIOS_OK && s->available_bytes<warning && !atomic_load(&first_short))atomic_store(&first_short,s->timestamp_ns);
    struct timespec t;clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t);
    atomic_store(&service_cpu,(uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec);
    return rc;
}
/* Nothing here may wait for ever: what does not come within a minute is an error. */
#define WAIT(x) do {uint64_t began_=mono();while(!(x)){MUST(mono()-began_<60000*MS);nap(MS/4);}} while(0)
static int work(void *user,aios_lane_view *v){(void)user;(void)v;nap(MS);return atomic_load(&stop)?AIOS_TASK_DONE:AIOS_TASK_YIELD;}
static void await_lanes(uint32_t n) {
    for(int i=0;i<5000;i++) {
        aios_control_stats s;OK(aios_control_get_stats(c,&s));
        if(s.lanes==n)return;
        nap(MS);
    }
    aios_fms_status w;aios_control_stats s;OK(aios_fms_get_status(f,&w));OK(aios_control_get_stats(c,&s));
    fprintf(stderr,"the ceiling is %u and never became %u: reason %d, pressure %d, %llu samples, %llu pending, %llu failures\n",
        s.lanes,n,(int)w.reason,(int)w.pressure,(unsigned long long)s.samples,(unsigned long long)s.pending,(unsigned long long)s.failures);
    exit(3);
}
static void cpu(const char *name) {
    nap(700*MS);
    uint64_t c0=atomic_load(&service_cpu),t0=mono();nap(3000*MS);
    metric(name,"cpu_ppm",(double)(atomic_load(&service_cpu)-c0)*1e6/(double)(mono()-t0));
}
int main(int argc,char **argv) {
    if(argc!=3)return 2;
    uint64_t interval=strtoull(argv[1],NULL,10)*MS;int rounds=atoi(argv[2]);
    MUST(interval && rounds>=0 && rounds<=ROUNDS_MAX);
    shared=mmap(NULL,sizeof(*shared),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);MUST(shared!=MAP_FAILED);
    pid_t me=getpid(),child=fork();MUST(child>=0);if(!child)holder(me);
    int fd=open("/proc/meminfo",O_RDONLY);MUST(fd>=0);
    uint64_t have=available_now(fd);
    if(have<4*BALLAST){printf("NOT_RUN available=%llu\n",(unsigned long long)have);kill(child,SIGKILL);return 0;}
    warning=rounds?have-BALLAST/2:have/4;
    OK(aios_host_platform(&platform));OK(aios_posix_threads(&ops));OK(aios_posix_memory(&pages));
    OK(aios_host_sampler_create(&platform,&(aios_host_config){.validity_ns=4*interval+1000*MS,.min_window_ns=90*MS},&sampler));
    OK(aios_authority_create_lanes(&platform,LANES,&a));OK(aios_registry_create(&platform,CONTEXTS,&r));OK(aios_registry_bind(r,a));
    OK(aios_ledger_create(&platform,64,256*MIB,&l));OK(aios_ledger_bind(l,a));
    OK(aios_memory_create(&pages,&(aios_memory_config){64*MIB,64,0},a,&m));
    aios_fms_config fc;memset(&fc,0,sizeof(fc));
    fc.governor=(aios_governor_config){.memory_cap_bytes=256*MIB,.host_reserve_bytes=64*MIB,.state_bytes_per_drone=4096,
        .scratch_bytes_per_lane=65536,.max_drones=CONTEXTS,.max_lanes=LANES,.recovery_samples=3,.cores_per_lane=0.05,.max_batch=1};
    fc.max_sample_age_ns=4*interval+1000*MS;fc.warning_available_bytes=warning;fc.critical_available_bytes=0;
    OK(aios_fms_create(&fc,a,&f));
    aios_pool_config pc={.workers=LANES,.queue_capacity=CONTEXTS,.scratch_bytes=65536};
    OK(aios_pool_create(&ops,&pc,a,&p));
    OK(aios_control_create(&ops,&(aios_control_config){.interval_ns=interval,.sample=source,.source=sampler},f,&c));
#ifdef PACED
    OK(aios_host_sampler_watch(sampler,&(aios_host_watch){{warning,64*MIB,0,0},5*MS,0}));
    aios_control_pace pace={.idle_interval_ns=2*interval,.look=aios_host_look,.source=sampler};
    OK(aios_control_set_pace(c,&pace));
#endif
    aios_drone d[CONTEXTS];
    for(int i=0;i<CONTEXTS;i++)while(aios_context_admit(a,&(aios_context_config){0},&d[i])!=AIOS_OK)nap(MS);
    await_lanes(LANES);
    cpu("service_idle");
    for(int i=0;i<CONTEXTS;i++) {
        aios_task t={.context=d[i],.run=work,.width=1};aios_task_id id;OK(aios_pool_submit(p,&t,&id));
    }
    cpu("service_loaded");
    pthread_t eye;MUST(!pthread_create(&eye,NULL,observer,NULL));
    static uint64_t observe[ROUNDS_MAX],decide[ROUNDS_MAX],all[ROUNDS_MAX],drain[ROUNDS_MAX],reclaim[ROUNDS_MAX],
        recover[ROUNDS_MAX],take[ROUNDS_MAX];
    uint64_t seed=88172645463325252u;
    int again=0;
    for(int i=0;i<rounds;i++) {
        /* What is available drifts: a virtual machine that reports free pages to its host gets
           freed memory back over many seconds. So wait for most of it, and take what is needed now. */
        WAIT(available_now(fd)>warning+BALLAST/4);
        await_lanes(LANES);nap(bench_draw(&seed)%(interval/MS+1)*MS+50*MS);
        aios_control_stats s0,s1;OK(aios_control_get_stats(c,&s0));
        atomic_store(&short_at,0);atomic_store(&well_at,0);atomic_store(&low_at,0);atomic_store(&high_at,0);atomic_store(&first_short,0);
        uint64_t now=available_now(fd),size=now>warning?now-warning+BALLAST/2:BALLAST/2;
        MUST(size<=3*BALLAST);
        uint64_t t0=mono();
        atomic_store(&shared->want,size);
        while((!atomic_load(&low_at) || !atomic_load(&short_at)) && mono()-t0<3000*MS)nap(MS/4);
        if(!atomic_load(&low_at) || !atomic_load(&short_at)) {
            /* No shortage came of it, because memory came back at the same time. Once more. */
            uint64_t have_now=available_now(fd);MUST(have_now>=warning && ++again<=rounds);
            atomic_store(&shared->want,0);WAIT(!atomic_load(&shared->held));i--;continue;
        }
        take[i]=atomic_load(&short_at)-t0;
        WAIT(aios_control_get_stats(c,&s1)==AIOS_OK && s1.reclaiming.count!=s0.reclaiming.count);
        uint64_t seen=atomic_load(&short_at),sampled=atomic_load(&first_short),low=atomic_load(&low_at);
        observe[i]=sampled>seen?sampled-seen:0;decide[i]=s1.reaction.last_ns;all[i]=low>seen?low-seen:0;
        drain[i]=s1.draining.last_ns;reclaim[i]=s1.reclaiming.last_ns;
        WAIT(atomic_load(&shared->held)==size);
        nap(100*MS);
        atomic_store(&shared->want,0);
        WAIT(atomic_load(&high_at) && atomic_load(&well_at));
        recover[i]=atomic_load(&high_at)-atomic_load(&well_at);
    }
    uint32_t n=(uint32_t)rounds;
    if(n) {
    distribution("disturbance",take,n);
    distribution("observation",observe,n);distribution("decision_and_publication",decide,n);
    distribution("contraction",all,n);distribution("drain",drain,n);distribution("reclamation",reclaim,n);
    distribution("recovery",recover,n);
    }
    atomic_store(&stop,1);MUST(!pthread_join(eye,NULL));
    aios_control_stats k;OK(aios_control_get_stats(c,&k));
    metric("rounds","again",(double)again);
    metric("sampling","last_ns",(double)k.sampling.last_ns);metric("sampling","max_ns",(double)k.sampling.max_ns);
#ifdef PACED
    aios_control_pace_stats q;OK(aios_control_get_pace_stats(c,&q));
    metric("looking","count",(double)q.looks);metric("looking","last_ns",(double)q.looking.last_ns);metric("looking","max_ns",(double)q.looking.max_ns);
#endif
    OK(aios_pool_wait_idle(p,AIOS_WAIT_FOREVER));
    OK(aios_control_destroy(c));OK(aios_pool_close(p,AIOS_POOL_DRAIN));OK(aios_pool_destroy(p));
    for(int i=0;i<CONTEXTS;i++)OK(aios_context_retire(a,d[i]));
    OK(aios_fms_destroy(f));OK(aios_host_sampler_destroy(sampler));OK(aios_memory_destroy(m));OK(aios_ledger_destroy(l));
    OK(aios_registry_destroy(r));OK(aios_authority_close(a));OK(aios_authority_destroy(a));
    kill(child,SIGKILL);return 0;
}
