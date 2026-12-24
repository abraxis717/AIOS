#include "aios/api.h"
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define MIB (UINT64_C(1)<<20)
static uint64_t checks=0;
#define CHECK(x) do { checks++;if(!(x)){fprintf(stderr,"FAIL %s:%d %s\n",__FILE__,__LINE__,#x);abort();}}while(0)
static aios_platform platform;
static void test_governor_and_authority(void) {
    aios_governor g;
    aios_governor_config cfg={256*MIB,64*MIB,1*MIB,16*MIB,8,4,3,1.0,1.0,16};
    CHECK(aios_governor_init(&g,&cfg)==AIOS_OK);
    aios_resource_usage usage={4*MIB,0,4,0};
    aios_resource_sample s={100,2000,512*MIB,4.0,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    aios_authority *a=NULL;
    CHECK(aios_authority_create(&platform,&a)==AIOS_OK);
    for(uint64_t t=101;t<=103;t++){
        s.timestamp_ns=t;
        aios_entitlement e;
        CHECK(aios_governor_evaluate(&g,&s,&usage,t,&e)==AIOS_OK);
        CHECK(e.generation==t-100);
        CHECK(e.permitted==(t==103));
        CHECK(e.batch_ceiling==(t==103?16u:0u));
        CHECK(aios_authority_publish(a,&e,t)==AIOS_OK);
    }
    aios_ticket t1,t2;
    CHECK(aios_authority_acquire(a,103,64,&t1)==AIOS_OK);
    CHECK(t1.width==16);
    CHECK(aios_authority_acquire(a,103,1,&t2)==AIOS_BUSY);
    s.pressure=AIOS_PRESSURE_CRITICAL;
    s.timestamp_ns=104;
    aios_entitlement revoked;
    CHECK(aios_governor_evaluate(&g,&s,&usage,104,&revoked)==AIOS_OK);
    CHECK(revoked.permitted==0 && revoked.drain==1);
    CHECK(aios_authority_publish(a,&revoked,104)==AIOS_OK);
    CHECK(aios_authority_acquire(a,104,1,&t2)==AIOS_REFUSED);
    CHECK(aios_authority_retire(a,&t1,16)==AIOS_OK);
    CHECK(aios_authority_retire(a,&t1,16)==AIOS_FOREIGN);
    s.pressure=AIOS_PRESSURE_NORMAL;
    for(uint64_t t=105;t<=107;t++){
        s.timestamp_ns=t;
        aios_entitlement e;
        CHECK(aios_governor_evaluate(&g,&s,&usage,t,&e)==AIOS_OK);
        CHECK(e.permitted==(t==107));
        CHECK(aios_authority_publish(a,&e,t)==AIOS_OK);
    }
    CHECK(aios_authority_acquire(a,107,8,&t1)==AIOS_OK);
    CHECK(aios_authority_acquire(a,2000,8,&t2)==AIOS_REFUSED);
    CHECK(aios_authority_retire(a,&t1,8)==AIOS_OK);
    aios_counters counts={0};uint32_t active=99;
    CHECK(aios_authority_snapshot(a,NULL,&counts,&active)==AIOS_OK);
    CHECK(counts.publications==7 && counts.acquisitions==2 && counts.retirements==2);
    CHECK(counts.operations==24 && active==0);
    CHECK(aios_authority_close(a)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_OK);
    printf("GOVERNOR_AUTHORITY=PASS\n");
}
static void test_invalid_entitlements(void){
    aios_governor g;
    aios_governor_config cfg={64*MIB,8*MIB,1*MIB,4*MIB,4,2,2,0.0,1.0,8};
    CHECK(aios_governor_init(&g,&cfg)==AIOS_OK);
    aios_resource_usage u={2*MIB,0,2,0};
    aios_resource_sample s={100,1000,128*MIB,2,0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    aios_entitlement e;
    for(unsigned q=0;q<4;q++){
        s.quality=(aios_sample_quality)q;
        for(unsigned p=0;p<4;p++){
            s.pressure=p==0?AIOS_PRESSURE_NORMAL:p==1?AIOS_PRESSURE_UNKNOWN:p==2?AIOS_PRESSURE_WARNING:AIOS_PRESSURE_CRITICAL;
            s.timestamp_ns=200+q*4+p;
            CHECK(aios_governor_evaluate(&g,&s,&u,200+q*4+p,&e)==AIOS_OK);
            CHECK(e.permitted==0 || (s.quality==AIOS_SAMPLE_FRESH && s.pressure==AIOS_PRESSURE_NORMAL));
            CHECK(e.expires_ns>e.published_ns);
            CHECK(!e.permitted || (e.batch_ceiling==8 && e.lane_ceiling>0));
        }
    }
    CHECK(aios_governor_evaluate(&g,&s,&u,100,&e)==AIOS_STALE);
    s.quality=AIOS_SAMPLE_FRESH;s.pressure=AIOS_PRESSURE_NORMAL;
    s.valid_until_ns=200;s.timestamp_ns=100;
    CHECK(aios_governor_evaluate(&g,&s,&u,1000,&e)==AIOS_OK);
    CHECK(!e.permitted && e.drain);
    /* Replaying an identical sample cannot satisfy recovery hysteresis. */
    aios_governor replay;
    CHECK(aios_governor_init(&replay,&cfg)==AIOS_OK);
    s.timestamp_ns=1010;s.valid_until_ns=2000;
    for(uint64_t t=1011;t<=1016;t++){
        CHECK(aios_governor_evaluate(&replay,&s,&u,t,&e)==AIOS_OK);
        CHECK(!e.permitted);
    }
    printf("FAIL_CLOSED_RESOURCES=PASS\n");
}
static void test_registry(void){
    aios_registry *r=NULL;
    CHECK(aios_registry_create(&platform,3,&r)==AIOS_OK);
    aios_drone a,b,c,d;
    CHECK(aios_registry_admit(r,2,&a)==AIOS_OK);
    CHECK(aios_registry_admit(r,2,&b)==AIOS_OK);
    CHECK(aios_registry_admit(r,2,&c)==AIOS_REFUSED);
    uint32_t n=0;CHECK(aios_registry_count(r,&n)==AIOS_OK && n==2);
    CHECK(aios_registry_begin(r,a)==AIOS_OK);
    CHECK(aios_registry_begin(r,a)==AIOS_BUSY);
    CHECK(aios_registry_retire(r,a)==AIOS_BUSY);
    CHECK(aios_registry_end(r,a)==AIOS_OK);
    CHECK(aios_registry_retire(r,a)==AIOS_OK);
    CHECK(aios_registry_admit(r,2,&d)==AIOS_OK);
    CHECK(aios_registry_begin(r,a)==AIOS_STALE);
    CHECK(aios_registry_retire(r,a)==AIOS_STALE);
    CHECK(aios_registry_retire(r,b)==AIOS_OK);
    CHECK(aios_registry_retire(r,d)==AIOS_OK);
    CHECK(aios_registry_count(r,&n)==AIOS_OK && n==0);
    CHECK(aios_registry_destroy(r)==AIOS_OK);
    printf("DRONE_REGISTRY=PASS\n");
}
typedef struct {aios_authority *a;atomic_uint *success;atomic_uint *stale;atomic_uint *busy;} job;
static void *contend(void *arg){
    job *j=(job*)arg;
    for(unsigned i=0;i<2000;i++){
        uint64_t now=0;
        if(j->a && platform.monotonic_ns(platform.context,&now)==0){
            aios_ticket t;
            int rc=aios_authority_acquire(j->a,now,1,&t);
            if(rc==AIOS_OK){
                if(aios_authority_retire(j->a,&t,1)!=AIOS_OK)abort();
                atomic_fetch_add(j->success,1u);
            }else if(rc==AIOS_BUSY) atomic_fetch_add(j->busy,1u);
            else if(rc==AIOS_STALE) atomic_fetch_add(j->stale,1u);
            else if(rc!=AIOS_REFUSED)abort();
        }
    }
    return NULL;
}
static void test_contention(void){
    aios_authority *a=NULL;
    CHECK(aios_authority_create(&platform,&a)==AIOS_OK);
    uint64_t now;
    CHECK(platform.monotonic_ns(platform.context,&now)==0);
    aios_entitlement e={0};
    e.generation=1;e.published_ns=now;e.expires_ns=now+5000000000ull;
    e.lane_ceiling=1;e.batch_ceiling=1;e.permitted=1;
    CHECK(aios_authority_publish(a,&e,now)==AIOS_OK);
    atomic_uint success=ATOMIC_VAR_INIT(0),busy=ATOMIC_VAR_INIT(0),stale=ATOMIC_VAR_INIT(0);
    pthread_t ts[4];job j={a,&success,&stale,&busy};
    for(int i=0;i<4;i++)CHECK(pthread_create(&ts[i],NULL,contend,&j)==0);
    for(int i=0;i<4;i++)CHECK(pthread_join(ts[i],NULL)==0);
    aios_counters c;uint32_t active;
    CHECK(aios_authority_snapshot(a,NULL,&c,&active)==AIOS_OK);
    CHECK(c.acquisitions==atomic_load(&success));
    CHECK(c.retirements==atomic_load(&success));
    CHECK(c.operations==atomic_load(&success));
    CHECK(active==0);
    CHECK(atomic_load(&success)+atomic_load(&busy)+atomic_load(&stale)==8000u);
    CHECK(aios_authority_close(a)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_OK);
    printf("CONCURRENT_TICKET_REPLAY=PASS successful=%u stale=%u busy=%u\n",
           atomic_load(&success),atomic_load(&stale),atomic_load(&busy));
}
int main(void){
    CHECK(aios_posix_platform(&platform)==AIOS_OK);
    test_governor_and_authority();test_invalid_entitlements();test_registry();test_contention();
    printf("AIOS_SUBSTRATE=PASS checks=%" PRIu64 "\n",checks);
    return 0;
}
