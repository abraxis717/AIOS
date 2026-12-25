/* What the FMS grants on devices: each by its own evidence, less at once, more only after
   several good samples, and never the memory of the host twice. */
#include "support/aios_test.h"
#include "support/device_rig.h"
#include "aios/control.h"
#include <string.h>

static devices_rig_config config(uint32_t devices) {
    devices_rig_config c;memset(&c,0,sizeof(c));
    c.base.lanes=2;c.base.contexts=2;c.base.pool.queue_capacity=8;
    c.devices=devices;
    return c;
}
static aios_device_entitlement tick(devices_rig *r,uint32_t i,const aios_device_sample *s,uint64_t now) {
    aios_device_entitlement e;
    MUST(aios_fms_tick_device(r->d,r->device[i],s,now,&e)==AIOS_OK);
    return e;
}
static uint64_t now(void){return atomic_load(&rig_clock);}
static aios_device_sample good(uint64_t t) {
    aios_device_sample s;memset(&s,0,sizeof(s));
    s.timestamp_ns=t;s.valid_until_ns=t+100;s.state=AIOS_DEVICE_AVAILABLE;s.health=AIOS_HEALTH_GOOD;
    s.pressure=AIOS_PRESSURE_NORMAL;s.available_known=3;s.available_bytes[0]=60*MIB;s.available_bytes[1]=16*MIB;s.epoch=1;
    return s;
}
/* Every kind of evidence that is none. */
static void test_evidence(void) {
    devices_rig r;devices_rig_config c=config(1);c.closed=1;
    rig_devices_open(&r,&c);
    rig_pass(1000);
    uint64_t t=now();
    aios_device_sample s=good(t);
#define SAY(change,why) do { s=good(t);change; \
        aios_device_entitlement e=tick(&r,0,&s,t); \
        CHECK(!e.permitted && e.drain && !e.operations && !e.memory_bytes[0] && !e.transfer_bytes); \
        CHECK(rig_device(&r,0).reason==(why) && !rig_device(&r,0).live); } while(0)
    SAY(s.timestamp_ns=0,AIOS_FMS_UNTRUSTED_SAMPLE);
    SAY(s.timestamp_ns=t+1,AIOS_FMS_UNTRUSTED_SAMPLE);
    SAY(s.valid_until_ns=t,AIOS_FMS_UNTRUSTED_SAMPLE);
    SAY(s.state=AIOS_DEVICE_STATE_UNKNOWN,AIOS_FMS_UNTRUSTED_SAMPLE);
    SAY(s.state=9,AIOS_FMS_UNTRUSTED_SAMPLE);
    SAY(s.pressure=17,AIOS_FMS_UNTRUSTED_SAMPLE);
    SAY(s.timestamp_ns=t-1000;s.valid_until_ns=t-1,AIOS_FMS_REPLAYED_SAMPLE);     /* the one of its discovery */
    SAY(s.state=AIOS_DEVICE_UNAVAILABLE,AIOS_FMS_UNAVAILABLE);
    t++;SAY(s.health=AIOS_HEALTH_FAILED,AIOS_FMS_UNAVAILABLE);
    t++;SAY(s.pressure=AIOS_PRESSURE_CRITICAL,AIOS_FMS_PRESSURE);
    SAY(s.pressure=AIOS_PRESSURE_NORMAL,AIOS_FMS_REPLAYED_SAMPLE);
    t++;SAY(s.pressure=AIOS_PRESSURE_WARNING,AIOS_FMS_PRESSURE);                  /* never starts anything */
    t++;SAY((void)0,AIOS_FMS_RECOVERING);
    CHECK(!tick(&r,0,NULL,t).permitted && rig_device(&r,0).reason==AIOS_FMS_NO_SAMPLE);
    t++;SAY((void)0,AIOS_FMS_RECOVERING);                                         /* from the beginning */
    t++;s=good(t);
    aios_device_entitlement e=tick(&r,0,&s,t);
    CHECK(e.permitted && !e.drain && e.operations==16 && e.memory_bytes[0]==59*MIB && e.memory_bytes[1]==64*MIB);
    CHECK(e.transfer_bytes==UINT64_MAX && e.expires_ns==t+100 && e.published_ns==t);
    /* The horizon of the limits counts if it is shorter. */
    aios_device_limits l=RIG_LIMITS;l.max_sample_age_ns=30;
    CHECK(aios_device_set_limits(r.d,r.device[0],&l)==AIOS_OK);
    s=good(++t);CHECK(tick(&r,0,&s,t).expires_ns==t+30);
    s=good(t+1);CHECK(!tick(&r,0,&s,t+31).permitted && rig_device(&r,0).reason==AIOS_FMS_EXPIRED_SAMPLE);
    l.max_sample_age_ns=0;CHECK(aios_device_set_limits(r.d,r.device[0],&l)==AIOS_OK);
    t+=50;s=good(t);CHECK(!tick(&r,0,&s,t).permitted && rig_device(&r,0).reason==AIOS_FMS_EXPIRED_SAMPLE);
    l=RIG_LIMITS;l.operations=l.warning_operations=0;l.memory_bytes=0;
    CHECK(aios_device_set_limits(r.d,r.device[0],&l)==AIOS_OK);
    t++;SAY((void)0,AIOS_FMS_NO_HEADROOM);
#undef SAY
    /* Generations only go up. */
    CHECK(rig_device(&r,0).entitlement.generation==rig_device(&r,0).evaluations);
    CHECK(aios_fms_tick_device(r.d,r.device[0],&s,UINT64_MAX,NULL)==AIOS_INVALID);
    aios_device x=r.device[0];x.generation+=9;CHECK(aios_fms_tick_device(r.d,x,&s,t,NULL)==AIOS_FOREIGN);
    rig_devices_shut(&r);
}
static void test_levels(void) {
    devices_rig r;devices_rig_config c=config(2);
    rig_devices_open(&r,&c);
    aios_allocation a=rig_allocate(&r,r.memory[0],10*MIB,AIOS_ALLOCATION_PRIVATE,NULL),x;
    aios_allocation_spec want={.domain=r.memory[0],.bytes=MIB,.purpose=AIOS_ALLOCATION_PRIVATE};
    /* WARNING: fewer operations, and what is held stays but does not grow. */
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_WARNING);rig_devices_observe(&r);
    aios_device_status s=rig_device(&r,0);
    CHECK(s.entitlement.operations==4 && s.reason==AIOS_FMS_CONTRACTED && s.entitlement.memory_bytes[0]==10*MIB && s.contractions==1);
    CHECK(aios_allocation_create(r.d,&want,&x)==AIOS_REFUSED);
    for(int i=0;i<4;i++)rig_work(&r,0,100,NULL);
    aios_operation_spec o={.queue=r.queue[0],.kind=AIOS_OPERATION_COMPUTE};aios_operation id;
    CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_BUSY);
    /* One good sample is not a recovery, and nothing is taken back. */
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_NORMAL);rig_devices_observe(&r);
    CHECK(rig_device(&r,0).entitlement.operations==4 && rig_device(&r,0).reason==AIOS_FMS_RECOVERING);
    rig_devices_observe(&r);
    CHECK(rig_device(&r,0).entitlement.operations==16 && rig_device(&r,0).recoveries==1);
    /* CRITICAL: nothing new. What is on the device goes on. */
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_CRITICAL);rig_devices_observe(&r);
    s=rig_device(&r,0);
    CHECK(!s.entitlement.permitted && s.outstanding==4 && s.contractions==2 && !s.entitlement.memory_bytes[0]);
    CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_REFUSED);
    /* The other device has its own evidence. */
    CHECK(rig_device(&r,1).entitlement.operations==16 && rig_device(&r,1).contractions==0);
    o.queue=r.queue[1];CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_OK && aios_operation_withdraw(r.d,id,0)==AIOS_OK);
    rig_pass(100);CHECK(rig_step(&r)==4 && rig_device(&r,0).completed==4);
    /* From CRITICAL to WARNING is not a beginning. */
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_WARNING);rig_devices_observe(&r);rig_devices_observe(&r);
    CHECK(!rig_device(&r,0).entitlement.permitted);
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_NORMAL);rig_devices_observe(&r);rig_devices_observe(&r);
    CHECK(rig_device(&r,0).entitlement.operations==16 && aios_allocation_create(r.d,&want,&x)==AIOS_OK);
    rig_release(&r,x,NULL);rig_release(&r,a,NULL);
    rig_devices_shut(&r);
}
/* Up and down with every sample: it never gets more than it has earned. */
static void test_oscillation(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    uint64_t granted=0;
    for(int i=0;i<200;i++) {
        rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,i%2?AIOS_PRESSURE_NORMAL:AIOS_PRESSURE_CRITICAL);
        rig_devices_observe(&r);
        granted+=rig_device(&r,0).entitlement.operations;
    }
    CHECK(granted==0 && rig_device(&r,0).contractions==1 && rig_device(&r,0).recoveries==0);
    rig_devices_observe(&r);
    CHECK(rig_device(&r,0).entitlement.operations==16);
    rig_devices_shut(&r);
}
/* No measurement for longer than the last one is good for. */
static void test_stale(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    aios_simulated_condition k;
    CHECK(aios_simulation_get_condition(r.sim,0,&k)==AIOS_OK);k.frozen=1;
    CHECK(aios_simulation_set_condition(r.sim,0,&k)==AIOS_OK);
    aios_operation_spec o={.queue=r.queue[0],.kind=AIOS_OPERATION_COMPUTE};aios_operation id;
    rig_devices_observe(&r);                    /* the same one again is no news */
    uint64_t until=rig_device(&r,0).entitlement.expires_ns;
    rig_pass(5000);rig_devices_observe(&r);
    CHECK(rig_device(&r,0).entitlement.expires_ns==until && rig_device(&r,0).live);
    atomic_store(&rig_clock,until-1);CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_OK && aios_operation_withdraw(r.d,id,0)==AIOS_OK);
    atomic_store(&rig_clock,until);                                              /* nobody has said anything: it is over by itself */
    CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_REFUSED && !rig_device(&r,0).live);
    aios_allocation x;aios_allocation_spec want={.domain=r.memory[0],.bytes=1,.purpose=AIOS_ALLOCATION_PRIVATE};
    CHECK(aios_allocation_create(r.d,&want,&x)==AIOS_REFUSED && rig_domain(&r,r.memory[0]).budget_bytes==0);
    rig_devices_observe(&r);CHECK(!rig_device(&r,0).entitlement.permitted);
    /* A gap in the evidence: from the beginning, although every sample was good. */
    k.frozen=0;CHECK(aios_simulation_set_condition(r.sim,0,&k)==AIOS_OK);
    rig_devices_observe(&r);CHECK(!rig_device(&r,0).entitlement.permitted && rig_device(&r,0).reason==AIOS_FMS_RECOVERING);
    rig_devices_observe(&r);CHECK(rig_device(&r,0).entitlement.permitted);
    /* The adapter cannot measure. */
    CHECK(aios_simulation_fail(r.sim,0,AIOS_SIMULATED_SAMPLE,0,2,AIOS_INTERNAL)==AIOS_OK);
    rig_devices_observe(&r);CHECK(!rig_device(&r,0).entitlement.permitted && rig_device(&r,0).sample_failures==1);
    CHECK(rig_device(&r,0).state==AIOS_DEVICE_AVAILABLE);                        /* which does not mean that it is gone */
    rig_devices_observe(&r);rig_devices_observe(&r);rig_devices_observe(&r);
    CHECK(rig_device(&r,0).entitlement.permitted);
    /* Somebody else has it. */
    rig_condition(&r,0,AIOS_DEVICE_UNAVAILABLE,AIOS_PRESSURE_NORMAL);rig_devices_observe(&r);
    CHECK(rig_device(&r,0).state==AIOS_DEVICE_UNAVAILABLE && rig_device(&r,0).reason==AIOS_FMS_UNAVAILABLE);
    rig_devices_shut(&r);
}
/* Not asked more often than wanted. */
static void test_interval(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    aios_device_limits l=RIG_LIMITS;l.interval_ns=1000;
    CHECK(aios_device_set_limits(r.d,r.device[0],&l)==AIOS_OK);
    rig_devices_observe(&r);
    uint64_t n=rig_simulation(&r).samples;
    for(int i=0;i<10;i++)rig_devices_observe(&r);
    CHECK(rig_simulation(&r).samples==n);
    rig_pass(1000);rig_devices_observe(&r);CHECK(rig_simulation(&r).samples==n+1);
    rig_devices_shut(&r);
}
/* Memory: what the runtime holds and what is available is all it may have, less the
   reserve; others count, and nothing of theirs is ever promised. */
static void test_memory(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    aios_device_limits l=RIG_LIMITS;
    l.reserve_bytes=4*MIB;l.warning_available_bytes=8*MIB;l.critical_available_bytes=2*MIB;
    CHECK(aios_device_set_limits(r.d,r.device[0],&l)==AIOS_OK);
    aios_simulated_condition k;
    CHECK(aios_simulation_get_condition(r.sim,0,&k)==AIOS_OK);
#define OTHERS(bytes) do {k.others_bytes[0]=(bytes);CHECK(aios_simulation_set_condition(r.sim,0,&k)==AIOS_OK); \
        rig_devices_observe(&r);} while(0)
    OTHERS(20*MIB);
    CHECK(rig_domain(&r,r.memory[0]).budget_bytes==40*MIB);
    aios_allocation a=rig_allocate(&r,r.memory[0],30*MIB,AIOS_ALLOCATION_PRIVATE,NULL),b;
    OTHERS(20*MIB);
    CHECK(rig_domain(&r,r.memory[0]).available_bytes==14*MIB && rig_domain(&r,r.memory[0]).budget_bytes==40*MIB);
    /* Another program takes memory: less is left for us, and at the floor there is pressure. */
    OTHERS(24*MIB);CHECK(rig_domain(&r,r.memory[0]).budget_bytes==36*MIB && rig_device(&r,0).pressure==AIOS_PRESSURE_NORMAL);
    OTHERS(28*MIB);
    aios_device_status s=rig_device(&r,0);
    CHECK(s.pressure==AIOS_PRESSURE_WARNING && s.entitlement.operations==4 && s.shortfall_bytes==2*MIB);
    aios_allocation_spec want={.domain=r.memory[0],.bytes=1,.purpose=AIOS_ALLOCATION_PRIVATE};
    CHECK(aios_allocation_create(r.d,&want,&b)==AIOS_REFUSED);
    OTHERS(33*MIB);
    s=rig_device(&r,0);
    CHECK(s.pressure==AIOS_PRESSURE_CRITICAL && !s.entitlement.permitted && s.shortfall_bytes==7*MIB);
    CHECK(aios_allocation_native(r.d,a,&(aios_native){{0,0}})==AIOS_OK && rig_simulation(&r).freed==0);     /* nothing is taken away */
    rig_release(&r,a,NULL);
    OTHERS(0);OTHERS(0);
    /* Idle scratch goes by itself when memory is short; what an operation uses does not. */
    aios_allocation idle=rig_allocate(&r,r.memory[0],10*MIB,AIOS_ALLOCATION_SCRATCH,NULL);
    aios_allocation used=rig_allocate(&r,r.memory[0],10*MIB,AIOS_ALLOCATION_SCRATCH,NULL);
    aios_allocation_use use={used,AIOS_ACCESS_WRITE,0};
    aios_operation_spec o={.uses=&use,.use_count=1};
    rig_work(&r,0,100,&o);
    OTHERS(38*MIB);                                                              /* 6 left of the 8 wanted */
    s=rig_device(&r,0);
    CHECK(s.reclaimed_bytes==10*MIB && !s.shortfall_bytes && rig_domain(&r,r.memory[0]).committed_bytes==10*MIB);
    CHECK(aios_allocation_release(r.d,NULL,idle)==AIOS_STALE);
    rig_pass(100);rig_step(&r);rig_release(&r,used,NULL);
    /* The limit has been lowered below what is held. */
    OTHERS(0);OTHERS(0);
    a=rig_allocate(&r,r.memory[0],10*MIB,AIOS_ALLOCATION_PRIVATE,NULL);
    l.memory_bytes=4*MIB;CHECK(aios_device_set_limits(r.d,r.device[0],&l)==AIOS_OK);
    OTHERS(0);
    CHECK(rig_device(&r,0).shortfall_bytes==6*MIB && rig_domain(&r,r.memory[0]).budget_bytes==4*MIB);
    rig_release(&r,a,NULL);
    /* A device that does not say what is available: only if the operator answers for it. */
    k.unmeasured=1;l=RIG_LIMITS;l.memory_bytes=8*MIB;CHECK(aios_device_set_limits(r.d,r.device[0],&l)==AIOS_OK);
    OTHERS(0);OTHERS(0);
    CHECK(rig_domain(&r,r.memory[0]).known==0 && rig_domain(&r,r.memory[0]).budget_bytes==0 && rig_device(&r,0).entitlement.permitted);
    l.unmeasured=1;CHECK(aios_device_set_limits(r.d,r.device[0],&l)==AIOS_OK);
    OTHERS(0);CHECK(rig_domain(&r,r.memory[0]).budget_bytes==8*MIB && !rig_domain(&r,r.memory[0]).available_bytes);
#undef OTHERS
    rig_devices_shut(&r);
}
/* A device in the memory of the host is judged with the host, a discrete one is not. */
static void test_shared_pressure(void) {
    devices_rig r;devices_rig_config c=config(3);
    rig_devices_open(&r,&c);
    rig_sample(&r.g,2.0,2048*MIB,AIOS_PRESSURE_CRITICAL);
    rig_devices_observe(&r);
    CHECK(!rig_device(&r,RIG_UNIFIED).entitlement.permitted && rig_device(&r,RIG_UNIFIED).pressure==AIOS_PRESSURE_CRITICAL);
    CHECK(rig_device(&r,0).entitlement.operations==16 && rig_device(&r,1).entitlement.operations==16);
    /* The processor recovers: the others are not touched by it, the unified one follows. */
    rig_sample(&r.g,2.0,2048*MIB,AIOS_PRESSURE_NORMAL);
    rig_devices_observe(&r);rig_devices_observe(&r);
    CHECK(rig_device(&r,RIG_UNIFIED).entitlement.permitted && rig_device(&r,0).contractions==0);
    rig_sample(&r.g,2.0,2048*MIB,AIOS_PRESSURE_CRITICAL);
    /* A discrete device in trouble, and the host well: the other way round. */
    rig_sample(&r.g,2.0,2048*MIB,AIOS_PRESSURE_NORMAL);
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_CRITICAL);rig_devices_observe(&r);
    CHECK(!rig_device(&r,0).entitlement.permitted && rig_device(&r,RIG_UNIFIED).entitlement.permitted);
    aios_device all[1];uint32_t n;aios_device_status s;
    CHECK(aios_devices_list(r.d,all,1,&n)==AIOS_OK && aios_device_get_status(r.d,all[0],&s)==AIOS_OK && s.entitlement.permitted);
    rig_capacity(&r.g,0);
    rig_devices_shut(&r);
}
/* The control service measures devices in the same cycle, and is not at rest while one works. */
static rig *host;
static int source(void *user,aios_resource_sample *out) {
    (void)user;
    uint64_t t=atomic_fetch_add(&rig_clock,1)+1;
    *out=(aios_resource_sample){t,t+host->validity,2048*MIB,2.0,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    return AIOS_OK;
}
static void test_control(void) {
    devices_rig r;devices_rig_config c=config(2);c.closed=1;
    rig_devices_open(&r,&c);
    host=&r.g;
    aios_control *control;
    aios_control_config k={.interval_ns=1000,.sample=source};
    CHECK(aios_control_create(NULL,&k,r.g.fms,&control)==AIOS_OK);
    uint64_t n=rig_simulation(&r).samples;
    CHECK(aios_control_step(control)==AIOS_OK && rig_simulation(&r).samples==n+2 && rig_device(&r,0).live);
    aios_control_pace pace;memset(&pace,0,sizeof(pace));pace.idle_interval_ns=9000;
    CHECK(aios_control_set_pace(control,&pace)==AIOS_OK);
    CHECK(aios_control_destroy(control)==AIOS_OK);
    rig_capacity(&r.g,0);
    rig_devices_shut(&r);
}
int main(void) {
    test_evidence();
    test_levels();
    test_oscillation();
    test_stale();
    test_interval();
    test_memory();
    test_shared_pressure();
    test_control();
    SUITE_END("device_policy");
    return 0;
}
