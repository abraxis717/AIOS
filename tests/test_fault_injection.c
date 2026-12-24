/* Allocation failure cleanup, publication rollback and generation exhaustion.
   Links the fault-injecting core build (small registry generation limit). */
#include "aios/api.h"
#include "aios/fms.h"
#include "support/aios_test.h"
#include "support/test_platform.h"
#include "support/fault_alloc.h"
#include <string.h>

#define GENERATION_LIMIT 4u
static test_platform tp;
static void test_allocation_failures(void) {
    aios_platform p=test_platform_init(&tp);
    aios_authority *a=(aios_authority*)1;
    fault_alloc_fail_after(0);
    CHECK(aios_authority_create(&p,&a)==AIOS_NOMEM && a==NULL);
    aios_registry *r=(aios_registry*)1;
    for(long ok=0;ok<2;ok++){          /* each registry allocation in turn */
        fault_alloc_fail_after(ok);
        CHECK(aios_registry_create(&p,8,&r)==AIOS_NOMEM && r==NULL);
        CHECK(fault_alloc_live()==0);
    }
    CHECK(atomic_load(&tp.mutex_created)==0);
    /* A mutex failure after allocation releases the allocations. */
    fault_alloc_fail_after(-1);
    tp.fail_create=1;CHECK(aios_authority_create(&p,&a)==AIOS_INTERNAL);
    tp.fail_create=1;CHECK(aios_registry_create(&p,8,&r)==AIOS_INTERNAL);
    CHECK(fault_alloc_live()==0);
    static const aios_fms_config cfg={{64*MIB,0,MIB,MIB,4,1,1,0.0,1.0,4},100,0,0};
    CHECK(aios_authority_create(&p,&a)==AIOS_OK);
    aios_fms *f=(aios_fms*)1;
    fault_alloc_fail_after(0);
    CHECK(aios_fms_create(&cfg,a,&f)==AIOS_NOMEM && f==NULL);
    fault_alloc_fail_after(-1);
    CHECK(aios_fms_create(&cfg,a,&f)==AIOS_OK);          /* no claim was left */
    CHECK(aios_fms_destroy(f)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_OK && aios_authority_destroy(a)==AIOS_OK);
    CHECK(fault_alloc_live()==0);
}
static void test_hot_path_does_not_allocate(void) {
    aios_platform p=test_platform_init(&tp);
    aios_authority *a=NULL;aios_registry *r=NULL;
    CHECK(aios_authority_create(&p,&a)==AIOS_OK);
    CHECK(aios_registry_create(&p,2,&r)==AIOS_OK);
    aios_entitlement e={1,100,1000,0,2,1,4,1,0};
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    unsigned long before=fault_alloc_total();
    fault_alloc_fail_after(0);
    for(int i=0;i<256;i++){
        aios_ticket t;aios_drone d;
        CHECK(aios_authority_acquire(a,100,4,&t)==AIOS_OK);
        CHECK(aios_authority_retire(a,&t,4)==AIOS_OK);
        if(i<(int)GENERATION_LIMIT){
            CHECK(aios_registry_admit(r,2,&d)==AIOS_OK);
            CHECK(aios_registry_retire(r,d)==AIOS_OK);
        }
    }
    CHECK(fault_alloc_total()==before);
    fault_alloc_fail_after(-1);
    CHECK(aios_authority_close(a)==AIOS_OK && aios_authority_destroy(a)==AIOS_OK);
    CHECK(aios_registry_destroy(r)==AIOS_OK);
    CHECK(fault_alloc_live()==0);
}
/* A rejected publication leaves governor, hysteresis and generation as they
   were, and the previous publication in force. */
static void test_publication_rollback(void) {
    static const aios_fms_config cfg={{64*MIB,0,MIB,MIB,4,1,2,0.0,1.0,4},1000,0,0};
    aios_platform p=test_platform_init(&tp);
    aios_authority *a=NULL;aios_fms *f=NULL;
    CHECK(aios_authority_create(&p,&a)==AIOS_OK);
    CHECK(aios_fms_create(&cfg,a,&f)==AIOS_OK);
    aios_resource_usage u={MIB,0,1,0};
    aios_resource_sample s={100,1000,32*MIB,4.0,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    aios_entitlement e,stored_before,stored_after;aios_fms_status before,after;
    CHECK(aios_fms_tick(f,&s,&u,100,&e)==AIOS_OK && !e.permitted);
    CHECK(aios_fms_get_status(f,&before)==AIOS_OK);
    CHECK(aios_authority_snapshot(a,&stored_before,NULL,NULL)==AIOS_OK);
    s.timestamp_ns=101;                      /* this tick would grant */
    fault_publish_fail_next();
    memset(&e,0xFF,sizeof(e));
    CHECK(aios_fms_tick(f,&s,&u,101,&e)==AIOS_STALE && e.generation==0);
    CHECK(aios_fms_get_status(f,&after)==AIOS_OK);
    CHECK(memcmp(&before,&after,sizeof(before))==0);
    CHECK(aios_authority_snapshot(a,&stored_after,NULL,NULL)==AIOS_OK);
    CHECK(memcmp(&stored_before,&stored_after,sizeof(stored_before))==0);
    /* The same sample is still usable: nothing about it was committed. */
    CHECK(aios_fms_tick(f,&s,&u,101,&e)==AIOS_OK && e.permitted);
    CHECK(e.generation==stored_before.generation+1);
    CHECK(aios_fms_destroy(f)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_OK && aios_authority_destroy(a)==AIOS_OK);
    CHECK(fault_alloc_live()==0);
}
static void test_generation_exhaustion(void) {
    aios_platform p=test_platform_init(&tp);
    aios_registry *r=NULL;
    CHECK(aios_registry_create(&p,2,&r)==AIOS_OK);
    aios_drone first={0},d;
    unsigned admitted=0;
    while(aios_registry_admit(r,2,&d)==AIOS_OK){
        CHECK(d.generation>=1 && d.generation<=GENERATION_LIMIT);
        if(!admitted)first=d;
        admitted++;
        CHECK(aios_registry_retire(r,d)==AIOS_OK);
        CHECK(admitted<=2*GENERATION_LIMIT);
    }
    CHECK(admitted==2*GENERATION_LIMIT);   /* both slots retired for good */
    CHECK(aios_registry_retire(r,first)==AIOS_STALE);
    CHECK(aios_registry_destroy(r)==AIOS_OK);
    CHECK(fault_alloc_live()==0);
}
int main(void) {
    test_allocation_failures();test_hot_path_does_not_allocate();test_publication_rollback();
    test_generation_exhaustion();
    SUITE_END("fault_injection");
    return 0;
}
