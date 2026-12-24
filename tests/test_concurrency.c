/* Concurrency arms. Each asserts an invariant that only holds if publication,
   ticket and admission transitions are linearisable. */
#include "aios/fms.h"
#include "support/aios_test.h"
#include "support/test_platform.h"
#include <pthread.h>
#include <string.h>

#define WORKERS 4
#define ITERATIONS 4000
static test_platform tp;
static aios_authority *authority;
static atomic_uint granted,busy,refused,inflight,window_revoked;
static atomic_int stop;

static void *worker(void *unused) {
    (void)unused;
    for(unsigned i=0;i<ITERATIONS;i++){
        aios_ticket t;
        int rc=aios_authority_acquire(authority,1000,1+i%32,&t);
        if(rc==AIOS_OK){
            MUST(atomic_fetch_add(&inflight,1)==0);    /* exclusivity */
            MUST(t.width>=1 && t.width<=8);
            MUST(t.generation%2==1);                    /* only grants are odd */
            atomic_fetch_add(&granted,1);
            MUST(atomic_fetch_sub(&inflight,1)==1);
            MUST(aios_authority_retire(authority,&t,t.width)==AIOS_OK);
        } else if(rc==AIOS_BUSY)atomic_fetch_add(&busy,1);
        else {MUST(rc==AIOS_REFUSED);atomic_fetch_add(&refused,1);}
    }
    return NULL;
}
static void *publisher(void *unused) {
    (void)unused;
    uint64_t generation=1;
    do {
        aios_entitlement g={0};
        g.generation=++generation|1;generation=g.generation;
        g.published_ns=1000;g.expires_ns=2000;g.lane_ceiling=1;g.batch_ceiling=8;g.permitted=1;
        MUST(aios_authority_publish(authority,&g,1000)==AIOS_OK);
        aios_entitlement r={0};
        r.generation=++generation;r.published_ns=1000;r.expires_ns=1001;r.drain=1;
        MUST(aios_authority_publish(authority,&r,1000)==AIOS_OK);
        /* Once a revocation returns, no acquisition may succeed until the
           next grant: the acquisition counter must stand still. */
        aios_counters before,after;
        MUST(aios_authority_snapshot(authority,NULL,&before,NULL)==AIOS_OK);
        for(volatile int spin=0;spin<200;spin++){}
        MUST(aios_authority_snapshot(authority,NULL,&after,NULL)==AIOS_OK);
        MUST(before.acquisitions==after.acquisitions);
        atomic_fetch_add(&window_revoked,1);
    } while(!atomic_load(&stop));
    return NULL;
}
static void arm(const char *name,int with_publisher) {
    aios_platform p=test_platform_init(&tp);
    CHECK(aios_authority_create(&p,&authority)==AIOS_OK);
    aios_entitlement first={0};
    first.generation=1;first.published_ns=1000;first.expires_ns=2000;
    first.lane_ceiling=1;first.batch_ceiling=8;first.permitted=1;
    CHECK(aios_authority_publish(authority,&first,1000)==AIOS_OK);
    atomic_store(&granted,0);atomic_store(&busy,0);atomic_store(&refused,0);
    atomic_store(&stop,0);
    pthread_t w[WORKERS],pub;
    if(with_publisher)CHECK(pthread_create(&pub,NULL,publisher,NULL)==0);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_create(&w[i],NULL,worker,NULL)==0);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_join(w[i],NULL)==0);
    atomic_store(&stop,1);
    if(with_publisher)CHECK(pthread_join(pub,NULL)==0);
    aios_counters c;uint32_t executing=9;
    CHECK(aios_authority_snapshot(authority,NULL,&c,&executing)==AIOS_OK);
    CHECK(executing==0);
    CHECK(c.acquisitions==atomic_load(&granted) && c.retirements==c.acquisitions);
    CHECK(c.busy_refusals==atomic_load(&busy) && c.refusals==atomic_load(&refused));
    CHECK(c.invalid_retirements==0);
    CHECK(atomic_load(&granted)+atomic_load(&busy)+atomic_load(&refused)==WORKERS*ITERATIONS);
    CHECK(aios_authority_close(authority)==AIOS_OK);
    CHECK(aios_authority_destroy(authority)==AIOS_OK);
    printf("CONCURRENCY_ARM=%s RESULT=PASS granted=%u busy=%u refused=%u\n",
           name,atomic_load(&granted),atomic_load(&busy),atomic_load(&refused));
}
/* ---- admission arms ------------------------------------------------------ */
#define CAPACITY 16
#define CHURN 3000
static aios_registry *registry;
static aios_fms *fms;
static atomic_uint_fast64_t clock_ns;
static atomic_uint owner[CAPACITY];   /* slot -> held by a worker */
static atomic_uint admitted,rejected,stale,grants,contractions;
static const aios_fms_config CFG={
    {256*MIB,64*MIB,1*MIB,1*MIB,12,1,2,0.0,1.0,8},UINT64_C(1)<<40,0,0
};

static aios_entitlement publish_sample(uint64_t slack,aios_pressure pressure) {
    uint64_t t=atomic_fetch_add(&clock_ns,1)+1;
    aios_resource_sample s={t,UINT64_MAX,64*MIB+slack,4.0,0.0,pressure,AIOS_SAMPLE_FRESH};
    aios_entitlement e;
    MUST(aios_fms_tick(fms,&s,NULL,t,&e)==AIOS_OK);
    return e;
}
static void admission_setup(uint32_t capacity) {
    aios_platform p=test_platform_init(&tp);
    CHECK(aios_authority_create(&p,&authority)==AIOS_OK);
    CHECK(aios_registry_create(&p,capacity,&registry)==AIOS_OK);
    CHECK(aios_registry_bind(registry,authority)==AIOS_OK);
    CHECK(aios_fms_create(&CFG,authority,&fms)==AIOS_OK);
    atomic_store(&clock_ns,1000);atomic_store(&stop,0);
    atomic_store(&admitted,0);atomic_store(&rejected,0);atomic_store(&stale,0);
    atomic_store(&grants,0);atomic_store(&contractions,0);
    for(int i=0;i<CAPACITY;i++)atomic_store(&owner[i],0);
}
static void admission_teardown(void) {
    uint32_t n=99;aios_admission_counters c;
    CHECK(aios_registry_count(registry,&n)==AIOS_OK && n==0);
    CHECK(aios_registry_counters(registry,&c)==AIOS_OK);
    CHECK(c.admissions==atomic_load(&admitted) && c.retirements==c.admissions);
    CHECK(c.refusals==atomic_load(&rejected));
    CHECK(aios_fms_destroy(fms)==AIOS_OK);
    CHECK(aios_registry_destroy(registry)==AIOS_OK);
    CHECK(aios_authority_close(authority)==AIOS_OK);
    CHECK(aios_authority_destroy(authority)==AIOS_OK);
}
static int try_admit(aios_drone *d) {
    int rc=aios_registry_admit_entitled(registry,atomic_fetch_add(&clock_ns,1)+1,d);
    if(rc==AIOS_OK) {
        atomic_fetch_add(&admitted,1);
        MUST(atomic_exchange(&owner[d->slot],1)==0);   /* identity is exclusive */
    } else if(rc==AIOS_REFUSED)atomic_fetch_add(&rejected,1);
    else {MUST(rc==AIOS_STALE);atomic_fetch_add(&stale,1);}
    return rc;
}
static void release(aios_drone d) {
    MUST(atomic_exchange(&owner[d.slot],0)==1);
    MUST(aios_registry_retire(registry,d)==AIOS_OK);
    MUST(aios_registry_retire(registry,d)==AIOS_STALE);
}
static void *greedy(void *out) {
    aios_drone *mine=out;
    unsigned held=0;
    for(unsigned i=0;i<400;i++){
        aios_drone d;
        if(try_admit(&d)==AIOS_OK){MUST(held<CAPACITY);mine[held++]=d;}
    }
    return NULL;
}
/* Many threads racing for a fixed ceiling get exactly that many drones. */
static void arm_admission_contention(void) {
    admission_setup(CAPACITY);
    publish_sample(192*MIB,AIOS_PRESSURE_NORMAL);
    aios_entitlement e=publish_sample(192*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(!e.drain && e.resident_ceiling==12);
    static aios_drone held[WORKERS][CAPACITY];
    memset(held,0,sizeof(held));
    pthread_t w[WORKERS];
    for(int i=0;i<WORKERS;i++)CHECK(pthread_create(&w[i],NULL,greedy,held[i])==0);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_join(w[i],NULL)==0);
    CHECK(atomic_load(&admitted)==12);
    uint32_t n=0;CHECK(aios_registry_count(registry,&n)==AIOS_OK && n==12);
    for(int i=0;i<WORKERS;i++)for(int k=0;k<CAPACITY;k++)
        if(held[i][k].registry_id)release(held[i][k]);
    printf("CONCURRENCY_ARM=admission_contention RESULT=PASS admitted=%u refused=%u stale=%u\n",
           atomic_load(&admitted),atomic_load(&rejected),atomic_load(&stale));
    admission_teardown();
}
static void churn_once(void) {
        aios_drone d;
        if(try_admit(&d)!=AIOS_OK)return;
        MUST(aios_registry_begin(registry,d)==AIOS_OK);
        aios_ticket t;
        int rc=aios_authority_acquire(authority,atomic_fetch_add(&clock_ns,1)+1,4,&t);
        if(rc==AIOS_OK){
            MUST(aios_registry_retire(registry,d)==AIOS_BUSY);
            MUST(aios_authority_retire(authority,&t,t.width)==AIOS_OK);
            atomic_fetch_add(&grants,1);
        } else MUST(rc==AIOS_REFUSED || rc==AIOS_BUSY || rc==AIOS_STALE);
        MUST(aios_registry_end(registry,d)==AIOS_OK);
        release(d);
}
static void *churner(void *unused) {
    (void)unused;
    for(unsigned i=0;i<CHURN;i++)churn_once();
    return NULL;
}
static void *churner_until_stopped(void *unused) {
    (void)unused;
    while(!atomic_load(&stop))churn_once();
    return NULL;
}
static void *flapping(void *unused) {
    (void)unused;
    uint64_t round=0;
    do {
        round++;
        publish_sample(192*MIB,AIOS_PRESSURE_NORMAL);
        aios_entitlement e=publish_sample((round%3?192:3)*MIB,AIOS_PRESSURE_NORMAL);
        uint32_t n=0;MUST(aios_registry_count(registry,&n)==AIOS_OK && n<=12);
        e=publish_sample(192*MIB,AIOS_PRESSURE_CRITICAL);
        MUST(e.drain && !e.resident_ceiling);
        /* While drained the resident count can only fall and no ticket is
           granted. */
        aios_counters c0,c1;uint32_t before,after;
        MUST(aios_authority_snapshot(authority,NULL,&c0,NULL)==AIOS_OK);
        MUST(aios_registry_count(registry,&before)==AIOS_OK);
        for(volatile int spin=0;spin<200;spin++){}
        MUST(aios_registry_count(registry,&after)==AIOS_OK);
        MUST(aios_authority_snapshot(authority,NULL,&c1,NULL)==AIOS_OK);
        MUST(after<=before && c0.acquisitions==c1.acquisitions);
        atomic_fetch_add(&contractions,1);
    } while(!atomic_load(&stop));
    return NULL;
}
static void arm_admission_vs_contraction(void) {
    admission_setup(CAPACITY);
    publish_sample(192*MIB,AIOS_PRESSURE_NORMAL);
    publish_sample(192*MIB,AIOS_PRESSURE_NORMAL);
    pthread_t w[WORKERS],pub;
    CHECK(pthread_create(&pub,NULL,flapping,NULL)==0);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_create(&w[i],NULL,churner,NULL)==0);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_join(w[i],NULL)==0);
    atomic_store(&stop,1);CHECK(pthread_join(pub,NULL)==0);
    CHECK(atomic_load(&admitted)+atomic_load(&rejected)+atomic_load(&stale)==WORKERS*CHURN);
    uint32_t executing=9;
    CHECK(aios_authority_snapshot(authority,NULL,NULL,&executing)==AIOS_OK && executing==0);
    printf("CONCURRENCY_ARM=admission_vs_contraction RESULT=PASS admitted=%u refused=%u stale=%u "
           "grants=%u contractions=%u\n",atomic_load(&admitted),atomic_load(&rejected),
           atomic_load(&stale),atomic_load(&grants),atomic_load(&contractions));
    admission_teardown();
}
/* No admission or ticket is granted at or after expiry, whatever the race. */
static uint64_t expiry_ns;
static void *expiring(void *unused) {
    (void)unused;
    for(unsigned i=0;i<CHURN;i++){
        uint64_t t=atomic_fetch_add(&clock_ns,1)+1;
        aios_drone d;
        int rc=aios_registry_admit_entitled(registry,t,&d);
        if(rc==AIOS_OK){
            MUST(t<expiry_ns);atomic_fetch_add(&admitted,1);
            MUST(atomic_exchange(&owner[d.slot],1)==0);release(d);
        } else if(rc==AIOS_REFUSED)atomic_fetch_add(&rejected,1);
        else {MUST(rc==AIOS_STALE);atomic_fetch_add(&stale,1);}
        aios_ticket k;
        t=atomic_fetch_add(&clock_ns,1)+1;
        rc=aios_authority_acquire(authority,t,1,&k);
        if(rc==AIOS_OK){
            MUST(t<expiry_ns);atomic_fetch_add(&grants,1);
            MUST(aios_authority_retire(authority,&k,1)==AIOS_OK);
        }
    }
    return NULL;
}
static void arm_expiry_race(void) {
    admission_setup(CAPACITY);
    publish_sample(192*MIB,AIOS_PRESSURE_NORMAL);
    aios_drone d;
    publish_sample(192*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(try_admit(&d)==AIOS_OK);              /* so that execution is granted */
    uint64_t t=atomic_load(&clock_ns)+1;atomic_store(&clock_ns,t);
    expiry_ns=t+4000;
    aios_resource_sample s={t,expiry_ns,256*MIB,4.0,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    aios_entitlement e;
    CHECK(aios_fms_tick(fms,&s,NULL,t,&e)==AIOS_OK && e.permitted && e.expires_ns==expiry_ns);
    pthread_t w[WORKERS];
    for(int i=0;i<WORKERS;i++)CHECK(pthread_create(&w[i],NULL,expiring,NULL)==0);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_join(w[i],NULL)==0);
    CHECK(atomic_load(&clock_ns)>expiry_ns);
    release(d);
    printf("CONCURRENCY_ARM=expiry_race RESULT=PASS admitted=%u grants=%u\n",
           atomic_load(&admitted),atomic_load(&grants));
    admission_teardown();
}
/* Once close returns, nothing further is admitted or granted. */
static void arm_close_race(void) {
    admission_setup(CAPACITY);
    publish_sample(192*MIB,AIOS_PRESSURE_NORMAL);
    publish_sample(192*MIB,AIOS_PRESSURE_NORMAL);
    aios_drone keep;
    CHECK(try_admit(&keep)==AIOS_OK);           /* so that execution is granted */
    aios_entitlement e=publish_sample(192*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(e.permitted);
    pthread_t w[WORKERS];
    for(int i=0;i<WORKERS;i++)CHECK(pthread_create(&w[i],NULL,churner_until_stopped,NULL)==0);
    aios_counters c0,c1;aios_admission_counters a0,a1;
    /* Close only once tickets are actually being granted. */
    do MUST(aios_authority_snapshot(authority,NULL,&c0,NULL)==AIOS_OK); while(c0.acquisitions<8);
    int rc=aios_authority_close(authority);
    CHECK(rc==AIOS_OK || rc==AIOS_BUSY);
    CHECK(aios_authority_snapshot(authority,NULL,&c0,NULL)==AIOS_OK);
    CHECK(aios_registry_counters(registry,&a0)==AIOS_OK);
    for(volatile int spin=0;spin<100000;spin++){}
    atomic_store(&stop,1);
    for(int i=0;i<WORKERS;i++)CHECK(pthread_join(w[i],NULL)==0);
    CHECK(aios_authority_snapshot(authority,NULL,&c1,NULL)==AIOS_OK);
    CHECK(aios_registry_counters(registry,&a1)==AIOS_OK);
    CHECK(c0.acquisitions==c1.acquisitions && a0.admissions==a1.admissions);
    CHECK(c1.retirements==c1.acquisitions && c1.acquisitions>=8);
    release(keep);
    printf("CONCURRENCY_ARM=close_race RESULT=PASS admitted=%u grants=%u\n",
           atomic_load(&admitted),atomic_load(&grants));
    admission_teardown();
}
int main(void) {
    arm("ticket_contention",0);
    arm("ticket_vs_revocation",1);
    arm_admission_contention();
    arm_admission_vs_contraction();
    arm_expiry_race();
    arm_close_race();
    SUITE_END("concurrency");
    return 0;
}
