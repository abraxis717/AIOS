/* Graduated WARNING contraction, compared with the strict S1 policy. */
#include "support/aios_test.h"
#include "support/test_platform.h"
#include "aios/fms.h"
#include <string.h>

#define STEP 100
static test_platform tp;
static aios_authority *a;static aios_registry *r;static aios_fms *f;
static aios_drone d[4];
static const aios_fms_config CFG={
    {256*MIB,0,MIB,MIB,6,4,3,0.0,1.0,8},50,32*MIB,16*MIB
};
static uint64_t now;
static aios_entitlement tick(uint64_t at,aios_pressure p,uint64_t mib,double cores) {
    now=at;
    aios_resource_sample s={now,now+50,mib*MIB,cores,0.0,p,AIOS_SAMPLE_FRESH};
    aios_entitlement e;
    CHECK(aios_fms_tick(f,&s,NULL,now,&e)==AIOS_OK);
    return e;
}
#define NORMAL AIOS_PRESSURE_NORMAL
#define WARNING AIOS_PRESSURE_WARNING
static void open_runtime(int graduated,uint32_t floor) {
    aios_platform p=test_platform_init(&tp);
    CHECK(aios_authority_create_lanes(&p,4,&a)==AIOS_OK && aios_registry_create(&p,8,&r)==AIOS_OK);
    CHECK(aios_registry_bind(r,a)==AIOS_OK && aios_fms_create(&CFG,a,&f)==AIOS_OK);
    aios_fms_graduated g={STEP,floor,0};
    if(graduated)CHECK(aios_fms_set_graduated(f,&g)==AIOS_OK);
    for(uint64_t t=1000;t<1003;t++)tick(t,NORMAL,128,4);
    for(int i=0;i<4;i++)CHECK(aios_registry_admit_entitled(r,now,&d[i])==AIOS_OK);
    aios_entitlement e=tick(1010,NORMAL,128,4);
    CHECK(e.permitted && e.lane_ceiling==4);
}
static void close_runtime(void) {
    uint32_t n=0;
    CHECK(aios_registry_count(r,&n)==AIOS_OK && n==4);        /* nobody was evicted */
    CHECK(aios_fms_destroy(f)==AIOS_OK);
    for(int i=0;i<4;i++)CHECK(aios_registry_retire(r,d[i])==AIOS_OK);
    CHECK(aios_registry_destroy(r)==AIOS_OK && aios_authority_close(a)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_OK);
}
static aios_fms_demand demand(void) {
    aios_fms_demand x;CHECK(aios_fms_get_demand(f,&x)==AIOS_OK);return x;
}
static aios_fms_status status(void) {
    aios_fms_status s;CHECK(aios_fms_get_status(f,&s)==AIOS_OK);return s;
}
static void test_strict_is_default(void) {
    open_runtime(0,0);
    aios_entitlement e=tick(1020,WARNING,128,4);
    CHECK(e.drain && !e.permitted && status().reason==AIOS_FMS_PRESSURE && status().contractions==1);
    CHECK(demand().contracted==0 && demand().steps==0 && demand().reclaim_requests==1);
    CHECK(tick(1021,NORMAL,128,4).drain && tick(1022,NORMAL,128,4).drain);
    CHECK(tick(1023,NORMAL,128,4).permitted);
    aios_fms_graduated bad={0,1,0};
    CHECK(aios_fms_set_graduated(f,&bad)==AIOS_INVALID);
    bad=(aios_fms_graduated){1,1,1};CHECK(aios_fms_set_graduated(f,&bad)==AIOS_INVALID);
    CHECK(aios_fms_set_graduated(NULL,NULL)==AIOS_INVALID && aios_fms_set_graduated(f,NULL)==AIOS_OK);
    close_runtime();
}
static void test_steps_follow_time_not_samples(void) {
    open_runtime(1,1);
    aios_entitlement e=tick(1020,WARNING,128,4);
    CHECK(e.permitted && !e.drain && e.lane_ceiling==3 && e.batch_ceiling==8);
    CHECK(status().reason==AIOS_FMS_CONTRACTED && status().contractions==0);
    /* No further admission. */
    CHECK(e.resident_ceiling==4);
    aios_drone x;CHECK(aios_registry_admit_entitled(r,now,&x)==AIOS_REFUSED);
    for(uint64_t t=1021;t<1120;t++)CHECK(tick(t,WARNING,128,4).lane_ceiling==3);   /* 99 samples */
    CHECK(tick(1120,WARNING,128,4).lane_ceiling==2);
    for(uint64_t t=1140;t<=1220;t+=20)e=tick(t,WARNING,128,4);
    CHECK(e.lane_ceiling==1 && demand().steps==3);
    for(uint64_t t=1240;t<=2000;t+=20)CHECK(tick(t,WARNING,128,4).lane_ceiling==1); /* floor */
    CHECK(demand().steps==3 && demand().lane_limit==1);
    /* Recovery is hysteretic, holds the reduced ceiling, and restarts when
       interrupted, without another step inside step_ns. */
    CHECK(tick(2010,NORMAL,128,4).lane_ceiling==1 && tick(2011,NORMAL,128,4).lane_ceiling==1);
    CHECK(tick(2012,WARNING,128,4).lane_ceiling==1);
    CHECK(tick(2013,NORMAL,128,4).lane_ceiling==1 && tick(2014,NORMAL,128,4).lane_ceiling==1);
    e=tick(2015,NORMAL,128,4);
    CHECK(e.lane_ceiling==4 && e.permitted && status().reason==AIOS_FMS_GRANTED);
    CHECK(!demand().contracted && status().contractions==0 && demand().reclaim_requests>0);
    close_runtime();
}
static void test_flapping_is_bounded(void) {
    open_runtime(1,1);
    /* WARNING and NORMAL alternating every nanosecond remove one lane per STEP. */
    uint32_t lanes=4;
    for(uint64_t t=1020;t<1020+2*STEP;t++)lanes=tick(t,t%2?NORMAL:WARNING,128,4).lane_ceiling;
    CHECK(lanes==2 && demand().steps==2);
    close_runtime();
}
static void test_fails_closed(void) {
    open_runtime(1,1);
    CHECK(tick(1020,WARNING,128,4).lane_ceiling==3);
    CHECK(tick(1021,AIOS_PRESSURE_CRITICAL,128,4).drain && !demand().contracted);
    /* From zero, WARNING never starts execution. */
    CHECK(tick(1022,WARNING,128,4).drain && tick(1023,WARNING,128,4).drain);
    for(uint64_t t=1030;t<1033;t++)tick(t,NORMAL,128,4);
    CHECK(tick(1033,WARNING,128,4).lane_ceiling==3);
    CHECK(tick(1034,AIOS_PRESSURE_UNKNOWN,128,4).drain);
    for(uint64_t t=1040;t<1043;t++)tick(t,NORMAL,128,4);
    /* A lapsed grant is not continued. */
    CHECK(tick(1200,WARNING,128,4).drain);
    for(uint64_t t=1210;t<1213;t++)tick(t,NORMAL,128,4);
    /* Missing and replayed evidence, and no headroom at all. */
    CHECK(tick(1213,WARNING,128,4).permitted);
    aios_entitlement e;
    CHECK(aios_fms_tick(f,NULL,NULL,1214,&e)==AIOS_OK && e.drain);
    for(uint64_t t=1220;t<1223;t++)tick(t,NORMAL,128,4);
    CHECK(tick(1223,WARNING,128,0).drain);
    close_runtime();
}
static void test_floor_zero_headroom_and_demand(void) {
    open_runtime(1,0);
    /* Real headroom still applies below the graduated limit. */
    CHECK(tick(1020,WARNING,128,2).lane_ceiling==2);
    /* The FMS's own floor raises NORMAL to WARNING and says what is missing. */
    aios_entitlement e=tick(1021,NORMAL,20,4);
    CHECK(e.permitted && e.lane_ceiling==3 && demand().reclaim_bytes==12*MIB);
    for(uint64_t t=1040;t<1420;t+=20)e=tick(t,WARNING,128,4);
    CHECK(e.drain && demand().steps==4 && !demand().contracted);     /* floor 0 */
    close_runtime();
}
/* Fewer cores than running lanes: a lower ceiling, not a revocation. */
static void test_shrink_below_running(void) {
    open_runtime(0,0);
    aios_ticket t[3];
    for(int i=0;i<3;i++)CHECK(aios_authority_acquire(a,now,1,&t[i])==AIOS_OK);
    aios_entitlement e=tick(1020,NORMAL,128,1);
    CHECK(e.permitted && e.lane_ceiling==1);
    aios_ticket u;
    CHECK(aios_authority_retire(a,&t[0],1)==AIOS_OK && aios_authority_acquire(a,now,1,&u)==AIOS_BUSY);
    CHECK(aios_authority_retire(a,&t[1],1)==AIOS_OK && aios_authority_acquire(a,now,1,&u)==AIOS_BUSY);
    CHECK(aios_authority_retire(a,&t[2],1)==AIOS_OK && aios_authority_acquire(a,now,1,&u)==AIOS_OK);
    CHECK(aios_authority_retire(a,&u,1)==AIOS_OK);
    close_runtime();
}
int main(void) {
    test_strict_is_default();test_steps_follow_time_not_samples();test_flapping_is_bounded();
    test_fails_closed();test_floor_zero_headroom_and_demand();test_shrink_below_running();
    SUITE_END("graduated");
    return 0;
}
