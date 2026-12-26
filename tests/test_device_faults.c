/* Every way devices can fail to be made, and names whose places are used up: on the core
   that fails on purpose and counts what is allocated. */
#include "support/aios_test.h"
#include "support/device_rig.h"
#include "support/fault_alloc.h"
#include <string.h>

#define PLACES 6u                    /* AIOS_DEVICE_GENERATION_LIMIT in this build */
static devices_rig_config config(void) {
    devices_rig_config c;memset(&c,0,sizeof(c));
    c.base.lanes=1;c.base.contexts=2;c.base.pool.queue_capacity=8;c.base.pool.deferrable_capacity=8;
    c.devices=2;
    aios_devices_defaults(&c.table);
    c.table.devices=8;c.table.queues=2;c.table.allocations=2;c.table.operations=2;c.table.fences=2;
    return c;
}
static int left;
static int (*mutex_create)(void *,void **),(*cond_create)(void *,void **);
static int flaky_mutex(void *c,void **out){if(left--<=0){*out=NULL;return -1;}return mutex_create(c,out);}
static int flaky_cond(void *c,void **out){if(left--<=0){*out=NULL;return -1;}return cond_create(c,out);}

static void test_creation(void) {
    devices_rig r;devices_rig_config c=config();
    memset(&r,0,sizeof(r));
    rig_open(&r.g,&c.base);
    long live=fault_alloc_live();
    aios_ledger_usage before,after;
    CHECK(aios_ledger_get_usage(r.g.ledger,&before)==AIOS_OK);
#define FAILS(expected) do { \
        r.d=(aios_devices*)1; \
        CHECK(aios_devices_create(&r.g.ops,&c.table,r.g.fms,&r.d)==(expected) && !r.d && fault_alloc_live()==live); \
        CHECK(aios_ledger_get_usage(r.g.ledger,&after)==AIOS_OK && after.outstanding==before.outstanding); \
    } while(0)
    long most=0;
    for(;;most++) {
        fault_alloc_fail_after(most);
        int rc=aios_devices_create(&r.g.ops,&c.table,r.g.fms,&r.d);
        fault_alloc_fail_after(-1);
        if(rc==AIOS_OK)break;
        CHECK(rc==AIOS_NOMEM && !r.d && fault_alloc_live()==live);
    }
    CHECK(most==12 && aios_devices_destroy(r.d)==AIOS_OK && fault_alloc_live()==live);
    cond_create=r.g.ops.cond_create;r.g.ops.cond_create=flaky_cond;
    for(int k=0;k<2;k++){left=k;FAILS(AIOS_INTERNAL);}
    r.g.ops.cond_create=cond_create;
    /* The observer does not start: nothing is attached, and trying again works. */
    aios_simulated_device is[2];rig_describe(0,&is[0]);rig_describe(1,&is[1]);
    aios_simulation_config s={.name="simulated",.device=is,.devices=2,.allocations=8,.queues=4,.operations=8,.threads=&r.g.ops};
    for(long k=0;k<5;k++) {
        fault_alloc_fail_after(k);
        CHECK(aios_simulation_create(&r.g.platform,&s,&r.sim)==AIOS_NOMEM && !r.sim);
        fault_alloc_fail_after(-1);
        CHECK(fault_alloc_live()==live);
    }
    mutex_create=r.g.platform.mutex_create;r.g.platform.mutex_create=flaky_mutex;left=0;
    CHECK(aios_simulation_create(&r.g.platform,&s,&r.sim)==AIOS_INTERNAL && !r.sim);
    r.g.platform.mutex_create=mutex_create;
    r.g.ops.cond_create=flaky_cond;
    for(int k=0;k<2;k++){left=k;CHECK(aios_simulation_create(&r.g.platform,&s,&r.sim)==AIOS_INTERNAL && !r.sim);}
    r.g.ops.cond_create=cond_create;
    for(int k=0;k<2;k++) {
        atomic_store(&rig_fail_thread,k);
        CHECK(aios_simulation_create(&r.g.platform,&s,&r.sim)==AIOS_INTERNAL && !r.sim);
    }
    atomic_store(&rig_fail_thread,-1);
    CHECK(fault_alloc_live()==live && atomic_load(&rig_threads_created)-1==atomic_load(&rig_threads_joined));   /* the worker */
    CHECK(aios_simulation_create(&r.g.platform,&s,&r.sim)==AIOS_OK && aios_simulation_backend(r.sim,&r.backend)==AIOS_OK);
    CHECK(aios_devices_create(&r.g.ops,&c.table,r.g.fms,&r.d)==AIOS_OK);
    uint32_t n=9;
    atomic_store(&rig_fail_thread,0);
    CHECK(aios_devices_attach(r.d,&r.backend,&RIG_LIMITS,&n)==AIOS_INTERNAL && n==0);
    atomic_store(&rig_fail_thread,-1);
    CHECK(aios_devices_attach(r.d,&r.backend,&RIG_LIMITS,&n)==AIOS_OK && n==2);
    r.count=0;
    rig_devices_shut(&r);
    CHECK(fault_alloc_live()==0);
#undef FAILS
}
/* A place whose generations are used up is not used again: an old name never comes to
   mean something new, and the table gets smaller instead. */
static void test_places(void) {
    devices_rig r;devices_rig_config c=config();c.no_queues=1;
    rig_devices_open(&r,&c);
    aios_queue q,first;aios_queue_info i;
    aios_queue_spec on={r.device[0],0,4,0,0};
    for(uint32_t k=0;k<2*PLACES;k++) {
        CHECK(aios_queue_create(r.d,&on,&q)==AIOS_OK);
        if(!k)first=q;else CHECK(aios_queue_describe(r.d,first,&i)==AIOS_STALE);
        CHECK(aios_queue_destroy(r.d,q)==AIOS_OK);
    }
    CHECK(aios_queue_create(r.d,&on,&q)==AIOS_BUSY && aios_queue_describe(r.d,first,&i)==AIOS_STALE);
    aios_fence f;
    for(uint32_t k=0;k<2*PLACES;k++)CHECK(aios_fence_create(r.d,&f)==AIOS_OK && aios_fence_release(r.d,f)==AIOS_OK);
    CHECK(aios_fence_create(r.d,&f)==AIOS_BUSY);
    aios_allocation a,old;
    for(uint32_t k=0;k<2*PLACES;k++) {
        a=rig_allocate(&r,r.memory[0],64,AIOS_ALLOCATION_PRIVATE,NULL);
        if(!k)old=a;
        rig_release(&r,a,NULL);
    }
    aios_allocation_spec want={.domain=r.memory[0],.bytes=64,.purpose=AIOS_ALLOCATION_PRIVATE};
    CHECK(aios_allocation_create(r.d,&want,&a)==AIOS_BUSY && aios_allocation_release(r.d,NULL,old)==AIOS_STALE);
    CHECK(!rig_domain(&r,r.memory[0]).reserved_bytes && !rig_domain(&r,r.memory[0]).committed_bytes);
    /* Devices come and go; so do their domains. */
    uint32_t n;
    for(uint32_t k=1;k<PLACES;k++) {
        CHECK(aios_devices_detach(r.d,"simulated")==AIOS_OK);
        CHECK(aios_devices_attach(r.d,&r.backend,&RIG_LIMITS,&n)==AIOS_OK && n==2);
    }
    r.count=0;
    rig_devices_shut(&r);
    CHECK(fault_alloc_live()==0);
}
/* The device has room, the machine of the test has not. */
static void test_no_memory(void) {
    devices_rig r;devices_rig_config c=config();
    rig_devices_open(&r,&c);
    aios_allocation a;aios_allocation_spec want={.domain=r.pinned[0],.bytes=4096,.purpose=AIOS_ALLOCATION_PRIVATE,
        .owner=r.g.context[0]};
    fault_alloc_fail_after(0);
    CHECK(aios_allocation_create(r.d,&want,&a)==AIOS_NOMEM && !a.generation);
    fault_alloc_fail_after(-1);
    CHECK(rig_class(&r.g,AIOS_MEMORY_DEVICE).committed==0 && rig_class(&r.g,AIOS_MEMORY_DEVICE).reserved==0);
    CHECK(rig_devices(&r).handles==0 && aios_allocation_create(r.d,&want,&a)==AIOS_OK);
    rig_release(&r,a,&r.g.context[0]);
    rig_devices_shut(&r);
    /* Without a ledger what is coupled with the host has the limits of the device only. */
    c.base.no_ledger=1;
    rig_devices_open(&r,&c);
    want.owner=(aios_drone){0};want.bytes=MIB;want.domain=r.pinned[0];
    CHECK(aios_allocation_create(r.d,&want,&a)==AIOS_OK);
    rig_release(&r,a,NULL);
    rig_devices_shut(&r);
    CHECK(fault_alloc_live()==0);
}
int main(void) {
    test_creation();
    test_places();
    test_no_memory();
    SUITE_END("device_faults");
    return 0;
}
