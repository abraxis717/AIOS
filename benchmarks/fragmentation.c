/* How well an arena stays usable: deterministic traces through the public API, so
 * that every difference between two libraries is one of the allocator.
 *
 *   refused    allocations refused although at least as many bytes were free
 *   payload    of the arena at the first refusal, in thousandths
 *   external   1 - largest free range / free bytes, mean over the trace
 *   fits_*     how often a block of that size could have been had, of 1000 probes */
#include "bench.h"

#define ARENA (16*MIB)
#define BLOCKS 65536
#define OPERATIONS 200000
static bench b;static aios_drone me;
static uint64_t seed;
static uint64_t draw(uint64_t n){return bench_draw(&seed)%n;}
/* Sizes with equal weight per power of two. */
static size_t spread(unsigned low,unsigned high) {
    unsigned p=low+(unsigned)draw(high-low);
    return ((size_t)1<<p)+draw((size_t)1<<p);
}
typedef struct {aios_block id;uint64_t until;int live;} item;
static item items[BLOCKS];static uint32_t count;
static uint64_t refused_space,refused_scattered,attempts,first_payload;
static double external,probes;static uint64_t fit[3];
static const size_t probe_size[3]={65536,262144,1048576};
static aios_memory_stats stats(void){aios_memory_stats s;OK(aios_memory_get_stats(b.memory,&s));return s;}
static int take(size_t bytes,uint64_t until) {
    void *p;
    if(count==BLOCKS-1)return 0;
    attempts++;
    int rc=aios_memory_allocate(b.memory,me,bytes,0,&items[count].id,&p);
    if(rc==AIOS_OK){items[count].until=until;items[count].live=1;count++;return 1;}
    MUST(rc==AIOS_REFUSED);
    aios_memory_stats s=stats();
    if(!first_payload)first_payload=s.allocated_bytes*1000/s.capacity_bytes;
    refused_space++;refused_scattered+=s.free_bytes>=bytes;
    return 0;
}
static void drop(uint32_t i){OK(aios_memory_free(b.memory,me,items[i].id));items[i]=items[--count];}
static void observe(void) {
    aios_memory_stats s=stats();
    if(!s.free_bytes)return;
    external+=(double)(s.free_bytes-s.largest_free_bytes)*1000.0/(double)s.free_bytes;probes++;
    for(int i=0;i<3;i++)fit[i]+=s.largest_free_bytes>=probe_size[i];
}
static void begin(void) {
    while(count)drop(count-1);
    seed=88172645463325252u;refused_space=refused_scattered=attempts=first_payload=0;
    external=probes=0;memset(fit,0,sizeof(fit));
    MUST(stats().largest_free_bytes==ARENA);
}
static void report(const char *name) {
    aios_memory_stats s=stats();
    metric(name,"refused",(double)refused_scattered);metric(name,"attempts",(double)attempts);
    metric(name,"payload_permille",first_payload?(double)first_payload:1000.0);
    metric(name,"external_permille",external/(probes?probes:1));
    metric(name,"internal_permille",s.internal_permille);
    metric(name,"fits_64k",probes?(double)fit[0]*1000/probes:1000);
    metric(name,"fits_256k",probes?(double)fit[1]*1000/probes:1000);
    metric(name,"fits_1m",probes?(double)fit[2]*1000/probes:1000);
    metric(name,"free_ranges",s.free_ranges);
}
/* Any block is as likely to go as any other. Kept at the given share of the arena. */
static void uniform(const char *name,unsigned low,unsigned high,unsigned permille) {
    begin();
    for(int i=0;i<OPERATIONS;i++) {
        if(stats().allocated_bytes*1000/ARENA<permille)(void)take(spread(low,high),0);
        else drop((uint32_t)draw(count));
        if(i>OPERATIONS/10 && i%180==0)observe();
    }
    report(name);
}
/* State of 2^low to 2^high bytes that stays, among working memory of 4 to 64 KiB that
   comes and goes. More life of that memory, a fuller arena. */
static void lifetimes(const char *name,unsigned low,unsigned high,uint64_t stay,unsigned life) {
    begin();
    for(uint64_t i=0;i<OPERATIONS;i++) {
        for(uint32_t k=0;k<count;)if(items[k].until<=i)drop(k);else k++;
        if(stats().allocated_bytes*100/ARENA<95) {
            if(draw(100)<30)(void)take(spread(low,high),i+stay/2+draw(stay));
            else (void)take(spread(12,16),i+10+draw(life));
        }
        if(i>OPERATIONS/10 && i%180==0)observe();
    }
    report(name);
}
/* Contexts of many small blocks replace each other while buffers are recycled. */
static void generations(const char *name) {
    begin();
    for(uint64_t g=0;g<400;g++) {
        for(uint32_t k=0;k<count;)if(items[k].until<=g)drop(k);else k++;
        for(int k=0;k<150;k++) {
            (void)take(spread(6,11),g+1+(draw(10)==0?draw(60):draw(4)));
            if(k%6==0)(void)take(spread(14,17),g+1+draw(3));
        }
        observe();
    }
    report(name);
}
/* The worst case for anything that may not move blocks: fill with small ones, free
   all but every eighth, ask for large ones. */
static void adversarial(const char *name,size_t small,unsigned keep) {
    begin();
    while(count<BLOCKS-1 && take(small,count%keep?1:2));
    refused_space=refused_scattered=first_payload=0;
    for(uint32_t k=0;k<count;)if(items[k].until==1)drop(k);else k++;
    observe();
    for(int i=0;i<64;i++)(void)take(65536,3);
    report(name);
}
/* The same, but the blocks that stay were allocated among larger ones. */
static void scattered(const char *name) {
    begin();
    for(int i=0;take(8192,1);i++)(void)take(64,2);
    refused_space=refused_scattered=first_payload=0;
    for(uint32_t k=0;k<count;)if(items[k].until==1)drop(k);else k++;
    observe();
    for(int i=0;i<200;i++)(void)take(65536,3);
    report(name);
}
int main(void) {
    bench_open(&b,&(bench_config){.lanes=1,.contexts=1,.arena=ARENA,.blocks=BLOCKS,.private_bytes=ARENA});
    bench_admit(&b,1);me=b.context[0];
    uniform("fixed_256",8,8+1,900);
    uniform("small_mixed",6,13,900);
    uniform("wide_mixed",6,16,900);
    uniform("wide_mixed_70",6,16,700);
    uniform("large",16,19,800);
    lifetimes("lasting_small_50",6,10,40000,150);
    lifetimes("lasting_small_60",6,10,40000,300);
    lifetimes("lasting_small_80",6,10,40000,600);
    lifetimes("lasting_mixed_60",6,13,7000,300);
    lifetimes("lasting_large_60",11,14,2200,300);
    generations("generations");
    adversarial("adversarial_small",256,8);
    adversarial("adversarial_pages",4096,8);
    scattered("scattered");
    while(count)drop(count-1);
    bench_close(&b);
    return 0;
}
