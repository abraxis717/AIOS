/* Arena, private budgets, handles, trimming, and the entitlement behind them. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include <string.h>

#define KIB UINT64_C(1024)
static uint64_t seed=UINT64_C(0x9e3779b97f4a7c15);
static uint32_t draw(uint32_t n) {
    seed^=seed<<13;seed^=seed>>7;seed^=seed<<17;return (uint32_t)((seed>>32)%n);
}
static int allocate(rig *g,uint32_t c,size_t bytes,size_t alignment,aios_block *b,void **p) {
    return aios_memory_allocate(g->memory,g->context[c],bytes,alignment,b,p);
}
static int zero(const unsigned char *p,size_t n){for(size_t i=0;i<n;i++)if(p[i])return 0;return 1;}

static void arguments(void) {
    rig g;rig_open_base(&g,&(rig_config){.lanes=1,.contexts=2});
    aios_memory *m=(aios_memory*)&g;
    aios_memory_config c={MIB,16,0};
    CHECK(aios_memory_create(NULL,&c,g.authority,&m)==AIOS_INVALID && !m);
    CHECK(aios_memory_create(&g.memory_ops,NULL,g.authority,&m)==AIOS_INVALID);
    CHECK(aios_memory_create(&g.memory_ops,&c,NULL,&m)==AIOS_INVALID);
    CHECK(aios_memory_create(&g.memory_ops,&c,g.authority,NULL)==AIOS_INVALID);
    const aios_memory_config bad[]={{0,16,0},{MIB,0,0},{MIB,(1u<<22)+1,0},{MIB,16,1},{UINT64_MAX,16,0},
                                    {(UINT64_C(1)<<46)+1,16,0}};
    for(size_t i=0;i<sizeof(bad)/sizeof(bad[0]);i++)
        CHECK(aios_memory_create(&g.memory_ops,&bad[i],g.authority,&m)==AIOS_INVALID);
    const size_t units[]={0,32,65,4095};
    for(size_t i=0;i<sizeof(units)/sizeof(units[0]);i++) {
        aios_memory_ops o=g.memory_ops;o.granularity=units[i];
        CHECK(aios_memory_create(&o,&c,g.authority,&m)==AIOS_INVALID);
    }
    /* The host has no memory for the arena: nothing is left behind. */
    aios_ledger_class before=rig_class(&g,AIOS_MEMORY_ALL);
    atomic_store(&rig_fail_acquire,1);
    CHECK(aios_memory_create(&g.memory_ops,&c,g.authority,&m)==AIOS_NOMEM && !m);
    CHECK(rig_class(&g,AIOS_MEMORY_ALL).committed==before.committed && atomic_load(&rig_regions)==0);

    CHECK(aios_memory_create(&g.memory_ops,&c,g.authority,&m)==AIOS_OK);
    aios_memory *second=NULL;
    CHECK(aios_memory_create(&g.memory_ops,&c,g.authority,&second)==AIOS_BUSY && !second);
    CHECK(atomic_load(&rig_regions)==1 && rig_class(&g,AIOS_MEMORY_RUNTIME_METADATA).committed>0);
    g.memory=m;
    rig_capacity(&g,1);
    CHECK(aios_memory_grant(m,g.context[0],0)==AIOS_INVALID);
    CHECK(aios_memory_grant(m,g.context[0],UINT64_MAX)==AIOS_INVALID);
    CHECK(aios_memory_grant(m,(aios_drone){0},64)==AIOS_INVALID);
    CHECK(aios_memory_grant(m,g.context[0],100)==AIOS_OK);
    CHECK(aios_memory_grant(m,g.context[0],100)==AIOS_BUSY);
    aios_drone stranger=g.context[1];stranger.registry_id++;
    CHECK(aios_memory_grant(m,stranger,64)==AIOS_FOREIGN);
    aios_memory_account x;
    CHECK(aios_memory_get_account(m,g.context[0],&x)==AIOS_OK && x.limit_bytes==128 && x.granted && !x.used_bytes);
    CHECK(aios_memory_get_account(m,g.context[1],&x)==AIOS_OK && !x.limit_bytes && !x.granted);
    CHECK(rig_class(&g,AIOS_MEMORY_PRIVATE_CONTEXT).reserved==128);

    aios_block b;void *p=&g;
    CHECK(allocate(&g,0,0,0,&b,&p)==AIOS_INVALID && !p);
    CHECK(allocate(&g,0,8,3,&b,&p)==AIOS_INVALID);
    CHECK(allocate(&g,0,8,g.memory_ops.granularity*2,&b,&p)==AIOS_INVALID);
    CHECK(allocate(&g,0,8,0,NULL,&p)==AIOS_INVALID && allocate(&g,0,8,0,&b,NULL)==AIOS_INVALID);
    CHECK(allocate(&g,1,8,0,&b,&p)==AIOS_FOREIGN);            /* no budget */
    /* Sizes that would wrap when rounded are over budget, not small. */
    CHECK(allocate(&g,0,SIZE_MAX,0,&b,&p)==AIOS_REFUSED && allocate(&g,0,SIZE_MAX-62,0,&b,&p)==AIOS_REFUSED);
    CHECK(allocate(&g,0,(size_t)1<<46,0,&b,&p)==AIOS_REFUSED);
    CHECK(rig_memory(&g).refused_budget==3 && rig_memory(&g).allocations==0);
    CHECK(aios_memory_get_stats(m,NULL)==AIOS_INVALID && aios_memory_trim(NULL,NULL)==AIOS_INVALID);
    CHECK(aios_memory_destroy(m)==AIOS_BUSY && aios_memory_destroy(NULL)==AIOS_INVALID);
    rig_shut_base(&g);
}
static void ownership(void) {
    rig g;rig_open_base(&g,&(rig_config){.lanes=1,.contexts=2,.memory={MIB,8,0},.private_bytes=4096});
    rig_capacity(&g,1);
    aios_block a,b,c;void *p,*q,*r;aios_block_info info;
    CHECK(allocate(&g,0,100,0,&a,&p)==AIOS_OK && allocate(&g,1,1,0,&b,&q)==AIOS_OK);
    CHECK((uintptr_t)p%64==0 && (uintptr_t)q%64==0 && zero(p,100));
    CHECK(aios_memory_describe(g.memory,a,&info)==AIOS_OK && info.requested_bytes==100 &&
          info.block_bytes==128 && info.memory_class==AIOS_MEMORY_PRIVATE_CONTEXT && !info.pins &&
          info.owner.slot==g.context[0].slot && info.owner.generation==g.context[0].generation);
    aios_memory_stats s=rig_memory(&g);
    CHECK(s.allocated_bytes==192 && s.requested_bytes==101 && s.internal_permille==(192-101)*1000/192);
    /* A context can neither free nor exceed what is another's. */
    CHECK(aios_memory_free(g.memory,g.context[1],a)==AIOS_FOREIGN);
    CHECK(aios_memory_free(g.memory,g.context[0],b)==AIOS_FOREIGN);
    CHECK(allocate(&g,0,4096-128+1,0,&c,&r)==AIOS_REFUSED && !r && !c.serial);
    CHECK(allocate(&g,0,4096-128,0,&c,&r)==AIOS_OK);
    CHECK(allocate(&g,0,1,0,&c,&r)==AIOS_REFUSED);
    aios_memory_account x;
    CHECK(aios_memory_get_account(g.memory,g.context[0],&x)==AIOS_OK && x.used_bytes==4096 && x.blocks==2);
    CHECK(allocate(&g,1,4032,0,&c,&r)==AIOS_OK);               /* unaffected by context 0 */
    /* Handles: altered, freed, reused. */
    aios_block bad=a;bad.memory_id++;
    CHECK(aios_memory_free(g.memory,g.context[0],bad)==AIOS_FOREIGN);
    bad=a;bad.serial+=1000;CHECK(aios_memory_free(g.memory,g.context[0],bad)==AIOS_FOREIGN);
    bad=a;bad.slot=UINT32_MAX;CHECK(aios_memory_free(g.memory,g.context[0],bad)==AIOS_FOREIGN);
    bad=a;bad.reserved=1;CHECK(aios_memory_free(g.memory,g.context[0],bad)==AIOS_FOREIGN);
    CHECK(aios_memory_free(g.memory,g.context[0],(aios_block){0})==AIOS_FOREIGN);
    memset(p,0xff,100);
    CHECK(aios_memory_free(g.memory,g.context[0],a)==AIOS_OK);
    CHECK(aios_memory_free(g.memory,g.context[0],a)==AIOS_STALE);
    CHECK(aios_memory_describe(g.memory,a,&info)==AIOS_STALE && aios_memory_pin(g.memory,a)==AIOS_STALE);
    CHECK(allocate(&g,0,128,0,&c,&r)==AIOS_OK && r==p && zero(r,128));     /* same place, cleared */
    CHECK(aios_memory_free(g.memory,g.context[0],a)==AIOS_STALE);
    /* Pins. */
    CHECK(aios_memory_unpin(g.memory,c)==AIOS_INVALID);
    CHECK(aios_memory_pin(g.memory,c)==AIOS_OK && aios_memory_pin(g.memory,c)==AIOS_OK);
    CHECK(aios_memory_free(g.memory,g.context[0],c)==AIOS_BUSY);
    CHECK(aios_registry_retire(g.registry,g.context[0])==AIOS_BUSY);
    CHECK(aios_context_retire(g.authority,g.context[0])==AIOS_BUSY);
    aios_context_status status;
    CHECK(aios_context_get_status(g.authority,g.context[0],&status)==AIOS_OK &&
          status.private_used_bytes==4096 && status.private_limit_bytes==4096 && status.blocks==2);
    CHECK(aios_memory_unpin(g.memory,c)==AIOS_OK && aios_memory_free(g.memory,g.context[0],c)==AIOS_BUSY);
    CHECK(aios_memory_unpin(g.memory,c)==AIOS_OK);
    /* Retirement returns blocks and budget; the slot starts afresh. */
    aios_drone old=g.context[0];
    CHECK(aios_context_retire(g.authority,old)==AIOS_OK && aios_context_retire(g.authority,old)==AIOS_STALE);
    CHECK(allocate(&g,0,1,0,&c,&r)==AIOS_FOREIGN);
    CHECK(aios_context_get_status(g.authority,old,&status)==AIOS_STALE);
    CHECK(rig_class(&g,AIOS_MEMORY_PRIVATE_CONTEXT).committed==4096 &&
          rig_class(&g,AIOS_MEMORY_PRIVATE_CONTEXT).reserved==0);
    aios_context_config cfg={64};
    CHECK(aios_context_admit(g.authority,&cfg,&g.context[0])==AIOS_OK);
    CHECK(g.context[0].slot==old.slot && g.context[0].generation>old.generation);
    CHECK(allocate(&g,0,64,0,&c,&r)==AIOS_OK && allocate(&g,0,1,0,&a,&p)==AIOS_REFUSED);
    /* A budget that cannot be had admits nobody. */
    uint32_t n=0,after=0;aios_drone none;
    CHECK(aios_registry_count(g.registry,&n)==AIOS_OK);
    cfg.private_bytes=UINT64_C(1)<<41;
    CHECK(aios_context_admit(g.authority,&cfg,&none)==AIOS_REFUSED && !none.generation);
    CHECK(aios_registry_count(g.registry,&after)==AIOS_OK && n==after);
    rig_shut_base(&g);
}
static void entitlement(void) {
    rig g;rig_open_base(&g,&(rig_config){.lanes=2,.contexts=2,.memory={MIB,8,0},.private_bytes=4096});
    aios_block a,b;void *p,*q;
    /* No growth while critical; what exists stays and can be given back. */
    CHECK(allocate(&g,0,64,0,&a,&p)==AIOS_REFUSED && rig_memory(&g).refused_entitlement==1);
    rig_capacity(&g,1);
    CHECK(allocate(&g,0,64,0,&a,&p)==AIOS_OK && allocate(&g,0,64,0,&b,&q)==AIOS_OK);
    memset(p,7,64);
    rig_capacity(&g,0);
    CHECK(allocate(&g,0,64,0,&(aios_block){0},&(void*){0})==AIOS_REFUSED);
    CHECK(aios_memory_grant(g.memory,g.context[0],64)==AIOS_REFUSED);
    aios_context_config cfg={64};aios_drone d;
    CHECK(aios_context_admit(g.authority,&cfg,&d)==AIOS_REFUSED);
    CHECK(((unsigned char*)p)[63]==7 && aios_memory_free(g.memory,g.context[0],b)==AIOS_OK);
    rig_capacity(&g,2);
    CHECK(((unsigned char*)p)[0]==7 && allocate(&g,0,64,0,&b,&q)==AIOS_OK);
    /* Expiry needs no publication to take effect. */
    atomic_fetch_add(&rig_clock,g.validity);
    CHECK(allocate(&g,0,64,0,&(aios_block){0},&(void*){0})==AIOS_REFUSED);
    CHECK(aios_memory_free(g.memory,g.context[0],b)==AIOS_OK);
    rig_capacity(&g,1);
    CHECK(allocate(&g,0,64,0,&b,&q)==AIOS_OK && rig_memory(&g).refused_entitlement==3);
    rig_shut_base(&g);
}
/* Every state is compared with one computed from the blocks alone. */
#define BLOCKS 96
typedef struct {aios_block id;unsigned char *at;uint64_t offset,size;size_t bytes;unsigned char mark;} live;
static live held[BLOCKS];static uint32_t count;
static int by_offset(const void *a,const void *b) {
    const live *x=a,*y=b;return x->offset<y->offset?-1:x->offset>y->offset;
}
static uint64_t gaps(uint64_t capacity,uint64_t size,uint64_t alignment,int *fits,uint32_t *ranges,uint64_t *largest) {
    qsort(held,count,sizeof(held[0]),by_offset);
    uint64_t at=0,total=0;*fits=0;*ranges=0;*largest=0;
    for(uint32_t i=0;i<=count;i++) {
        uint64_t end=i<count?held[i].offset:capacity;
        MUST(end>=at);                                      /* no overlap */
        if(end>at) {
            uint64_t start=(at+alignment-1)/alignment*alignment;
            if(start<=end && end-start>=size)*fits=1;
            (*ranges)++;total+=end-at;if(end-at>*largest)*largest=end-at;
        }
        if(i<count)at=end+held[i].size;
    }
    return total;
}
static void churn(uint32_t rounds,uint64_t capacity,uint32_t largest,uint32_t *refusals,uint32_t *worst) {
    rig g;rig_open_base(&g,&(rig_config){.lanes=1,.contexts=1,.memory={capacity,BLOCKS,0},.private_bytes=capacity});
    rig_capacity(&g,1);
    count=0;
    for(uint32_t i=0;i<rounds;i++) {
        int fits;uint32_t ranges;uint64_t top;
        if(count && (count==BLOCKS || draw(5)<2)) {
            uint32_t k=draw(count);
            for(size_t j=0;j<held[k].bytes;j++)MUST(held[k].at[j]==held[k].mark);
            MUST(aios_memory_free(g.memory,g.context[0],held[k].id)==AIOS_OK);
            held[k]=held[--count];
        } else {
            size_t bytes=1+draw(draw(4)?largest/8:largest),alignment=(size_t)64<<draw(7);
            uint64_t size=(bytes+63)/64*64;
            gaps(capacity,size,alignment,&fits,&ranges,&top);
            live n;memset(&n,0,sizeof(n));void *p;aios_block_info info;
            int rc=allocate(&g,0,bytes,alignment,&n.id,&p);
            MUST(rc==(fits?AIOS_OK:AIOS_REFUSED));          /* exactly when it cannot fit */
            if(!fits){++*refusals;continue;}
            MUST(aios_memory_describe(g.memory,n.id,&info)==AIOS_OK && info.block_bytes==size);
            n.at=p;n.offset=info.offset;n.size=size;n.bytes=bytes;n.mark=(unsigned char)(1+draw(255));
            MUST(n.offset%alignment==0 && (uintptr_t)p%alignment==0 && zero(p,bytes));
            memset(p,n.mark,bytes);
            held[count++]=n;
        }
        if(draw(64)==0)MUST(aios_memory_trim(g.memory,NULL)==AIOS_OK);
        aios_memory_stats s=rig_memory(&g);
        uint64_t total=gaps(capacity,64,64,&fits,&ranges,&top);
        MUST(s.free_bytes==total && s.free_ranges==ranges && s.largest_free_bytes==top && s.blocks==count);
        if(s.external_permille>*worst)*worst=s.external_permille;
    }
    CHECK(rig_memory(&g).allocations>rounds/4);
    rig_shut_base(&g);
}
static void model(void) {
    uint32_t refusals=0,worst=0;
    churn(20000,64*4096,16384,&refusals,&worst);
    churn(20000,4096,512,&refusals,&worst);                  /* nearly always full */
    churn(5000,8*MIB,1u<<20,&refusals,&worst);
    CHECK(refusals>1000);
    printf("COUNTERS arena_model refusals=%" PRIu32 " worst_external_permille=%" PRIu32 "\n",refusals,worst);
}
static void fragmentation(void) {
    /* Every second block free: half the arena, none of it usable for two. */
    enum {N=64};
    rig g;rig_open_base(&g,&(rig_config){.lanes=1,.contexts=1,.memory={N*4096,N,0},.private_bytes=2*N*4096});
    rig_capacity(&g,1);
    aios_block b[N],big;void *p[N],*q;
    for(int i=0;i<N;i++)CHECK(allocate(&g,0,4096,0,&b[i],&p[i])==AIOS_OK);
    CHECK(rig_memory(&g).free_bytes==0 && rig_memory(&g).external_permille==0);
    CHECK(allocate(&g,0,1,0,&big,&q)==AIOS_BUSY && rig_memory(&g).refused_blocks==1);
    for(int i=0;i<N;i+=2)CHECK(aios_memory_free(g.memory,g.context[0],b[i])==AIOS_OK);
    aios_memory_stats s=rig_memory(&g);
    CHECK(s.free_ranges==N/2 && s.free_bytes==N/2*4096 && s.largest_free_bytes==4096 &&
          s.external_permille==(N/2-1)*1000/(N/2));
    CHECK(allocate(&g,0,4097,0,&big,&q)==AIOS_REFUSED && rig_memory(&g).refused_space==1);
    CHECK(allocate(&g,0,4096,0,&b[0],&q)==AIOS_OK);
    /* Neighbours merge in either order, and the whole arena becomes one block. */
    for(int i=1;i<N;i+=2)CHECK(aios_memory_free(g.memory,g.context[0],b[i])==AIOS_OK);
    CHECK(aios_memory_free(g.memory,g.context[0],b[0])==AIOS_OK);
    s=rig_memory(&g);
    CHECK(s.free_ranges==1 && s.external_permille==0 && s.peak_allocated_bytes==N*4096 && s.peak_blocks==N);
    CHECK(allocate(&g,0,N*4096,0,&big,&q)==AIOS_OK && zero(q,N*4096));
    rig_shut_base(&g);
}
static void trimming(void) {
    /* So few blocks that there are no zones: a, b and c lie next to each other. */
    rig g;rig_open_base(&g,&(rig_config){.lanes=1,.contexts=1,.memory={16*MIB,15,0},.private_bytes=16*MIB});
    rig_capacity(&g,1);
    uint64_t page=g.memory_ops.granularity,out=1;
    aios_block a,b,c;void *p,*q,*r;
    atomic_store(&rig_discards,0);
    CHECK(aios_memory_trim(g.memory,&out)==AIOS_OK && out==0 && atomic_load(&rig_discards)==0);
    CHECK(allocate(&g,0,64,0,&a,&p)==AIOS_OK && allocate(&g,0,4*MIB,0,&b,&q)==AIOS_OK &&
          allocate(&g,0,64,0,&c,&r)==AIOS_OK);
    memset(p,1,64);memset(q,2,4*MIB);memset(r,3,64);
    CHECK(aios_memory_free(g.memory,g.context[0],b)==AIOS_OK && rig_memory(&g).retained_bytes==4*MIB);
    /* The host declines: still usable, still counted as retained, still cleared. */
    atomic_store(&rig_fail_discard,1);
    CHECK(aios_memory_trim(g.memory,&out)==AIOS_OK && out==0 && rig_memory(&g).retained_bytes==4*MIB);
    CHECK(allocate(&g,0,4*MIB,0,&b,&q)==AIOS_OK && zero(q,4*MIB));
    memset(q,2,4*MIB);
    CHECK(aios_memory_free(g.memory,g.context[0],b)==AIOS_OK);
    CHECK(aios_memory_trim(g.memory,&out)==AIOS_OK && out==4*MIB-page);  /* not the shared pages */
    aios_memory_stats s=rig_memory(&g);
    CHECK(s.retained_bytes==0 && s.discarded_bytes==out && s.trims==3 && s.free_ranges==2);
    CHECK(((unsigned char*)p)[63]==1 && ((unsigned char*)r)[0]==3);
    CHECK(allocate(&g,0,4*MIB,0,&b,&q)==AIOS_OK && zero(q,4*MIB));
    CHECK(aios_memory_free(g.memory,g.context[0],b)==AIOS_OK);
    rig_shut_base(&g);

    /* With zones the small ones lie together, and the rest is given back whole. */
    rig_open_base(&g,&(rig_config){.lanes=1,.contexts=1,.memory={16*MIB,1024,0},.private_bytes=16*MIB});
    rig_capacity(&g,1);
    CHECK(allocate(&g,0,64,0,&a,&p)==AIOS_OK && allocate(&g,0,4*MIB,0,&b,&q)==AIOS_OK &&
          allocate(&g,0,64,0,&c,&r)==AIOS_OK);
    CHECK((unsigned char*)r==(unsigned char*)p+64);
    memset(p,1,64);memset(q,2,4*MIB);memset(r,3,64);
    CHECK(aios_memory_free(g.memory,g.context[0],b)==AIOS_OK && rig_memory(&g).retained_bytes>=4*MIB);
    CHECK(aios_memory_trim(g.memory,&out)==AIOS_OK && out>=4*MIB && rig_memory(&g).retained_bytes==0);
    CHECK(((unsigned char*)p)[0]==1 && ((unsigned char*)r)[63]==3 && rig_memory(&g).free_ranges==1);
    CHECK(allocate(&g,0,4*MIB,0,&b,&q)==AIOS_OK && zero(q,4*MIB));
    rig_shut_base(&g);

    /* An adapter without discard. */
    rig_open_base(&g,&(rig_config){.lanes=1,.contexts=0});
    aios_memory_ops o=g.memory_ops;o.discard=NULL;o.protect=NULL;
    CHECK(aios_memory_create(&o,&(aios_memory_config){1,1,0},g.authority,&g.memory)==AIOS_OK);
    CHECK(rig_memory(&g).capacity_bytes==page);
    CHECK(aios_memory_trim(g.memory,&out)==AIOS_OK && out==0);
    rig_shut_base(&g);
}
int main(void) {
    arguments();ownership();entitlement();model();fragmentation();trimming();
    SUITE_END("memory");
    return 0;
}
