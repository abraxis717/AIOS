/* S1A regression tests: publication ordering, ticket conservation, shutdown,
   locking and error propagation. Uses the deterministic test platform. */
#include "aios/api.h"
#include "support/aios_test.h"
#include "support/test_platform.h"
#include <string.h>

static aios_entitlement grant(uint64_t generation,uint64_t at,uint64_t expires) {
    aios_entitlement e={0};
    e.generation=generation;e.published_ns=at;e.expires_ns=expires;
    e.lane_ceiling=1;e.batch_ceiling=8;e.resident_ceiling=4;e.permitted=1;
    return e;
}
static aios_entitlement revocation(uint64_t generation,uint64_t at) {
    aios_entitlement e={0};
    e.generation=generation;e.published_ns=at;e.expires_ns=at+1;e.drain=1;
    return e;
}
static test_platform tp;
static aios_platform platform;
static aios_authority *make(void) {
    platform=test_platform_init(&tp);
    aios_authority *a=NULL;
    CHECK(aios_authority_create(&platform,&a)==AIOS_OK && a);
    return a;
}
static void discard(aios_authority *a) {
    CHECK(aios_authority_close(a)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_OK);
    CHECK(atomic_load(&tp.mutex_created)==atomic_load(&tp.mutex_destroyed));
    CHECK(atomic_load(&tp.held)==0);
}
/* A revocation sampled before another thread's later acquisition was dropped
   as STALE, leaving the permissive publication in force. */
static void test_revocation_is_never_dropped_for_time(void) {
    aios_authority *a=make();
    aios_entitlement e=grant(1,100,1000),r=revocation(2,200);
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    aios_ticket t,u;
    CHECK(aios_authority_acquire(a,500,1,&t)==AIOS_OK);   /* observes 500 */
    CHECK(aios_authority_publish(a,&r,200)==AIOS_OK);     /* sampled earlier */
    CHECK(aios_authority_acquire(a,500,1,&u)==AIOS_REFUSED);
    CHECK(aios_authority_retire(a,&t,1)==AIOS_OK);
    CHECK(aios_authority_acquire(a,500,1,&u)==AIOS_REFUSED);
    /* A permissive publication already expired at the observed time is STALE. */
    aios_entitlement late=grant(3,210,400);
    CHECK(aios_authority_publish(a,&late,210)==AIOS_STALE);
    aios_entitlement live=grant(3,210,900);
    CHECK(aios_authority_publish(a,&live,210)==AIOS_OK);
    /* The observed clock never moves backwards. */
    CHECK(aios_authority_acquire(a,499,1,&u)==AIOS_STALE);
    CHECK(aios_authority_acquire(a,500,1,&u)==AIOS_OK);
    CHECK(aios_authority_retire(a,&u,0)==AIOS_OK);
    discard(a);
}
static void test_publication_validation(void) {
    aios_authority *a=make();
    aios_entitlement e;
#define REJECT(mutation) do { e=grant(1,100,1000);mutation; \
        CHECK(aios_authority_publish(a,&e,100)==AIOS_INVALID); } while(0)
    REJECT(e.generation=0);REJECT(e.published_ns=101);REJECT(e.expires_ns=100);
    REJECT(e.permitted=2);REJECT(e.drain=2);REJECT(e.drain=1);
    REJECT(e.batch_ceiling=0);REJECT(e.lane_ceiling=0);
    REJECT((e.permitted=0,e.batch_ceiling=1));
    CHECK(aios_authority_publish(a,NULL,100)==AIOS_INVALID);
    CHECK(aios_authority_publish(NULL,&e,100)==AIOS_INVALID);
    aios_counters c;aios_entitlement stored;uint32_t executing=9;
    CHECK(aios_authority_snapshot(a,&stored,&c,&executing)==AIOS_OK);
    CHECK(c.publications==0 && stored.generation==0 && executing==0);
    /* Generation and publication time are strictly ordered. */
    e=grant(5,100,1000);CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    e=grant(5,101,1000);CHECK(aios_authority_publish(a,&e,101)==AIOS_STALE);
    e=grant(4,101,1000);CHECK(aios_authority_publish(a,&e,101)==AIOS_STALE);
    e=grant(6,99,1000);CHECK(aios_authority_publish(a,&e,101)==AIOS_STALE);
    e=revocation(4,101);CHECK(aios_authority_publish(a,&e,101)==AIOS_STALE);
    /* The accepted publication is a private copy. */
    aios_entitlement mine=grant(7,102,1000);
    CHECK(aios_authority_publish(a,&mine,102)==AIOS_OK);
    mine.batch_ceiling=4096;mine.expires_ns=UINT64_MAX;
    CHECK(aios_authority_snapshot(a,&stored,NULL,NULL)==AIOS_OK);
    CHECK(stored.batch_ceiling==8 && stored.expires_ns==1000);
    stored.permitted=0;
    aios_ticket t;CHECK(aios_authority_acquire(a,103,100,&t)==AIOS_OK && t.width==8);
    CHECK(aios_authority_retire(a,&t,8)==AIOS_OK);
    discard(a);
}
static void test_expiry_and_clamp(void) {
    aios_authority *a=make();
    aios_entitlement e=grant(1,100,200);
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    aios_ticket t;
    CHECK(aios_authority_acquire(a,100,3,&t)==AIOS_OK && t.width==3);
    CHECK(aios_authority_retire(a,&t,3)==AIOS_OK);
    CHECK(aios_authority_acquire(a,199,UINT32_MAX,&t)==AIOS_OK && t.width==8);
    CHECK(aios_authority_retire(a,&t,8)==AIOS_OK);
    CHECK(aios_authority_acquire(a,200,1,&t)==AIOS_REFUSED);  /* expiry is exclusive */
    CHECK(t.serial==0 && t.width==0);
    /* Rejected requests never leave a previous ticket in the output. */
    memset(&t,0xFF,sizeof(t));
    CHECK(aios_authority_acquire(a,200,0,&t)==AIOS_INVALID && t.serial==0);
    discard(a);
}
static void test_ticket_rejection(void) {
    aios_authority *a=make(),*b=NULL;
    CHECK(aios_authority_create(&platform,&b)==AIOS_OK);
    aios_entitlement e=grant(1,100,1000);
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    CHECK(aios_authority_publish(b,&e,100)==AIOS_OK);
    aios_ticket ta,tb,bad;
    CHECK(aios_authority_acquire(a,100,4,&ta)==AIOS_OK);
    CHECK(aios_authority_acquire(b,100,4,&tb)==AIOS_OK);
    CHECK(aios_authority_retire(a,&tb,1)==AIOS_FOREIGN);
    bad=ta;bad.serial++;CHECK(aios_authority_retire(a,&bad,1)==AIOS_FOREIGN);
    bad=ta;bad.generation++;CHECK(aios_authority_retire(a,&bad,1)==AIOS_FOREIGN);
    bad=ta;bad.width++;CHECK(aios_authority_retire(a,&bad,1)==AIOS_FOREIGN);
    bad=ta;bad.reserved=1;CHECK(aios_authority_retire(a,&bad,1)==AIOS_FOREIGN);
    bad=(aios_ticket){0};CHECK(aios_authority_retire(a,&bad,0)==AIOS_FOREIGN);
    /* Over-reporting operations is invalid and leaves the ticket outstanding. */
    CHECK(aios_authority_retire(a,&ta,5)==AIOS_INVALID);
    uint32_t executing=0;aios_counters c;
    CHECK(aios_authority_snapshot(a,NULL,&c,&executing)==AIOS_OK);
    CHECK(executing==1 && c.retirements==0 && c.invalid_retirements==7 && c.operations==0);
    CHECK(aios_authority_retire(a,&ta,4)==AIOS_OK);
    CHECK(aios_authority_retire(a,&ta,4)==AIOS_FOREIGN);       /* duplicate */
    aios_ticket next;
    CHECK(aios_authority_acquire(a,101,4,&next)==AIOS_OK);
    CHECK(next.serial>ta.serial);
    CHECK(aios_authority_retire(a,&ta,4)==AIOS_FOREIGN);       /* stale */
    CHECK(aios_authority_retire(a,&next,4)==AIOS_OK);
    CHECK(aios_authority_retire(b,&tb,4)==AIOS_OK);
    CHECK(aios_authority_close(b)==AIOS_OK && aios_authority_destroy(b)==AIOS_OK);
    discard(a);
}
static void test_shutdown_with_outstanding_ticket(void) {
    aios_authority *a=make();
    aios_entitlement e=grant(1,100,1000);
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_BUSY);             /* not yet closed */
    aios_ticket t,u;
    CHECK(aios_authority_acquire(a,100,2,&t)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_BUSY);
    CHECK(aios_authority_destroy(a)==AIOS_BUSY);
    CHECK(aios_authority_acquire(a,101,1,&u)==AIOS_REFUSED);
    aios_entitlement again=grant(2,102,1000);
    CHECK(aios_authority_publish(a,&again,102)==AIOS_REFUSED);
    CHECK(aios_authority_retire(a,&t,2)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_OK);                  /* idempotent */
    CHECK(aios_authority_destroy(a)==AIOS_OK);
    CHECK(atomic_load(&tp.mutex_created)==atomic_load(&tp.mutex_destroyed));
}
/* The core takes no clock reading and holds no mutex while a ticket is out. */
static void test_no_lock_across_execution_and_no_clock(void) {
    aios_authority *a=make();
    aios_entitlement e=grant(1,100,1000);
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    for(int i=0;i<64;i++){
        aios_ticket t;
        CHECK(aios_authority_acquire(a,100,1,&t)==AIOS_OK);
        CHECK(atomic_load(&tp.held)==0);
        CHECK(aios_authority_retire(a,&t,1)==AIOS_OK);
        CHECK(atomic_load(&tp.held)==0);
    }
    CHECK(atomic_load(&tp.clock_reads)==0);
    discard(a);
}
static void test_platform_failures(void) {
    platform=test_platform_init(&tp);
    aios_authority *a=(aios_authority*)1;
    tp.fail_create=1;
    CHECK(aios_authority_create(&platform,&a)==AIOS_INTERNAL && a==NULL);
    aios_platform incomplete=platform;incomplete.mutex_unlock=NULL;
    a=(aios_authority*)1;
    CHECK(aios_authority_create(&incomplete,&a)==AIOS_INVALID && a==NULL);
    CHECK(aios_authority_create(&platform,&a)==AIOS_OK);
    aios_entitlement e=grant(1,100,1000);
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    tp.fail_lock=1;
    aios_ticket t;aios_entitlement r=revocation(2,101);
    CHECK(aios_authority_acquire(a,101,1,&t)==AIOS_INTERNAL && t.serial==0);
    CHECK(aios_authority_publish(a,&r,101)==AIOS_INTERNAL);
    CHECK(aios_authority_close(a)==AIOS_INTERNAL);
    CHECK(aios_authority_destroy(a)==AIOS_INTERNAL);
    tp.fail_lock=0;
    /* An unlock failure grants nothing and poisons the authority. */
    tp.fail_unlock=1;
    CHECK(aios_authority_acquire(a,101,1,&t)==AIOS_INTERNAL && t.serial==0);
    test_platform_heal(&tp);
    aios_counters c;uint32_t executing=9;
    CHECK(aios_authority_snapshot(a,NULL,&c,&executing)==AIOS_OK);
    CHECK(executing==0 && c.acquisitions==0);
    CHECK(aios_authority_acquire(a,102,1,&t)==AIOS_INTERNAL);
    aios_entitlement n=grant(3,102,1000);
    CHECK(aios_authority_publish(a,&n,102)==AIOS_INTERNAL);
    discard(a);
}
int main(void) {
    test_revocation_is_never_dropped_for_time();test_publication_validation();
    test_expiry_and_clamp();test_ticket_rejection();
    test_shutdown_with_outstanding_ticket();test_no_lock_across_execution_and_no_clock();
    test_platform_failures();
    SUITE_END("authority");
    return 0;
}
