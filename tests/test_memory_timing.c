/* Cost of memory operations on this host, and of the same work through the C
 * library for scale. Reported, not thresholded. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include <string.h>

#define N 20000
static uint64_t v[N];
static int order(const void *a,const void *b) {
    uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b;return x<y?-1:x>y;
}
static void report(const char *name,size_t n) {
    qsort(v,n,sizeof(v[0]),order);
    printf("TIMING name=%s n=%zu p50_ns=%" PRIu64 " p95_ns=%" PRIu64 " p99_ns=%" PRIu64 "\n",
           name,n,v[n/2],v[n*95/100],v[n*99/100]);
}
#define TIME(i,call) do {uint64_t t_=rig_real_ns();call;v[i]=rig_real_ns()-t_;} while(0)
static uint64_t seed=88172645463325252u;
static uint32_t draw(uint32_t n) {
    seed^=seed<<13;seed^=seed>>7;seed^=seed<<17;return (uint32_t)((seed>>32)%n);
}
int main(void) {
    rig g;rig_open_base(&g,&(rig_config){.lanes=1,.contexts=1,.memory={64*MIB,4096,0},
        .private_bytes=48*MIB,.directory={64,1024}});
    rig_capacity(&g,1);
    enum {LIVE=1024};
    static aios_block b[LIVE];static uint64_t freed[N];void *p;
    for(int i=0;i<LIVE;i++)MUST(aios_memory_allocate(g.memory,g.context[0],64+draw(8192),0,&b[i],&p)==AIOS_OK);
    /* Replacing random blocks among a thousand of mixed size. */
    uint64_t external=0;
    for(int i=0;i<N;i++) {
        uint32_t k=draw(LIVE);
        TIME(i,MUST(aios_memory_free(g.memory,g.context[0],b[k])==AIOS_OK));
        freed[i]=v[i];
        size_t bytes=64+draw(8192);
        TIME(i,MUST(aios_memory_allocate(g.memory,g.context[0],bytes,0,&b[k],&p)==AIOS_OK));
        if(i%100==0)external+=rig_memory(&g).external_permille;
    }
    report("memory_allocate_mixed",N);
    memcpy(v,freed,sizeof(v));report("memory_free_mixed",N);
    aios_memory_stats s=rig_memory(&g);
    printf("COUNTERS arena_mixed blocks=%" PRIu32 " allocated=%" PRIu64 " internal_permille=%" PRIu32
           " external_permille_mean=%" PRIu64 " free_ranges=%" PRIu32 "\n",s.blocks,s.allocated_bytes,
           s.internal_permille,external/(N/100),s.free_ranges);
    for(int i=0;i<LIVE;i++)MUST(aios_memory_free(g.memory,g.context[0],b[i])==AIOS_OK);
    for(int i=0;i<N;i++) {
        TIME(i,MUST(aios_memory_allocate(g.memory,g.context[0],256,0,&b[0],&p)==AIOS_OK));
        freed[i]=v[i];
        TIME(i,MUST(aios_memory_free(g.memory,g.context[0],b[0])==AIOS_OK));
    }
    report("memory_free_256",N);memcpy(v,freed,sizeof(v));report("memory_allocate_256",N);
    for(int i=0;i<N;i++) {
        void *volatile q;
        TIME(i,q=calloc(1,256));MUST(q);free(q);
    }
    report("libc_calloc_256",N);

    aios_resource_spec spec={0,MIB,0,{0},0,AIOS_RIGHT_READ};aios_resource r;aios_reference f;
    MUST(aios_resource_create(g.directory,&spec,&r,&p)==AIOS_OK && aios_resource_seal(g.directory,NULL,r,NULL)==AIOS_OK);
    for(int i=0;i<N;i++) {
        TIME(i,MUST(aios_resource_acquire(g.directory,r,&g.context[0],AIOS_RIGHT_READ,&f)==AIOS_OK));
        uint64_t t=rig_real_ns();MUST(aios_reference_release(g.directory,&g.context[0],f)==AIOS_OK);
        freed[i]=rig_real_ns()-t;
    }
    report("shared_acquire",N);memcpy(v,freed,sizeof(v));report("shared_release",N);
    MUST(aios_resource_retire(g.directory,NULL,r)==AIOS_OK);
    aios_context_config c={4096};aios_drone d;
    MUST(aios_context_retire(g.authority,g.context[0])==AIOS_OK);
    for(int i=0;i<N;i++) {
        TIME(i,MUST(aios_context_admit(g.authority,&c,&d)==AIOS_OK));
        uint64_t t=rig_real_ns();MUST(aios_context_retire(g.authority,d)==AIOS_OK);
        freed[i]=rig_real_ns()-t;
        if(i%50==0)rig_capacity(&g,0),rig_sample(&g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
    }
    report("context_admit",N);memcpy(v,freed,sizeof(v));report("context_retire",N);
    MUST(aios_context_admit(g.authority,&c,&g.context[0])==AIOS_OK);
    for(int i=0;i<N;i++)TIME(i,(void)0);
    report("clock_read_overhead_memory",N);
    CHECK(rig_memory(&g).blocks==0);
    rig_shut_base(&g);
    SUITE_END("memory_timing");
    return 0;
}
