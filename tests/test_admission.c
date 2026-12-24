/* S1D: the FMS governor coupled to the bounded drone registry. */
#include "aios/fms.h"
#include "support/aios_test.h"
#include "support/test_platform.h"
#include <string.h>

/* 1M per drone, 16M per lane, up to 6 drones, 1 lane, 2 recovery samples. */
static const aios_fms_config CFG={
    {256*MIB,64*MIB,1*MIB,16*MIB,6,1,2,0.0,1.0,16},100,0,0
};
static test_platform tp;
static aios_authority *authority;
static aios_registry *registry;
static aios_fms *fms;
static uint64_t now_ns;

static void setup(uint32_t capacity) {
    aios_platform p=test_platform_init(&tp);
    CHECK(aios_authority_create(&p,&authority)==AIOS_OK);
    CHECK(aios_registry_create(&p,capacity,&registry)==AIOS_OK);
    CHECK(aios_registry_bind(registry,authority)==AIOS_OK);
    CHECK(aios_fms_create(&CFG,authority,&fms)==AIOS_OK);
    now_ns=100;
}
static void teardown(void) {
    CHECK(aios_fms_destroy(fms)==AIOS_OK);
    CHECK(aios_registry_destroy(registry)==AIOS_OK);
    CHECK(aios_authority_close(authority)==AIOS_OK);
    CHECK(aios_authority_destroy(authority)==AIOS_OK);
    CHECK(atomic_load(&tp.mutex_created)==atomic_load(&tp.mutex_destroyed));
}
/* One sample with the given slack above the host reserve. */
static aios_entitlement tick_slack(uint64_t slack,aios_pressure pressure) {
    now_ns++;
    aios_resource_sample s={now_ns,now_ns+1000,64*MIB+slack,4.0,0.0,pressure,AIOS_SAMPLE_FRESH};
    aios_entitlement e;
    CHECK(aios_fms_tick(fms,&s,NULL,now_ns,&e)==AIOS_OK);
    return e;
}
static aios_entitlement healthy(void) {return tick_slack(192*MIB,AIOS_PRESSURE_NORMAL);}
static aios_entitlement critical(void) {return tick_slack(192*MIB,AIOS_PRESSURE_CRITICAL);}
static void recover(void) {healthy();healthy();}
static uint32_t count(void) {
    uint32_t n=99;CHECK(aios_registry_count(registry,&n)==AIOS_OK);return n;
}
static void conserved(void) {
    aios_admission_counters c;
    CHECK(aios_registry_counters(registry,&c)==AIOS_OK);
    CHECK(c.admissions-c.retirements==count());
}

static void test_recovery_gates_admission(void) {
    setup(8);
    aios_drone d;
    CHECK(aios_registry_admit_entitled(registry,now_ns,&d)==AIOS_REFUSED); /* nothing yet */
    aios_entitlement e=healthy();
    CHECK(e.drain && aios_registry_admit_entitled(registry,now_ns,&d)==AIOS_REFUSED);
    CHECK(d.registry_id==0);
    e=healthy();
    CHECK(!e.drain && !e.permitted && e.resident_ceiling==6);
    CHECK(aios_registry_admit_entitled(registry,now_ns,&d)==AIOS_OK);
    e=healthy();
    CHECK(e.permitted);                          /* a resident drone can now run */
    CHECK(aios_registry_retire(registry,d)==AIOS_OK);
    conserved();teardown();
}
static void test_no_bypass_and_binding_rules(void) {
    aios_platform p=test_platform_init(&tp);
    aios_authority *a=NULL,*b=NULL;aios_registry *r=NULL,*r2=NULL;aios_drone d;
    CHECK(aios_authority_create(&p,&a)==AIOS_OK);
    CHECK(aios_authority_create(&p,&b)==AIOS_OK);
    CHECK(aios_registry_create(&p,4,&r)==AIOS_OK);
    CHECK(aios_registry_create(&p,4,&r2)==AIOS_OK);
    CHECK(aios_registry_admit_entitled(r,100,&d)==AIOS_INVALID);     /* unbound */
    CHECK(aios_registry_admit(r,4,&d)==AIOS_OK);
    CHECK(aios_registry_bind(r,a)==AIOS_BUSY);                  /* not empty */
    CHECK(aios_registry_retire(r,d)==AIOS_OK);
    CHECK(aios_registry_bind(r,a)==AIOS_OK);
    CHECK(aios_registry_bind(r,b)==AIOS_BUSY);
    CHECK(aios_registry_bind(r2,a)==AIOS_BUSY);       /* one registry per authority */
    CHECK(aios_registry_admit(r,4,&d)==AIOS_REFUSED);              /* no bypass */
    CHECK(aios_authority_close(a)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_BUSY);                  /* still bound */
    CHECK(aios_registry_bind(r2,a)==AIOS_REFUSED);
    CHECK(aios_registry_destroy(r)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_OK);
    aios_fms *f=NULL;
    CHECK(aios_fms_create(&CFG,b,&f)==AIOS_OK);
    CHECK(aios_registry_bind(r2,b)==AIOS_BUSY);   /* accounting fixed at creation */
    CHECK(aios_registry_bind(NULL,b)==AIOS_INVALID);
    CHECK(aios_fms_destroy(f)==AIOS_OK);
    CHECK(aios_authority_close(b)==AIOS_OK && aios_authority_destroy(b)==AIOS_OK);
    CHECK(aios_registry_destroy(r2)==AIOS_OK);
}
static void test_accounting_source_and_lifetimes(void) {
    setup(8);
    aios_resource_usage u={0};aios_entitlement e;
    CHECK(aios_fms_tick(fms,NULL,&u,101,&e)==AIOS_INVALID);  /* registry owns it */
    CHECK(aios_registry_destroy(registry)==AIOS_BUSY);      /* FMS reads it */
    recover();
    aios_drone d;CHECK(aios_registry_admit_entitled(registry,now_ns,&d)==AIOS_OK);
    CHECK(aios_fms_destroy(fms)==AIOS_OK);
    CHECK(aios_registry_destroy(registry)==AIOS_BUSY);      /* resident drone */
    aios_drone refused;
    CHECK(aios_registry_admit_entitled(registry,now_ns,&refused)==AIOS_REFUSED);
    CHECK(aios_registry_retire(registry,d)==AIOS_OK);
    CHECK(aios_fms_create(&CFG,authority,&fms)==AIOS_OK);
    teardown();
}
static void test_capacity_and_memory_exhaustion(void) {
    setup(8);recover();
    aios_drone d[8];
    for(int i=0;i<6;i++)CHECK(aios_registry_admit_entitled(registry,now_ns,&d[i])==AIOS_OK);
    CHECK(aios_registry_admit_entitled(registry,now_ns,&d[6])==AIOS_REFUSED); /* max_drones */
    for(int i=0;i<6;i++)for(int k=i+1;k<6;k++)CHECK(d[i].slot!=d[k].slot);
    for(int i=0;i<6;i++)CHECK(aios_registry_retire(registry,d[i])==AIOS_OK);
    CHECK(aios_registry_retire(registry,d[0])==AIOS_STALE);     /* duplicate */
    conserved();
    /* Memory: 19M slack with nothing resident leaves room for 3 drones beside
       one 16M lane. */
    aios_entitlement e=tick_slack(19*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(e.resident_ceiling==3);
    for(int i=0;i<3;i++)CHECK(aios_registry_admit_entitled(registry,now_ns,&d[i])==AIOS_OK);
    CHECK(aios_registry_admit_entitled(registry,now_ns,&d[3])==AIOS_REFUSED);
    e=tick_slack(15*MIB,AIOS_PRESSURE_NORMAL);       /* not even a lane fits */
    CHECK(e.drain && e.resident_ceiling==0 && count()==3);
    for(int i=0;i<3;i++)CHECK(aios_registry_retire(registry,d[i])==AIOS_OK);
    teardown();
    /* Registry capacity below the entitlement ceiling still binds. */
    setup(2);recover();
    CHECK(aios_registry_admit_entitled(registry,now_ns,&d[0])==AIOS_OK);
    CHECK(aios_registry_admit_entitled(registry,now_ns,&d[1])==AIOS_OK);
    CHECK(aios_registry_admit_entitled(registry,now_ns,&d[2])==AIOS_REFUSED);
    aios_admission_counters c;CHECK(aios_registry_counters(registry,&c)==AIOS_OK);
    CHECK(c.admissions==2 && c.refusals==1 && c.retirements==0);
    CHECK(aios_registry_retire(registry,d[0])==AIOS_OK);
    CHECK(aios_registry_retire(registry,d[1])==AIOS_OK);
    teardown();
}
static void test_contraction_preserves_state_and_pending_work(void) {
    setup(8);recover();
    aios_drone busy,idle,refused;
    CHECK(aios_registry_admit_entitled(registry,now_ns,&busy)==AIOS_OK);
    CHECK(aios_registry_admit_entitled(registry,now_ns,&idle)==AIOS_OK);
    healthy();
    aios_ticket t,u;
    CHECK(aios_registry_begin(registry,busy)==AIOS_OK);
    CHECK(aios_authority_acquire(authority,now_ns,8,&t)==AIOS_OK);
    aios_entitlement e=critical();
    CHECK(e.drain && e.resident_ceiling==0 && e.lane_ceiling==0 && e.batch_ceiling==0);
    CHECK(aios_registry_admit_entitled(registry,now_ns,&refused)==AIOS_REFUSED);
    CHECK(aios_authority_acquire(authority,now_ns,8,&u)==AIOS_REFUSED);
    CHECK(count()==2);                                    /* nothing evicted */
    CHECK(aios_registry_retire(registry,busy)==AIOS_BUSY); /* work still pending */
    CHECK(aios_authority_retire(authority,&t,8)==AIOS_OK); /* after revocation */
    CHECK(aios_registry_end(registry,busy)==AIOS_OK);
    CHECK(aios_registry_retire(registry,idle)==AIOS_OK);   /* after revocation */
    e=healthy();
    CHECK(e.drain && aios_registry_admit_entitled(registry,now_ns,&refused)==AIOS_REFUSED);
    e=healthy();
    CHECK(e.permitted && count()==1);
    CHECK(aios_registry_begin(registry,busy)==AIOS_OK);    /* same identity */
    CHECK(aios_registry_end(registry,busy)==AIOS_OK);
    CHECK(aios_registry_retire(registry,busy)==AIOS_OK);
    conserved();teardown();
}
static void test_expiry(void) {
    setup(8);recover();
    uint64_t sampled=now_ns;
    aios_drone d;
    CHECK(aios_registry_admit_entitled(registry,sampled+99,&d)==AIOS_OK);
    CHECK(aios_registry_retire(registry,d)==AIOS_OK);
    CHECK(aios_registry_admit_entitled(registry,sampled+100,&d)==AIOS_REFUSED);
    CHECK(aios_registry_admit_entitled(registry,sampled+99,&d)==AIOS_STALE);
    teardown();
}
/* Slack measured before an admission must not be spent twice. */
static void test_headroom_predating_admission(void) {
    setup(8);
    tick_slack(18*MIB,AIOS_PRESSURE_NORMAL);
    aios_entitlement e=tick_slack(18*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(e.resident_ceiling==2);
    uint64_t sampled=now_ns+1;                  /* measured now, delivered late */
    aios_drone a,b,c;
    CHECK(aios_registry_admit_entitled(registry,now_ns+5,&a)==AIOS_OK);
    CHECK(aios_registry_admit_entitled(registry,now_ns+5,&b)==AIOS_OK);
    aios_resource_sample s={sampled,sampled+1000,64*MIB+18*MIB,4.0,0.0,
                            AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    CHECK(aios_fms_tick(fms,&s,NULL,now_ns+6,&e)==AIOS_OK);
    CHECK(!e.drain && e.resident_ceiling==2);   /* not 2 residents + 2 more */
    CHECK(aios_registry_admit_entitled(registry,now_ns+6,&c)==AIOS_REFUSED);
    now_ns+=6;
    e=tick_slack(18*MIB,AIOS_PRESSURE_NORMAL); /* measured after them: counts */
    CHECK(e.resident_ceiling==4);
    CHECK(aios_registry_retire(registry,a)==AIOS_OK);
    CHECK(aios_registry_retire(registry,b)==AIOS_OK);
    teardown();
}
static void test_unlock_failure_admits_nothing(void) {
    setup(8);recover();
    aios_drone d;
    tp.fail_unlock=1;          /* the first unlock in the call: registry peek */
    CHECK(aios_registry_admit_entitled(registry,now_ns,&d)==AIOS_INTERNAL);
    CHECK(d.registry_id==0);
    test_platform_heal(&tp);
    CHECK(count()==0);
    conserved();teardown();
}
/* A registry mutex that stays locked, either side of the commit. */
static void test_registry_unlock_failure_poisons(void) {
    aios_drone d;aios_ticket t;aios_entitlement e;
    setup(8);recover();
    tp.unlocks_before_failure=1;tp.fail_unlock=1;  /* the unlock after the insert */
    CHECK(aios_registry_admit_entitled(registry,now_ns,&d)==AIOS_INTERNAL);
    CHECK(d.registry_id==0);
    test_platform_heal(&tp);
    CHECK(count()==0);
    CHECK(aios_authority_acquire(authority,now_ns,1,&t)==AIOS_INTERNAL);
    conserved();teardown();
    setup(8);recover();
    CHECK(aios_registry_admit_entitled(registry,now_ns,&d)==AIOS_OK);
    now_ns++;
    aios_resource_sample s={now_ns,now_ns+1000,256*MIB,4.0,0.0,
                            AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    tp.fail_unlock=1;                    /* the registry unlock inside the tick */
    CHECK(aios_fms_tick(fms,&s,NULL,now_ns,&e)==AIOS_INTERNAL && e.generation==0);
    test_platform_heal(&tp);
    CHECK(aios_authority_acquire(authority,now_ns,1,&t)==AIOS_INTERNAL);
    CHECK(aios_registry_retire(registry,d)==AIOS_OK);
    teardown();
}
int main(void) {
    test_registry_unlock_failure_poisons();
    test_recovery_gates_admission();test_no_bypass_and_binding_rules();
    test_accounting_source_and_lifetimes();test_capacity_and_memory_exhaustion();
    test_contraction_preserves_state_and_pending_work();test_expiry();
    test_headroom_predating_admission();test_unlock_failure_admits_nothing();
    SUITE_END("admission");
    return 0;
}
