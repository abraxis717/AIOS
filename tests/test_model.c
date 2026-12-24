/* Seeded random operation sequences over one FMS, authority and registry, with
 * the safety invariants re-checked after every step. Deterministic: a failure
 * names its seed and step. */
#include "aios/fms.h"
#include "support/aios_test.h"
#include "support/test_platform.h"
#include <string.h>

#define STEPS 20000
#define CAP 12
static const aios_fms_config CFG={
    {128*MIB,16*MIB,1*MIB,4*MIB,10,3,3,0.5,1.0,16},50,8*MIB,4*MIB
};
typedef struct {aios_drone d;int live,busy;} held;
static uint64_t rng;
static uint32_t draw(uint32_t n) {
    rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;
    return (uint32_t)(rng%n);
}
static uint64_t tally_grants,tally_admits,tally_refusals,tally_ticks;

static void run(uint64_t seed) {
    test_platform tp;
    aios_platform p=test_platform_init(&tp);
    aios_authority *a=NULL;aios_registry *r=NULL;aios_fms *f=NULL;
    CHECK(aios_authority_create(&p,&a)==AIOS_OK);
    CHECK(aios_registry_create(&p,CAP,&r)==AIOS_OK);
    CHECK(aios_registry_bind(r,a)==AIOS_OK);
    CHECK(aios_fms_create(&CFG,a,&f)==AIOS_OK);
    rng=seed;
    held drones[CAP];memset(drones,0,sizeof(drones));
    aios_ticket ticket={0};int outstanding=0;
    uint32_t live=0,healthy_streak=0;
    uint64_t now=1000,high_water=0,generation=0;
    for(int step=0;step<STEPS;step++){
        now+=draw(8);
        aios_entitlement before;
        CHECK(aios_authority_snapshot(a,&before,NULL,NULL)==AIOS_OK);
        int current=before.generation && now<before.expires_ns;
        switch(draw(7)){
        case 0: case 1: {                                        /* FMS tick */
            aios_resource_sample s={now,now+1+draw(80),(uint64_t)(16+draw(100))*MIB,
                                    4.0,(double)draw(4),AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
            if(!draw(12))s.pressure=(aios_pressure)(draw(2)?AIOS_PRESSURE_WARNING:AIOS_PRESSURE_CRITICAL);
            if(!draw(16))s.quality=(aios_sample_quality)draw(4);
            if(!draw(16))s.timestamp_ns=high_water;                  /* replay */
            if(!draw(24))s.available_bytes=draw(12)*MIB;
            int delivered=draw(20)!=0;
            int newer=delivered && s.quality==AIOS_SAMPLE_FRESH && s.timestamp_ns>high_water;
            int good=newer && s.pressure==AIOS_PRESSURE_NORMAL &&
                     s.available_bytes>=CFG.warning_available_bytes;
            if(newer)high_water=s.timestamp_ns;
            aios_entitlement e;
            CHECK(aios_fms_tick(f,delivered?&s:NULL,NULL,now,&e)==AIOS_OK);
            tally_ticks++;
            CHECK(e.generation>generation);generation=e.generation;
            if(!e.drain){
                /* Nothing is admitted or granted without enough consecutive
                   good samples, the latest of them this one. */
                CHECK(good && healthy_streak+1>=CFG.governor.recovery_samples);
                CHECK(e.resident_ceiling<=CFG.governor.max_drones);
                CHECK(e.expires_ns<=s.timestamp_ns+CFG.max_sample_age_ns);
                CHECK(e.expires_ns<=s.valid_until_ns);
            } else CHECK(!e.permitted && !e.resident_ceiling && !e.lane_ceiling);
            if(e.permitted)CHECK(e.lane_ceiling>=1 && e.lane_ceiling<=CFG.governor.max_lanes &&
                                e.lane_ceiling<=live && e.batch_ceiling==CFG.governor.max_batch);
            healthy_streak=good?healthy_streak+1:0;
            break;
        }
        case 2: {                                                /* acquire */
            aios_ticket t;
            int rc=aios_authority_acquire(a,now,1+draw(32),&t);
            if(rc==AIOS_OK){
                CHECK(!outstanding && current && before.permitted);
                CHECK(t.width>=1 && t.width<=before.batch_ceiling && t.generation==before.generation);
                ticket=t;outstanding=1;tally_grants++;
            } else if(rc==AIOS_BUSY)CHECK(outstanding && current && before.permitted);
            else CHECK(rc==AIOS_REFUSED && !(current && before.permitted));
            break;
        }
        case 3:                                                   /* retire */
            if(outstanding){
                CHECK(aios_authority_retire(a,&ticket,draw(ticket.width+1))==AIOS_OK);
                outstanding=0;
            }
            if(ticket.serial)CHECK(aios_authority_retire(a,&ticket,0)==AIOS_FOREIGN);
            break;
        case 4: {                                                  /* admit */
            aios_drone d;
            int rc=aios_registry_admit_entitled(r,now,&d);
            if(rc==AIOS_OK){
                CHECK(current && !before.drain && live<before.resident_ceiling && d.slot<CAP);
                CHECK(!drones[d.slot].live && d.generation>drones[d.slot].d.generation);
                drones[d.slot].d=d;drones[d.slot].live=1;drones[d.slot].busy=0;
                live++;tally_admits++;
            } else {
                CHECK(rc==AIOS_REFUSED && !(current && !before.drain && live<before.resident_ceiling));
                tally_refusals++;
            }
            break;
        }
        case 5: {                                                /* retire drone */
            held *h=&drones[draw(CAP)];
            if(!h->d.generation)break;
            int rc=aios_registry_retire(r,h->d);
            if(!h->live)CHECK(rc==AIOS_STALE);
            else if(h->busy)CHECK(rc==AIOS_BUSY);
            else {CHECK(rc==AIOS_OK);h->live=0;live--;}
            break;
        }
        default: {                                              /* begin / end */
            held *h=&drones[draw(CAP)];
            if(!h->live)break;
            if(h->busy){CHECK(aios_registry_end(r,h->d)==AIOS_OK);h->busy=0;}
            else {CHECK(aios_registry_begin(r,h->d)==AIOS_OK);h->busy=1;}
            break;
        }
        }
        uint32_t n,executing;
        CHECK(aios_registry_count(r,&n)==AIOS_OK && n==live);
        CHECK(aios_authority_snapshot(a,NULL,NULL,&executing)==AIOS_OK);
        CHECK(executing==(uint32_t)outstanding);
    }
    /* Shutdown from an arbitrary state conserves everything. */
    int rc=aios_authority_close(a);
    CHECK(rc==(outstanding?AIOS_BUSY:AIOS_OK));
    if(outstanding)CHECK(aios_authority_retire(a,&ticket,0)==AIOS_OK);
    CHECK(aios_fms_destroy(f)==AIOS_OK);
    for(int i=0;i<CAP;i++)if(drones[i].live){
        if(drones[i].busy)CHECK(aios_registry_end(r,drones[i].d)==AIOS_OK);
        CHECK(aios_registry_retire(r,drones[i].d)==AIOS_OK);
    }
    aios_admission_counters ac;aios_counters c;
    CHECK(aios_registry_counters(r,&ac)==AIOS_OK && ac.admissions==ac.retirements);
    CHECK(aios_authority_snapshot(a,NULL,&c,NULL)==AIOS_OK && c.acquisitions==c.retirements);
    CHECK(aios_registry_destroy(r)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_OK);
    CHECK(atomic_load(&tp.mutex_created)==atomic_load(&tp.mutex_destroyed));
}
int main(void) {
    const uint64_t seeds[]={1,UINT64_C(0x9e3779b97f4a7c15),42,UINT64_C(0xfeedface),
                            7,2026,UINT64_C(0x123456789abcdef),99};
    for(size_t i=0;i<sizeof(seeds)/sizeof(seeds[0]);i++)run(seeds[i]);
    /* The walk must actually reach the interesting states. */
    CHECK(tally_grants>100 && tally_admits>100 && tally_refusals>100);
    printf("COUNTERS model ticks=%" PRIu64 " grants=%" PRIu64 " admissions=%" PRIu64
           " refusals=%" PRIu64 "\n",tally_ticks,tally_grants,tally_admits,tally_refusals);
    SUITE_END("model");
    return 0;
}
