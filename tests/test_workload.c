/* Managed workloads against scripted processes: every state and every call from it, starts
   that fail at each point, the accounts, the entitlement, requests, diagnostics. */
#include "support/aios_test.h"
#include "support/workload_rig.h"
#include <string.h>

static workloads_rig w;
#define T w.t
static void open_rig(uint32_t lanes,uint32_t capacity) {
    workloads_rig_config c;memset(&c,0,sizeof(c));
    c.base.lanes=lanes;c.base.pool.queue_capacity=4;c.base.pool.deferrable_capacity=4;
    aios_workloads_defaults(&c.table);c.table.capacity=capacity;c.table.links=3;c.table.output_bytes=256;
    rig_workloads_open(&w,&c);
    /* Healthy, and not one context: admission, no execution. */
    aios_entitlement e=rig_sample(&w.g,lanes,2048*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(!e.drain && !e.permitted && e.resident_ceiling);
}
static void pass(uint64_t ns){atomic_fetch_add(&rig_clock,ns);}
static void step(aios_workload h){MUST(aios_workload_step(T,h,NULL)==AIOS_OK);}
/* The last requests are given back, the place too, and the accounts are as before. */
static void gone(aios_workload h,const aios_ledger_class *before) {
    aios_workload_snapshot s=rig_look(&w,h);
    CHECK((s.state==AIOS_WORKLOAD_ENDED || s.state==AIOS_WORKLOAD_FAILED) && !s.reserved_bytes && !s.drawn_bytes);
    CHECK(s.charge==AIOS_CHARGE_RETURNED && s.reclaimed_bytes==MIB && !s.context.generation && !s.outstanding);
    CHECK(aios_workload_retire(T,h)==AIOS_OK && aios_workload_retire(T,h)==AIOS_STALE);
    aios_ledger_class now=rig_class(&w.g,AIOS_MEMORY_ALL);
    CHECK(now.reserved==before->reserved && now.committed==before->committed);
    rig_table(&w);
}
static void test_table(void) {
    open_rig(2,3);
    aios_workloads *t=(aios_workloads*)1;aios_workloads_config c;aios_workloads_defaults(&c);
    CHECK(c.capacity==8 && c.links==2 && c.payload_bytes==4092 && c.output_bytes==4096);
    CHECK(aios_workloads_create(&w.g.platform,&c,&w.adapter,w.g.authority,&t)==AIOS_BUSY && !t);        /* one */
#define BAD(field,value) do {aios_workloads_config x=c;x.field=(value); \
        CHECK(aios_workloads_create(&w.g.platform,&x,&w.adapter,w.g.authority,&t)==AIOS_INVALID && !t);} while(0)
    BAD(capacity,0);BAD(capacity,AIOS_WORKLOADS_MAX+1);BAD(links,5);BAD(payload_bytes,0);BAD(payload_bytes,4093);
    BAD(output_bytes,255);BAD(output_bytes,65537);
    aios_workload_adapter a=w.adapter;
    a.size--;CHECK(aios_workloads_create(&w.g.platform,&c,&a,w.g.authority,&t)==AIOS_INVALID);
    a=w.adapter;a.clear=NULL;CHECK(aios_workloads_create(&w.g.platform,&c,&a,w.g.authority,&t)==AIOS_INVALID);
    CHECK(aios_workloads_create(&w.g.platform,&c,NULL,w.g.authority,&t)==AIOS_INVALID);
    /* Needs a registry and a ledger; keeps both, and the authority, from being destroyed. */
    aios_authority *bare;CHECK(aios_authority_create(&w.g.platform,&bare)==AIOS_OK);
    CHECK(aios_workloads_create(&w.g.platform,&c,&w.adapter,bare,&t)==AIOS_INVALID && !t);
    CHECK(aios_authority_close(bare)==AIOS_OK && aios_workloads_create(&w.g.platform,&c,&w.adapter,bare,&t)==AIOS_REFUSED);
    CHECK(aios_authority_destroy(bare)==AIOS_OK);
    CHECK(aios_registry_destroy(w.g.registry)==AIOS_BUSY && aios_ledger_destroy(w.g.ledger)==AIOS_BUSY);
    /* Everything it will ever need is there, and accounted for. */
    aios_workloads_stats s=rig_table(&w);
    CHECK(s.capacity==3 && !s.registered && s.overhead_bytes>3*s.bytes_per_workload && s.bytes_per_workload>3*2*4096+512);
    CHECK(rig_class(&w.g,AIOS_MEMORY_RUNTIME_METADATA).committed>=s.overhead_bytes);
    CHECK(aios_workloads_create(&w.g.platform,&c,&w.adapter,w.g.authority,NULL)==AIOS_INVALID);
    CHECK(aios_workloads_destroy(NULL)==AIOS_INVALID && aios_workloads_step(NULL,NULL)==AIOS_INVALID);

    /* What a registration may say. */
    aios_workload h;aios_workload_spec good=rig_spec(),x;
#define REFUSES(change) do {x=good;change;h.slot=9;CHECK(aios_workload_register(T,&x,&h)==AIOS_INVALID && !h.table_id && !h.slot);} while(0)
    REFUSES(x.name=NULL);REFUSES(x.name="");REFUSES(x.name="Upper");REFUSES(x.name="a/b");REFUSES(x.name="../x");
    REFUSES(x.name="abcdefghijklmnopqrstuvwxyz0123456");
    REFUSES(x.reserve_bytes=0);REFUSES(x.ceiling_bytes=MIB+1);REFUSES(x.links=4);REFUSES(x.link[0].payload_max=4093);
    REFUSES(x.link[0].payload_min=0);REFUSES(x.ready=3);REFUSES(x.ready_ns=0);REFUSES(x.stop=0);REFUSES(x.stop=4);
    REFUSES(x.ready=AIOS_READY_LINE);REFUSES(x.ready_line="x");
    REFUSES((x.ready=AIOS_READY_LINE,x.ready_line="a\nb"));REFUSES((x.ready=AIOS_READY_LINE,x.ready_line=""));
    CHECK(aios_workload_register(T,&good,NULL)==AIOS_INVALID && aios_workload_register(T,NULL,&h)==AIOS_INVALID);

    /* Three places, and not one more; each used again under a new name. */
    aios_workload a1=rig_registered(&w,NULL),a2=rig_registered(&w,NULL),a3=rig_registered(&w,NULL);
    CHECK(aios_workload_register(T,&good,&h)==AIOS_BUSY && !h.table_id);
    CHECK(rig_class(&w.g,AIOS_MEMORY_PRIVATE_CONTEXT).reserved==0);        /* a place is all it has */
    CHECK(aios_workloads_destroy(T)==AIOS_BUSY);
    aios_workload list[2];uint32_t n;
    CHECK(aios_workloads_list(T,list,2,&n)==AIOS_OK && n==3 && list[0].slot==a1.slot && list[1].generation==a2.generation);
    CHECK(aios_workloads_list(T,NULL,0,&n)==AIOS_OK && n==3 && aios_workloads_list(T,NULL,1,&n)==AIOS_INVALID);
    CHECK(aios_workload_retire(T,a2)==AIOS_OK);
    h=rig_registered(&w,NULL);
    CHECK(h.slot==a2.slot && h.generation==a2.generation+1);
    /* The old name reaches nothing, whatever it is used for. */
    aios_workload_snapshot q;uint32_t k;char text[8];
    CHECK(aios_workload_admit(T,a2)==AIOS_STALE && aios_workload_start(T,a2,NULL)==AIOS_STALE && aios_workload_drain(T,a2,1,1)==AIOS_STALE);
    CHECK(aios_workload_terminate(T,a2)==AIOS_STALE && aios_workload_retire(T,a2)==AIOS_STALE && aios_workload_freeze(T,a2,1)==AIOS_STALE);
    CHECK(aios_workload_send(T,a2,0,"x",1,1)==AIOS_STALE && aios_workload_receive(T,a2,0,text,8,&k)==AIOS_STALE);
    CHECK(aios_workload_get_snapshot(T,a2,&q)==AIOS_STALE && !q.state && aios_workload_output(T,a2,0,text,8,&k)==AIOS_STALE);
    CHECK(aios_workload_step(T,a2,NULL)==AIOS_STALE && aios_workload_declare_ready(T,a2)==AIOS_STALE);
    CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_REGISTERED);
    aios_workload bad=h;bad.table_id++;CHECK(aios_workload_retire(T,bad)==AIOS_FOREIGN);
    bad=h;bad.slot=3;CHECK(aios_workload_retire(T,bad)==AIOS_FOREIGN);
    bad=h;bad.generation++;CHECK(aios_workload_retire(T,bad)==AIOS_FOREIGN);
    bad=h;bad.generation=0;CHECK(aios_workload_retire(T,bad)==AIOS_FOREIGN);
    CHECK(aios_workload_retire(T,h)==AIOS_OK && aios_workload_retire(T,a1)==AIOS_OK && aios_workload_retire(T,a3)==AIOS_OK);
    CHECK(rig_table(&w).retirements==4 && atomic_load(&w.started)==0);
    rig_workloads_shut(&w);
}
/* From each state, every call that does not belong there. */
enum {ADMIT=1,START=2,READY=4,SEND=8,RECEIVE=16,DRAIN=32,TERMINATE=64,FREEZE=128,RETIRE=256};
static void only(aios_workload h,uint32_t state,unsigned possible) {
    aios_workload_snapshot before=rig_look(&w,h),after;
    CHECK(before.state==state);
    uint64_t counted=rig_table(&w).invalid_transitions,wrong=0;
    char b[8];uint32_t n;
#define NOT(call,flag,code) if(!(possible&(flag))){CHECK((call)==(code));wrong+=(code)==AIOS_INVALID;}
    NOT(aios_workload_admit(T,h),ADMIT,AIOS_INVALID);
    NOT(aios_workload_start(T,h,NULL),START,AIOS_INVALID);
    NOT(aios_workload_declare_ready(T,h),READY,AIOS_INVALID);
    NOT(aios_workload_send(T,h,0,"x",1,1),SEND,AIOS_INVALID);
    NOT(aios_workload_receive(T,h,0,b,8,&n),RECEIVE,AIOS_INVALID);
    NOT(aios_workload_drain(T,h,1,0),DRAIN,AIOS_INVALID);
    NOT(aios_workload_terminate(T,h),TERMINATE,AIOS_INVALID);
    NOT(aios_workload_freeze(T,h,1),FREEZE,AIOS_INVALID);
    NOT(aios_workload_retire(T,h),RETIRE,AIOS_BUSY);
    after=rig_look(&w,h);
    CHECK(rig_table(&w).invalid_transitions==counted+wrong);
    CHECK(after.state==state && after.since_ns==before.since_ns && after.cause==before.cause && after.reserved_bytes==before.reserved_bytes);
}
static void test_states(void) {
    open_rig(2,4);
    aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
    aios_workload_spec s=rig_spec();s.ready=AIOS_READY_DECLARED;
    aios_workload h=rig_registered(&w,&s);
    only(h,AIOS_WORKLOAD_REGISTERED,ADMIT|RETIRE);
    CHECK(aios_workload_admit(T,h)==AIOS_OK);
    aios_workload_snapshot q=rig_look(&w,h);
    CHECK(q.context.generation && q.reserved_bytes==MIB && q.charge==AIOS_CHARGE_HELD && !q.known && !q.pid);
    only(h,AIOS_WORKLOAD_ADMITTED,START|RETIRE);
    /* Its context is not the application's to retire. */
    CHECK(aios_context_retire(w.g.authority,q.context)==AIOS_BUSY && aios_registry_retire(w.g.registry,q.context)==AIOS_BUSY);
    script is={.slow_start=2,.dies_slowly=2,.clears_slowly=2};
    CHECK(aios_workload_start(T,h,&is)==AIOS_OK);
    only(h,AIOS_WORKLOAD_STARTING,READY|RECEIVE|DRAIN|TERMINATE|FREEZE);
    CHECK(aios_workload_declare_ready(T,h)==AIOS_OK);
    step(h);step(h);CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_STARTING);      /* says it is ready before it runs */
    step(h);
    only(h,AIOS_WORKLOAD_RUNNING,SEND|RECEIVE|DRAIN|TERMINATE|FREEZE);
    CHECK(aios_workload_drain(T,h,1000000,0)==AIOS_OK);
    only(h,AIOS_WORKLOAD_DRAINING,RECEIVE|TERMINATE);
    CHECK(aios_workload_terminate(T,h)==AIOS_OK);
    CHECK(rig_look(&w,h).charge==AIOS_CHARGE_PENDING);
    only(h,AIOS_WORKLOAD_STOPPING,RECEIVE);
    step(h);step(h);
    only(h,AIOS_WORKLOAD_CLEARING,RECEIVE);
    q=rig_look(&w,h);
    CHECK(q.charge==AIOS_CHARGE_PENDING && q.reserved_bytes==MIB && !q.reclaimed_bytes);     /* counts until the end is certain */
    step(h);step(h);
    only(h,AIOS_WORKLOAD_ENDED,RECEIVE|RETIRE);
    q=rig_look(&w,h);
    CHECK(q.cause==AIOS_CAUSE_TERMINATED && q.end==AIOS_END_SIGNAL && q.code==9);
    CHECK(atomic_load(&w.asked[AIOS_ASK_KILL])==1 && rig_table(&w).kills==1);
    gone(h,&before);
    /* Given back before it was ever started. */
    h=rig_registered(&w,NULL);
    CHECK(aios_workload_admit(T,h)==AIOS_OK && aios_workload_retire(T,h)==AIOS_OK && rig_table(&w).active==0);
    CHECK(rig_table(&w).reclaimed_bytes==MIB);                               /* only what had been in use counts as that */
    rig_workloads_shut(&w);
}
static void ends(const aios_workload_spec *s,const script *is,uint32_t state,uint32_t cause) {
    aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
    aios_workload h=rig_registered(&w,s);
    CHECK(aios_workload_admit(T,h)==AIOS_OK && aios_workload_start(T,h,is)==AIOS_OK);
    for(int i=0;i<200 && !rig_look(&w,h).reclaimed_bytes;i++){pass(10000000);step(h);}
    aios_workload_snapshot q=rig_look(&w,h);
    CHECK(q.state==state && q.cause==cause);
    gone(h,&before);
}
static void test_starts(void) {
    open_rig(2,4);
    aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
    /* The adapter cannot: nothing left, or something to clear that takes a while. */
    for(int leaves=0;leaves<2;leaves++)for(int positive=0;positive<2;positive++) {
        script is={.start=positive?AIOS_REFUSED:AIOS_NOMEM,.leaves_something=leaves,.clears_slowly=3};
        aios_workload h=rig_registered(&w,NULL);
        CHECK(aios_workload_admit(T,h)==AIOS_OK && aios_workload_start(T,h,&is)==(positive?AIOS_INTERNAL:AIOS_NOMEM));
        if(leaves) {
            CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_CLEARING && rig_look(&w,h).reserved_bytes==MIB);
            for(int i=0;i<3;i++)step(h);
        }
        aios_workload_snapshot q=rig_look(&w,h);
        CHECK(q.state==AIOS_WORKLOAD_FAILED && q.cause==AIOS_CAUSE_NOT_STARTED && q.end==AIOS_END_NOT_STARTED && !q.pid);
        gone(h,&before);
    }
    CHECK(rig_table(&w).starts==4 && rig_table(&w).failed==4);
    aios_workload_spec line=rig_spec(),declared=rig_spec();
    line.ready=AIOS_READY_LINE;line.ready_line="GUARD=PASS";declared.ready=AIOS_READY_DECLARED;
    ends(NULL,&(script){.exit_after=1,.code=3},AIOS_WORKLOAD_FAILED,AIOS_CAUSE_EXIT_CODE);        /* at once */
    ends(NULL,&(script){.exit_after=1},AIOS_WORKLOAD_ENDED,AIOS_CAUSE_COMPLETED);
    ends(NULL,&(script){.exit_after=9},AIOS_WORKLOAD_ENDED,AIOS_CAUSE_COMPLETED);
    ends(NULL,&(script){.slow_start=1000},AIOS_WORKLOAD_FAILED,AIOS_CAUSE_NOT_READY);             /* never its own program */
    ends(&declared,NULL,AIOS_WORKLOAD_FAILED,AIOS_CAUSE_NOT_READY);                               /* nobody says it is */
    ends(&line,NULL,AIOS_WORKLOAD_FAILED,AIOS_CAUSE_NOT_READY);
    ends(&line,&(script){.says="GUARD=PASS and more\n"},AIOS_WORKLOAD_FAILED,AIOS_CAUSE_NOT_READY);
    ends(&line,&(script){.says=" GUARD=PASS\nGUARD=PAS\nGUARD=PASS"},AIOS_WORKLOAD_FAILED,AIOS_CAUSE_NOT_READY);
    ends(&line,&(script){.exit_after=5},AIOS_WORKLOAD_FAILED,AIOS_CAUSE_NOT_READY);               /* well, but too early */
    ends(&line,&(script){.says="starting\nGUARD=PASS\nmore",.exit_after=5},AIOS_WORKLOAD_ENDED,AIOS_CAUSE_COMPLETED);
    ends(&line,&(script){.says="GUARD=PASS\n",.exit_after=1},AIOS_WORKLOAD_ENDED,AIOS_CAUSE_COMPLETED);
    /* Reports a limit above what has been reserved: not to be trusted with it. */
    ends(NULL,&(script){.known=AIOS_WORKLOAD_KNOWS_CEILING,.ceiling=MIB+4096},AIOS_WORKLOAD_FAILED,AIOS_CAUSE_NOT_STARTED);
    /* Ended while it starts, politely and not. */
    for(int kill=0;kill<2;kill++) {
        aios_workload h=rig_registered(&w,&line);
        CHECK(aios_workload_admit(T,h)==AIOS_OK && aios_workload_start(T,h,NULL)==AIOS_OK);
        step(h);
        CHECK((kill?aios_workload_terminate(T,h):aios_workload_drain(T,h,1000,1))==AIOS_OK);
        rig_until(&w,h,AIOS_WORKLOAD_ENDED);
        CHECK(rig_look(&w,h).cause==(kill?AIOS_CAUSE_TERMINATED:AIOS_CAUSE_COMPLETED));
        gone(h,&before);
    }
    rig_workloads_shut(&w);
}
static void test_ending(void) {
    open_rig(2,4);
    aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
    aios_workload_spec s=rig_spec();aios_workload h;
    s.stop=AIOS_STOP_BY_SIGNAL;
    h=rig_running(&w,&s,NULL);
    CHECK(aios_workload_drain(T,h,1000,1)==AIOS_OK);
    rig_until(&w,h,AIOS_WORKLOAD_ENDED);
    CHECK(rig_look(&w,h).cause==AIOS_CAUSE_STOPPED && rig_look(&w,h).end==AIOS_END_ASKED && !atomic_load(&w.asked[AIOS_ASK_END_INPUT]));
    gone(h,&before);
    /* Listens to neither: overdue. Killed only if that was asked for beforehand. */
    s.stop=AIOS_STOP_BY_SIGNAL|AIOS_STOP_BY_INPUT;
    script deaf={.ignores_input=1,.ignores_stop=1};
    h=rig_running(&w,&s,&deaf);
    CHECK(aios_workload_drain(T,h,1000,0)==AIOS_OK);
    for(int i=0;i<50;i++)step(h);
    CHECK(atomic_load(&w.asked[AIOS_ASK_STOP])==2 && atomic_load(&w.asked[AIOS_ASK_END_INPUT])==1);   /* once each */
    CHECK(!rig_look(&w,h).overdue);
    pass(1000);step(h);
    CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_DRAINING && rig_look(&w,h).overdue && !atomic_load(&w.asked[AIOS_ASK_KILL]));
    CHECK(aios_workload_terminate(T,h)==AIOS_OK);
    rig_until(&w,h,AIOS_WORKLOAD_ENDED);CHECK(rig_look(&w,h).cause==AIOS_CAUSE_TERMINATED);
    gone(h,&before);
    h=rig_running(&w,&s,&deaf);
    CHECK(aios_workload_drain(T,h,1000,1)==AIOS_OK);
    step(h);pass(1000);step(h);
    CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_STOPPING);
    rig_until(&w,h,AIOS_WORKLOAD_FAILED);CHECK(rig_look(&w,h).cause==AIOS_CAUSE_OVERDUE);
    gone(h,&before);
    /* Asked again after a while if the kill had no effect, or failed. */
    script tough={.dies_slowly=100};
    h=rig_running(&w,NULL,&tough);
    unsigned kills=atomic_load(&w.asked[AIOS_ASK_KILL]);
    atomic_store(&w.fail_ask,1);
    CHECK(aios_workload_terminate(T,h)==AIOS_OK && rig_table(&w).kills==2);
    for(int i=0;i<10;i++)step(h);
    CHECK(atomic_load(&w.asked[AIOS_ASK_KILL])==kills+1);
    for(int i=0;i<3;i++){pass(50000000);step(h);}
    CHECK(atomic_load(&w.asked[AIOS_ASK_KILL])==kills+4 && rig_table(&w).kills==3);
    rig_until(&w,h,AIOS_WORKLOAD_ENDED);
    gone(h,&before);
    /* What cannot be seen is not taken for over. */
    script brief={.exit_after=2};
    h=rig_registered(&w,NULL);
    CHECK(aios_workload_admit(T,h)==AIOS_OK && aios_workload_start(T,h,&brief)==AIOS_OK);
    uint64_t errors=rig_table(&w).adapter_errors;
    step(h);
    atomic_store(&w.fail_observe,20);
    for(int i=0;i<20;i++)step(h);
    CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_RUNNING && rig_look(&w,h).reserved_bytes==MIB && rig_table(&w).adapter_errors==errors+20);
    step(h);
    CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_ENDED);
    gone(h,&before);
    /* The application still uses the context: its memory is back, the context stays until then. */
    h=rig_running(&w,NULL,NULL);
    aios_drone d=rig_look(&w,h).context;
    CHECK(aios_registry_begin(w.g.registry,d)==AIOS_OK && aios_workload_terminate(T,h)==AIOS_OK);
    for(int i=0;i<5;i++)step(h);
    CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_CLEARING && !rig_look(&w,h).reserved_bytes && rig_look(&w,h).charge==AIOS_CHARGE_RETURNED);
    CHECK(aios_registry_end(w.g.registry,d)==AIOS_OK);
    step(h);gone(h,&before);
    rig_workloads_shut(&w);
}
static void test_accounts(void) {
    open_rig(2,4);
    const uint32_t PRIVATE=AIOS_MEMORY_PRIVATE_CONTEXT;
    aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
    aios_workload_spec s=rig_spec();
    s.reserve_bytes=64*MIB;s.ceiling_bytes=48*MIB;s.declared_bytes=100*MIB;           /* what it says of itself binds nobody */
    script is={.known=AIOS_WORKLOAD_KNOWS_CURRENT|AIOS_WORKLOAD_KNOWS_CEILING,.current=10*MIB};
    aios_workload h=rig_running(&w,&s,&is);
    scripted *p=rig_process(&w,h);
    CHECK(p->info.ceiling_bytes==48*MIB && !strcmp(p->info.name,"w") && p->info.links==1);
    aios_workload_snapshot q=rig_look(&w,h);
    CHECK(q.reserved_bytes==64*MIB && q.ceiling_bytes==48*MIB && q.current_bytes==10*MIB && q.drawn_bytes==10*MIB);
    CHECK(q.declared_bytes==100*MIB && (q.known&AIOS_WORKLOAD_KNOWS_DECLARED));
    CHECK(!(q.known&(AIOS_WORKLOAD_KNOWS_PEAK|AIOS_WORKLOAD_KNOWS_CACHED|AIOS_WORKLOAD_KNOWS_RESIDENT)) && !q.peak_bytes);
    /* Measured memory changes places with reserved memory. The sum is the reservation, always. */
    static const uint64_t seen[]={0,1,30*MIB,48*MIB,64*MIB,65*MIB,UINT64_MAX,5*MIB,0,20*MIB};
    for(unsigned i=0;i<sizeof(seen)/sizeof(seen[0]);i++) {
        p->is.current=seen[i];
        pass(100000000);step(h);
        aios_ledger_class c=rig_class(&w.g,PRIVATE);
        CHECK(c.reserved+c.committed==64*MIB && c.committed==(seen[i]<64*MIB?seen[i]:64*MIB));
        CHECK(rig_look(&w,h).current_bytes==seen[i] && rig_table(&w).drawn_bytes==c.committed);
        CHECK(rig_class(&w.g,AIOS_MEMORY_ALL).reserved+rig_class(&w.g,AIOS_MEMORY_ALL).committed==before.reserved+before.committed+64*MIB);
    }
    /* File pages that can be taken back are still everybody's. */
    p->is.known|=AIOS_WORKLOAD_KNOWS_CACHED|AIOS_WORKLOAD_KNOWS_PEAK;p->is.cached=15*MIB;p->is.peak=21*MIB;
    pass(100000000);step(h);CHECK(rig_look(&w,h).drawn_bytes==5*MIB && rig_look(&w,h).peak_bytes==21*MIB);
    p->is.cached=25*MIB;pass(100000000);step(h);CHECK(rig_look(&w,h).drawn_bytes==0);
    /* Without the group's numbers the first process has to do; without any, all stays reserved. */
    p->is.known=AIOS_WORKLOAD_KNOWS_RESIDENT;p->is.resident=7*MIB;
    pass(100000000);step(h);
    q=rig_look(&w,h);
    CHECK(q.drawn_bytes==7*MIB && q.current_bytes==20*MIB && !(q.known&AIOS_WORKLOAD_KNOWS_CURRENT) && !(q.known&AIOS_WORKLOAD_KNOWS_CEILING));
    p->is.known=0;pass(100000000);step(h);
    CHECK(rig_look(&w,h).drawn_bytes==7*MIB);                                          /* the last that was known */
    /* Measured only when it is due. */
    p->is.known=AIOS_WORKLOAD_KNOWS_CURRENT;p->is.current=9*MIB;
    uint64_t at=rig_look(&w,h).measured_ns;
    pass(99999999);step(h);CHECK(rig_look(&w,h).measured_ns==at && rig_look(&w,h).drawn_bytes==7*MIB);
    pass(1);step(h);CHECK(rig_look(&w,h).measured_ns>at && rig_look(&w,h).drawn_bytes==9*MIB);
    /* The FMS holds back what is promised and not used yet, once: 55 of 64 MiB here. */
    aios_ledger_usage u;CHECK(aios_ledger_get_usage(w.g.ledger,&u)==AIOS_OK && u.reserved[PRIVATE]==55*MIB && u.committed[PRIVATE]==9*MIB);
    /* Memory that has left the host's available bytes and is drawn is not subtracted again: the
       same picture before and after the process has filled 32 MiB. */
    aios_entitlement e[2];
    for(int filled=0;filled<2;filled++) {
        p->is.current=filled?32*MIB:0;pass(100000000);step(h);
        for(int i=0;i<2;i++)e[filled]=rig_sample(&w.g,1,2048*MIB-p->is.current,AIOS_PRESSURE_NORMAL);     /* the first may predate it */
    }
    CHECK(e[0].memory_ceiling_bytes==e[1].memory_ceiling_bytes && e[0].resident_ceiling==e[1].resident_ceiling && e[0].memory_ceiling_bytes);
    /* All of it counts until the end is confirmed. */
    p->is.clears_slowly=1;p->is.dies_slowly=1;
    CHECK(aios_workload_terminate(T,h)==AIOS_OK);
    aios_ledger_class c=rig_class(&w.g,PRIVATE);CHECK(c.reserved+c.committed==64*MIB);
    step(h);c=rig_class(&w.g,PRIVATE);CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_CLEARING && c.reserved+c.committed==64*MIB);
    step(h);c=rig_class(&w.g,PRIVATE);CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_ENDED && c.reserved+c.committed==0);
    CHECK(rig_look(&w,h).reclaimed_bytes==64*MIB && rig_table(&w).reclaimed_bytes==64*MIB);
    CHECK(aios_workload_retire(T,h)==AIOS_OK);

    /* No room: neither memory nor a resident context is taken, however large the wish. */
    static const uint64_t wishes[]={UINT64_MAX,UINT64_MAX/2,UINT64_C(1)<<40,4096*MIB};
    uint32_t residents;
    for(unsigned i=0;i<4;i++) {
        s.reserve_bytes=wishes[i];s.ceiling_bytes=0;
        h=rig_registered(&w,&s);
        CHECK(aios_workload_admit(T,h)==AIOS_REFUSED && rig_look(&w,h).state==AIOS_WORKLOAD_REGISTERED);
        CHECK(aios_registry_count(w.g.registry,&residents)==AIOS_OK && residents==0 && rig_table(&w).active==0);
        aios_ledger_class now=rig_class(&w.g,AIOS_MEMORY_ALL);
        CHECK(now.reserved==before.reserved && now.committed==before.committed);
        CHECK(aios_workload_retire(T,h)==AIOS_OK);
    }
    /* Two of 1.2 GiB do not fit into what the FMS allows here; one does, and then the other. */
    s.reserve_bytes=1200*MIB;
    aios_workload x=rig_registered(&w,&s),y=rig_registered(&w,&s);
    CHECK(aios_workload_admit(T,x)==AIOS_OK && aios_workload_admit(T,y)==AIOS_REFUSED);
    CHECK(aios_workload_retire(T,x)==AIOS_OK && aios_workload_admit(T,y)==AIOS_OK && aios_workload_retire(T,y)==AIOS_OK);
    CHECK(rig_table(&w).refusals==5);
    rig_workloads_shut(&w);
}
static void test_entitlement(void) {
    open_rig(2,4);
    aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
    aios_workload_spec s=rig_spec();s.links=3;s.link[1]=s.link[2]=s.link[0];
    script is={.echo=1};
    char b[64];uint32_t n;
    /* Admission without execution: nobody is resident yet. */
    aios_workload h=rig_registered(&w,&s);
    aios_workload_snapshot q=rig_look(&w,h);
    CHECK(q.may_admit && !q.may_dispatch && q.publication);
    CHECK(aios_workload_admit(T,h)==AIOS_OK && aios_workload_start(T,h,&is)==AIOS_OK);
    step(h);CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_RUNNING);
    CHECK(aios_workload_send(T,h,0,"x",1,1000)==AIOS_REFUSED && rig_table(&w).dispatch_refusals==1);
    CHECK(rig_process(&w,h)->to_bytes[0]==0 && rig_look(&w,h).outstanding==0);
    /* The context that it is makes the FMS grant a lane, to it as to any other. However many links
       it has, it is one process and occupies one. */
    aios_workload other=rig_registered(&w,&s);
    CHECK(aios_workload_admit(T,other)==AIOS_OK && aios_workload_start(T,other,&is)==AIOS_OK);
    step(other);
    rig_capacity(&w.g,1);
    CHECK(rig_look(&w,h).may_dispatch);
    CHECK(aios_workload_send(T,h,0,"one",3,1000)==AIOS_OK && aios_workload_send(T,h,1,"two",3,1000)==AIOS_OK);
    aios_lane_status l;CHECK(aios_authority_lanes(w.g.authority,&l)==AIOS_OK && l.executing==1 && rig_look(&w,h).outstanding==2);
    CHECK(aios_workload_send(T,h,0,"four",4,1000)==AIOS_BUSY);                                          /* one at a time */
    CHECK(aios_workload_send(T,other,0,"x",1,1000)==AIOS_BUSY && rig_table(&w).dispatch_refusals==2);    /* the lane is taken */
    aios_ticket ticket;
    CHECK(aios_authority_acquire(w.g.authority,atomic_load(&rig_clock),1,&ticket)==AIOS_BUSY);           /* for anybody */
    rig_capacity(&w.g,2);
    CHECK(aios_workload_send(T,other,0,"x",1,1000)==AIOS_OK);
    CHECK(aios_authority_lanes(w.g.authority,&l)==AIOS_OK && l.executing==2);
    /* One lane less than are at work: nobody gets more until one is given back. */
    rig_capacity(&w.g,1);
    CHECK(aios_workload_send(T,h,2,"three",5,1000)==AIOS_BUSY);
    CHECK(aios_workload_receive(T,other,0,b,sizeof(b),&n)==AIOS_OK && aios_workload_send(T,h,2,"three",5,1000)==AIOS_OK);
    CHECK(aios_workload_receive(T,h,2,b,sizeof(b),&n)==AIOS_OK && n==5 && !memcmp(b,"three",5));
    CHECK(aios_workload_terminate(T,other)==AIOS_OK && rig_look(&w,other).state==AIOS_WORKLOAD_STOPPING);
    step(other);CHECK(rig_look(&w,other).state==AIOS_WORKLOAD_ENDED && aios_workload_retire(T,other)==AIOS_OK);
    /* Withdrawn: nothing new, but what was accepted is answered, and its lane returned. */
    rig_capacity(&w.g,0);
    q=rig_look(&w,h);CHECK(!q.may_admit && !q.may_dispatch && q.state==AIOS_WORKLOAD_RUNNING);
    CHECK(aios_workload_receive(T,h,0,b,sizeof(b),&n)==AIOS_OK && n==3 && !memcmp(b,"one",3));
    CHECK(aios_workload_receive(T,h,1,b,sizeof(b),&n)==AIOS_OK && !memcmp(b,"two",3) && rig_look(&w,h).outstanding==0);
    CHECK(aios_authority_lanes(w.g.authority,&l)==AIOS_OK && l.executing==0);
    CHECK(aios_workload_send(T,h,0,"x",1,1000)==AIOS_REFUSED);
    aios_workload x=rig_registered(&w,&s);
    CHECK(aios_workload_admit(T,x)==AIOS_REFUSED && rig_look(&w,x).state==AIOS_WORKLOAD_REGISTERED);
    /* The process itself goes on: that is not what an entitlement is about. */
    uint32_t observed=rig_process(&w,h)->observed;
    step(h);CHECK(rig_process(&w,h)->observed==observed+1 && atomic_load(&w.asked[AIOS_ASK_KILL])==1 && !atomic_load(&w.asked[AIOS_ASK_FREEZE]));
    CHECK(aios_workload_freeze(T,h,1)==AIOS_OK && rig_look(&w,h).frozen && rig_process(&w,h)->frozen);  /* this is, by name */
    CHECK(aios_workload_freeze(T,h,0)==AIOS_OK && !rig_look(&w,h).frozen);
    rig_process(&w,h)->is.cannot_freeze=1;CHECK(aios_workload_freeze(T,h,1)==AIOS_REFUSED && !rig_look(&w,h).frozen);
    /* Renewed. */
    rig_capacity(&w.g,1);
    CHECK(aios_workload_send(T,h,0,"y",1,1000)==AIOS_OK && aios_workload_receive(T,h,0,b,sizeof(b),&n)==AIOS_OK);
    CHECK(aios_workload_admit(T,x)==AIOS_OK);
    /* Withdrawn between admission and start: stays admitted, and starts when there is one again. */
    rig_capacity(&w.g,0);
    CHECK(aios_workload_start(T,x,&is)==AIOS_REFUSED && rig_look(&w,x).state==AIOS_WORKLOAD_ADMITTED && atomic_load(&w.started)==2);
    rig_capacity(&w.g,1);
    is.slow_start=3;
    CHECK(aios_workload_start(T,x,&is)==AIOS_OK);
    /* Withdrawn while it starts: it becomes ready, and waits. */
    rig_capacity(&w.g,0);
    rig_until(&w,x,AIOS_WORKLOAD_RUNNING);
    CHECK(aios_workload_send(T,x,0,"z",1,1000)==AIOS_REFUSED);
    /* Expired, without anybody publishing a word. */
    w.g.validity=1000;rig_capacity(&w.g,2);w.g.validity=UINT64_C(1)<<40;
    CHECK(rig_look(&w,h).may_dispatch);
    pass(1000);
    q=rig_look(&w,h);CHECK(!q.may_dispatch && !q.may_admit);
    CHECK(aios_workload_send(T,h,0,"x",1,1000)==AIOS_REFUSED);
    aios_workload z=rig_registered(&w,&s);
    CHECK(aios_workload_admit(T,z)==AIOS_REFUSED && aios_workload_retire(T,z)==AIOS_OK);
    /* Draining, ending and clearing need no permission. */
    CHECK(aios_workload_drain(T,h,1000,1)==AIOS_OK && aios_workload_terminate(T,x)==AIOS_OK);
    rig_until(&w,h,AIOS_WORKLOAD_ENDED);rig_until(&w,x,AIOS_WORKLOAD_ENDED);
    gone(h,&before);gone(x,&before);
    /* Not even an authority that has closed keeps one from leaving. */
    rig_capacity(&w.g,0);rig_sample(&w.g,2,2048*MIB,AIOS_PRESSURE_NORMAL);
    h=rig_running(&w,&s,&is);
    CHECK(aios_authority_close(w.g.authority)==AIOS_OK && aios_workload_terminate(T,h)==AIOS_OK);
    rig_until(&w,h,AIOS_WORKLOAD_ENDED);gone(h,&before);
    rig_workloads_shut(&w);
}
static void test_requests(void) {
    open_rig(3,4);
    aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
    aios_workload_spec s=rig_spec();s.links=2;s.link[1]=(aios_link_config){24,24,0};
    aios_workload h=rig_running(&w,&s,NULL);
    scripted *p=rig_process(&w,h);
    char b[600];uint32_t n;
    rig_capacity(&w.g,1);
    CHECK(aios_workload_send(T,h,2,"x",1,1)==AIOS_INVALID && aios_workload_send(T,h,0,NULL,1,1)==AIOS_INVALID);
    CHECK(aios_workload_send(T,h,0,b,513,1)==AIOS_INVALID && aios_workload_send(T,h,1,b,23,1)==AIOS_INVALID);
    CHECK(aios_workload_receive(T,h,0,b,sizeof(b),&n)==AIOS_BUSY && aios_workload_receive(T,h,2,b,1,&n)==AIOS_INVALID);
#define ANSWER(link,text) do {uint32_t k_=(uint32_t)strlen(text);memset(p->from[link],0,4);p->from[link][0]=(unsigned char)k_; \
        memcpy(p->from[link]+4,(text),k_);p->from_bytes[link]=k_+4;} while(0)
    /* One lane does not wait for the other. */
    memset(b,7,24);
    CHECK(aios_workload_send(T,h,0,"slow",4,5000)==AIOS_OK && aios_workload_send(T,h,1,b,24,5000)==AIOS_OK);
    ANSWER(1,"abcdefghijklmnopqrstuvwx");
    CHECK(aios_workload_receive(T,h,1,b,sizeof(b),&n)==AIOS_OK && n==24 && aios_workload_receive(T,h,0,b,sizeof(b),&n)==AIOS_BUSY);
    CHECK(rig_look(&w,h).outstanding==1 && rig_look(&w,h).link[0].outstanding && !rig_look(&w,h).link[1].outstanding);
    /* The answer is noticed by a step as well, and then waits to be taken. */
    ANSWER(0,"yes");step(h);
    CHECK(rig_look(&w,h).outstanding==0 && rig_look(&w,h).link[0].arrived);
    CHECK(aios_workload_send(T,h,0,"next",4,5000)==AIOS_BUSY);                 /* first take the one before */
    CHECK(aios_workload_receive(T,h,0,b,2,&n)==AIOS_NOMEM && n==3 && aios_workload_receive(T,h,0,b,3,&n)==AIOS_OK);
    /* Not written in time: given up, said once, and the link goes on. */
    p->full[0]=1;
    CHECK(aios_workload_send(T,h,0,"late",4,5000)==AIOS_OK && rig_look(&w,h).link[0].later==1);
    pass(5000);step(h);
    CHECK(rig_look(&w,h).outstanding==0 && rig_look(&w,h).link[0].expired==1 && rig_look(&w,h).link[0].condition==AIOS_LINK_OPEN);
    CHECK(aios_workload_receive(T,h,0,b,9,&n)==AIOS_EXPIRED && aios_workload_receive(T,h,0,b,9,&n)==AIOS_BUSY);
    p->full[0]=0;
    /* No answer expected: the lane is free once it is written. */
    CHECK(aios_workload_send(T,h,0,"tell",4,0)==AIOS_OK && rig_look(&w,h).outstanding==0);
    p->full[0]=1;
    CHECK(aios_workload_send(T,h,0,"tell",4,0)==AIOS_OK && rig_look(&w,h).outstanding==1);
    p->full[0]=0;step(h);CHECK(rig_look(&w,h).outstanding==0);
    /* A frame nobody asked for is delivered, and is no answer to what is not even written. */
    ANSWER(0,"news");p->full[0]=1;
    CHECK(aios_workload_send(T,h,0,"ask",3,5000)==AIOS_OK);step(h);
    CHECK(aios_workload_receive(T,h,0,b,9,&n)==AIOS_OK && n==4 && rig_look(&w,h).outstanding==1);
    p->full[0]=0;step(h);ANSWER(0,"told");
    CHECK(aios_workload_receive(T,h,0,b,9,&n)==AIOS_OK && !memcmp(b,"told",4) && rig_look(&w,h).outstanding==0);
    /* Written, and no answer: a late one could be mistaken for the next. */
    CHECK(aios_workload_send(T,h,0,"hello?",6,5000)==AIOS_OK);
    pass(5000);
    CHECK(aios_workload_receive(T,h,0,b,9,&n)==AIOS_EXPIRED && aios_workload_receive(T,h,0,b,9,&n)==AIOS_LOST);
    CHECK(rig_look(&w,h).link[0].condition==AIOS_LINK_TOO_SLOW && aios_workload_send(T,h,0,"x",1,1)==AIOS_LOST);
    ANSWER(0,"now");CHECK(aios_workload_receive(T,h,0,b,9,&n)==AIOS_LOST);
    /* The other link is as good as before, until the peer closes it. */
    memset(b,1,24);
    CHECK(aios_workload_send(T,h,1,b,24,5000)==AIOS_OK);
    p->hung_up[1]=1;
    step(h);CHECK(rig_look(&w,h).outstanding==0 && aios_workload_receive(T,h,1,b,99,&n)==AIOS_LOST);
    CHECK(rig_look(&w,h).link[1].condition==AIOS_LINK_HUNG_UP && rig_look(&w,h).state==AIOS_WORKLOAD_RUNNING);
    aios_workloads_stats t=rig_table(&w);
    CHECK(t.requests==8 && t.answers==5 && t.abandoned==3);
    CHECK(aios_workload_terminate(T,h)==AIOS_OK);rig_until(&w,h,AIOS_WORKLOAD_ENDED);gone(h,&before);

    /* Draining waits for the answers that are due, not for longer than they may take, and takes
       no new requests. */
    h=rig_running(&w,&s,NULL);p=rig_process(&w,h);
    CHECK(aios_workload_send(T,h,0,"last",4,5000)==AIOS_OK && aios_workload_drain(T,h,1000000,1)==AIOS_OK);
    unsigned asked=atomic_load(&w.asked[AIOS_ASK_END_INPUT]);
    step(h);step(h);
    CHECK(aios_workload_send(T,h,1,b,24,5000)==AIOS_INVALID && atomic_load(&w.asked[AIOS_ASK_END_INPUT])==asked);
    ANSWER(0,"done");
    CHECK(aios_workload_receive(T,h,0,b,9,&n)==AIOS_OK && !memcmp(b,"done",4));
    rig_until(&w,h,AIOS_WORKLOAD_ENDED);CHECK(rig_look(&w,h).cause==AIOS_CAUSE_COMPLETED);gone(h,&before);
    /* An answer that nobody took is still there when the process no longer is. */
    h=rig_running(&w,&s,NULL);p=rig_process(&w,h);
    CHECK(aios_workload_send(T,h,0,"last",4,5000)==AIOS_OK);
    ANSWER(0,"will");p->is.exit_after=1;
    rig_until(&w,h,AIOS_WORKLOAD_ENDED);
    CHECK(aios_workload_receive(T,h,0,b,9,&n)==AIOS_OK && !memcmp(b,"will",4) && aios_workload_receive(T,h,0,b,9,&n)==AIOS_LOST);
    gone(h,&before);
    /* It dies with requests under way: their lanes are free again. */
    h=rig_running(&w,&s,&(script){.exit_after=3,.code=1});
    memset(b,1,24);
    CHECK(aios_workload_send(T,h,0,"a",1,UINT64_MAX)==AIOS_OK && aios_workload_send(T,h,1,b,24,UINT64_MAX)==AIOS_OK);
    rig_until(&w,h,AIOS_WORKLOAD_FAILED);
    aios_lane_status l;CHECK(aios_authority_lanes(w.g.authority,&l)==AIOS_OK && l.executing==0);
    gone(h,&before);
    rig_workloads_shut(&w);
}
static void test_outputs(void) {
    open_rig(1,2);
    static char says[4001];
    for(int i=0;i<4000;i++)says[i]=i%10==9?'\n':(char)('a'+i%26);
    script is={.says=says};
    aios_workload h=rig_running(&w,NULL,&is);
    char b[300];uint32_t n;
    for(int i=0;i<3;i++)step(h);
    aios_workload_snapshot q=rig_look(&w,h);
    CHECK(q.output_bytes[0]==4000 && q.dropped_bytes[0]==4000-256 && q.dropped_lines[0]==374 && q.output_bytes[1]==0);
    CHECK(aios_workload_output(T,h,0,b,sizeof(b),&n)==AIOS_OK && n==256 && !memcmp(b,says+4000-256,256));
    CHECK(aios_workload_output(T,h,0,b,10,&n)==AIOS_OK && n==10 && !memcmp(b,says+3990,10));     /* the newest */
    CHECK(aios_workload_output(T,h,1,b,10,&n)==AIOS_OK && n==0 && aios_workload_output(T,h,2,b,10,&n)==AIOS_INVALID);
    CHECK(aios_workload_terminate(T,h)==AIOS_OK);rig_until(&w,h,AIOS_WORKLOAD_ENDED);
    CHECK(aios_workload_output(T,h,0,b,sizeof(b),&n)==AIOS_OK && n==256);                         /* until it is retired */
    CHECK(aios_workload_retire(T,h)==AIOS_OK);
    h=rig_registered(&w,NULL);
    CHECK(aios_workload_output(T,h,0,b,sizeof(b),&n)==AIOS_OK && n==0 && aios_workload_retire(T,h)==AIOS_OK);
    rig_workloads_shut(&w);
}
static void test_next(void) {
    open_rig(1,4);
    uint64_t next=1;
    CHECK(aios_workloads_step(T,&next)==AIOS_OK && next==UINT64_MAX);
    aios_workload_spec s=rig_spec();s.ready=AIOS_READY_DECLARED;s.ready_ns=5000;
    aios_workload h=rig_registered(&w,&s);
    CHECK(aios_workload_step(T,h,&next)==AIOS_OK && next==UINT64_MAX);
    CHECK(aios_workload_admit(T,h)==AIOS_OK && aios_workload_start(T,h,NULL)==AIOS_OK);
    CHECK(aios_workloads_step(T,&next)==AIOS_OK && next==5000);
    pass(4000);CHECK(aios_workloads_step(T,&next)==AIOS_OK && next==1000);
    CHECK(aios_workload_declare_ready(T,h)==AIOS_OK && aios_workloads_step(T,&next)==AIOS_OK && next==0);    /* news */
    CHECK(aios_workloads_step(T,&next)==AIOS_OK && next==100000000);
    rig_capacity(&w.g,1);
    CHECK(aios_workload_send(T,h,0,"x",1,777)==AIOS_OK && aios_workloads_step(T,&next)==AIOS_OK && next==777);
    {scripted *p=rig_process(&w,h);char b[8];uint32_t n;memcpy(p->from[0],"\1\0\0\0y",5);p->from_bytes[0]=5;
    CHECK(aios_workloads_step(T,&next)==AIOS_OK && next==0 && aios_workloads_step(T,&next)==AIOS_OK && next==100000000);
    CHECK(aios_workload_receive(T,h,0,b,8,&n)==AIOS_OK && n==1);}
    CHECK(aios_workload_drain(T,h,100,0)==AIOS_OK && aios_workloads_step(T,&next)==AIOS_OK && next==100);
    /* The step that sees the end says so, and then there is nothing to wait for. */
    CHECK(aios_workloads_step(T,&next)==AIOS_OK && next==0 && rig_look(&w,h).state==AIOS_WORKLOAD_ENDED);
    CHECK(aios_workloads_step(T,&next)==AIOS_OK && next==UINT64_MAX);
    CHECK(rig_look(&w,h).state==AIOS_WORKLOAD_ENDED && aios_workload_retire(T,h)==AIOS_OK);
    rig_workloads_shut(&w);
}
int main(void) {
    test_table();test_states();test_starts();test_ending();test_accounts();test_entitlement();test_requests();test_outputs();test_next();
    SUITE_END("workload");
    return 0;
}
