/* The same work with and without placement (docs/topology.md).
 *
 * Every context keeps one task outstanding, as in scale.c. Three kinds of work:
 *   tiny     the callback does next to nothing: what is measured is the runtime
 *   memory   it walks through 1 MiB of its context's own memory
 *   compute  about 20 us in registers
 * alone, and with as many busy threads of another kind beside it as there are lanes, which
 * stand for other programs. A round measures every policy once, in changing order; what
 * is printed is the median over the rounds and the span of the middle half.
 *
 *   placement [ms per cell] [rounds]       default 60 9; about a minute */
#include "bench.h"
#include "aios/topology.h"
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>

enum {TINY,MEMORY,COMPUTE,KINDS,POLICIES=5,CONTEXTS=32,MOST=64};
#define STATE MIB
static const char *const kinds[]={"tiny","memory","compute"};
static const char *const policies[]={"system","processors","cores","node","processors, 1 reserved"};
typedef struct {bench *b;aios_drone id;uint64_t *state;_Alignas(64) uint64_t runs;uint64_t sum;int kind;} context;
static context all[CONTEXTS];
static atomic_int stop,over;

static int run(void *user,aios_lane_view *v) {
    context *c=user;uint64_t x=c->sum;
    if(c->kind==MEMORY)for(size_t i=0;i<STATE/8;i+=8)x+=c->state[i]^=x;
    if(c->kind==COMPUTE)for(int i=0;i<16000;i++)x=(x^(x>>13))*UINT64_C(0x9E3779B97F4A7C15)+1;
    c->sum=x;c->runs++;v->operations=1;
    return AIOS_TASK_DONE;
}
static void submit(context *);
static void again(void *user,aios_task_id id,aios_task_outcome how,int code) {
    (void)id;MUST(how==AIOS_TASK_COMPLETED && code==0);
    if(!atomic_load_explicit(&stop,memory_order_relaxed))submit(user);
}
static void submit(context *c) {
    aios_task t={c->id,run,again,c,1,0};aios_task_id id;
    OK(aios_pool_submit(c->b->pool,&t,&id));
}
static void *busy(void *user) {
    uint64_t *n=user,x=1;
    while(!atomic_load_explicit(&over,memory_order_relaxed))
        {for(int i=0;i<16000;i++)x=(x^(x>>13))*UINT64_C(0x9E3779B97F4A7C15)+1;++*n;}
    *(volatile uint64_t*)&x=x;return NULL;
}
typedef struct {double rate,others;} result;
static result cell(const aios_topology *t,uint32_t lanes,int kind,int policy,int beside,uint64_t time) {
    static bench b;result r={0,0};
    aios_placement_config pc;aios_placement_defaults(&pc);
    pc.policy=policy==4?AIOS_PLACE_PROCESSORS:(uint32_t)policy;pc.reserved_processors=policy==4;
    aios_placement *place;
    if(aios_placement_create(t,&pc,lanes,&place)!=AIOS_OK)return r;
    /* As bench_open, but the pool's threads and the memory come through the placement. */
    bench_open(&b,&(bench_config){.lanes=lanes,.contexts=CONTEXTS,.private_bytes=STATE});
    aios_thread_ops ops;aios_memory_ops memory;
    OK(aios_placement_threads(place,&b.ops,&ops));OK(aios_posix_memory(&memory));OK(aios_placement_memory(place,&memory,&memory));
    aios_memory_config mc={CONTEXTS*(uint64_t)STATE+lanes*4096+MIB,CONTEXTS+lanes+8,0};
    OK(aios_memory_create(&memory,&mc,b.authority,&b.memory));
    aios_pool_config size={lanes,CONTEXTS+lanes+8,0,0,4096};b.c.workers=lanes;
    OK(aios_pool_create(&ops,&size,b.authority,&b.pool));bench_lock(b.pool);
    bench_admit(&b,CONTEXTS);bench_lanes(&b,lanes);
    atomic_store(&stop,0);atomic_store(&over,0);
    for(uint32_t i=0;i<CONTEXTS;i++) {
        context *c=&all[i];aios_block block;void *at;
        OK(aios_memory_allocate(b.memory,b.context[i],STATE,64,&block,&at));
        *c=(context){.b=&b,.id=b.context[i],.state=at,.kind=kind};memset(at,(int)i,STATE);
    }
    pthread_t other[MOST];static struct {_Alignas(64) uint64_t n;} count[MOST];
    for(uint32_t i=0;beside && i<lanes;i++){count[i].n=0;MUST(pthread_create(&other[i],NULL,busy,&count[i].n)==0);}
    for(uint32_t i=0;i<CONTEXTS;i++)submit(&all[i]);
    pause_ns(time/6);
    uint64_t at=ns(),first=0,last=0,o=0;
    for(uint32_t i=0;i<CONTEXTS;i++)first+=((volatile context*)&all[i])->runs;
    for(uint32_t i=0;beside && i<lanes;i++)o-=*(volatile uint64_t*)&count[i].n;
    pause_ns(time);
    for(uint32_t i=0;i<CONTEXTS;i++)last+=((volatile context*)&all[i])->runs;
    for(uint32_t i=0;beside && i<lanes;i++)o+=*(volatile uint64_t*)&count[i].n;
    const double took=(double)(ns()-at)/1e9;
    r.rate=(double)(last-first)/took;r.others=(double)o/took;
    atomic_store(&stop,1);atomic_store(&over,1);
    for(uint32_t i=0;beside && i<lanes;i++)MUST(pthread_join(other[i],NULL)==0);
    OK(aios_pool_wait_idle(b.pool,UINT64_C(30000000000)));
    aios_placement_info w;OK(aios_placement_describe(place,&w));MUST(!w.refused);
    b.c.workers=lanes;bench_close(&b);
    OK(aios_placement_destroy(place));
    return r;
}
static int order(const void *a,const void *b){double x=*(const double*)a,y=*(const double*)b;return (x>y)-(x<y);}
int main(int argc,char **argv) {
    const uint64_t time=(uint64_t)(argc>1?atoi(argv[1]):60)*1000000u;
    const int rounds=argc>2?atoi(argv[2]):9;
    MUST(time>=1000000u && rounds>0 && rounds<=64);
    aios_topology *t;aios_topology_info i;
    OK(aios_topology_create(NULL,&t));OK(aios_topology_describe(t,&i));
    printf("%u logical processors for this process, %u cores, %u nodes; %d rounds of %"PRIu64" ms\n\n",i.allowed,i.allowed_cores,i.nodes,rounds,time/1000000u);
    puts("| Work | Lanes | Beside it | Policy | Runs/s | Middle half | Against system | Runs/s of the others against system |\n|--|--|--|--|--|--|--|--|");
    for(int kind=0;kind<KINDS;kind++)for(uint32_t lanes=1;lanes<=i.allowed && lanes<=4;lanes*=2)for(int beside=0;beside<2;beside++) {
        static double rate[POLICIES][64],others[POLICIES][64];
        for(int r=0;r<rounds;r++)for(int k=0;k<POLICIES;k++) {
            const int p=(r+k)%POLICIES;result x=cell(t,lanes,kind,p,beside,time);
            rate[p][r]=x.rate;others[p][r]=x.others;
        }
        double base=0,theirs=0;
        for(int p=0;p<POLICIES;p++) {
            qsort(rate[p],(size_t)rounds,sizeof(double),order);qsort(others[p],(size_t)rounds,sizeof(double),order);
            const double m=rate[p][rounds/2],o=others[p][rounds/2];
            if(!p){base=m;theirs=o;}
            if(!(m>0)){printf("| %s | %u | %s | %s | not possible here | | | |\n",kinds[kind],lanes,beside?"busy threads":"nothing",policies[p]);continue;}
            printf("| %s | %u | %s | %s | %.0f | %.0f to %.0f | %.2f | ",kinds[kind],lanes,beside?"busy threads":"nothing",policies[p],m,
                   rate[p][rounds/4],rate[p][rounds-1-rounds/4],m/base);
            if(beside)printf("%.2f |\n",o/theirs);else puts("|");
        }
        (void)fflush(stdout);
    }
    return aios_topology_destroy(t)==AIOS_OK?0:1;
}
