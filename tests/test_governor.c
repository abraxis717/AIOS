/* S1A regression tests: deterministic resource arithmetic. */
#include "aios/api.h"
#include "support/aios_test.h"
#include <math.h>
#include <string.h>

/* Static storage zeroes the padding, so bytewise rollback comparisons read
   only defined memory. */
static const aios_governor_config BASE={256*MIB,64*MIB,1*MIB,16*MIB,8,4,1,1.0,1.0,16};
static aios_governor_config base_config(void) {
    aios_governor_config c;memcpy(&c,&BASE,sizeof(c));return c;
}
static aios_resource_sample sample_at(uint64_t t) {
    aios_resource_sample s={t,t+1000,512*MIB,8.0,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    return s;
}
/* Quotients above UINT32_MAX used to wrap before being clamped. */
static void test_wide_quotients(void) {
    aios_governor g;
    aios_governor_config c={UINT64_C(1)<<40,0,1,1,1000,64,1,0.0,1.0,16};
    CHECK(aios_governor_init(&g,&c)==AIOS_OK);
    aios_resource_usage u={4,0,4,0};
    aios_resource_sample s=sample_at(100);
    s.available_bytes=(UINT64_C(1)<<32);    /* quotient is exactly 2^32 + 4 */
    s.capacity_cores=64.0;
    aios_entitlement e;
    CHECK(aios_governor_evaluate(&g,&s,&u,100,&e)==AIOS_OK);
    CHECK(e.resident_ceiling==1000);
    CHECK(e.permitted && e.lane_ceiling==4);  /* bounded by resident drones */
    s=sample_at(101);s.available_bytes=UINT64_MAX;
    CHECK(aios_governor_evaluate(&g,&s,&u,101,&e)==AIOS_OK);
    CHECK(e.memory_ceiling_bytes==(UINT64_C(1)<<40));
    CHECK(e.resident_ceiling==1000);
}
/* A newer CRITICAL reading must invalidate older NORMAL readings. */
static void test_replay_after_pressure(void) {
    aios_governor g;aios_governor_config c=base_config();
    CHECK(aios_governor_init(&g,&c)==AIOS_OK);
    aios_resource_usage u={4*MIB,0,4,0};
    aios_entitlement e;
    aios_resource_sample critical=sample_at(200);
    critical.pressure=AIOS_PRESSURE_CRITICAL;
    CHECK(aios_governor_evaluate(&g,&critical,&u,200,&e)==AIOS_OK && !e.permitted);
    aios_resource_sample older=sample_at(150);
    CHECK(aios_governor_evaluate(&g,&older,&u,201,&e)==AIOS_OK);
    CHECK(!e.permitted && e.drain);
    CHECK(g.recovery_count==0);
    aios_resource_sample newer=sample_at(202);
    CHECK(aios_governor_evaluate(&g,&newer,&u,202,&e)==AIOS_OK && e.permitted);
}
/* All lanes in use is not a reason to revoke. */
static void test_full_utilisation(void) {
    aios_governor g;aios_governor_config c=base_config();
    c.max_lanes=2;
    CHECK(aios_governor_init(&g,&c)==AIOS_OK);
    aios_entitlement e;
    for(uint32_t active=0;active<=3;active++){
        aios_resource_usage u={4*MIB,active*16*MIB,4,active};
        aios_resource_sample s=sample_at(100+active);
        CHECK(aios_governor_evaluate(&g,&s,&u,100+active,&e)==AIOS_OK);
        if(active<=2){CHECK(e.permitted && e.lane_ceiling==2 && e.batch_ceiling==16);}
        else {CHECK(!e.permitted && e.drain && !e.lane_ceiling && !e.batch_ceiling);}
    }
}
static void test_rollback_and_errors(void) {
    aios_governor g;
    CHECK(aios_governor_init(&g,&BASE)==AIOS_OK);
    aios_resource_usage u={4*MIB,0,4,0};
    aios_resource_sample s=sample_at(500);
    aios_entitlement e;
    CHECK(aios_governor_evaluate(&g,&s,&u,500,&e)==AIOS_OK && e.permitted);
    aios_governor before;memcpy(&before,&g,sizeof(g));
    aios_entitlement zero;memset(&zero,0,sizeof(zero));
    CHECK(aios_governor_evaluate(&g,&s,NULL,501,&e)==AIOS_INVALID);
    CHECK(memcmp(&e,&zero,sizeof(e))==0);
    CHECK(aios_governor_evaluate(&g,&s,&u,UINT64_MAX,&e)==AIOS_INVALID);
    CHECK(aios_governor_evaluate(&g,&s,&u,499,&e)==AIOS_STALE);
    CHECK(memcmp(&e,&zero,sizeof(e))==0);
    CHECK(aios_governor_evaluate(NULL,&s,&u,501,&e)==AIOS_INVALID);
    CHECK(aios_governor_evaluate(&g,&s,&u,501,NULL)==AIOS_INVALID);
    CHECK(memcmp(&g,&before,sizeof(g))==0);
    g.generation=UINT64_MAX;
    CHECK(aios_governor_evaluate(&g,&s,&u,501,&e)==AIOS_OVERFLOW);
    CHECK(e.generation==0 && !e.permitted);
}
static void test_config_validation(void) {
    aios_governor g;
    aios_governor_config c;
#define BAD(field,value) do { c=base_config();c.field=(value); \
        CHECK(aios_governor_init(&g,&c)==AIOS_INVALID); } while(0)
    BAD(memory_cap_bytes,0);BAD(state_bytes_per_drone,0);BAD(scratch_bytes_per_lane,0);
    BAD(max_drones,0);BAD(max_lanes,0);BAD(recovery_samples,0);BAD(max_batch,0);
    BAD(reserved_cores,-1.0);BAD(reserved_cores,NAN);BAD(reserved_cores,INFINITY);
    BAD(cores_per_lane,0.0);BAD(cores_per_lane,-1.0);BAD(cores_per_lane,NAN);
    c=base_config();
    CHECK(aios_governor_init(NULL,&c)==AIOS_INVALID);
    CHECK(aios_governor_init(&g,NULL)==AIOS_INVALID);
}
/* Non-finite, negative and future-dated telemetry never grants. */
static void test_malformed_samples(void) {
    aios_resource_usage u={4*MIB,0,4,0};
    aios_entitlement e;
    for(unsigned arm=0;arm<8;arm++){
        aios_governor g;aios_governor_config c=base_config();
        CHECK(aios_governor_init(&g,&c)==AIOS_OK);
        aios_resource_sample s=sample_at(100);
        if(arm==0)s.capacity_cores=NAN;
        if(arm==1)s.capacity_cores=INFINITY;
        if(arm==2)s.external_busy_cores=NAN;
        if(arm==3)s.external_busy_cores=-1.0;
        if(arm==4)s.capacity_cores=-1.0;
        if(arm==5)s.timestamp_ns=101;          /* from the future */
        if(arm==6)s.timestamp_ns=0;
        if(arm==7)s.valid_until_ns=100;        /* already lapsed */
        CHECK(aios_governor_evaluate(&g,&s,&u,100,&e)==AIOS_OK);
        CHECK(!e.permitted && e.drain && e.expires_ns>e.published_ns);
    }
    aios_governor g;aios_governor_config c=base_config();
    CHECK(aios_governor_init(&g,&c)==AIOS_OK);
    CHECK(aios_governor_evaluate(&g,NULL,&u,100,&e)==AIOS_OK && !e.permitted);
}
/* Same inputs, same publications, bit for bit. */
static void test_determinism(void) {
    aios_governor a,b;aios_governor_config c=base_config();
    c.recovery_samples=3;
    CHECK(aios_governor_init(&a,&c)==AIOS_OK);
    CHECK(aios_governor_init(&b,&c)==AIOS_OK);
    uint64_t x=UINT64_C(0x9e3779b97f4a7c15);
    for(uint64_t t=1;t<=2000;t++){
        x^=x<<13;x^=x>>7;x^=x<<17;
        aios_resource_sample s=sample_at(t);
        s.available_bytes=(x%1024)*MIB;
        s.external_busy_cores=(double)(x>>10&15);
        s.pressure=(x>>20&7)==0?AIOS_PRESSURE_WARNING:AIOS_PRESSURE_NORMAL;
        aios_resource_usage u={(x>>24&7)*MIB,0,(uint32_t)(x>>24&7),0};
        aios_entitlement ea,eb;
        memset(&ea,0xAA,sizeof(ea));memset(&eb,0x55,sizeof(eb));
        CHECK(aios_governor_evaluate(&a,&s,&u,t,&ea)==AIOS_OK);
        CHECK(aios_governor_evaluate(&b,&s,&u,t,&eb)==AIOS_OK);
        CHECK(ea.generation==t && ea.generation==eb.generation);
        CHECK(ea.permitted==eb.permitted && ea.lane_ceiling==eb.lane_ceiling &&
              ea.resident_ceiling==eb.resident_ceiling &&
              ea.memory_ceiling_bytes==eb.memory_ceiling_bytes &&
              ea.expires_ns==eb.expires_ns && ea.drain==eb.drain);
        CHECK(ea.lane_ceiling<=c.max_lanes && ea.resident_ceiling<=c.max_drones);
        CHECK(ea.memory_ceiling_bytes<=c.memory_cap_bytes);
    }
}
int main(void) {
    test_wide_quotients();test_replay_after_pressure();test_full_utilisation();
    test_rollback_and_errors();test_config_validation();test_malformed_samples();
    test_determinism();
    SUITE_END("governor");
    return 0;
}
