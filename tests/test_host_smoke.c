/* This machine's real collector, end to end into admission and a ticket. It
   checks invariants, not values: the host's load is whatever it is. */
#define _POSIX_C_SOURCE 200809L
#include "aios/fms.h"
#include "aios/host.h"
#include "support/aios_test.h"
#include <time.h>

#define SECOND UINT64_C(1000000000)
static void pause_ms(long ms) {
    struct timespec t={ms/1000,(ms%1000)*1000000L};
    while(nanosleep(&t,&t)!=0){}
}
int main(void) {
    aios_platform p;
    CHECK(aios_host_platform(&p)==AIOS_OK);
    aios_host_config c={2*SECOND,SECOND/10,NULL,NULL,0};
    aios_host_sampler *sampler=NULL;
    CHECK(aios_host_sampler_create(&p,&c,&sampler)==AIOS_OK);
    aios_resource_sample s;uint32_t signals=0;
    CHECK(aios_host_sampler_sample(sampler,&s,&signals)==AIOS_OK);
    CHECK(s.quality==AIOS_SAMPLE_PENDING);

    aios_authority *a=NULL;aios_registry *r=NULL;aios_fms *f=NULL;
    static const aios_fms_config cfg={
        {64*MIB,0,MIB,MIB,4,1,2,0.0,0.001,8},2*SECOND,0,0
    };
    CHECK(aios_authority_create(&p,&a)==AIOS_OK);
    CHECK(aios_registry_create(&p,4,&r)==AIOS_OK);
    CHECK(aios_registry_bind(r,a)==AIOS_OK);
    CHECK(aios_fms_create(&cfg,a,&f)==AIOS_OK);
    aios_entitlement e;
    CHECK(aios_fms_tick(f,&s,NULL,s.timestamp_ns,&e)==AIOS_OK && e.drain);

    uint64_t previous=s.timestamp_ns;
    for(int i=0;i<3;i++){
        /* A kernel may take a while to advance its counters (BUSY). */
        int rc=AIOS_BUSY;
        for(int attempt=0;attempt<40 && rc==AIOS_BUSY;attempt++){
            pause_ms(150);
            rc=aios_host_sampler_sample(sampler,&s,&signals);
        }
        CHECK(rc==AIOS_OK);
        if(s.quality!=AIOS_SAMPLE_FRESH)
            fprintf(stderr,"HOST_UNEXPECTED quality=%d signals=0x%x\n",
                    (int)s.quality,(unsigned)signals);
        CHECK(s.quality==AIOS_SAMPLE_FRESH && s.timestamp_ns>previous);
        CHECK(s.valid_until_ns==s.timestamp_ns+2*SECOND);
        CHECK(s.available_bytes>0);
        CHECK(s.capacity_cores>0.0 && s.external_busy_cores>=0.0 &&
              s.external_busy_cores<=s.capacity_cores);
        CHECK((signals&(AIOS_HOST_SIGNAL_MEMORY|AIOS_HOST_SIGNAL_CPU))==
              (AIOS_HOST_SIGNAL_MEMORY|AIOS_HOST_SIGNAL_CPU));
        previous=s.timestamp_ns;
        CHECK(aios_fms_tick(f,&s,NULL,s.timestamp_ns,&e)==AIOS_OK);
    }
    aios_fms_status status;CHECK(aios_fms_get_status(f,&status)==AIOS_OK);
    printf("HOST pressure=%d signals=0x%x available_bytes=%" PRIu64
           " capacity_cores=%.2f external_busy_cores=%.2f fms_reason=%d\n",
           (int)s.pressure,(unsigned)signals,s.available_bytes,s.capacity_cores,
           s.external_busy_cores,(int)status.reason);
    aios_drone d;uint64_t now;
    CHECK(p.monotonic_ns(p.context,&now)==0 && now>=s.timestamp_ns);
    int admitted=aios_registry_admit_entitled(r,now,&d);
    CHECK(e.drain?admitted==AIOS_REFUSED:admitted==AIOS_OK);
    if(admitted==AIOS_OK)CHECK(aios_registry_retire(r,d)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_OK);
    CHECK(aios_fms_destroy(f)==AIOS_OK);
    CHECK(aios_registry_destroy(r)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_OK);
    CHECK(aios_host_sampler_destroy(sampler)==AIOS_OK);
    SUITE_END("host_smoke");
    return 0;
}
