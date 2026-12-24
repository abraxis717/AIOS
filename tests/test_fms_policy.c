/* S1B: freshness, expiry, classification, headroom, hysteresis, contraction. */
#include "aios/fms.h"
#include "support/aios_test.h"
#include <string.h>

/* cap 256M, reserve 64M, 1M per drone, 16M per lane, 8 drones, 4 lanes,
   3 recovery samples, 1 reserved core, 1 core per lane, batch 16. */
static const aios_fms_config CFG={
    {256*MIB,64*MIB,1*MIB,16*MIB,8,4,3,1.0,1.0,16},
    100,32*MIB,16*MIB
};
static aios_resource_sample sample_at(uint64_t t) {
    aios_resource_sample s={t,t+1000,512*MIB,5.0,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    return s;
}
static aios_resource_usage usage_of(uint32_t drones) {
    aios_resource_usage u={drones*MIB,0,drones,0};
    return u;
}
static aios_entitlement step(aios_fms_policy *p,const aios_resource_sample *s,
                             uint32_t drones,uint64_t now) {
    aios_resource_usage u=usage_of(drones);
    aios_entitlement e;
    CHECK(aios_fms_policy_evaluate(p,s,&u,now,&e)==AIOS_OK);
    return e;
}
static void recover(aios_fms_policy *p,uint32_t drones,uint64_t from) {
    for(uint64_t t=from;t<from+CFG.governor.recovery_samples;t++){
        aios_resource_sample s=sample_at(t);
        step(p,&s,drones,t);
    }
}
static void test_config(void) {
    aios_fms_policy p;aios_fms_config c=CFG;
    CHECK(aios_fms_policy_init(&p,&c)==AIOS_OK);
    c.max_sample_age_ns=0;CHECK(aios_fms_policy_init(&p,&c)==AIOS_INVALID);
    c=CFG;c.critical_available_bytes=c.warning_available_bytes+1;
    CHECK(aios_fms_policy_init(&p,&c)==AIOS_INVALID);
    c=CFG;c.governor.max_drones=0;CHECK(aios_fms_policy_init(&p,&c)==AIOS_INVALID);
    CHECK(aios_fms_policy_init(NULL,&CFG)==AIOS_INVALID);
    CHECK(aios_fms_policy_init(&p,NULL)==AIOS_INVALID);
}
static void test_recovery_without_premature_admission(void) {
    aios_fms_policy p;CHECK(aios_fms_policy_init(&p,&CFG)==AIOS_OK);
    for(uint64_t t=10;t<12;t++){
        aios_resource_sample s=sample_at(t);
        aios_entitlement e=step(&p,&s,0,t);
        CHECK(e.drain && !e.permitted && e.resident_ceiling==0);
        CHECK(p.status.reason==AIOS_FMS_RECOVERING);
    }
    aios_resource_sample s=sample_at(12);
    aios_entitlement e=step(&p,&s,0,12);
    /* Healthy with nothing resident: admission only, no execution. */
    CHECK(!e.drain && !e.permitted && e.resident_ceiling==8);
    CHECK(!e.lane_ceiling && !e.batch_ceiling);
    CHECK(e.expires_ns==12+CFG.max_sample_age_ns);
    CHECK(p.status.reason==AIOS_FMS_ADMISSION_ONLY);
    s=sample_at(13);e=step(&p,&s,2,13);
    CHECK(!e.drain && e.permitted && e.lane_ceiling==2 && e.batch_ceiling==16);
    CHECK(p.status.reason==AIOS_FMS_GRANTED);
}
static void test_freshness(void) {
    aios_fms_policy p;CHECK(aios_fms_policy_init(&p,&CFG)==AIOS_OK);
    recover(&p,4,100);
    /* The horizon caps an over-generous valid_until. */
    aios_resource_sample s=sample_at(110);s.valid_until_ns=UINT64_MAX;
    aios_entitlement e=step(&p,&s,4,110);
    CHECK(e.permitted && e.expires_ns==210);
    s=sample_at(115);s.valid_until_ns=130;                 /* shorter wins */
    e=step(&p,&s,4,115);CHECK(e.permitted && e.expires_ns==130);
    /* Each untrusted or unusable sample revokes, with its reason. */
#define REVOKES(mutation,why,now) do { \
        aios_fms_policy q;memcpy(&q,&p,sizeof(q)); \
        s=sample_at(120);mutation; \
        e=step(&q,&s,4,(now)); \
        CHECK(e.drain && !e.permitted && e.resident_ceiling==0); \
        CHECK(q.status.reason==(why)); \
        CHECK(q.status.contractions==p.status.contractions+1); \
    } while(0)
    REVOKES(s.quality=AIOS_SAMPLE_PENDING,AIOS_FMS_UNTRUSTED_SAMPLE,120);
    REVOKES(s.quality=AIOS_SAMPLE_STALE,AIOS_FMS_UNTRUSTED_SAMPLE,120);
    REVOKES(s.quality=AIOS_SAMPLE_INVALID,AIOS_FMS_UNTRUSTED_SAMPLE,120);
    REVOKES(s.timestamp_ns=121,AIOS_FMS_UNTRUSTED_SAMPLE,120);
    REVOKES(s.external_busy_cores=-1,AIOS_FMS_UNTRUSTED_SAMPLE,120);
    REVOKES((void)0,AIOS_FMS_EXPIRED_SAMPLE,220);
    REVOKES(s.timestamp_ns=115,AIOS_FMS_REPLAYED_SAMPLE,120);
    REVOKES(s.pressure=AIOS_PRESSURE_WARNING,AIOS_FMS_PRESSURE,120);
    REVOKES(s.pressure=AIOS_PRESSURE_CRITICAL,AIOS_FMS_PRESSURE,120);
    REVOKES(s.pressure=AIOS_PRESSURE_UNKNOWN,AIOS_FMS_PRESSURE,120);
    REVOKES(s.available_bytes=8*MIB,AIOS_FMS_PRESSURE,120);
    REVOKES(s.external_busy_cores=4.5,AIOS_FMS_NO_HEADROOM,120);
    aios_fms_policy q;memcpy(&q,&p,sizeof(q));
    e=step(&q,NULL,4,120);
    CHECK(e.drain && q.status.reason==AIOS_FMS_NO_SAMPLE);
}
static void test_classification(void) {
    aios_resource_sample s=sample_at(1);
#define CLASSIFY(bytes,reported,expected) do { \
        s.available_bytes=(bytes);s.pressure=(aios_pressure)(reported); \
        CHECK(aios_fms_classify(&CFG,&s)==(expected)); } while(0)
    CLASSIFY(64*MIB,AIOS_PRESSURE_NORMAL,AIOS_PRESSURE_NORMAL);
    CLASSIFY(32*MIB,AIOS_PRESSURE_NORMAL,AIOS_PRESSURE_NORMAL);   /* floor is exclusive */
    CLASSIFY(32*MIB-1,AIOS_PRESSURE_NORMAL,AIOS_PRESSURE_WARNING);
    CLASSIFY(16*MIB-1,AIOS_PRESSURE_NORMAL,AIOS_PRESSURE_CRITICAL);
    CLASSIFY(512*MIB,AIOS_PRESSURE_WARNING,AIOS_PRESSURE_WARNING);
    CLASSIFY(8*MIB,AIOS_PRESSURE_WARNING,AIOS_PRESSURE_CRITICAL);
    CLASSIFY(512*MIB,AIOS_PRESSURE_CRITICAL,AIOS_PRESSURE_CRITICAL);
    CLASSIFY(512*MIB,AIOS_PRESSURE_UNKNOWN,AIOS_PRESSURE_UNKNOWN);
    CLASSIFY(24*MIB,AIOS_PRESSURE_UNKNOWN,AIOS_PRESSURE_WARNING);
    CLASSIFY(512*MIB,3,AIOS_PRESSURE_UNKNOWN);                  /* not a level */
    aios_fms_config off=CFG;off.warning_available_bytes=0;off.critical_available_bytes=0;
    s.available_bytes=0;s.pressure=AIOS_PRESSURE_NORMAL;
    CHECK(aios_fms_classify(&off,&s)==AIOS_PRESSURE_NORMAL);
}
static void test_lapsed_evidence_restarts_recovery(void) {
    aios_fms_policy p;CHECK(aios_fms_policy_init(&p,&CFG)==AIOS_OK);
    aios_resource_sample s=sample_at(100);step(&p,&s,4,100);
    s=sample_at(101);step(&p,&s,4,101);
    CHECK(p.status.recovery_count==2);
    s=sample_at(500);aios_entitlement e=step(&p,&s,4,500);     /* gap > horizon */
    CHECK(!e.permitted && e.drain && p.status.recovery_count==1);
    s=sample_at(599);step(&p,&s,4,599);                        /* inside horizon */
    s=sample_at(600);e=step(&p,&s,4,600);
    CHECK(e.permitted && p.status.recovery_count==3);
    /* Contraction restarts hysteresis from zero. */
    s=sample_at(601);s.pressure=AIOS_PRESSURE_CRITICAL;step(&p,&s,4,601);
    CHECK(p.status.recovery_count==0 && p.status.contractions==1);
    for(uint64_t t=602;t<604;t++){
        s=sample_at(t);e=step(&p,&s,4,t);CHECK(e.drain && e.resident_ceiling==0);
    }
    s=sample_at(604);e=step(&p,&s,4,604);CHECK(e.permitted);
}
static void test_headroom_and_contraction(void) {
    aios_fms_policy p;CHECK(aios_fms_policy_init(&p,&CFG)==AIOS_OK);
    recover(&p,4,100);
    /* CPU contraction narrows lanes without revoking. */
    aios_resource_sample s=sample_at(110);s.external_busy_cores=2.0;
    aios_entitlement e=step(&p,&s,4,110);
    CHECK(e.permitted && e.lane_ceiling==2 && e.batch_ceiling==16);
    s=sample_at(111);s.external_busy_cores=3.0;
    e=step(&p,&s,4,111);CHECK(e.permitted && e.lane_ceiling==1);
    s=sample_at(112);e=step(&p,&s,4,112);CHECK(e.permitted && e.lane_ceiling==4);
    /* Memory headroom: 64M reserve + 36M slack leaves 4M resident + 36M, of
       which one lane's 16M is held back from residents. */
    s=sample_at(113);s.available_bytes=100*MIB;
    e=step(&p,&s,4,113);
    CHECK(e.memory_ceiling_bytes==40*MIB && e.resident_ceiling==8 && e.lane_ceiling==2);
    s=sample_at(114);s.available_bytes=(64+17)*MIB;      /* 21M ceiling */
    e=step(&p,&s,4,114);
    CHECK(e.resident_ceiling==5 && e.lane_ceiling==1);
    s=sample_at(115);s.available_bytes=(64+15)*MIB;      /* no lane fits */
    e=step(&p,&s,4,115);
    CHECK(e.drain && e.resident_ceiling==0 && p.status.reason==AIOS_FMS_NO_HEADROOM);
}
static void test_rollback(void) {
    aios_fms_policy p;CHECK(aios_fms_policy_init(&p,&CFG)==AIOS_OK);
    recover(&p,4,100);
    aios_fms_policy before;memcpy(&before,&p,sizeof(p));
    aios_resource_sample s=sample_at(200);
    aios_resource_usage u=usage_of(4);
    aios_entitlement e;
    CHECK(aios_fms_policy_evaluate(&p,&s,&u,50,&e)==AIOS_STALE && e.generation==0);
    CHECK(aios_fms_policy_evaluate(&p,&s,NULL,200,&e)==AIOS_INVALID);
    CHECK(aios_fms_policy_evaluate(&p,&s,&u,UINT64_MAX,&e)==AIOS_INVALID);
    CHECK(aios_fms_policy_evaluate(&p,&s,&u,200,NULL)==AIOS_INVALID);
    CHECK(aios_fms_policy_evaluate(NULL,&s,&u,200,&e)==AIOS_INVALID);
    CHECK(memcmp(&before,&p,sizeof(p))==0);
}
int main(void) {
    test_config();test_recovery_without_premature_admission();test_freshness();
    test_classification();test_lapsed_evidence_restarts_recovery();
    test_headroom_and_contraction();test_rollback();
    SUITE_END("fms_policy");
    return 0;
}
