/* Resource ownership: transactions, bounds, identity, a seeded walk against an
   oracle, and what the FMS makes of it. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "support/test_platform.h"
#include <string.h>

static test_platform tp;
static const aios_memory_class SHARED=AIOS_MEMORY_SHARED_IMMUTABLE,PRIVATE=AIOS_MEMORY_PRIVATE_CONTEXT,
    SCRATCH=AIOS_MEMORY_LANE_SCRATCH,METADATA=AIOS_MEMORY_RUNTIME_METADATA;
static aios_ledger_usage usage(aios_ledger *l) {
    aios_ledger_usage u;MUST(aios_ledger_get_usage(l,&u)==AIOS_OK);return u;
}
static void test_transactions(void) {
    aios_platform p=test_platform_init(&tp);
    aios_ledger *l=(aios_ledger*)1,*other=NULL;
    CHECK(aios_ledger_create(&p,0,100,&l)==AIOS_INVALID && l==NULL);
    CHECK(aios_ledger_create(&p,3,0,&l)==AIOS_INVALID && aios_ledger_create(&p,3,100,NULL)==AIOS_INVALID);
    CHECK(aios_ledger_create(&p,(1u<<24)+1,100,&l)==AIOS_INVALID);
    CHECK(aios_ledger_create(&p,3,100,&l)==AIOS_OK && aios_ledger_create(&p,3,100,&other)==AIOS_OK);
    aios_drone d={2,1,77};
    aios_reservation a,b,c,x;
    CHECK(aios_ledger_reserve(l,SHARED,NULL,0,0,&a)==AIOS_INVALID);
    CHECK(aios_ledger_reserve(l,(aios_memory_class)AIOS_MEMORY_CLASS_COUNT,NULL,1,0,&a)==AIOS_INVALID);
    CHECK(aios_ledger_reserve(l,PRIVATE,NULL,1,0,&a)==AIOS_INVALID);     /* no owner */
    CHECK(aios_ledger_reserve(l,SHARED,&d,1,0,&a)==AIOS_INVALID);        /* an owner */
    CHECK(aios_ledger_reserve(l,SHARED,NULL,60,0,&a)==AIOS_OK);
    CHECK(aios_ledger_reserve(l,PRIVATE,&d,41,0,&b)==AIOS_REFUSED && b.serial==0);
    CHECK(aios_ledger_reserve(l,PRIVATE,&d,UINT64_MAX,0,&b)==AIOS_REFUSED);
    CHECK(aios_ledger_reserve(l,PRIVATE,&d,30,0,&b)==AIOS_OK);
    CHECK(aios_ledger_reserve(l,METADATA,NULL,10,0,&c)==AIOS_OK);        /* exactly full */
    CHECK(aios_ledger_reserve(l,SCRATCH,NULL,1,0,&x)==AIOS_BUSY);        /* no slot */
    CHECK(aios_ledger_commit(l,&a)==AIOS_OK);
    CHECK(aios_ledger_commit(l,&a)==AIOS_INVALID && aios_ledger_rollback(l,&a)==AIOS_INVALID);
    CHECK(aios_ledger_release(l,&b)==AIOS_INVALID);                      /* not committed */
    aios_ledger_usage u=usage(l);
    CHECK(u.committed[SHARED]==60 && u.reserved[PRIVATE]==30 && u.reserved[METADATA]==10);
    CHECK(u.outstanding==3 && u.peak_bytes==100 && u.invalid_transitions==3 && u.refusals==3);
    uint64_t r=9,k=9;
    CHECK(aios_ledger_context_bytes(l,d,&r,&k)==AIOS_OK && r==30 && k==0);
    CHECK(aios_ledger_destroy(l)==AIOS_BUSY);
    /* Finished, foreign and altered reservations. */
    CHECK(aios_ledger_rollback(l,&b)==AIOS_OK && aios_ledger_rollback(l,&b)==AIOS_STALE);
    CHECK(aios_ledger_reserve(l,SCRATCH,NULL,30,0,&x)==AIOS_OK && x.slot==b.slot);
    CHECK(aios_ledger_commit(l,&b)==AIOS_STALE);          /* the slot's next owner is safe */
    CHECK(aios_ledger_commit(other,&x)==AIOS_FOREIGN);
    aios_reservation bad=x;bad.bytes--;CHECK(aios_ledger_commit(l,&bad)==AIOS_FOREIGN);
    bad=x;bad.memory_class=SHARED;CHECK(aios_ledger_commit(l,&bad)==AIOS_FOREIGN);
    bad=x;bad.slot=99;CHECK(aios_ledger_commit(l,&bad)==AIOS_FOREIGN);
    bad=x;bad.serial+=100;CHECK(aios_ledger_commit(l,&bad)==AIOS_FOREIGN);
    CHECK(aios_ledger_commit(l,&x)==AIOS_OK && aios_ledger_release(l,&x)==AIOS_OK);
    CHECK(aios_ledger_rollback(l,&c)==AIOS_OK && aios_ledger_release(l,&a)==AIOS_OK);
    u=usage(l);
    CHECK(u.reservations==4 && u.commits==2 && u.rollbacks==2 && u.releases==2 && !u.outstanding);
    /* A failed unlock reports failure and reserves nothing. */
    tp.fail_unlock=1;tp.unlocks_before_failure=1;
    CHECK(aios_ledger_reserve(l,SHARED,NULL,5,0,&a)==AIOS_INTERNAL && a.serial==0);
    test_platform_heal(&tp);
    CHECK(usage(l).outstanding==0 && usage(l).reservations==4);
    CHECK(aios_ledger_destroy(l)==AIOS_OK && aios_ledger_destroy(other)==AIOS_OK);
}
static uint64_t rng;
static uint32_t draw(uint32_t n){rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;return (uint32_t)(rng%n);}
#define SLOTS 24
static void walk(uint64_t seed) {
    aios_platform p=test_platform_init(&tp);
    aios_ledger *l=NULL;
    CHECK(aios_ledger_create(&p,SLOTS,4096,&l)==AIOS_OK);
    rng=seed;
    struct {aios_reservation r;int state;} h[SLOTS]={0};
    aios_reservation dead={0};
    uint64_t sums[2][4]={{0}},used=0;uint32_t live=0;
    for(int step=0;step<20000;step++) {
        uint32_t i=draw(SLOTS);
        if(!h[i].state) {
            aios_memory_class cls=(aios_memory_class)draw(4);
            uint64_t bytes=1+draw(400);
            aios_drone d={draw(5),1,1};
            int rc=aios_ledger_reserve(l,cls,cls==PRIVATE?&d:NULL,bytes,0,&h[i].r);
            if(used+bytes>4096)CHECK(rc==AIOS_REFUSED);
            else {
                CHECK(rc==AIOS_OK);
                h[i].state=1;sums[0][cls]+=bytes;used+=bytes;live++;
            }
        } else {
            uint32_t cls=h[i].r.memory_class;uint64_t bytes=h[i].r.bytes;
            int action=(int)draw(3),rc;
            rc=action==0?aios_ledger_commit(l,&h[i].r):action==1?aios_ledger_rollback(l,&h[i].r):
               aios_ledger_release(l,&h[i].r);
            int legal=action==2?h[i].state==2:h[i].state==1;
            CHECK(rc==(legal?AIOS_OK:AIOS_INVALID));
            if(legal && action==0){h[i].state=2;sums[0][cls]-=bytes;sums[1][cls]+=bytes;}
            else if(legal){sums[action==1?0:1][cls]-=bytes;used-=bytes;live--;h[i].state=0;dead=h[i].r;}
        }
        if(dead.serial)CHECK(aios_ledger_release(l,&dead)==AIOS_STALE);
        aios_ledger_usage u=usage(l);
        CHECK(!memcmp(u.reserved,sums[0],sizeof(u.reserved)) && !memcmp(u.committed,sums[1],sizeof(u.committed)));
        CHECK(u.outstanding==live && u.peak_bytes<=4096);
    }
    for(int i=0;i<SLOTS;i++) {
        if(h[i].state==1)CHECK(aios_ledger_rollback(l,&h[i].r)==AIOS_OK);
        if(h[i].state==2)CHECK(aios_ledger_release(l,&h[i].r)==AIOS_OK);
    }
    aios_ledger_usage u=usage(l);
    CHECK(u.reservations==u.commits+u.rollbacks && u.commits==u.releases && !u.outstanding);
    CHECK(aios_ledger_destroy(l)==AIOS_OK);
}
/* ---- with an authority and an FMS ---------------------------------------- */
/* state 1 MiB per context, scratch 1 MiB per lane, reserve 64 MiB. */
static aios_entitlement sample(rig *g,uint64_t slack_mib,double cores) {
    return rig_sample(g,cores,(64+slack_mib)*MIB,AIOS_PRESSURE_NORMAL);
}
static void test_entitled_reservation(void) {
    rig g;rig_config c;memset(&c,0,sizeof(c));c.lanes=2;c.contexts=2;
    rig_open_base(&g,&c);
#define NOW atomic_load(&rig_clock)
    aios_reservation a,b;
    CHECK(aios_ledger_reserve(g.ledger,SHARED,NULL,MIB,NOW,&a)==AIOS_REFUSED);  /* drained */
    sample(&g,10,2);
    CHECK(usage(g.ledger).budget_bytes==10*MIB);
    CHECK(aios_ledger_reserve(g.ledger,SHARED,NULL,MIB,NOW-1,&a)==AIOS_STALE);
    CHECK(aios_ledger_reserve(g.ledger,SHARED,NULL,11*MIB,NOW,&a)==AIOS_REFUSED);
    CHECK(aios_ledger_reserve(g.ledger,SHARED,NULL,6*MIB,NOW,&a)==AIOS_OK);
    CHECK(aios_ledger_reserve(g.ledger,PRIVATE,&g.context[0],5*MIB,NOW,&b)==AIOS_REFUSED);
    /* Private memory needs a resident owner and keeps it resident. */
    aios_drone ghost=g.context[0];ghost.generation++;
    CHECK(aios_ledger_reserve(g.ledger,PRIVATE,&ghost,MIB,NOW,&b)==AIOS_FOREIGN);
    CHECK(aios_ledger_reserve(g.ledger,PRIVATE,&g.context[0],4*MIB,NOW,&b)==AIOS_OK);
    CHECK(aios_registry_retire(g.registry,g.context[0])==AIOS_BUSY);
    /* Revocation stops reservation, never completion or release. */
    rig_capacity(&g,0);
    CHECK(aios_ledger_commit(g.ledger,&a)==AIOS_OK && aios_ledger_commit(g.ledger,&b)==AIOS_OK);
    CHECK(aios_ledger_release(g.ledger,&b)==AIOS_OK && aios_ledger_release(g.ledger,&a)==AIOS_OK);
    CHECK(aios_registry_retire(g.registry,g.context[1])==AIOS_OK);
    sample(&g,10,2);
    CHECK(aios_registry_admit_entitled(g.registry,NOW,&g.context[1])==AIOS_OK);
    /* Binding rules. */
    aios_ledger *l2=NULL;CHECK(aios_ledger_create(&g.platform,4,MIB,&l2)==AIOS_OK);
    CHECK(aios_ledger_bind(l2,g.authority)==AIOS_BUSY && aios_ledger_bind(NULL,g.authority)==AIOS_INVALID);
    CHECK(aios_ledger_destroy(l2)==AIOS_OK && aios_ledger_destroy(g.ledger)==AIOS_BUSY);
    rig_shut_base(&g);
}
/* The ceilings follow what the ledger holds rather than the estimate alone. */
static void test_accounting(void) {
    rig g;rig_config c;memset(&c,0,sizeof(c));c.lanes=64;c.contexts=10;
    rig_open_base(&g,&c);
    /* 10 contexts promised 1 MiB each and holding none: of 40 MiB measured, 10
       are spoken for. One lane's scratch is kept from residents. */
    aios_entitlement e=sample(&g,40,64);
    CHECK(e.permitted && e.lane_ceiling==10 && e.resident_ceiling==39);
    aios_reservation a[10],s,big;
    for(int i=0;i<10;i++) {
        CHECK(aios_ledger_reserve(g.ledger,PRIVATE,&g.context[i],MIB,NOW,&a[i])==AIOS_OK);
        CHECK(aios_ledger_commit(g.ledger,&a[i])==AIOS_OK);
    }
    /* Just allocated: this sample may predate it, so it is held back once. */
    e=sample(&g,40,64);CHECK(e.resident_ceiling==39);
    e=sample(&g,30,64);CHECK(e.resident_ceiling==39);     /* now measured; same answer */
    /* Reserved shared memory lowers headroom, committed shared memory only the
       cap (4096 MiB here). */
    CHECK(aios_ledger_reserve(g.ledger,SHARED,NULL,20*MIB,NOW,&s)==AIOS_OK);
    e=sample(&g,30,64);CHECK(e.resident_ceiling==19);
    CHECK(aios_ledger_commit(g.ledger,&s)==AIOS_OK);
    (void)sample(&g,10,64);
    e=sample(&g,10,64);CHECK(e.resident_ceiling==19);
    CHECK(aios_ledger_reserve(g.ledger,PRIVATE,&g.context[0],8*MIB,NOW,&big)==AIOS_OK);
    e=sample(&g,10,64);CHECK(e.resident_ceiling==11);     /* beyond the estimate */
    CHECK(aios_ledger_rollback(g.ledger,&big)==AIOS_OK);
    /* No room for what is promised: contraction, and nobody is evicted. */
    e=sample(&g,0,64);CHECK(e.drain && !e.permitted);
    uint32_t n=0;CHECK(aios_registry_count(g.registry,&n)==AIOS_OK && n==10);
    CHECK(aios_ledger_release(g.ledger,&s)==AIOS_OK);
    for(int i=0;i<10;i++)CHECK(aios_ledger_release(g.ledger,&a[i])==AIOS_OK);
    rig_shut_base(&g);
    CHECK(METADATA==3);
}
int main(void) {
    test_transactions();
    const uint64_t seeds[]={1,42,UINT64_C(0x9e3779b97f4a7c15)};
    for(size_t i=0;i<3;i++)walk(seeds[i]);
    test_entitled_reservation();test_accounting();
    SUITE_END("ledger");
    return 0;
}
