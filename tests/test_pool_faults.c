/* Every way creating a pool or its scratch can fail, on the fault-injecting
   core with a small lane generation limit. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "support/fault_alloc.h"
#include "aios/async.h"
#include <string.h>

#define LANE_LIMIT 1000u         /* AIOS_LANE_GENERATION_LIMIT in this build */
static atomic_uint runs,dones;
static int run(void *user,aios_lane_view *v) {
    (void)user;if(v->scratch)memset(v->scratch,1,v->scratch_bytes);
    atomic_fetch_add(&runs,1);return AIOS_TASK_DONE;
}
static void done(void *user,aios_task_id id,aios_task_outcome o,int code) {
    (void)user;(void)id;(void)code;MUST(o==AIOS_TASK_COMPLETED);atomic_fetch_add(&dones,1);
}
static rig_config config(void) {
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=3;c.contexts=2;c.pool.workers=3;c.pool.queue_capacity=8;c.pool.scratch_bytes=1024;
    return c;
}
static void submit(rig *g,uint32_t n) {
    for(uint32_t i=0;i<n;i++) {
        aios_task t=rig_task(g,i%2,run,NULL);t.done=done;aios_task_id id;
        CHECK(aios_pool_submit(g->pool,&t,&id)==AIOS_OK);
    }
}
static int fail_mutex;
static int (*mutex_create)(void *,void **);
static int flaky_mutex(void *c,void **out){if(fail_mutex){*out=NULL;return -1;}return mutex_create(c,out);}
static int conds_left;
static int (*cond_create)(void *,void **);
static int flaky_cond(void *c,void **out) {
    if(conds_left-- <=0){*out=NULL;return -1;}
    return cond_create(c,out);
}
static void test_creation(void) {
    rig g;rig_config c=config();
    rig_open_base(&g,&c);
    long live=fault_alloc_live();
    aios_pool *p=(aios_pool*)1;
#define FAILS(expected) do { \
        p=(aios_pool*)1; \
        CHECK(aios_pool_create(&g.ops,&c.pool,g.authority,&p)==(expected) && p==NULL); \
        aios_ledger_usage u_;CHECK(aios_ledger_get_usage(g.ledger,&u_)==AIOS_OK && !u_.outstanding); \
        CHECK(fault_alloc_live()==live); \
        CHECK(atomic_load(&rig_threads_created)==atomic_load(&rig_threads_joined)); \
    } while(0)
    for(long ok=0;ok<6;ok++){fault_alloc_fail_after(ok);FAILS(AIOS_NOMEM);}
    fault_alloc_fail_after(-1);
    for(int t=0;t<3;t++){atomic_store(&rig_fail_thread,t);FAILS(AIOS_INTERNAL);}
    atomic_store(&rig_fail_thread,-1);
    cond_create=g.ops.cond_create;g.ops.cond_create=flaky_cond;
    for(int k=0;k<2;k++){conds_left=k;FAILS(AIOS_INTERNAL);}
    g.ops.cond_create=cond_create;
    /* The authority is not left claimed by any of those. */
    CHECK(aios_pool_create(&g.ops,&c.pool,g.authority,&g.pool)==AIOS_OK);
    rig_capacity(&g,2);submit(&g,8);
    CHECK(aios_pool_wait_idle(g.pool,AIOS_WAIT_FOREVER)==AIOS_OK && atomic_load(&runs)==8);
    CHECK(aios_pool_close(g.pool,AIOS_POOL_DRAIN)==AIOS_OK);
    rig_shut(&g);
    CHECK(fault_alloc_live()==0);
}
/* A tick that fails to publish leaves the ledger's view of recent commits as it
   was: they are still held back from the next one. */
static void test_async_creation(void) {
    rig g;rig_config c=config();
    rig_open(&g,&c);
    long live=fault_alloc_live();
    aios_async_config a;memset(&a,0,sizeof(a));a.capacity=8;
    aios_ledger_usage before,after;
    CHECK(aios_ledger_get_usage(g.ledger,&before)==AIOS_OK);
    aios_async *s;
#define REFUSED(expected) do { \
        s=(aios_async*)1; \
        CHECK(aios_async_create(&g.ops,&a,g.pool,&s)==(expected) && s==NULL); \
        CHECK(aios_ledger_get_usage(g.ledger,&after)==AIOS_OK && after.outstanding==before.outstanding); \
        CHECK(fault_alloc_live()==live); \
    } while(0)
    for(long ok=0;ok<3;ok++){fault_alloc_fail_after(ok);REFUSED(AIOS_NOMEM);}
    fault_alloc_fail_after(-1);
    cond_create=g.ops.cond_create;g.ops.cond_create=flaky_cond;
    conds_left=0;REFUSED(AIOS_INTERNAL);
    g.ops.cond_create=cond_create;
    CHECK(aios_async_create(&g.ops,&a,g.pool,&s)==AIOS_OK);
    CHECK(aios_ledger_get_usage(g.ledger,&after)==AIOS_OK && after.outstanding==before.outstanding+1);
    CHECK(aios_async_close(s,AIOS_POOL_CANCEL)==AIOS_OK && aios_async_destroy(s)==AIOS_OK);
    CHECK(fault_alloc_live()==live);
    rig_finish(&g);rig_shut(&g);
    CHECK(fault_alloc_live()==0);
}
static void test_ledger_publication_rollback(void) {
    rig g;rig_config c=config();rig_open_base(&g,&c);
    aios_entitlement e=rig_sample(&g,3,(64+10)*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(e.resident_ceiling==9);
    aios_reservation a[2];
    for(int i=0;i<2;i++) {
        CHECK(aios_ledger_reserve(g.ledger,AIOS_MEMORY_SHARED_IMMUTABLE,NULL,2*MIB,
                                  atomic_load(&rig_clock),&a[i])==AIOS_OK);
        CHECK(aios_ledger_commit(g.ledger,&a[i])==AIOS_OK);
    }
    uint64_t t=atomic_fetch_add(&rig_clock,1)+1;
    aios_resource_sample s={t,t+g.validity,(64+10)*MIB,3.0,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    fault_publish_fail_next();
    CHECK(aios_fms_tick(g.fms,&s,NULL,t,&e)==AIOS_STALE);
    CHECK(aios_ledger_release(g.ledger,&a[1])==AIOS_OK);   /* observed, not settled */
    CHECK(aios_fms_tick(g.fms,&s,NULL,t,&e)==AIOS_OK && e.resident_ceiling==7);
    e=rig_sample(&g,3,(64+8)*MIB,AIOS_PRESSURE_NORMAL);CHECK(e.resident_ceiling==7);
    CHECK(aios_ledger_release(g.ledger,&a[0])==AIOS_OK);
    rig_shut_base(&g);
    CHECK(fault_alloc_live()==0);
}
static void test_mutex_failure(void) {
    /* The mutex adapter is fixed when the authority is created. */
    aios_platform p;aios_thread_ops ops;
    CHECK(aios_posix_platform(&p)==AIOS_OK && aios_posix_threads(&ops)==AIOS_OK);
    mutex_create=p.mutex_create;p.mutex_create=flaky_mutex;
    aios_authority *a=NULL;aios_registry *r=NULL;aios_pool *q=NULL;
    CHECK(aios_authority_create_lanes(&p,3,&a)==AIOS_OK && aios_registry_create(&p,2,&r)==AIOS_OK);
    CHECK(aios_registry_bind(r,a)==AIOS_OK);
    aios_pool_config c=config().pool;
    fail_mutex=1;CHECK(aios_pool_create(&ops,&c,a,&q)==AIOS_INTERNAL && q==NULL);
    fail_mutex=0;CHECK(aios_pool_create(&ops,&c,a,&q)==AIOS_OK);
    CHECK(aios_pool_close(q,AIOS_POOL_CANCEL)==AIOS_OK && aios_pool_destroy(q)==AIOS_OK);
    CHECK(aios_registry_destroy(r)==AIOS_OK && aios_authority_close(a)==AIOS_OK);
    CHECK(aios_authority_destroy(a)==AIOS_OK && fault_alloc_live()==0);
}
/* Scratch that cannot be allocated: the lane is given back, the task keeps its
   place, workers sleep, and the next publication tries again. */
static void test_scratch(void) {
    rig g;rig_config c=config();rig_open(&g,&c);
    atomic_store(&runs,0);atomic_store(&dones,0);
    fault_alloc_fail_after(0);
    submit(&g,4);rig_capacity(&g,2);
    AWAIT(rig_stats(&g).scratch_failures>0);
    rig_wait_parked(&g);
    uint64_t wakeups=rig_stats(&g).wakeups;
    for(int i=0;i<50;i++)rig_nap();
    aios_pool_stats s=rig_stats(&g);
    CHECK(s.wakeups-wakeups<=4 && s.ready==4 && s.runs==0 && s.scratch_total==0);
    uint32_t executing=9;
    CHECK(aios_authority_snapshot(g.authority,NULL,NULL,&executing)==AIOS_OK && !executing);
    aios_ledger_usage u;CHECK(aios_ledger_get_usage(g.ledger,&u)==AIOS_OK);
    CHECK(!u.reserved[AIOS_MEMORY_LANE_SCRATCH] && !u.committed[AIOS_MEMORY_LANE_SCRATCH]);
    CHECK(u.rollbacks==s.scratch_failures);
    fault_alloc_fail_after(-1);
    rig_capacity(&g,2);
    CHECK(aios_pool_wait_idle(g.pool,AIOS_WAIT_FOREVER)==AIOS_OK);
    CHECK(atomic_load(&runs)==4 && atomic_load(&dones)==4);
    /* Dispatch itself allocates nothing. */
    rig_wait_parked(&g);
    unsigned long before=fault_alloc_total();
    uint64_t created=rig_stats(&g).scratch_created;
    submit(&g,8);CHECK(aios_pool_wait_idle(g.pool,AIOS_WAIT_FOREVER)==AIOS_OK);
    CHECK(fault_alloc_total()-before==rig_stats(&g).scratch_created-created);
    CHECK(aios_pool_close(g.pool,AIOS_POOL_DRAIN)==AIOS_OK);
    rig_shut(&g);
    CHECK(fault_alloc_live()==0);
}
/* A lane that has used up its generations is never granted again; the others
   carry on, and when none is left the authority says so. */
static void test_lane_exhaustion(void) {
    aios_platform p;CHECK(aios_posix_platform(&p)==AIOS_OK);
    aios_authority *a=NULL;CHECK(aios_authority_create_lanes(&p,2,&a)==AIOS_OK);
    aios_entitlement e={1,100,1000,0,2,2,4,1,0};
    CHECK(aios_authority_publish(a,&e,100)==AIOS_OK);
    aios_ticket t,keep;aios_lane lane;aios_lane_status s;
    uint32_t seen[2]={0};
    for(uint32_t i=0;i<2*LANE_LIMIT-1;i++) {
        CHECK(aios_authority_acquire(a,100,1,&t)==AIOS_OK);
        CHECK(aios_authority_ticket_lane(a,&t,&lane)==AIOS_OK && lane.generation==++seen[lane.index]);
        CHECK(aios_authority_retire(a,&t,1)==AIOS_OK);
    }
    CHECK(aios_authority_lanes(a,&s)==AIOS_OK && s.exhausted==1);
    CHECK(aios_authority_acquire(a,100,1,&keep)==AIOS_OK);
    CHECK(aios_authority_acquire(a,100,1,&t)==AIOS_OVERFLOW && !t.serial);
    CHECK(aios_authority_retire(a,&keep,1)==AIOS_OK && aios_authority_retire(a,&keep,1)==AIOS_FOREIGN);
    CHECK(aios_authority_acquire(a,100,1,&t)==AIOS_OVERFLOW);
    CHECK(aios_authority_lanes(a,&s)==AIOS_OK && s.exhausted==2 && s.executing==0);
    CHECK(aios_authority_close(a)==AIOS_OK && aios_authority_destroy(a)==AIOS_OK);
}
int main(void) {
    test_creation();
    test_async_creation();test_ledger_publication_rollback();test_mutex_failure();test_scratch();test_lane_exhaustion();
    SUITE_END("pool_faults");
    return 0;
}
