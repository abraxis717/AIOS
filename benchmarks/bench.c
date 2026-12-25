/* The workloads that baseline and candidate are compared by. One process measures
 * one workload and prints "M name value" lines; benchmarks/compare.py runs them.
 *
 * p50, p95, p99 and max include two clock reads. cost_ns is taken over a whole
 * loop without them. cpu_ns is the processor time of the process per operation. */
#include "bench.h"
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <sys/resource.h>

#define N 50000
static uint64_t v[N],w[N];
static bench b;
#define TIME(at,call) do {uint64_t t_=ns();call;(at)=ns()-t_;} while(0)
static void cost(const char *name,uint64_t n,uint64_t wall,uint64_t cpu) {
    metric(name,"cost_ns",(double)wall/(double)n);metric(name,"cpu_ns",(double)cpu/(double)n);
}
#define LOOP(name,n,body) do { \
    uint64_t c0_=cpu_ns(),t0_=ns(); \
    for(uint64_t i=0;i<(n);i++){body;} \
    uint64_t t1_=ns();cost(name,n,t1_-t0_,cpu_ns()-c0_); \
} while(0)

/* --- several threads doing the same --------------------------------------- */
#define THREADS_MAX 16
typedef struct {int index;uint64_t n,*sample;size_t samples;} job;
static pthread_barrier_t gate;
static void together(const char *name,int threads,uint64_t n,void *(*run)(void *)) {
    pthread_t id[THREADS_MAX];job j[THREADS_MAX];
    size_t each=N/(size_t)threads;
    MUST(pthread_barrier_init(&gate,NULL,(unsigned)threads+1)==0);
    for(int i=0;i<threads;i++) {
        j[i]=(job){i,n,v+(size_t)i*each,each};
        MUST(pthread_create(&id[i],NULL,run,&j[i])==0);
    }
    (void)pthread_barrier_wait(&gate);
    uint64_t c=cpu_ns(),t=ns();
    for(int i=0;i<threads;i++)MUST(pthread_join(id[i],NULL)==0);
    t=ns()-t;c=cpu_ns()-c;
    uint64_t all=n*(uint64_t)threads;
    cost(name,all,t,c);
    metric(name,"mops",(double)all*1000.0/(double)t);
    distribution(name,v,each*(size_t)threads);
}
/* Every n/samples-th operation is timed. */
#define EACH(j,call) do { \
    uint64_t every=(j)->n/(j)->samples;size_t s_=0; \
    (void)pthread_barrier_wait(&gate); \
    for(uint64_t i=0;i<(j)->n;i++) { \
        if(i%every==0 && s_<(j)->samples){uint64_t t_=ns();{call;}(j)->sample[s_++]=ns()-t_;} \
        else {call;} \
    } \
} while(0)

/* --- authorization --------------------------------------------------------- */
static void pair(void) {
    aios_ticket k;
    int rc;
    while((rc=aios_authority_acquire(b.authority,ns(),1,&k))==AIOS_STALE);
    OK(rc);OK(aios_authority_retire(b.authority,&k,1));
}
static void authorize(void) {
    bench_open(&b,&(bench_config){.lanes=8,.contexts=8});
    bench_admit(&b,8);bench_lanes(&b,8);
    aios_ticket k;
    for(int r=0;r<2;r++)for(int i=0;i<N;i++) {
        uint64_t now=ns();
        TIME(v[i],OK(aios_authority_acquire(b.authority,now,1,&k)));
        TIME(w[i],OK(aios_authority_retire(b.authority,&k,1)));
    }
    distribution("authorize",v,N);distribution("retire",w,N);
    LOOP("authorize_retire",2000000,pair());
}
static void *authorize_thread(void *p){job *j=p;EACH(j,pair());return NULL;}
static void authorize_contended(int threads) {
    bench_open(&b,&(bench_config){.lanes=16,.contexts=16});
    bench_admit(&b,16);bench_lanes(&b,16);
    together("authorize_contended",threads,1000000,authorize_thread);
}

/* --- memory ---------------------------------------------------------------- */
#define LIVE 1024
static void allocate(void) {
    static aios_block block[LIVE];void *p;uint64_t seed=88172645463325252u;
    bench_open(&b,&(bench_config){.lanes=1,.contexts=1,.arena=64*MIB,.blocks=4096,.private_bytes=48*MIB});
    bench_admit(&b,1);aios_drone c=b.context[0];
    aios_block one;
    for(int r=0;r<2;r++)for(int i=0;i<N;i++) {
        TIME(v[i],OK(aios_memory_allocate(b.memory,c,256,0,&one,&p)));
        TIME(w[i],OK(aios_memory_free(b.memory,c,one)));
    }
    distribution("allocate_256",v,N);distribution("free_256",w,N);
    LOOP("allocate_free_256",1000000,OK(aios_memory_allocate(b.memory,c,256,0,&one,&p));OK(aios_memory_free(b.memory,c,one)));
#define SIZE (64+bench_draw(&seed)%8192)
    for(int i=0;i<LIVE;i++)OK(aios_memory_allocate(b.memory,c,SIZE,0,&block[i],&p));
    for(int r=0;r<2;r++)for(int i=0;i<N;i++) {
        uint64_t k=bench_draw(&seed)%LIVE;size_t size=SIZE;
        TIME(w[i],OK(aios_memory_free(b.memory,c,block[k])));
        TIME(v[i],OK(aios_memory_allocate(b.memory,c,size,0,&block[k],&p)));
    }
    distribution("allocate_mixed",v,N);distribution("free_mixed",w,N);
    LOOP("allocate_free_mixed",500000,uint64_t k=bench_draw(&seed)%LIVE;OK(aios_memory_free(b.memory,c,block[k]));
         OK(aios_memory_allocate(b.memory,c,SIZE,0,&block[k],&p)));
    /* Small objects of many sizes, the usual state of an application. */
    for(int i=0;i<LIVE;i++)OK(aios_memory_free(b.memory,c,block[i]));
#define SMALL (16+bench_draw(&seed)%1008)
    for(int i=0;i<LIVE;i++)OK(aios_memory_allocate(b.memory,c,SMALL,0,&block[i],&p));
    for(int r=0;r<2;r++)for(int i=0;i<N;i++) {
        uint64_t k=bench_draw(&seed)%LIVE;size_t size=SMALL;
        TIME(w[i],OK(aios_memory_free(b.memory,c,block[k])));
        TIME(v[i],OK(aios_memory_allocate(b.memory,c,size,0,&block[k],&p)));
    }
    distribution("allocate_small",v,N);distribution("free_small",w,N);
    for(int i=0;i<LIVE;i++)OK(aios_memory_free(b.memory,c,block[i]));
}
static void *allocate_thread(void *q) {
    job *j=q;enum {OWN=256};
    aios_block block[OWN];void *p;uint64_t seed=88172645463325252u+(uint64_t)j->index*977;
    aios_drone c=b.context[j->index];
    for(int i=0;i<OWN;i++)OK(aios_memory_allocate(b.memory,c,SMALL,0,&block[i],&p));
    EACH(j,uint64_t k=bench_draw(&seed)%OWN;OK(aios_memory_free(b.memory,c,block[k]));
         OK(aios_memory_allocate(b.memory,c,SMALL,0,&block[k],&p)));
    for(int i=0;i<OWN;i++)OK(aios_memory_free(b.memory,c,block[i]));
    return NULL;
}
static void allocate_contended(int threads) {
    bench_open(&b,&(bench_config){.lanes=1,.contexts=16,.arena=64*MIB,.blocks=8192,.private_bytes=2*MIB});
    bench_admit(&b,16);
    together("allocate_contended",threads,500000,allocate_thread);
}

/* --- execution ------------------------------------------------------------- */
static uint64_t started[N],ended[N];
static uint64_t work_ns;
typedef struct {uint32_t index;} arg;
static arg args[N];
static int stamp(void *user,aios_lane_view *lane) {
    const arg *x=user;
    uint64_t t=started[x->index]=ns();
    lane->operations=1;
    if(work_ns)while(ns()-t<work_ns);
    ended[x->index]=ns();
    return AIOS_TASK_DONE;
}
static int nothing(void *user,aios_lane_view *lane){(void)user;lane->operations=1;return AIOS_TASK_DONE;}
static aios_task task(uint32_t i,aios_task_run run) {
    args[i%N].index=i%N;
    return (aios_task){b.context[i%b.admitted],run,NULL,&args[i%N],1,0};
}
static void execute_open(uint32_t lanes,uint32_t queue,uint32_t async) {
    bench_open(&b,&(bench_config){.lanes=lanes,.contexts=64,.workers=lanes,.queue=queue,.async=async,
        .arena=16*MIB,.blocks=256,.private_bytes=4096,.scratch=4096});
    bench_admit(&b,64);bench_lanes(&b,lanes);
}
static void direct(void){aios_task t=task(0,nothing);int code;OK(aios_pool_execute(b.pool,&t,&code));}
static void sync_dispatch(void) {
    execute_open(2,64,0);
    for(int r=0;r<2;r++)for(int i=0;i<N;i++)TIME(v[i],direct());
    distribution("sync_dispatch",v,N);
    LOOP("sync_dispatch",1000000,direct());
}
static void *direct_thread(void *p) {
    job *j=p;aios_task t=task((uint32_t)j->index,nothing);int code;
    EACH(j,OK(aios_pool_execute(b.pool,&t,&code)));
    return NULL;
}
static void sync_contended(int threads){execute_open(16,64,0);together("sync_contended",threads,300000,direct_thread);}
static void submit(void) {
    execute_open(1,N,0);
    aios_task_id id[AIOS_POOL_GROUP];
    for(int r=0;r<3;r++) {
        bench_lanes(&b,0);
        for(uint32_t i=0;i<N;i++){aios_task t=task(i,stamp);TIME(v[i],OK(aios_pool_submit(b.pool,&t,id)));}
        bench_lanes(&b,1);bench_settle(&b);
        for(int i=1;i<N;i++)w[i-1]=started[i]-ended[i-1];
    }
    /* End of one callback to the start of the next, on one lane. */
    distribution("submit",v,N);distribution("dispatch_queued",w,N-1);
    for(int r=0;r<2;r++) {
        bench_lanes(&b,0);
        for(uint32_t i=0;i+AIOS_POOL_GROUP<=N;i+=AIOS_POOL_GROUP) {
            aios_task t[AIOS_POOL_GROUP];
            for(uint32_t k=0;k<AIOS_POOL_GROUP;k++)t[k]=task(i+k,nothing);
            TIME(v[i/AIOS_POOL_GROUP],OK(aios_pool_submit_group(b.pool,t,AIOS_POOL_GROUP,id)));
        }
        bench_lanes(&b,1);bench_settle(&b);
    }
    distribution("submit_group_64",v,N/AIOS_POOL_GROUP);
}
/* A full queue worked off by several lanes: what the runtime adds to callbacks of
   a given length. */
static void throughput(uint32_t lanes,uint64_t length,const char *name) {
    execute_open(lanes,N,0);work_ns=length;
    uint64_t best=UINT64_MAX,best_cpu=0,sum=0;
    enum {ROUNDS=5};
    for(int r=0;r<ROUNDS;r++) {
        bench_lanes(&b,0);
        aios_task_id id;
        for(uint32_t i=0;i<N;i++){aios_task t=task(i,length?stamp:nothing);OK(aios_pool_submit(b.pool,&t,&id));}
        uint64_t c=cpu_ns(),t=ns();
        bench_lanes(&b,lanes);
        OK(aios_pool_wait_idle(b.pool,AIOS_WAIT_FOREVER));
        t=ns()-t;c=cpu_ns()-c;sum+=t;
        if(t<best){best=t;best_cpu=c;}
    }
    cost(name,N,best,best_cpu);
    metric(name,"mtasks",(double)N*1000.0/(double)best);
    metric(name,"mean_ns",(double)sum/ROUNDS/N);
}
/* A producer and the workers at the same time. */
static void stream(uint32_t lanes,uint64_t spin,uint64_t length,const char *name) {
    execute_open(lanes,1024,0);OK(aios_pool_set_spin(b.pool,spin));work_ns=length;
    aios_task_id id;
    const uint32_t TASKS=length?100000:400000;
    uint64_t c=cpu_ns(),t=ns();
    for(uint32_t i=0;i<TASKS;) {
        aios_task k=task(i,length?stamp:nothing);
        int rc=aios_pool_submit(b.pool,&k,&id);
        if(rc==AIOS_BUSY){sched_yield();continue;}
        OK(rc);i++;
    }
    OK(aios_pool_wait_idle(b.pool,AIOS_WAIT_FOREVER));
    t=ns()-t;c=cpu_ns()-c;
    cost(name,TASKS,t,c);metric(name,"mtasks",TASKS*1000.0/(double)t);
}
/* A worker woken by a submission, the gap before it being gap nanoseconds. */
static void wake(uint32_t lanes,uint64_t gap,uint64_t spin,const char *name) {
    enum {ROUNDS=4000};
    execute_open(lanes,64,0);OK(aios_pool_set_spin(b.pool,spin));
    uint64_t c=cpu_ns(),t=ns();
    for(uint32_t i=0;i<ROUNDS;i++) {
        aios_task_id id;aios_task k=task(i,stamp);
        uint64_t t0=ns();
        OK(aios_pool_submit(b.pool,&k,&id));
        w[i]=ns()-t0;
        OK(aios_pool_wait(b.pool,id,AIOS_WAIT_FOREVER));
        v[i]=started[i]-t0;
        for(uint64_t from=ns();ns()-from<gap;)if(gap>20000)pause_ns(gap-10000);
    }
    t=ns()-t;c=cpu_ns()-c;
    distribution(name,v,ROUNDS);
    char call[64];snprintf(call,sizeof(call),"%s_call",name);distribution(call,w,ROUNDS);
    metric(name,"cpu_permille",(double)c*1000.0/(double)t);
}
/* As many tasks as lanes, 100 us each, for workers that are all asleep: when has
   the last one started, and when are all done? */
static int stamp_and_work(void *user,aios_lane_view *view) {
    int rc=stamp(user,view);
    for(uint64_t from=ns();ns()-from<100000;){}
    return rc;
}
static void ramp(uint32_t lanes) {
    enum {ROUNDS=1500};
    execute_open(lanes,64,0);
    for(uint32_t r=0;r<ROUNDS;r++) {
        aios_task_id id;uint64_t t0=ns(),last=0;
        for(uint32_t i=0;i<lanes;i++){aios_task k=task(i,stamp_and_work);OK(aios_pool_submit(b.pool,&k,&id));}
        OK(aios_pool_wait_idle(b.pool,AIOS_WAIT_FOREVER));
        w[r]=ns()-t0;
        for(uint32_t i=0;i<lanes;i++)if(started[i]>last)last=started[i];
        v[r]=last-t0;
        pause_ns(100000);
    }
    distribution("ramp_started",v,ROUNDS);distribution("ramp_done",w,ROUNDS);
}
static void idle(void) {
    execute_open(4,64,0);
    bench_lanes(&b,0);
    aios_task_id id;
    for(uint32_t i=0;i<16;i++){aios_task t=task(i,nothing);OK(aios_pool_submit(b.pool,&t,&id));}
    uint64_t c=cpu_ns(),t=ns();
    pause_ns(500000000);
    metric("idle_zero","cpu_permille",(double)(cpu_ns()-c)*1000.0/(double)(ns()-t));
    bench_lanes(&b,4);bench_settle(&b);
    c=cpu_ns();t=ns();
    pause_ns(500000000);
    metric("idle_open","cpu_permille",(double)(cpu_ns()-c)*1000.0/(double)(ns()-t));
}

/* --- completions ------------------------------------------------------------ */
static aios_request_spec request(uint32_t i) {
    aios_request_spec q;memset(&q,0,sizeof(q));
    q.context=b.context[i%b.admitted];q.run=nothing;q.width=1;
    return q;
}
static void completions(void) {
    enum {BATCH=1024,ROUNDS=N/BATCH};
    execute_open(1,BATCH,BATCH);
    aios_request id;aios_completion done;uint32_t got;
    size_t n=0;
    for(int r=0;r<ROUNDS;r++) {
        bench_lanes(&b,0);
        for(uint32_t i=0;i<BATCH;i++){aios_request_spec q=request(i);TIME(v[n+i],OK(aios_async_submit(b.async,&q,&id)));}
        bench_lanes(&b,1);
        aios_async_stats s;
        do {pause_ns(20000);OK(aios_async_get_stats(b.async,&s));} while(s.ready<BATCH);
        for(uint32_t i=0;i<BATCH;i++)TIME(w[n+i],OK(aios_async_take(b.async,&done,1,0,&got)));
        n+=BATCH;
    }
    distribution("async_submit",v,n);distribution("async_take",w,n);
    /* Request and answer, the consumer waiting. */
    enum {TRIPS=4000};
    for(uint32_t i=0;i<TRIPS;i++) {
        aios_request_spec q=request(i);
        TIME(v[i],OK(aios_async_submit(b.async,&q,&id));OK(aios_async_take(b.async,&done,1,AIOS_WAIT_FOREVER,&got)));
    }
    distribution("async_round_trip",v,TRIPS);
}

/* --- communication ---------------------------------------------------------- */
static void communicate(void) {
    bench_open(&b,&(bench_config){.lanes=1,.contexts=8,.arena=16*MIB,.blocks=1024,.private_bytes=4096,
        .resources=64,.references=1024,.ports=16});
    bench_admit(&b,8);
    aios_port port;aios_channel_config cc;memset(&cc,0,sizeof(cc));
    cc.owner=b.context[0];cc.capacity=64;cc.message_bytes=64;
    OK(aios_channel_create(b.exchange,&cc,&port));
    char data[64]={1};aios_message_spec m;memset(&m,0,sizeof(m));m.data=data;m.bytes=sizeof(data);
    aios_message got;uint64_t sequence;
    for(int r=0;r<2;r++)for(int i=0;i<N;i++) {
        TIME(v[i],OK(aios_channel_send(b.exchange,port,&b.context[1],&m,&sequence)));
        TIME(w[i],OK(aios_channel_receive(b.exchange,port,&b.context[0],data,sizeof(data),&got)));
    }
    distribution("send",v,N);distribution("receive",w,N);
    LOOP("send_receive",1000000,OK(aios_channel_send(b.exchange,port,&b.context[1],&m,&sequence));
         OK(aios_channel_receive(b.exchange,port,&b.context[0],data,sizeof(data),&got)));
    OK(aios_port_destroy(b.exchange,NULL,port));
    aios_publication_config pc;memset(&pc,0,sizeof(pc));
    pc.owner=b.context[0];pc.retain=2;pc.rights=AIOS_RIGHT_READ;
    OK(aios_publication_create(b.exchange,&pc,&port));
    aios_resource_spec spec;memset(&spec,0,sizeof(spec));spec.bytes=4096;spec.owner=b.context[0];
    aios_resource r;void *p;aios_reference f,mine;uint64_t version;
    OK(aios_resource_create(b.directory,&spec,&r,&p));OK(aios_resource_seal(b.directory,&b.context[0],r,&f));
    for(int k=0;k<2;k++)for(int i=0;i<N;i++) {
        OK(aios_reference_share(b.directory,&b.context[0],f,&b.context[0],AIOS_RIGHT_READ|AIOS_RIGHT_SHARE,&mine));
        TIME(v[i],OK(aios_publication_publish(b.exchange,port,&b.context[0],mine,&version)));
        TIME(w[i],OK(aios_publication_acquire(b.exchange,port,&b.context[1],0,&mine,&version)));
        OK(aios_reference_release(b.directory,&b.context[1],mine));
    }
    distribution("publish",v,N);distribution("publication_acquire",w,N);
    OK(aios_port_destroy(b.exchange,NULL,port));
    OK(aios_reference_release(b.directory,&b.context[0],f));OK(aios_resource_retire(b.directory,NULL,r));
}
static aios_port common;
static void *read_thread(void *q) {
    job *j=q;aios_reference f;uint64_t version;
    aios_drone c=b.context[1+j->index%7];
    EACH(j,OK(aios_publication_acquire(b.exchange,common,&c,0,&f,&version));
         OK(aios_reference_release(b.directory,&c,f)));
    return NULL;
}
static void publication_contended(int threads) {
    bench_open(&b,&(bench_config){.lanes=1,.contexts=8,.arena=16*MIB,.blocks=1024,.private_bytes=4096,
        .resources=64,.references=1024,.ports=16});
    bench_admit(&b,8);
    aios_publication_config pc;memset(&pc,0,sizeof(pc));
    pc.owner=b.context[0];pc.retain=1;pc.rights=AIOS_RIGHT_READ;
    OK(aios_publication_create(b.exchange,&pc,&common));
    aios_resource_spec spec;memset(&spec,0,sizeof(spec));spec.bytes=4096;spec.owner=b.context[0];
    aios_resource r;void *p;aios_reference f;uint64_t version;
    OK(aios_resource_create(b.directory,&spec,&r,&p));OK(aios_resource_seal(b.directory,&b.context[0],r,&f));
    OK(aios_publication_publish(b.exchange,common,&b.context[0],f,&version));
    together("publication_contended",threads,300000,read_thread);
    OK(aios_port_destroy(b.exchange,NULL,common));OK(aios_resource_retire(b.directory,NULL,r));
}

/* --- contexts and governance ------------------------------------------------ */
static void admission(uint32_t contexts) {
    bench_open(&b,&(bench_config){.lanes=1,.contexts=contexts,.arena=64*MIB,.blocks=4096,.private_bytes=4096});
    uint64_t t=ns();bench_admit(&b,contexts);t=ns()-t;
    metric("admission","fill_ns",(double)t/contexts);
    aios_context_config cc={4096};aios_drone d;
    OK(aios_context_retire(b.authority,b.context[contexts-1]));
    for(int i=0;i<N;i++) {
        TIME(v[i],OK(aios_context_admit(b.authority,&cc,&d)));
        TIME(w[i],OK(aios_context_retire(b.authority,d)));
    }
    b.admitted--;
    distribution("admission",v,N);distribution("retirement",w,N);
}
static atomic_int release;static atomic_uint begun;
static int hold(void *user,aios_lane_view *lane) {
    (void)user;(void)lane;
    atomic_fetch_add(&begun,1);
    while(!atomic_load(&release))sched_yield();
    return AIOS_TASK_DONE;
}
static void contraction(void) {
    enum {LANES=2,ROUNDS=1000};
    static uint64_t drain[ROUNDS],recover[ROUNDS];
    execute_open(LANES,64,0);
    for(int i=0;i<ROUNDS;i++) {
        atomic_store(&release,0);atomic_store(&begun,0);
        aios_task_id id;
        for(uint32_t q=0;q<16;q++){aios_task t=task(q,q<LANES?hold:stamp);OK(aios_pool_submit(b.pool,&t,&id));}
        while(atomic_load(&begun)<LANES)pause_ns(20000);
        uint64_t t0=ns();bench_lanes(&b,0);v[i]=ns()-t0;
        atomic_store(&release,1);
        while(bench_stats(&b).running)sched_yield();
        drain[i]=ns()-t0;
        while(bench_stats(&b).workers_parked<LANES)pause_ns(20000);
        t0=ns();bench_lanes(&b,LANES);bench_settle(&b);
        recover[i]=started[LANES]-t0;
    }
    distribution("contraction_publish",v,ROUNDS);distribution("contraction_drained",drain,ROUNDS);
    distribution("recovery_first_run",recover,ROUNDS);
}
int main(int argc,char **argv) {
    const char *k=argc>1?argv[1]:"";
    if(!strcmp(k,"authorize"))authorize();
    else if(!strcmp(k,"authorize_contended"))authorize_contended(4);
    else if(!strcmp(k,"allocate"))allocate();
    else if(!strcmp(k,"allocate_contended"))allocate_contended(4);
    else if(!strcmp(k,"sync"))sync_dispatch();
    else if(!strcmp(k,"sync_contended"))sync_contended(4);
    else if(!strcmp(k,"submit"))submit();
    else if(!strcmp(k,"throughput1"))throughput(1,0,"throughput_1");
    else if(!strcmp(k,"throughput4"))throughput(4,0,"throughput_4");
    else if(!strcmp(k,"throughput4_1us"))throughput(4,1000,"throughput_4_1us");
    else if(!strcmp(k,"throughput4_10us"))throughput(4,10000,"throughput_4_10us");
    else if(!strcmp(k,"stream"))stream(2,0,0,"stream");
    else if(!strcmp(k,"stream_spin"))stream(2,20000,0,"stream_spin");
    else if(!strcmp(k,"stream4_1us"))stream(4,20000,1000,"stream4_1us");
    else if(!strcmp(k,"stream4_3us"))stream(4,20000,3000,"stream4_3us");
    else if(!strcmp(k,"wake"))wake(1,200000,0,"wake");
    else if(!strcmp(k,"wake_spin"))wake(1,5000,50000,"wake_spin");
    else if(!strcmp(k,"wake_sparse"))wake(1,1000000,50000,"wake_sparse");
    else if(!strcmp(k,"ramp"))ramp(3);
    else if(!strcmp(k,"idle"))idle();
    else if(!strcmp(k,"completions"))completions();
    else if(!strcmp(k,"communicate"))communicate();
    else if(!strcmp(k,"publication_contended"))publication_contended(4);
    else if(!strcmp(k,"admission"))admission(1024);
    else if(!strcmp(k,"contraction"))contraction();
    else {fprintf(stderr,"unknown workload '%s'\n",k);return 2;}
    bench_close(&b);
    struct rusage u;MUST(getrusage(RUSAGE_SELF,&u)==0);
    metric(k,"switches",(double)(u.ru_nvcsw+u.ru_nivcsw));
    return 0;
}
