/* Multi-lane execution authority: a seeded walk against an oracle, and races
   between acquisition, revocation, contraction and close. */
#include "aios/api.h"
#include "support/aios_test.h"
#include "support/test_platform.h"
#include <pthread.h>
#include <string.h>

static test_platform tp;
static aios_entitlement grant(uint64_t generation,uint64_t now,uint64_t expires,uint32_t lanes,uint32_t batch) {
    aios_entitlement e={0};
    e.generation=generation;e.published_ns=now;e.expires_ns=expires;
    e.lane_ceiling=lanes;e.batch_ceiling=batch;e.permitted=1;
    return e;
}
static aios_entitlement revocation(uint64_t generation,uint64_t now) {
    aios_entitlement e={0};
    e.generation=generation;e.published_ns=now;e.expires_ns=now+1;e.drain=1;
    return e;
}
static aios_authority *make(uint32_t lanes) {
    aios_platform p=test_platform_init(&tp);
    aios_authority *a=NULL;
    CHECK(aios_authority_create_lanes(&p,lanes,&a)==AIOS_OK);
    return a;
}
static void discard(aios_authority *a) {
    CHECK(aios_authority_close(a)==AIOS_OK && aios_authority_destroy(a)==AIOS_OK);
    CHECK(atomic_load(&tp.held)==0);
}
static void test_arguments(void) {
    aios_platform p=test_platform_init(&tp);
    aios_authority *a=(aios_authority*)1;
    CHECK(aios_authority_create_lanes(&p,0,&a)==AIOS_INVALID && a==NULL);
    CHECK(aios_authority_create_lanes(&p,4097,&a)==AIOS_INVALID && a==NULL);
    CHECK(aios_authority_create_lanes(&p,1,NULL)==AIOS_INVALID);
    /* The S1 constructor is a one-lane authority with lane 0 in its tickets. */
    CHECK(aios_authority_create(&p,&a)==AIOS_OK);
    aios_entitlement e=grant(1,100,1000,8,4);
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    aios_ticket t,u;aios_lane_status s;
    CHECK(aios_authority_acquire(a,100,9,&t)==AIOS_OK && t.reserved==0 && t.width==4);
    CHECK(aios_authority_acquire(a,100,1,&u)==AIOS_BUSY && u.serial==0);
    CHECK(aios_authority_lanes(a,&s)==AIOS_OK && s.capacity==1 && s.executing==1);
    CHECK(aios_authority_retire(a,&t,4)==AIOS_OK);
    discard(a);
}
static void test_identity_and_exclusivity(void) {
    aios_authority *a=make(3);
    aios_entitlement e=grant(1,100,1000,3,4);
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    aios_ticket t[3],extra;aios_lane lane[3],again;
    for(int i=0;i<3;i++) {
        CHECK(aios_authority_acquire(a,100,16,&t[i])==AIOS_OK && t[i].width==4);
        CHECK(aios_authority_ticket_lane(a,&t[i],&lane[i])==AIOS_OK && lane[i].generation==1);
        for(int k=0;k<i;k++)CHECK(lane[k].index!=lane[i].index && t[k].serial!=t[i].serial);
    }
    CHECK(aios_authority_acquire(a,100,1,&extra)==AIOS_BUSY);
    /* Every field is checked, including the lane. */
    aios_ticket bad=t[0];bad.reserved=t[1].reserved;
    CHECK(aios_authority_retire(a,&bad,0)==AIOS_FOREIGN);
    bad=t[0];bad.serial=t[1].serial;CHECK(aios_authority_retire(a,&bad,0)==AIOS_FOREIGN);
    bad=t[0];bad.reserved=3;CHECK(aios_authority_retire(a,&bad,0)==AIOS_FOREIGN);
    bad=t[0];bad.reserved=UINT32_MAX;CHECK(aios_authority_retire(a,&bad,0)==AIOS_FOREIGN);
    bad=t[0];bad.width++;CHECK(aios_authority_retire(a,&bad,0)==AIOS_FOREIGN);
    memset(&bad,0,sizeof(bad));CHECK(aios_authority_retire(a,&bad,0)==AIOS_FOREIGN);
    CHECK(aios_authority_retire(a,&t[0],5)==AIOS_INVALID);       /* stays outstanding */
    /* Retire out of order; a duplicate cannot free the lane's next owner. */
    CHECK(aios_authority_retire(a,&t[1],4)==AIOS_OK);
    CHECK(aios_authority_acquire(a,100,2,&extra)==AIOS_OK && extra.reserved==t[1].reserved);
    CHECK(aios_authority_ticket_lane(a,&extra,&again)==AIOS_OK && again.generation==2);
    CHECK(aios_authority_retire(a,&t[1],0)==AIOS_FOREIGN);
    CHECK(aios_authority_ticket_lane(a,&t[1],&again)==AIOS_FOREIGN && again.generation==0);
    /* Another authority's ticket is foreign. */
    aios_authority *b=make(3);
    CHECK(aios_authority_retire(b,&t[0],0)==AIOS_FOREIGN);
    discard(b);
    CHECK(aios_authority_retire(a,&t[0],0)==AIOS_OK && aios_authority_retire(a,&t[2],0)==AIOS_OK);
    CHECK(aios_authority_retire(a,&extra,2)==AIOS_OK);
    aios_counters c;
    CHECK(aios_authority_snapshot(a,NULL,&c,NULL)==AIOS_OK);
    CHECK(c.acquisitions==4 && c.retirements==4 && c.operations==6);
    discard(a);
}
static void test_contraction(void) {
    aios_authority *a=make(4);
    aios_entitlement e=grant(1,100,1000,4,8);
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    aios_ticket t[4],u;
    for(int i=0;i<4;i++)CHECK(aios_authority_acquire(a,100,8,&t[i])==AIOS_OK);
    /* 4 -> 2 with four running: nothing is invalidated, and nothing new starts
       until fewer than two remain. Batch width follows the publication. */
    e=grant(2,101,1000,2,3);CHECK(aios_authority_publish(a,&e,101)==AIOS_OK);
    CHECK(aios_authority_retire(a,&t[0],8)==AIOS_OK);
    CHECK(aios_authority_acquire(a,101,8,&u)==AIOS_BUSY);
    CHECK(aios_authority_retire(a,&t[1],8)==AIOS_OK);
    CHECK(aios_authority_acquire(a,101,8,&u)==AIOS_BUSY);
    CHECK(aios_authority_retire(a,&t[2],8)==AIOS_OK);
    CHECK(aios_authority_acquire(a,101,8,&u)==AIOS_OK && u.width==3 && u.generation==2);
    /* Revoked, expired and closed: outstanding tickets still retire. */
    e=revocation(3,102);CHECK(aios_authority_publish(a,&e,102)==AIOS_OK);
    aios_ticket none;
    CHECK(aios_authority_acquire(a,102,1,&none)==AIOS_REFUSED);
    CHECK(aios_authority_close(a)==AIOS_BUSY && aios_authority_destroy(a)==AIOS_BUSY);
    CHECK(aios_authority_retire(a,&t[3],8)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_BUSY);
    CHECK(aios_authority_retire(a,&u,3)==AIOS_OK);
    aios_lane_status s;CHECK(aios_authority_lanes(a,&s)==AIOS_OK);
    CHECK(s.peak==4 && s.executing==0 && s.exhausted==0);
    discard(a);
}
/* A failed unlock after a grant reports failure and leaves no ticket behind. */
static void test_unlock_failure(void) {
    aios_authority *a=make(2);
    aios_entitlement e=grant(1,100,1000,2,1);
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    aios_ticket t,u;uint32_t n;
    CHECK(aios_authority_acquire(a,100,1,&t)==AIOS_OK);
    tp.fail_unlock=1;
    CHECK(aios_authority_acquire(a,100,1,&u)==AIOS_INTERNAL && u.serial==0);
    test_platform_heal(&tp);
    CHECK(aios_authority_snapshot(a,NULL,NULL,&n)==AIOS_OK && n==1);
    CHECK(aios_authority_acquire(a,100,1,&u)==AIOS_INTERNAL);      /* poisoned */
    CHECK(aios_authority_retire(a,&t,1)==AIOS_OK);
    discard(a);
}
/* ---- seeded walk --------------------------------------------------------- */
static uint64_t rng;
static uint32_t draw(uint32_t n){rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;return (uint32_t)(rng%n);}
#define CAP 7
static uint64_t walk_grants,walk_busy,walk_refused,walk_peak;
static void walk(uint64_t seed) {
    aios_authority *a=make(CAP);
    rng=seed;
    aios_ticket held[CAP],last={0};uint64_t lane_generation[CAP]={0};
    uint32_t n=0;uint64_t now=1000,serial=0;
    aios_entitlement e={0};
    for(int step=0;step<20000;step++) {
        now+=draw(4);
        switch(draw(6)) {
        case 0: {
            /* One draw per statement: argument evaluation order is unspecified. */
            uint32_t permit=draw(4),life=draw(60),lanes=draw(CAP+2),batch=draw(8);
            aios_entitlement next=permit?grant(e.generation+1,now,now+1+life,1+lanes,1+batch):
                                         revocation(e.generation+1,now);
            CHECK(aios_authority_publish(a,&next,now)==AIOS_OK);e=next;
            break;
        }
        case 1: case 2: case 3: {
            uint32_t want=1+draw(12);aios_ticket t;aios_lane lane;
            int rc=aios_authority_acquire(a,now,want,&t);
            if(!e.permitted || now>=e.expires_ns){CHECK(rc==AIOS_REFUSED);walk_refused++;break;}
            if(n>=CAP || n>=e.lane_ceiling){CHECK(rc==AIOS_BUSY);walk_busy++;break;}
            CHECK(rc==AIOS_OK && t.serial==++serial && t.generation==e.generation);
            CHECK(t.width==(want<e.batch_ceiling?want:e.batch_ceiling));
            CHECK(aios_authority_ticket_lane(a,&t,&lane)==AIOS_OK && lane.index<CAP);
            for(uint32_t i=0;i<n;i++)CHECK(held[i].reserved!=t.reserved);
            CHECK(lane.generation==++lane_generation[lane.index]);
            held[n++]=t;walk_grants++;
            if(n>walk_peak)walk_peak=n;
            break;
        }
        case 4:
            if(n) {
                uint32_t i=draw(n);
                CHECK(aios_authority_retire(a,&held[i],draw(held[i].width+1))==AIOS_OK);
                last=held[i];held[i]=held[--n];
            }
            break;
        default:
            if(last.serial)CHECK(aios_authority_retire(a,&last,0)==AIOS_FOREIGN);
        }
        uint32_t executing;aios_counters c;
        CHECK(aios_authority_snapshot(a,NULL,&c,&executing)==AIOS_OK);
        CHECK(executing==n && c.acquisitions==c.retirements+n);
    }
    while(n)CHECK(aios_authority_retire(a,&held[--n],0)==AIOS_OK);
    discard(a);
}
/* ---- races --------------------------------------------------------------- */
#define WORKERS 6
#define LANES 3
#define ITERATIONS 4000
static aios_authority *shared;
static atomic_uint owner[LANES],inflight,granted,busy,refused;
static atomic_int stop;
static void *contender(void *unused) {
    (void)unused;
    for(unsigned i=0;i<ITERATIONS;i++) {
        aios_ticket t;
        int rc=aios_authority_acquire(shared,1000,1+i%16,&t);
        if(rc==AIOS_OK) {
            MUST(t.reserved<LANES && atomic_exchange(&owner[t.reserved],1)==0);
            MUST(atomic_fetch_add(&inflight,1)<LANES);
            MUST(t.generation%2==1);                    /* only grants are odd */
            atomic_fetch_add(&granted,1);
            atomic_fetch_sub(&inflight,1);
            MUST(atomic_exchange(&owner[t.reserved],0)==1);
            MUST(aios_authority_retire(shared,&t,t.width)==AIOS_OK);
            MUST(aios_authority_retire(shared,&t,0)==AIOS_FOREIGN);
        } else if(rc==AIOS_BUSY)atomic_fetch_add(&busy,1);
        else {MUST(rc==AIOS_REFUSED);atomic_fetch_add(&refused,1);}
    }
    return NULL;
}
static void *flapper(void *unused) {
    (void)unused;
    uint64_t generation=1;uint32_t lanes=0;
    do {
        aios_entitlement r=revocation(++generation,1000);
        MUST(aios_authority_publish(shared,&r,1000)==AIOS_OK);
        aios_counters c0,c1;
        MUST(aios_authority_snapshot(shared,NULL,&c0,NULL)==AIOS_OK);
        for(volatile int spin=0;spin<200;spin++){}
        MUST(aios_authority_snapshot(shared,NULL,&c1,NULL)==AIOS_OK);
        MUST(c0.acquisitions==c1.acquisitions);        /* revoked means revoked */
        aios_entitlement g=grant(++generation,1000,2000,1+lanes++%LANES,8);
        MUST(aios_authority_publish(shared,&g,1000)==AIOS_OK);
    } while(!atomic_load(&stop));
    return NULL;
}
static void race(const char *name,int flapping) {
    shared=make(LANES);
    aios_entitlement g=grant(1,1000,2000,LANES,8);
    CHECK(aios_authority_publish(shared,&g,1000)==AIOS_OK);
    atomic_store(&granted,0);atomic_store(&busy,0);atomic_store(&refused,0);atomic_store(&stop,0);
    pthread_t w[WORKERS],f;
    if(flapping)CHECK(pthread_create(&f,NULL,flapper,NULL)==0);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_create(&w[i],NULL,contender,NULL)==0);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_join(w[i],NULL)==0);
    atomic_store(&stop,1);
    if(flapping)CHECK(pthread_join(f,NULL)==0);
    aios_counters c;aios_lane_status s;
    CHECK(aios_authority_snapshot(shared,NULL,&c,NULL)==AIOS_OK);
    CHECK(aios_authority_lanes(shared,&s)==AIOS_OK && s.executing==0 && s.peak<=LANES);
    CHECK(c.acquisitions==atomic_load(&granted) && c.retirements==c.acquisitions);
    CHECK(c.invalid_retirements==c.acquisitions);        /* one duplicate each */
    CHECK(c.busy_refusals==atomic_load(&busy) && c.refusals==atomic_load(&refused));
    CHECK(c.acquisitions+c.busy_refusals+c.refusals==WORKERS*ITERATIONS);
    printf("CONCURRENCY_ARM=%s RESULT=PASS granted=%u busy=%u refused=%u peak_lanes=%u\n",name,
           atomic_load(&granted),atomic_load(&busy),atomic_load(&refused),s.peak);
    discard(shared);
}
/* close races with grants: whatever was granted retires, nothing follows. */
static void *until_refused(void *unused) {
    (void)unused;
    for(;;) {
        aios_ticket t;
        int rc=aios_authority_acquire(shared,1000,1,&t);
        if(rc==AIOS_REFUSED)return NULL;
        if(rc==AIOS_OK)MUST(aios_authority_retire(shared,&t,1)==AIOS_OK);
        else MUST(rc==AIOS_BUSY);
    }
}
static void race_close(void) {
    for(int round=0;round<50;round++) {
        shared=make(LANES);
        aios_entitlement g=grant(1,1000,2000,LANES,8);
        CHECK(aios_authority_publish(shared,&g,1000)==AIOS_OK);
        pthread_t w[WORKERS];
        for(int i=0;i<WORKERS;i++)CHECK(pthread_create(&w[i],NULL,until_refused,NULL)==0);
        int rc=aios_authority_close(shared);
        CHECK(rc==AIOS_OK || rc==AIOS_BUSY);
        for(int i=0;i<WORKERS;i++)CHECK(pthread_join(w[i],NULL)==0);
        aios_counters c;CHECK(aios_authority_snapshot(shared,NULL,&c,NULL)==AIOS_OK);
        CHECK(c.acquisitions==c.retirements);
        discard(shared);
    }
    printf("CONCURRENCY_ARM=lane_close RESULT=PASS rounds=50\n");
}
int main(void) {
    test_arguments();test_identity_and_exclusivity();test_contraction();test_unlock_failure();
    const uint64_t seeds[]={1,42,UINT64_C(0x9e3779b97f4a7c15),2026};
    for(size_t i=0;i<sizeof(seeds)/sizeof(seeds[0]);i++)walk(seeds[i]);
    CHECK(walk_grants>1000 && walk_busy>100 && walk_refused>1000 && walk_peak==CAP);
    printf("COUNTERS lanes grants=%" PRIu64 " busy=%" PRIu64 " refused=%" PRIu64 " peak=%" PRIu64 "\n",
           walk_grants,walk_busy,walk_refused,walk_peak);
    race("lane_contention",0);race("lane_vs_revocation",1);race_close();
    SUITE_END("lanes");
    return 0;
}
