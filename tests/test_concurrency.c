/* Concurrent acquisition and retirement against a publisher that keeps
   granting and revoking. */
#include "aios/api.h"
#include "support/aios_test.h"
#include "support/test_platform.h"
#include <pthread.h>

#define WORKERS 4
#define ITERATIONS 4000
static test_platform tp;
static aios_authority *authority;
static atomic_uint granted,busy,refused,inflight,window_revoked;
static atomic_int stop;

static void *worker(void *unused) {
    (void)unused;
    for(unsigned i=0;i<ITERATIONS;i++){
        aios_ticket t;
        int rc=aios_authority_acquire(authority,1000,1+i%32,&t);
        if(rc==AIOS_OK){
            MUST(atomic_fetch_add(&inflight,1)==0);    /* exclusivity */
            MUST(t.width>=1 && t.width<=8);
            MUST(t.generation%2==1);                    /* only grants are odd */
            atomic_fetch_add(&granted,1);
            MUST(atomic_fetch_sub(&inflight,1)==1);
            MUST(aios_authority_retire(authority,&t,t.width)==AIOS_OK);
        } else if(rc==AIOS_BUSY)atomic_fetch_add(&busy,1);
        else {MUST(rc==AIOS_REFUSED);atomic_fetch_add(&refused,1);}
    }
    return NULL;
}
static void *publisher(void *unused) {
    (void)unused;
    uint64_t generation=1;
    do {
        aios_entitlement g={0};
        g.generation=++generation|1;generation=g.generation;
        g.published_ns=1000;g.expires_ns=2000;g.lane_ceiling=1;g.batch_ceiling=8;g.permitted=1;
        MUST(aios_authority_publish(authority,&g,1000)==AIOS_OK);
        aios_entitlement r={0};
        r.generation=++generation;r.published_ns=1000;r.expires_ns=1001;r.drain=1;
        MUST(aios_authority_publish(authority,&r,1000)==AIOS_OK);
        /* Once a revocation returns, no acquisition may succeed until the
           next grant: the acquisition counter must stand still. */
        aios_counters before,after;
        MUST(aios_authority_snapshot(authority,NULL,&before,NULL)==AIOS_OK);
        for(volatile int spin=0;spin<200;spin++){}
        MUST(aios_authority_snapshot(authority,NULL,&after,NULL)==AIOS_OK);
        MUST(before.acquisitions==after.acquisitions);
        atomic_fetch_add(&window_revoked,1);
    } while(!atomic_load(&stop));
    return NULL;
}
static void arm(const char *name,int with_publisher) {
    aios_platform p=test_platform_init(&tp);
    CHECK(aios_authority_create(&p,&authority)==AIOS_OK);
    aios_entitlement first={0};
    first.generation=1;first.published_ns=1000;first.expires_ns=2000;
    first.lane_ceiling=1;first.batch_ceiling=8;first.permitted=1;
    CHECK(aios_authority_publish(authority,&first,1000)==AIOS_OK);
    atomic_store(&granted,0);atomic_store(&busy,0);atomic_store(&refused,0);
    atomic_store(&stop,0);
    pthread_t w[WORKERS],pub;
    if(with_publisher)CHECK(pthread_create(&pub,NULL,publisher,NULL)==0);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_create(&w[i],NULL,worker,NULL)==0);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_join(w[i],NULL)==0);
    atomic_store(&stop,1);
    if(with_publisher)CHECK(pthread_join(pub,NULL)==0);
    aios_counters c;uint32_t executing=9;
    CHECK(aios_authority_snapshot(authority,NULL,&c,&executing)==AIOS_OK);
    CHECK(executing==0);
    CHECK(c.acquisitions==atomic_load(&granted) && c.retirements==c.acquisitions);
    CHECK(c.busy_refusals==atomic_load(&busy) && c.refusals==atomic_load(&refused));
    CHECK(c.invalid_retirements==0);
    CHECK(atomic_load(&granted)+atomic_load(&busy)+atomic_load(&refused)==WORKERS*ITERATIONS);
    CHECK(aios_authority_close(authority)==AIOS_OK);
    CHECK(aios_authority_destroy(authority)==AIOS_OK);
    printf("CONCURRENCY_ARM=%s RESULT=PASS granted=%u busy=%u refused=%u\n",
           name,atomic_load(&granted),atomic_load(&busy),atomic_load(&refused));
}
int main(void) {
    arm("ticket_contention",0);
    arm("ticket_vs_revocation",1);
    SUITE_END("concurrency");
    return 0;
}
