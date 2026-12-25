/* Contexts against lanes: what a logical context costs, and whether every one of
 * them gets its share.
 *
 * Each cell is a process of its own. Every context keeps one task outstanding: as
 * soon as one is done, the next is submitted from its done callback, so all of
 * them always want to run. The callback works on 4 KiB of the context's private
 * memory for about half a microsecond per pass; it stands for any application.
 *
 *   scale [ms per cell] [cells|greedy|stop] [passes]       default 150 cells 6 */
#include "bench.h"
#include <dirent.h>
#include <math.h>
#include <stdatomic.h>
#include <sys/wait.h>
#include <unistd.h>

#define STATE 4096
#define SCRATCH 16384
#define SHARED (256*1024)
#define BUCKETS 1024                        /* 16 per power of two */

typedef struct {
    bench *b;aios_reference shared;uint64_t *state;uint64_t submitted;
    uint64_t runs,longest;uint32_t burn;char pad[8];
} context;
typedef struct {_Alignas(64) uint64_t wait[BUCKETS],busy;} lane;
static context all[1024];
static lane lanes[8];
static atomic_int stop;
static uint32_t passes=6;

static unsigned bucket(uint64_t v) {
    if(v<16)return (unsigned)v;
    unsigned top=63u-(unsigned)__builtin_clzll(v);
    return (top-3)*16+(unsigned)(v>>(top-4)&15);
}
static uint64_t of_bucket(unsigned b){return b<16?b:(UINT64_C(16)+b%16)<<(b/16-1);}
static int run(void *user,aios_lane_view *l) {
    context *c=user;
    uint64_t start=ns(),wait=start-c->submitted,x=0;
    lanes[l->lane].wait[bucket(wait)]++;
    if(wait>c->longest)c->longest=wait;
    for(uint32_t k=0;k<c->burn;k++)
        for(size_t i=0;i<STATE/8;i++)x+=c->state[i]^=x+k;
    ((volatile uint64_t*)l->scratch)[0]=x;
    c->runs++;l->operations=1;
    lanes[l->lane].busy+=ns()-start;
    return AIOS_TASK_DONE;
}
static void again(void *user,aios_task_id,aios_task_outcome,int);
static void submit(context *c) {
    aios_task t={c->b->context[c-all],run,again,c,1,0};aios_task_id id;
    c->submitted=ns();
    OK(aios_pool_submit(c->b->pool,&t,&id));
}
static void again(void *user,aios_task_id id,aios_task_outcome how,int code) {
    (void)id;MUST(how==AIOS_TASK_COMPLETED && code==0);
    if(!atomic_load_explicit(&stop,memory_order_relaxed))submit(user);
}
typedef struct {uint64_t pss,rss,private_dirty;} footprint;
static footprint measure(void) {
    footprint f={0,0,0};char line[256];uint64_t v;
    FILE *s=fopen("/proc/self/smaps_rollup","r");MUST(s);
    while(fgets(line,sizeof(line),s)) {
        if(sscanf(line,"Pss: %"SCNu64,&v)==1)f.pss=v*1024;
        if(sscanf(line,"Rss: %"SCNu64,&v)==1)f.rss=v*1024;
        if(sscanf(line,"Private_Dirty: %"SCNu64,&v)==1)f.private_dirty=v*1024;
    }
    fclose(s);return f;
}
static uint32_t threads(void) {
    uint32_t n=0;DIR *d=opendir("/proc/self/task");MUST(d);
    for(struct dirent *e;(e=readdir(d))!=NULL;)n+=e->d_name[0]!='.';
    closedir(d);return n;
}
static uint64_t all_runs(uint32_t n) {
    uint64_t sum=0;
    for(uint32_t i=0;i<n;i++)sum+=((volatile context*)&all[i])->runs;
    return sum;
}
static void waited(uint32_t width,uint64_t *out) {
    for(unsigned i=0;i<BUCKETS;i++) {
        out[i]=0;
        for(uint32_t k=0;k<width;k++)out[i]+=((volatile lane*)&lanes[k])->wait[i];
    }
}
typedef struct {
    uint64_t runtime,idle,active,metadata,rss,pss;     /* bytes */
    double rate,share,least,use,cpu;
    uint64_t p50,p95,p99,most;
    uint32_t threads;uint64_t refused,first,others;
} result;
static uint64_t ledger(bench *b,unsigned cls){aios_ledger_class c;OK(aios_ledger_get_class(b->ledger,cls,&c));return c.committed;}

/* greedy: context 0 does as much per run as `greedy` others. */
static result cell(uint32_t n,uint32_t width,uint64_t time,uint32_t greedy) {
    result r;memset(&r,0,sizeof(r));
    memset(all,1,sizeof(all));memset(all,0,sizeof(all));memset(lanes,1,sizeof(lanes));memset(lanes,0,sizeof(lanes));
    (void)measure();
    footprint base=measure();
    static bench b;
    bench_open(&b,&(bench_config){.lanes=width,.contexts=n,.workers=width,.queue=n+width+8,.blocks=n+width+16,
        .resources=4,.references=n+4,.arena=(uint64_t)n*STATE+width*SCRATCH+SHARED+MIB,.private_bytes=STATE,.scratch=SCRATCH});
    r.runtime=measure().pss-base.pss;r.metadata=ledger(&b,AIOS_MEMORY_RUNTIME_METADATA);
    bench_admit(&b,n);
    bench_lanes(&b,width);
    r.idle=measure().pss-base.pss;
    /* One resource for all of them. */
    aios_resource_spec spec={1,SHARED,0,{0,0,0},0,AIOS_RIGHT_READ};
    aios_resource common;void *w;
    OK(aios_resource_create(b.directory,&spec,&common,&w));memset(w,1,SHARED);OK(aios_resource_seal(b.directory,NULL,common,NULL));
    for(uint32_t i=0;i<n;i++) {
        context *c=&all[i];aios_block block;void *p;
        OK(aios_memory_allocate(b.memory,b.context[i],STATE,64,&block,&p));
        OK(aios_resource_acquire(b.directory,common,&b.context[i],AIOS_RIGHT_READ,&c->shared));
        c->b=&b;c->state=p;c->burn=passes*(greedy && !i?greedy:1);
        memset(p,(int)i,STATE);
    }
    MUST(ledger(&b,AIOS_MEMORY_SHARED_IMMUTABLE)==SHARED && ledger(&b,AIOS_MEMORY_PRIVATE_CONTEXT)==(uint64_t)n*STATE);
    for(uint32_t i=0;i<n;i++)submit(&all[i]);
    pause_ns(time/8);
    uint64_t before[1024];uint32_t open=width<n?width:n;
    /* From here on it counts, until the counters are read again; what comes after
       that (no lanes for a while) is not part of the waits. */
    static uint64_t waits[BUCKETS];waited(width,waits);
    for(uint32_t i=0;i<n;i++)before[i]=((volatile context*)&all[i])->runs;
    uint64_t busy=0,t=ns(),cpu=cpu_ns();
    for(uint32_t i=0;i<width;i++)busy-=((volatile lane*)&lanes[i])->busy;
    /* Long enough for 20 rounds, or the shares would only show where it stopped. */
    uint64_t sofar=all_runs(n);
    do pause_ns(time);while(all_runs(n)-sofar<20u*n && ns()-t<UINT64_C(2000000000));
    r.threads=threads()-1;
    for(uint32_t i=0;i<width;i++)busy+=((volatile lane*)&lanes[i])->busy;
    uint64_t took=ns()-t;cpu=cpu_ns()-cpu;
    static uint64_t at_end[BUCKETS];waited(width,at_end);
    double sum=0,squares=0,least=1e300;
    for(uint32_t i=0;i<n;i++) {
        double x=(double)(((volatile context*)&all[i])->runs-before[i]);
        sum+=x;squares+=x*x;if(x<least)least=x;
        if(!i)r.first=(uint64_t)x;
    }
    footprint now=measure();
    r.active=now.pss-base.pss;r.pss=now.pss;r.rss=now.rss;
    for(uint32_t i=0;i<n;i++){uint64_t x=((volatile context*)&all[i])->longest;if(x>r.most)r.most=x;}
    /* No capacity: nothing runs, nothing is lost, and it goes on afterwards. */
    bench_lanes(&b,0);
    uint32_t executing=1;
    while(executing){pause_ns(20000);OK(aios_authority_snapshot(b.authority,NULL,NULL,&executing));}
    /* Counted by the callbacks themselves: without a ticket none is running, and
       the pool books a run only after it has given the ticket back. */
    uint64_t still=all_runs(n);
    pause_ns(2000000);
    MUST(all_runs(n)==still);
    while(bench_stats(&b).unfinished!=n || bench_stats(&b).running)pause_ns(20000);
    bench_lanes(&b,width);
    pause_ns(2000000);
    atomic_store(&stop,1);
    OK(aios_pool_wait_idle(b.pool,UINT64_C(30000000000)));
    aios_pool_stats s=bench_stats(&b);
    MUST(s.accepted==s.completed && !s.failed && !s.cancelled && !s.refused && !s.unfinished);
    r.refused=s.claims_refused;
    uint64_t total=0,at=0,runs=0,every=0;
    for(uint32_t k=0;k<width;k++)for(unsigned i=0;i<BUCKETS;i++)every+=lanes[k].wait[i];
    for(unsigned i=0;i<BUCKETS;i++){waits[i]=at_end[i]-waits[i];total+=waits[i];}
    for(unsigned i=0;i<BUCKETS;i++) {
        at+=waits[i];
        if(!r.p50 && at*2>=total)r.p50=of_bucket(i);
        if(!r.p95 && at*100>=total*95)r.p95=of_bucket(i);
        if(!r.p99 && at*100>=total*99)r.p99=of_bucket(i);
    }
    for(uint32_t i=0;i<n;i++){runs+=all[i].runs;}
    MUST(runs==every && every==s.completed && runs>still);
    r.rate=sum*1e9/(double)took;r.share=sum*sum/(n*squares);r.least=least*n/sum;
    r.others=n>1?(uint64_t)((sum-(double)r.first)/(n-1)):0;
    r.use=(double)busy/((double)took*open);r.cpu=(double)cpu/(double)took;
    aios_resource_retire(b.directory,NULL,common);
    bench_close(&b);
    /* A joined thread may be counted for a moment longer. */
    for(int i=0;i<1000 && threads()!=1;i++)nanosleep(&(struct timespec){0,1000000},NULL);
    MUST(threads()==1);
    return r;
}
static result apart(uint32_t n,uint32_t width,uint64_t time,uint32_t greedy) {
    int p[2];result r;fflush(stdout);
    MUST(pipe(p)==0);pid_t child=fork();MUST(child>=0);
    if(!child) {
        r=cell(n,width,time,greedy);
        MUST(write(p[1],&r,sizeof(r))==(ssize_t)sizeof(r));
        exit(0);
    }
    close(p[1]);int status=1;
    MUST(read(p[0],&r,sizeof(r))==(ssize_t)sizeof(r));close(p[0]);
    MUST(waitpid(child,&status,0)==child && status==0);
    return r;
}
int main(int argc,char **argv) {
    uint64_t time=(uint64_t)(argc>1?atoi(argv[1]):150)*1000000u;
    const char *what=argc>2?argv[2]:"cells";
    if(argc>3)passes=(uint32_t)atoi(argv[3]);
    static const uint32_t contexts[]={1,8,32,128,256,512,1024},width[]={1,2,4,8};
    MUST(time>=20000000u && passes && passes<100000);
    if(!strcmp(what,"stop")) {
        /* Capacity withdrawn from 512 contexts on 8 lanes, again and again. */
        for(int i=0;i<40;i++)(void)apart(512,8,time,0);
        puts("40 withdrawals: nothing ran without capacity, nothing was lost");
        return 0;
    }
    if(!strcmp(what,"greedy")) {
        puts("| Contexts | Lanes | Work of context 0 | Its runs | Runs of each other | wait p50 us | p99 us | max us |\n|--|--|--|--|--|--|--|--|");
        static const uint32_t factor[]={1,16,256,1024};
        for(int i=0;i<4;i++) {
            result r=apart(256,4,time,factor[i]);
            printf("| 256 | 4 | x%u | %"PRIu64" | %"PRIu64" | %.0f | %.0f | %.0f |\n",factor[i],r.first,r.others,
                (double)r.p50/1e3,(double)r.p99/1e3,(double)r.most/1e3);
        }
        return 0;
    }
    puts("| Contexts | Lanes | Threads | Runs/s | Lane use | Fairness | Least share | wait p50 us | p95 | p99 | max | Lane refusals | Metadata KiB | Runtime KiB | + idle KiB | + active KiB | PSS KiB | RSS KiB |\n"
         "|--|--|--|--|--|--|--|--|--|--|--|--|--|--|--|--|--|--|");
    for(int i=0;i<7;i++)for(int k=0;k<4;k++) {
        uint32_t n=contexts[i];
        result r=apart(n,width[k],time,0);
        printf("| %u | %u | %u | %.0f | %.2f | %.4f | %.3f | %.1f | %.1f | %.1f | %.1f | %"PRIu64" | %.0f | %.0f | %.0f | %.0f | %.0f | %.0f |\n",
            n,width[k],r.threads,r.rate,r.use,r.share,r.least,(double)r.p50/1e3,(double)r.p95/1e3,(double)r.p99/1e3,(double)r.most/1e3,
            r.refused,(double)r.metadata/1024,(double)r.runtime/1024,(double)(r.idle-r.runtime)/1024,(double)(r.active-r.idle)/1024,
            (double)r.pss/1024,(double)r.rss/1024);
        fflush(stdout);
    }
    return 0;
}
