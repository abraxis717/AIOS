/* What the session table does when memory, a mutex or the generations of a place run out:
   on the core that fails on purpose and counts what is allocated. */
#include "support/aios_test.h"
#include "support/fault_alloc.h"
#include "support/session_rig.h"
#include <string.h>

static sessions_rig r;
static int (*mutex_lock)(void *,void *);
static int left=-1;                    /* locks until one fails; -1: none does */
static int flaky_lock(void *c,void *m){return left>=0 && left--==0?-1:mutex_lock(c,m);}
static int no_mutex(void *c,void **out){(void)c;*out=NULL;return -1;}
static void open_rig(int with_table) {
    sessions_rig_config c;memset(&c,0,sizeof(c));c.no_table=!with_table;
    rig_sessions_open(&r,&c);
}
static void test_creation(void) {
    open_rig(0);
    long live=fault_alloc_live();aios_ledger_usage before,after;aios_sessions_config c;
    CHECK(aios_ledger_get_usage(r.g.ledger,&before)==AIOS_OK && aios_sessions_defaults(&c,sizeof(c))==AIOS_OK);
#define NOTHING_LEFT() (!r.t && fault_alloc_live()==live && \
    aios_ledger_get_usage(r.g.ledger,&after)==AIOS_OK && after.outstanding==before.outstanding)
    long n=0;
    for(;;n++) {
        fault_alloc_fail_after(n);
        int rc=aios_sessions_create(&r.g.platform,&c,&r.contract,NULL,r.g.fms,&r.t);
        fault_alloc_fail_after(-1);
        if(rc==AIOS_OK)break;
        CHECK(rc==AIOS_NOMEM && NOTHING_LEFT());
    }
    CHECK(n==6);                       /* the table, sessions, links, places, index, descriptors */
    CHECK(aios_sessions_destroy(r.t)==AIOS_OK);r.t=NULL;CHECK(NOTHING_LEFT());
    aios_platform p=r.g.platform;p.mutex_create=no_mutex;
    CHECK(aios_sessions_create(&p,&c,&r.contract,NULL,r.g.fms,&r.t)==AIOS_INTERNAL && NOTHING_LEFT());
    rig_sessions_shut(&r);
}
/* Without memory for the copy the original stays, and without memory to expand the copy does. */
static void test_state(void) {
    open_rig(1);
    app a;app_open(&a,MIB,1);aios_session h=rig_session(&r,&a);long live=fault_alloc_live();
    aios_session_link k;aios_session b=rig_session(&r,NULL);
    fault_alloc_fail_after(0);         /* nothing is allocated for any of these */
    CHECK(aios_session_relate(r.t,h,AIOS_BOND_SHARES,b,&k)==AIOS_OK && aios_session_describe(r.t,b,"x",1)==AIOS_OK && aios_session_touched(r.t,h,AIOS_TOUCH_INPUT)==AIOS_OK);
    CHECK(aios_session_shrink(r.t,h,AIOS_RESIDENCY_COMPACTED,NULL)==AIOS_OK);
    for(long n=0;n<2;n++) {
        fault_alloc_fail_after(n);
        CHECK(aios_session_shrink(r.t,h,AIOS_RESIDENCY_COMPRESSED,NULL)==AIOS_REFUSED);
        fault_alloc_fail_after(-1);
        CHECK(app_whole(&a) && fault_alloc_live()==live && !rig_sessions_stats(&r).store_bytes && rig_view(&r,h).state==AIOS_RESIDENCY_COMPACTED);
    }
    CHECK(aios_session_shrink(r.t,h,AIOS_RESIDENCY_COMPRESSED,NULL)==AIOS_OK && !a.state && fault_alloc_live()==live+1);
    fault_alloc_fail_after(0);CHECK(aios_session_wake(r.t,h)==AIOS_REFUSED);fault_alloc_fail_after(-1);
    CHECK(rig_view(&r,h).state==AIOS_RESIDENCY_COMPRESSED && aios_session_wake(r.t,h)==AIOS_OK && app_whole(&a) && fault_alloc_live()==live);
    /* Still compressed when the table goes. */
    atomic_fetch_add(&rig_clock,UINT64_C(5000000000));
    CHECK(aios_session_shrink(r.t,h,AIOS_RESIDENCY_COMPRESSED,NULL)==AIOS_OK);
    rig_sessions_shut(&r);app_close(&a);
}
static void test_generations(void) {
    open_rig(1);
    aios_session old[4096];uint32_t n=0;aios_session_spec s=rig_session_spec(NULL);
    /* Each place serves so many times and then never again; no old handle ever fits. */
    while(n<4096 && aios_session_add(r.t,&s,&old[n])==AIOS_OK){CHECK(aios_session_retire(r.t,old[n])==AIOS_OK);n++;}
    aios_session_view v;
    for(uint32_t i=0;i<n;i++)MUST(aios_session_get(r.t,old[i],&v,sizeof(v))==AIOS_STALE);
    aios_session none;
    CHECK(n>64 && n<4096 && n%64==0 && aios_session_add(r.t,&s,&none)==AIOS_NOMEM && !rig_sessions_stats(&r).registered);
    rig_sessions_shut(&r);
}
/* A mutex that fails is an answer, not a crash. Which one fails is tried in turn. */
extern sessions_rig left_over[40];
sessions_rig left_over[40];
static void test_mutex(void) {
    /* Where it failed in the middle the table stays in use for ever, so these are only left. */
    static app apps[40];
    for(int at=0;at<40;at++) {
        open_rig(0);
        aios_platform p=r.g.platform;mutex_lock=p.mutex_lock;p.mutex_lock=flaky_lock;
        aios_sessions_config c;CHECK(aios_sessions_defaults(&c,sizeof(c))==AIOS_OK && aios_sessions_create(&p,&c,&r.contract,NULL,r.g.fms,&r.t)==AIOS_OK);
        app *a=&apps[at];app_open(a,4096,1);aios_session h=rig_session(&r,a);
        left=at;
        int one=aios_session_shrink(r.t,h,AIOS_RESIDENCY_COMPRESSED,NULL),two=aios_session_wake(r.t,h);
        int unused=left>=0;left=-1;
        CHECK(unused?one==AIOS_OK && two==AIOS_OK:one==AIOS_INTERNAL || two==AIOS_INTERNAL);
        /* The state is in one place or the other, never in neither. */
        aios_session_view v;CHECK(aios_session_get(r.t,h,&v,sizeof(v))==AIOS_OK && (app_whole(a) || v.compressed_bytes));
        if(unused){rig_sessions_shut(&r);app_close(a);break;}
        left_over[at]=r;
        CHECK(at<39);
    }
}
int main(void) {
    test_creation();test_state();test_generations();test_mutex();
    SUITE_END("session_faults");
    return 0;
}
