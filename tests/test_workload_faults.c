/* What a table of workloads does when memory, a mutex or the generations of a place run out:
   on the core that fails on purpose and counts what is allocated. */
#include "support/aios_test.h"
#include "support/fault_alloc.h"
#include "support/workload_rig.h"
#include <string.h>

static workloads_rig w;
static int (*mutex_lock)(void *,void *);
static int left=-1;                    /* locks until one fails; -1: none does */
static int flaky_lock(void *c,void *m){return left>=0 && left--==0?-1:mutex_lock(c,m);}
static int no_mutex(void *c,void **out){(void)c;*out=NULL;return -1;}
static void open_rig(void) {
    workloads_rig_config c;memset(&c,0,sizeof(c));
    c.base.lanes=1;c.base.pool.queue_capacity=4;c.base.pool.deferrable_capacity=4;c.no_table=1;
    rig_workloads_open(&w,&c);
    rig_sample(&w.g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
}
static void test_creation(void) {
    open_rig();
    long live=fault_alloc_live();
    aios_workloads_config c;aios_workloads_defaults(&c);
    aios_ledger_usage before,after;CHECK(aios_ledger_get_usage(w.g.ledger,&before)==AIOS_OK);
#define NOTHING_LEFT() (!w.t && fault_alloc_live()==live && \
    aios_ledger_get_usage(w.g.ledger,&after)==AIOS_OK && after.outstanding==before.outstanding)
    long n=0;
    for(;;n++) {
        fault_alloc_fail_after(n);
        int rc=aios_workloads_create(&w.g.platform,&c,&w.adapter,w.g.authority,&w.t);
        fault_alloc_fail_after(-1);
        if(rc==AIOS_OK)break;
        CHECK(rc==AIOS_NOMEM && NOTHING_LEFT());
    }
    CHECK(n==3);                       /* the table, its rows, their buffers; nothing later */
    CHECK(aios_workloads_destroy(w.t)==AIOS_OK);w.t=NULL;
    CHECK(NOTHING_LEFT());
    aios_platform p=w.g.platform;p.mutex_create=no_mutex;
    CHECK(aios_workloads_create(&p,&c,&w.adapter,w.g.authority,&w.t)==AIOS_INTERNAL && NOTHING_LEFT());
    CHECK(aios_workloads_create(&w.g.platform,&c,&w.adapter,w.g.authority,&w.t)==AIOS_OK);
    /* Afterwards nothing is allocated, whatever happens. */
    unsigned long allocations=fault_alloc_total();
    fault_alloc_fail_after(0);
    aios_workload_spec s=rig_spec();s.links=2;s.link[1]=s.link[0];
    char b[600];uint32_t k;
    for(int i=0;i<6;i++) {
        aios_workload h=rig_running(&w,&s,&(script){.echo=1,.says="hello\n"});
        rig_capacity(&w.g,1);
        CHECK(aios_workload_send(w.t,h,1,"x",1,1000)==AIOS_OK && aios_workload_receive(w.t,h,1,b,sizeof(b),&k)==AIOS_OK);
        CHECK(aios_workload_drain(w.t,h,1000,1)==AIOS_OK);
        rig_until(&w,h,AIOS_WORKLOAD_ENDED);
        CHECK(aios_workload_retire(w.t,h)==AIOS_OK);
    }
    fault_alloc_fail_after(-1);
    CHECK(fault_alloc_total()==allocations);
    rig_workloads_shut(&w);
}
/* Six generations for a place in this build. An old name must never fit a new workload, so a
   place that has used them all stays empty. */
static void test_generations(void) {
    open_rig();
    aios_workloads_config c;aios_workloads_defaults(&c);c.capacity=2;
    CHECK(aios_workloads_create(&w.g.platform,&c,&w.adapter,w.g.authority,&w.t)==AIOS_OK);
    aios_workload old[13];aios_workload_spec s=rig_spec();
    for(int i=0;i<12;i++) {
        CHECK(aios_workload_register(w.t,&s,&old[i])==AIOS_OK);
        for(int j=0;j<i;j++)CHECK(old[j].slot!=old[i].slot || old[j].generation!=old[i].generation);
        CHECK(aios_workload_retire(w.t,old[i])==AIOS_OK);
    }
    CHECK(aios_workload_register(w.t,&s,&old[12])==AIOS_BUSY && rig_table(&w).exhausted==2 && !rig_table(&w).registered);
    aios_workload_snapshot q;
    for(int i=0;i<12;i++)CHECK(aios_workload_get_snapshot(w.t,old[i],&q)==AIOS_STALE);
    rig_workloads_shut(&w);
}
/* The mutex of the table fails, at each place where it is taken in the life of a workload.
   Whatever is answered, no more is given back than was taken, and nothing twice. */
/* What leaks here is meant to, and is still reachable. Not static: nobody reads it, and a compiler that
   knows this leaves it out. */
extern struct kept {aios_workloads *t;rig g;} kept[200];
struct kept kept[200];
static void test_mutex(void) {
    int places=0,lost=0;
    for(int at=0;at<200;at++) {
        open_rig();
        aios_platform p=w.g.platform;mutex_lock=p.mutex_lock;p.mutex_lock=flaky_lock;left=-1;
        CHECK(aios_workloads_create(&p,NULL,&w.adapter,w.g.authority,&w.t)==AIOS_OK);
        aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
        aios_workload_spec s=rig_spec();aios_workload h;
        CHECK(aios_workload_register(w.t,&s,&h)==AIOS_OK);
        rig_capacity(&w.g,0);rig_sample(&w.g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
        left=at;
        char b[8];uint32_t n;int failed=0;
#define SAID(call) do {int rc_=(call);if(rc_==AIOS_INTERNAL){failed=1;goto over;}} while(0)
        SAID(aios_workload_admit(w.t,h));
        script is={.echo=1,.says="x\n"};
        SAID(aios_workload_start(w.t,h,&is));
        SAID(aios_workload_step(w.t,h,NULL));
        SAID(aios_workload_send(w.t,h,0,"x",1,1000));
        SAID(aios_workload_receive(w.t,h,0,b,8,&n));
        SAID(aios_workload_drain(w.t,h,1000,1));
        SAID(aios_workload_step(w.t,h,NULL));
        SAID(aios_workload_step(w.t,h,NULL));
        SAID(aios_workload_retire(w.t,h));
over:
        left=-1;
        aios_ledger_class now=rig_class(&w.g,AIOS_MEMORY_ALL);
        uint64_t more=now.reserved+now.committed-before.reserved-before.committed;
        CHECK(more==0 || more==MIB);   /* all of it, or none */
        aios_ledger_usage u;CHECK(aios_ledger_get_usage(w.g.ledger,&u)==AIOS_OK && u.invalid_transitions==0);
        if(!failed){rig_workloads_shut(&w);break;}
        places++;
        /* The mutex works again, which no real one does: what was not under way goes on. */
        aios_workload_snapshot q;
        int stuck=0;
        for(int i=0;i<20 && aios_workload_get_snapshot(w.t,h,&q)==AIOS_OK;i++) {
            if(q.state==AIOS_WORKLOAD_RUNNING || q.state==AIOS_WORKLOAD_STARTING)(void)aios_workload_terminate(w.t,h);
            (void)aios_workload_step(w.t,h,NULL);(void)aios_workload_retire(w.t,h);
            stuck=i==19;
        }
        if(!stuck){rig_workloads_shut(&w);continue;}
        /* Marked as being worked on by a call that never came back: still there, still charged
           for, and the table says so by not letting itself be destroyed. This one leaks, as a
           process with a broken mutex would. */
        CHECK(aios_workloads_destroy(w.t)==AIOS_BUSY && aios_workload_retire(w.t,h)==AIOS_BUSY);
        rig_finish(&w.g);CHECK(aios_pool_destroy(w.g.pool)==AIOS_OK);w.g.pool=NULL;
        kept[at].t=w.t;kept[at].g=w.g;lost++;
    }
    CHECK(places>15 && places<200);
    printf("places=%d never_returned=%d\n",places,lost);
}
int main(void) {
    test_creation();test_generations();test_mutex();
    SUITE_END("workload_faults");
    return 0;
}
