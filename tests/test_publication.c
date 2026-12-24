/* S1C: one authoritative publisher and transactional publication. */
#include "aios/fms.h"
#include "support/aios_test.h"
#include "support/test_platform.h"
#include <string.h>

static const aios_fms_config CFG={
    {256*MIB,64*MIB,1*MIB,16*MIB,8,1,2,0.0,1.0,16},100,0,0
};
static test_platform tp;
static aios_authority *authority;
static aios_fms *fms;
static const aios_resource_usage FOUR={4*MIB,0,4,0};

static aios_resource_sample sample_at(uint64_t t) {
    aios_resource_sample s={t,t+1000,512*MIB,4.0,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    return s;
}
static int tick(uint64_t t,aios_entitlement *out) {
    aios_resource_sample s=sample_at(t);
    return aios_fms_tick(fms,&s,&FOUR,t,out);
}
static void setup(void) {
    aios_platform p=test_platform_init(&tp);
    CHECK(aios_authority_create(&p,&authority)==AIOS_OK);
    CHECK(aios_fms_create(&CFG,authority,&fms)==AIOS_OK);
}
static void teardown(void) {
    CHECK(aios_fms_destroy(fms)==AIOS_OK);
    CHECK(aios_authority_close(authority)==AIOS_OK);
    CHECK(aios_authority_destroy(authority)==AIOS_OK);
    CHECK(atomic_load(&tp.held)==0);
}
static void test_single_publisher(void) {
    aios_platform p=test_platform_init(&tp);
    CHECK(aios_authority_create(&p,&authority)==AIOS_OK);
    aios_entitlement direct={7,100,1000,0,4,1,8,1,0};
    CHECK(aios_authority_publish(authority,&direct,100)==AIOS_OK);
    CHECK(aios_fms_create(&CFG,authority,&fms)==AIOS_OK);
    aios_ticket t;
    CHECK(aios_authority_acquire(authority,100,1,&t)==AIOS_REFUSED); /* handover revokes */
    aios_entitlement stored;
    CHECK(aios_authority_snapshot(authority,&stored,NULL,NULL)==AIOS_OK);
    CHECK(stored.generation==8 && stored.drain && !stored.permitted);
    direct.generation=99;
    CHECK(aios_authority_publish(authority,&direct,100)==AIOS_REFUSED);
    aios_fms *second=(aios_fms*)1;
    CHECK(aios_fms_create(&CFG,authority,&second)==AIOS_BUSY && second==NULL);
    aios_entitlement e;
    CHECK(tick(101,&e)==AIOS_OK && e.generation==9);   /* sequence continues */
    CHECK(tick(102,&e)==AIOS_OK && e.generation==10 && e.permitted);
    CHECK(aios_authority_close(authority)==AIOS_OK);
    CHECK(aios_authority_destroy(authority)==AIOS_BUSY);     /* FMS still attached */
    CHECK(aios_fms_destroy(fms)==AIOS_OK);
    CHECK(aios_authority_destroy(authority)==AIOS_OK);
}
static void test_revocation_on_destroy_and_successor(void) {
    setup();
    aios_entitlement e;aios_ticket t,u;
    CHECK(tick(101,&e)==AIOS_OK && !e.permitted);
    CHECK(tick(102,&e)==AIOS_OK && e.permitted);
    CHECK(aios_authority_acquire(authority,102,64,&t)==AIOS_OK && t.width==16);
    CHECK(aios_fms_destroy(fms)==AIOS_OK);
    CHECK(aios_authority_acquire(authority,102,1,&u)==AIOS_REFUSED);
    CHECK(aios_authority_retire(authority,&t,16)==AIOS_OK);
    /* A successor continues the generation sequence and starts recovering. */
    CHECK(aios_fms_create(&CFG,authority,&fms)==AIOS_OK);
    CHECK(tick(103,&e)==AIOS_OK && e.generation>3 && !e.permitted);
    CHECK(tick(104,&e)==AIOS_OK && e.permitted);
    teardown();
}
static void test_in_flight_ticket_across_contraction(void) {
    setup();
    aios_entitlement e;aios_ticket t,u;
    CHECK(tick(101,&e)==AIOS_OK);CHECK(tick(102,&e)==AIOS_OK && e.permitted);
    CHECK(aios_authority_acquire(authority,102,4,&t)==AIOS_OK);
    /* The only lane is in use: still permitted, exclusivity is C/RS's job. */
    CHECK(tick(103,&e)==AIOS_OK && e.permitted && e.lane_ceiling==1);
    CHECK(aios_authority_acquire(authority,103,4,&u)==AIOS_BUSY);
    CHECK(aios_fms_tick(fms,NULL,&FOUR,104,&e)==AIOS_OK && e.drain);
    CHECK(aios_authority_acquire(authority,104,4,&u)==AIOS_REFUSED);
    CHECK(aios_authority_retire(authority,&t,4)==AIOS_OK);
    CHECK(aios_authority_retire(authority,&t,4)==AIOS_FOREIGN);
    teardown();
}
/* A sample can lapse between sampling and publication. */
static void test_time_observed_by_others(void) {
    setup();
    aios_entitlement e;aios_ticket t;
    CHECK(tick(101,&e)==AIOS_OK);CHECK(tick(102,&e)==AIOS_OK && e.permitted);
    CHECK(aios_authority_acquire(authority,5000,1,&t)==AIOS_REFUSED);
    aios_resource_sample s=sample_at(103);
    CHECK(aios_fms_tick(fms,&s,&FOUR,103,&e)==AIOS_OK);
    CHECK(!e.permitted && e.drain && e.published_ns==5000);
    aios_fms_status st;
    CHECK(aios_fms_get_status(fms,&st)==AIOS_OK && st.reason==AIOS_FMS_EXPIRED_SAMPLE);
    teardown();
}
/* Every way a publication can fail leaves policy state as it was. */
static void test_publication_failure_commits_nothing(void) {
    setup();
    aios_entitlement e,stored_before,stored_after;
    CHECK(tick(101,&e)==AIOS_OK);
    aios_fms_status before,after;
    CHECK(aios_fms_get_status(fms,&before)==AIOS_OK && before.recovery_count==1);
    CHECK(aios_authority_snapshot(authority,&stored_before,NULL,NULL)==AIOS_OK);
    tp.fail_lock=1;
    memset(&e,0xFF,sizeof(e));
    CHECK(tick(102,&e)==AIOS_INTERNAL && e.generation==0);
    tp.fail_lock=0;
    CHECK(aios_fms_tick(fms,NULL,NULL,102,&e)==AIOS_INVALID);
    CHECK(aios_fms_tick(fms,NULL,&FOUR,UINT64_MAX,&e)==AIOS_INVALID);
    CHECK(aios_fms_get_status(fms,&after)==AIOS_OK);
    CHECK(memcmp(&before,&after,sizeof(before))==0);
    CHECK(aios_authority_snapshot(authority,&stored_after,NULL,NULL)==AIOS_OK);
    CHECK(memcmp(&stored_before,&stored_after,sizeof(stored_before))==0);
    CHECK(tick(102,&e)==AIOS_OK && e.permitted && e.generation==stored_before.generation+1);
    CHECK(aios_authority_close(authority)==AIOS_OK);
    CHECK(aios_fms_get_status(fms,&before)==AIOS_OK);
    CHECK(tick(103,&e)==AIOS_REFUSED && e.generation==0);
    CHECK(aios_fms_get_status(fms,&after)==AIOS_OK);
    CHECK(memcmp(&before,&after,sizeof(before))==0);
    teardown();
}
static void test_unlock_failure_during_tick(void) {
    setup();
    aios_entitlement e;aios_ticket t;
    CHECK(tick(101,&e)==AIOS_OK);
    tp.fail_unlock=1;
    CHECK(tick(102,&e)==AIOS_INTERNAL && e.generation==0);
    test_platform_heal(&tp);
    CHECK(aios_authority_acquire(authority,102,1,&t)==AIOS_INTERNAL);
    CHECK(tick(103,&e)==AIOS_INTERNAL);
    teardown();
}
static void test_create_validation(void) {
    aios_platform p=test_platform_init(&tp);
    CHECK(aios_authority_create(&p,&authority)==AIOS_OK);
    aios_fms *f=(aios_fms*)1;
    aios_fms_config bad=CFG;bad.max_sample_age_ns=0;
    CHECK(aios_fms_create(&bad,authority,&f)==AIOS_INVALID && f==NULL);
    CHECK(aios_fms_create(NULL,authority,&f)==AIOS_INVALID);
    CHECK(aios_fms_create(&CFG,NULL,&f)==AIOS_INVALID);
    CHECK(aios_fms_create(&CFG,authority,NULL)==AIOS_INVALID);
    CHECK(aios_authority_close(authority)==AIOS_OK);
    CHECK(aios_fms_create(&CFG,authority,&f)==AIOS_REFUSED && f==NULL);
    CHECK(aios_authority_destroy(authority)==AIOS_OK);
}
int main(void) {
    test_single_publisher();test_revocation_on_destroy_and_successor();
    test_in_flight_ticket_across_contraction();test_time_observed_by_others();
    test_publication_failure_commits_nothing();test_unlock_failure_during_tick();
    test_create_validation();
    SUITE_END("publication");
    return 0;
}
