/* Bounded timing measurements of the control operations on this host. Reported,
 * not thresholded: they are not a performance guarantee. */
#define _POSIX_C_SOURCE 200809L
#include "aios/fms.h"
#include "support/aios_test.h"
#include <time.h>

#define N 20000
static uint64_t ns(void) {
    struct timespec t;
    MUST(clock_gettime(CLOCK_MONOTONIC,&t)==0);
    return (uint64_t)t.tv_sec*1000000000ull+(uint64_t)t.tv_nsec;
}
static int order(const void *a,const void *b) {
    uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b;
    return x<y?-1:x>y;
}
static uint64_t v[N];
static void report(const char *name) {
    qsort(v,N,sizeof(v[0]),order);
    printf("TIMING name=%s n=%d p50_ns=%" PRIu64 " p95_ns=%" PRIu64 " p99_ns=%" PRIu64 "\n",
           name,N,v[N/2],v[N*95/100],v[N*99/100]);
}
int main(void) {
    aios_platform p;CHECK(aios_posix_platform(&p)==AIOS_OK);
    static const aios_fms_config cfg={
        {256*MIB,64*MIB,1*MIB,16*MIB,64,1,1,0.0,1.0,16},UINT64_C(1)<<50,0,0
    };
    aios_authority *a=NULL;aios_registry *r=NULL;aios_fms *f=NULL;
    CHECK(aios_authority_create(&p,&a)==AIOS_OK);
    CHECK(aios_registry_create(&p,64,&r)==AIOS_OK);
    CHECK(aios_registry_bind(r,a)==AIOS_OK);
    CHECK(aios_fms_create(&cfg,a,&f)==AIOS_OK);
    for(int i=0;i<N;i++){uint64_t t0=ns();v[i]=ns()-t0;}
    report("clock_read_overhead");

    uint64_t t=1000;
    aios_resource_sample s={t,UINT64_MAX,512*MIB,4.0,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    aios_entitlement e;
    CHECK(aios_fms_tick(f,&s,NULL,t,&e)==AIOS_OK && !e.drain);
    aios_drone keep;CHECK(aios_registry_admit_entitled(r,t,&keep)==AIOS_OK);
    for(int i=0;i<N;i++){
        s.timestamp_ns=++t;
        uint64_t t0=ns();
        int rc=aios_fms_tick(f,&s,NULL,t,&e);
        v[i]=ns()-t0;
        MUST(rc==AIOS_OK && e.permitted);
    }
    report("fms_tick");
    for(int i=0;i<N;i++){
        aios_ticket k;
        uint64_t t0=ns();
        int rc=aios_authority_acquire(a,t,16,&k);
        int rr=aios_authority_retire(a,&k,16);
        v[i]=ns()-t0;
        MUST(rc==AIOS_OK && rr==AIOS_OK);
    }
    report("ticket_acquire_retire");
    for(int i=0;i<N;i++){
        aios_drone d;
        uint64_t t0=ns();
        int rc=aios_registry_admit_entitled(r,t,&d);
        int rr=aios_registry_retire(r,d);
        v[i]=ns()-t0;
        MUST(rc==AIOS_OK && rr==AIOS_OK);
    }
    report("admit_retire");
    aios_counters c;CHECK(aios_authority_snapshot(a,NULL,&c,NULL)==AIOS_OK);
    CHECK(c.acquisitions==N && c.retirements==N && c.operations==(uint64_t)N*16);
    CHECK(aios_registry_retire(r,keep)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_OK);
    CHECK(aios_fms_destroy(f)==AIOS_OK);
    CHECK(aios_registry_destroy(r)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_OK);
    SUITE_END("timing");
    return 0;
}
