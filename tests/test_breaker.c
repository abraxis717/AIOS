/* Memory accounting and the breakers: figures, limits, hysteresis, what the FMS does with
   them, claims by several threads at once, and the memory and processor time of workloads
   that used to be counted twice. */
#include "support/aios_test.h"
#include "support/workload_rig.h"
#include "aios/breaker.h"
#include <string.h>

#define SECOND UINT64_C(1000000000)
#define GIB (1024*MIB)
static workloads_rig w;
static aios_breakers_config defaults(uint64_t usable) {
    aios_breakers_config c;CHECK(aios_breakers_defaults(&c,sizeof(c),usable,0)==AIOS_OK);
    return c;
}
static uint64_t read_figure(const aios_physical *p,aios_physical_figure f){uint64_t n;MUST(aios_physical_get(p,f,&n));return n;}

static void test_figures(void) {
    aios_physical p;aios_physical_init(&p);
    uint64_t n=7;uint32_t which;
    CHECK(p.size==sizeof(p) && !aios_physical_get(&p,AIOS_PHYSICAL_FREE,&n) && !n && aios_physical_check(&p,&which)==AIOS_OK);
    aios_physical_derive(&p);
    CHECK(!aios_physical_get(&p,AIOS_PHYSICAL_UNMANAGED,NULL) && !aios_physical_get(&p,AIOS_PHYSICAL_HEADROOM,NULL));
#define SET(f,mib) aios_physical_set(&p,AIOS_PHYSICAL_##f,AIOS_FIGURE_MEASURED,(mib)*MIB,0)
    SET(USABLE,8000);SET(FREE,1000);SET(AVAILABLE,4000);SET(ANONYMOUS,2500);SET(SHARED,500);SET(FILE,3000);SET(KERNEL,600);SET(RECLAIMABLE,3000);
    aios_physical_derive(&p);
    CHECK(aios_physical_check(&p,&which)==AIOS_OK && which==AIOS_PHYSICAL_FIGURES);
    CHECK(read_figure(&p,AIOS_PHYSICAL_UNMANAGED)==3000*MIB && read_figure(&p,AIOS_PHYSICAL_HEADROOM)==4000*MIB);
    /* Ledger and groups describe the same pages: only the larger one is taken off. */
    SET(COMMITTED,700);SET(WORKLOADS,600);SET(RESERVED,300);SET(PROTECTED,500);
    aios_physical_derive(&p);
    CHECK(read_figure(&p,AIOS_PHYSICAL_UNMANAGED)==2300*MIB && read_figure(&p,AIOS_PHYSICAL_HEADROOM)==3200*MIB);
    /* Compressed memory occupies pages. It fits here only in what is not accounted for. */
    SET(COMPRESSED,400);CHECK(aios_physical_check(&p,&which)==AIOS_OK);
    SET(COMPRESSED,401);CHECK(aios_physical_check(&p,&which)==AIOS_INVALID && which==AIOS_PHYSICAL_COMPRESSED);
    aios_physical_set(&p,AIOS_PHYSICAL_KERNEL,AIOS_FIGURE_ESTIMATED,600*MIB,MIB);CHECK(aios_physical_check(&p,&which)==AIOS_OK);
    SET(COMPRESSED,0);SET(AVAILABLE,8001);CHECK(aios_physical_check(&p,&which)==AIOS_INVALID && which==AIOS_PHYSICAL_AVAILABLE);
    SET(AVAILABLE,4000);SET(SWAP_DISK,10);SET(SWAP_DISK_USED,11);CHECK(aios_physical_check(&p,&which)==AIOS_INVALID && which==AIOS_PHYSICAL_SWAP_DISK_USED);
    for(uint32_t i=0;i<AIOS_PHYSICAL_FIGURES;i++)CHECK(strcmp(aios_physical_name(i),"unknown")!=0);
    CHECK(!strcmp(aios_physical_name(AIOS_PHYSICAL_FIGURES),"unknown") && !strcmp(aios_figure_source_name(5),"accounted") && !strcmp(aios_figure_source_name(6),"unknown"));
}

static void test_defaults(void) {
    aios_breakers_config c;aios_breakers b;
    CHECK(aios_breakers_defaults(&c,sizeof(c)-1,8*GIB,0)==AIOS_INVALID && aios_breakers_defaults(&c,sizeof(c),GIB-1,0)==AIOS_INVALID);
    static const struct {uint64_t usable,gpu,emergency;} machines[]={
        {3800*MIB,256*MIB,3800*MIB/16},{2000*MIB,0,192*MIB},{7800*MIB,512*MIB,7800*MIB/16},{16*GIB,0,GIB},{64*GIB,GIB,2*GIB}};
    for(size_t i=0;i<sizeof(machines)/sizeof(machines[0]);i++) {
        CHECK(aios_breakers_defaults(&c,sizeof(c),machines[i].usable,machines[i].gpu)==AIOS_OK && aios_breakers_init(&b,&c)==AIOS_OK);
        const aios_breaker_limits *l=c.limit;
        CHECK(l[AIOS_BREAKER_EMERGENCY].trip_bytes==machines[i].emergency && l[AIOS_BREAKER_HARD].trip_bytes>l[AIOS_BREAKER_EMERGENCY].trip_bytes);
        CHECK(l[AIOS_BREAKER_SOFT].trip_bytes>=l[AIOS_BREAKER_HARD].trip_bytes+machines[i].gpu && l[AIOS_BREAKER_SOFT].clear_bytes<machines[i].usable/2);
        CHECK(l[AIOS_BREAKER_UNMANAGED].trip_bytes+l[AIOS_BREAKER_EMERGENCY].trip_bytes+machines[i].gpu<machines[i].usable);
    }
    c=defaults(8*GIB);
    aios_breakers_config x;
#define BAD(change) do{x=c;change;CHECK(aios_breakers_init(&b,&x)==AIOS_INVALID);}while(0)
    BAD(x.size--);BAD(x.enforce_swap=2);BAD(x.reserved=1);BAD(x.limit[0].recovery_samples=0);BAD(x.limit[1].clear_bytes=x.limit[1].trip_bytes-1);
    BAD(x.limit[AIOS_BREAKER_UNMANAGED].clear_bytes=x.limit[AIOS_BREAKER_UNMANAGED].trip_bytes+1);
    BAD(x.limit[AIOS_BREAKER_HARD].trip_bytes=x.limit[AIOS_BREAKER_EMERGENCY].trip_bytes-1);
    BAD(x.limit[AIOS_BREAKER_COMPRESSION].trip_bytes=MIB);
    x=c;memset(&x.limit[AIOS_BREAKER_SOFT],0,sizeof(x.limit[0]));CHECK(aios_breakers_init(&b,&x)==AIOS_OK);     /* off */
    CHECK(aios_breaker_refuses(NULL,AIOS_BREAKER_HARD) && aios_breaker_refuses(&b,AIOS_BREAKER_COUNT) && !strcmp(aios_breaker_name(8),"unknown"));
}

static aios_breakers brk;
static uint64_t at_ns;
static uint32_t see(uint64_t mib,int known) {
    uint64_t v[AIOS_BREAKER_COUNT];uint32_t k[AIOS_BREAKER_COUNT];
    for(int i=0;i<AIOS_BREAKER_COUNT;i++){v[i]=mib*MIB;k[i]=(uint32_t)known;}
    aios_breakers_observe(&brk,v,k,at_ns);
    return brk.at[AIOS_BREAKER_HARD].state;
}
static void test_hysteresis(void) {
    aios_breakers_config c=defaults(8*GIB);
    c.limit[AIOS_BREAKER_HARD]=(aios_breaker_limits){1000*MIB,1200*MIB,SECOND,3,0};
    CHECK(aios_breakers_init(&brk,&c)==AIOS_OK);at_ns=SECOND;
    const aios_breaker_status *h=&brk.at[AIOS_BREAKER_HARD];
    CHECK(h->state==AIOS_BREAKER_OFF && see(0,0)==AIOS_BREAKER_OFF && see(1000,1)==AIOS_BREAKER_CLOSED);
    CHECK(see(999,1)==AIOS_BREAKER_OPEN && h->trips==1 && h->value==999*MIB);
    /* Between the two values nothing changes, however long it lasts. */
    for(int i=0;i<10;i++){at_ns+=SECOND;CHECK(see(1199,1)==AIOS_BREAKER_OPEN);}
    CHECK(see(1200,1)==AIOS_BREAKER_RECOVERING && see(1200,1)==AIOS_BREAKER_RECOVERING && aios_breaker_refuses(&brk,AIOS_BREAKER_HARD));
    CHECK(see(1199,1)==AIOS_BREAKER_OPEN);                       /* begins again */
    see(1300,1);see(1300,1);CHECK(see(1300,1)==AIOS_BREAKER_CLOSED && !aios_breaker_refuses(&brk,AIOS_BREAKER_HARD));
    /* Enough samples, but too soon after the last trouble. */
    CHECK(see(10,1)==AIOS_BREAKER_OPEN);
    for(int i=0;i<50;i++)CHECK(see(5000,1)==AIOS_BREAKER_RECOVERING);
    at_ns+=SECOND;CHECK(see(5000,1)==AIOS_BREAKER_CLOSED && h->trips==2);
    /* An open one stays open without evidence, a closed one does not pretend. */
    see(10,1);at_ns+=5*SECOND;CHECK(see(0,0)==AIOS_BREAKER_OPEN);
    see(5000,1);see(5000,1);CHECK(see(0,0)==AIOS_BREAKER_OPEN);
    see(5000,1);see(5000,1);CHECK(see(5000,1)==AIOS_BREAKER_CLOSED && see(0,0)==AIOS_BREAKER_OFF);
    /* A value that swings around one limit opens it once. */
    uint64_t trips=h->trips;
    see(5000,1);
    for(int i=0;i<1000;i++){at_ns+=SECOND/10;see(i&1?999:1001,1);}
    CHECK(h->trips==trips+1);
    /* UNMANAGED opens above its value, SWAP with the first area. */
    const uint64_t top=c.limit[AIOS_BREAKER_UNMANAGED].trip_bytes/MIB;
    CHECK(aios_breakers_init(&brk,&c)==AIOS_OK);
    see(top,1);CHECK(!aios_breaker_refuses(&brk,AIOS_BREAKER_UNMANAGED) && aios_breaker_refuses(&brk,AIOS_BREAKER_SWAP));
    see(top+1,1);CHECK(aios_breaker_refuses(&brk,AIOS_BREAKER_UNMANAGED));
}

static void open_rig(uint32_t lanes,uint32_t contexts) {
    workloads_rig_config c;memset(&c,0,sizeof(c));
    c.base.lanes=lanes;c.base.contexts=contexts;c.base.pool.queue_capacity=4;c.base.pool.deferrable_capacity=4;
    aios_workloads_defaults(&c.table);c.table.capacity=8;
    rig_workloads_open(&w,&c);
}
static void pass(uint64_t ns){atomic_fetch_add(&rig_clock,ns);}
static aios_entitlement sample(uint64_t available_mib){pass(SECOND);return rig_sample(&w.g,8,available_mib*MIB,AIOS_PRESSURE_NORMAL);}
static aios_entitlement crowded(uint64_t available_mib) {
    pass(SECOND);uint64_t t=atomic_fetch_add(&rig_clock,1)+1;
    aios_resource_sample s={t,t+w.g.validity,available_mib*MIB,8,8,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};aios_entitlement e;
    MUST(aios_fms_tick(w.g.fms,&s,NULL,t,&e)==AIOS_OK);
    return e;
}
static aios_breaker_status status(aios_breaker b){aios_breaker_status s[AIOS_BREAKER_COUNT];MUST(aios_fms_get_breakers(w.g.fms,s)==AIOS_OK);return s[b];}

static void test_fms(void) {
    open_rig(4,4);
    CHECK(status(AIOS_BREAKER_HARD).state==AIOS_BREAKER_OFF && aios_fms_set_breakers(NULL,NULL)==AIOS_INVALID);
    aios_reservation r;
    CHECK(aios_fms_claim(w.g.fms,AIOS_BREAKER_ADMISSION,AIOS_MEMORY_COMMUNICATION,MIB,&r)==AIOS_INVALID);     /* no breakers */
    aios_breakers_config c;CHECK(aios_breakers_defaults(&c,sizeof(c),4*GIB,0)==AIOS_OK);
    aios_breakers_config wrong=c;wrong.size=1;
    CHECK(aios_fms_set_breakers(w.g.fms,&wrong)==AIOS_INVALID && aios_fms_set_breakers(w.g.fms,&c)==AIOS_OK);
    /* emergency 256, hard 384, compression 320, soft 640, admission 128 and restoration 384 beyond the reserve */
    sample(2048);
    aios_entitlement e=sample(2048);
    CHECK(e.permitted && e.lane_ceiling==4 && e.resident_ceiling>4 && status(AIOS_BREAKER_SOFT).state==AIOS_BREAKER_CLOSED);
    aios_fms_demand d,before;CHECK(aios_fms_get_demand(w.g.fms,&before)==AIOS_OK && !before.reclaim_bytes);
    e=sample(600);CHECK(aios_fms_get_demand(w.g.fms,&d)==AIOS_OK);
    CHECK(e.permitted && d.reclaim_requests==before.reclaim_requests+1 && d.reclaim_bytes==200*MIB && status(AIOS_BREAKER_SOFT).state==AIOS_BREAKER_OPEN);
    e=sample(383);CHECK(!e.permitted && e.drain && status(AIOS_BREAKER_HARD).state==AIOS_BREAKER_OPEN);   /* the strict policy */
    e=sample(255);CHECK(e.drain && status(AIOS_BREAKER_EMERGENCY).state==AIOS_BREAKER_OPEN && status(AIOS_BREAKER_COMPRESSION).state==AIOS_BREAKER_OPEN);
    CHECK(aios_fms_claim(w.g.fms,AIOS_BREAKER_COMPRESSION,AIOS_MEMORY_COMPRESSED,4096,&r)==AIOS_REFUSED && !r.serial);
    /* Well again, but one good sample is not enough. */
    e=sample(2048);CHECK(!e.permitted && status(AIOS_BREAKER_EMERGENCY).state==AIOS_BREAKER_RECOVERING);
    int rounds=0;while(!(e=sample(2048)).permitted)MUST(++rounds<50);
    CHECK(rounds>=3 && status(AIOS_BREAKER_EMERGENCY).state==AIOS_BREAKER_CLOSED && status(AIOS_BREAKER_EMERGENCY).trips==1);

    /* Claims: room for one is not there for the next. 2048-256-128 free of promises, 1024 left
       by the budget of the rig in no way less. */
    uint64_t free_mib=2048-256-128;aios_reservation many[32];int n=0;
    while(n<32 && aios_fms_claim(w.g.fms,AIOS_BREAKER_ADMISSION,AIOS_MEMORY_COMMUNICATION,100*MIB,&many[n])==AIOS_OK)n++;
    CHECK(n==(int)(free_mib/100) && status(AIOS_BREAKER_ADMISSION).refusals==1);
    CHECK(aios_fms_claim(w.g.fms,AIOS_BREAKER_RESTORATION,AIOS_MEMORY_COMPRESSED,MIB,&r)==AIOS_REFUSED);  /* must leave more */
    CHECK(aios_fms_claim(w.g.fms,AIOS_BREAKER_COMPRESSION,AIOS_MEMORY_COMPRESSED,100*MIB,&r)==AIOS_OK && aios_ledger_rollback(w.g.ledger,&r)==AIOS_OK);
    CHECK(aios_ledger_rollback(w.g.ledger,&many[--n])==AIOS_OK);
    CHECK(aios_fms_claim(w.g.fms,AIOS_BREAKER_ADMISSION,AIOS_MEMORY_COMMUNICATION,100*MIB,&many[n])==AIOS_OK);n++;
    /* Allocated, but no sample has seen it yet: it is still not there. */
    CHECK(aios_ledger_commit(w.g.ledger,&many[0])==AIOS_OK);
    CHECK(aios_fms_claim(w.g.fms,AIOS_BREAKER_ADMISSION,AIOS_MEMORY_COMMUNICATION,100*MIB,&r)==AIOS_REFUSED);
    /* Promises count against the headroom of the next tick too: the breaker opens before
       the operating system has seen a byte of them. */
    sample(2048);e=sample(1850);
    CHECK(status(AIOS_BREAKER_ADMISSION).state==AIOS_BREAKER_OPEN && e.permitted && e.resident_ceiling==4);
    aios_drone more;CHECK(aios_registry_admit_entitled(w.g.registry,atomic_load(&rig_clock),&more)==AIOS_REFUSED);
    CHECK(aios_fms_claim(w.g.fms,AIOS_BREAKER_ADMISSION,AIOS_MEMORY_COMMUNICATION,1,&r)==AIOS_REFUSED);
    CHECK(aios_ledger_release(w.g.ledger,&many[0])==AIOS_OK);
    for(int i=1;i<n;i++)CHECK(aios_ledger_rollback(w.g.ledger,&many[i])==AIOS_OK);
    for(int i=0;i<4;i++)e=sample(2048);
    CHECK(status(AIOS_BREAKER_ADMISSION).state==AIOS_BREAKER_CLOSED && e.resident_ceiling>4);
    CHECK(aios_registry_admit_entitled(w.g.registry,atomic_load(&rig_clock),&more)==AIOS_OK && aios_registry_retire(w.g.registry,more)==AIOS_OK);

    /* Old evidence is none. */
    pass(UINT64_C(1)<<41);
    CHECK(aios_fms_claim(w.g.fms,AIOS_BREAKER_COMPRESSION,AIOS_MEMORY_COMPRESSED,4096,&r)==AIOS_REFUSED);
    for(int i=0;i<4;i++)sample(2048);
#define WRONG(kind,cls,bytes) CHECK(aios_fms_claim(w.g.fms,kind,cls,bytes,&r)==AIOS_INVALID)
    WRONG(AIOS_BREAKER_SOFT,AIOS_MEMORY_COMPRESSED,1);WRONG(AIOS_BREAKER_ADMISSION,AIOS_MEMORY_PRIVATE_CONTEXT,1);
    WRONG(AIOS_BREAKER_ADMISSION,AIOS_MEMORY_COMPRESSED,0);WRONG(AIOS_BREAKER_ADMISSION,(aios_memory_class)AIOS_MEMORY_CLASS_COUNT,1);

    /* What others use, and swap. */
    aios_physical p;aios_physical_init(&p);
    CHECK(aios_fms_get_physical(w.g.fms,&p)==AIOS_REFUSED && aios_fms_report_physical(w.g.fms,&p)==AIOS_INVALID);
    p.timestamp_ns=atomic_load(&rig_clock);p.swap_known=1;
    aios_physical_set(&p,AIOS_PHYSICAL_USABLE,AIOS_FIGURE_MEASURED,4*GIB,0);aios_physical_set(&p,AIOS_PHYSICAL_AVAILABLE,AIOS_FIGURE_ESTIMATED,2*GIB,0);
    aios_physical_set(&p,AIOS_PHYSICAL_ANONYMOUS,AIOS_FIGURE_MEASURED,3*GIB+MIB,0);aios_physical_set(&p,AIOS_PHYSICAL_SHARED,AIOS_FIGURE_MEASURED,64*MIB,0);
    CHECK(aios_fms_report_physical(w.g.fms,&p)==AIOS_OK && aios_fms_report_physical(w.g.fms,&p)==AIOS_STALE);
    aios_physical full;CHECK(aios_fms_get_physical(w.g.fms,&full)==AIOS_OK && full.at[AIOS_PHYSICAL_COMMITTED].source==AIOS_FIGURE_ACCOUNTED);
    CHECK(read_figure(&full,AIOS_PHYSICAL_PROTECTED)==256*MIB && read_figure(&full,AIOS_PHYSICAL_UNMANAGED)==3*GIB+65*MIB-read_figure(&full,AIOS_PHYSICAL_COMMITTED));
    e=sample(2048);CHECK(status(AIOS_BREAKER_UNMANAGED).state==AIOS_BREAKER_OPEN && e.permitted && e.resident_ceiling==4 && status(AIOS_BREAKER_SWAP).state==AIOS_BREAKER_CLOSED);
    aios_physical_set(&p,AIOS_PHYSICAL_ANONYMOUS,AIOS_FIGURE_MEASURED,GIB,0);
    for(int i=0;i<4;i++){p.timestamp_ns=atomic_load(&rig_clock);p.disk_swaps=1;CHECK(aios_fms_report_physical(w.g.fms,&p)==AIOS_OK);e=sample(2048);}
    /* Swap is reported, and refuses only where that has been asked for. */
    CHECK(status(AIOS_BREAKER_UNMANAGED).state==AIOS_BREAKER_CLOSED && status(AIOS_BREAKER_SWAP).state==AIOS_BREAKER_OPEN && e.resident_ceiling>4);
    c.enforce_swap=1;CHECK(aios_fms_set_breakers(w.g.fms,&c)==AIOS_OK);
    p.timestamp_ns=atomic_load(&rig_clock);CHECK(aios_fms_report_physical(w.g.fms,&p)==AIOS_OK);
    e=sample(2048);CHECK(e.resident_ceiling==4 && aios_fms_claim(w.g.fms,AIOS_BREAKER_ADMISSION,AIOS_MEMORY_COMMUNICATION,1,&r)==AIOS_REFUSED);
    /* Others take every processor. Alone that withdraws everything; with a lane that is kept
       memory decides, and still does. */
    c.enforce_swap=0;c.lanes_kept=2;
    CHECK(aios_fms_set_breakers(w.g.fms,NULL)==AIOS_OK && sample(2048).permitted && !crowded(2048).permitted);
    CHECK(aios_fms_set_breakers(w.g.fms,&c)==AIOS_OK);sample(2048);
    e=crowded(2048);CHECK(e.permitted && e.lane_ceiling==2);
    CHECK(!crowded(300).permitted && sample(2048).lane_ceiling!=2);
    CHECK(aios_fms_set_breakers(w.g.fms,NULL)==AIOS_OK && sample(300).permitted);
    rig_workloads_shut(&w);
}

/* Several at once near the limit: together never more than there is. */
static atomic_uint_fast64_t got;static atomic_uint yes,no;static atomic_int go;
static void claimer(void *arg) {
    uint64_t mine=(uint64_t)(uintptr_t)arg;
    while(!atomic_load(&go))rig_nap();
    for(int i=0;i<2000;i++) {
        aios_reservation r;
        int rc=aios_fms_claim(w.g.fms,i&1?AIOS_BREAKER_ADMISSION:AIOS_BREAKER_COMPRESSION,AIOS_MEMORY_COMPRESSED,mine,&r);
        MUST(rc==AIOS_OK || rc==AIOS_REFUSED);
        if(rc!=AIOS_OK){atomic_fetch_add(&no,1);continue;}
        uint64_t all=atomic_fetch_add(&got,mine)+mine;
        MUST(all<=(uint64_t)(1024-256)*MIB);atomic_fetch_add(&yes,1);
        if(i%3==0){rig_nap();MUST(aios_ledger_commit(w.g.ledger,&r)==AIOS_OK);}
        atomic_fetch_sub(&got,mine);
        MUST((i%3==0?aios_ledger_release:aios_ledger_rollback)(w.g.ledger,&r)==AIOS_OK);
    }
}
static void test_together(void) {
    open_rig(2,1);
    aios_breakers_config c;CHECK(aios_breakers_defaults(&c,sizeof(c),4*GIB,0)==AIOS_OK && aios_fms_set_breakers(w.g.fms,&c)==AIOS_OK);
    for(int i=0;i<4;i++)sample(1024);
    aios_ledger_class before=rig_class(&w.g,AIOS_MEMORY_ALL);
    void *t[4];
    for(uintptr_t i=0;i<4;i++)CHECK(w.g.ops.thread_create(w.g.ops.context,claimer,(void*)((200+i*50)*(uintptr_t)MIB),&t[i])==0);
    atomic_store(&go,1);
    for(int i=0;i<4;i++)CHECK(w.g.ops.thread_join(w.g.ops.context,t[i])==0);
    aios_ledger_class after=rig_class(&w.g,AIOS_MEMORY_ALL);
    CHECK(atomic_load(&yes) && atomic_load(&yes)+atomic_load(&no)==8000 && !atomic_load(&got));
    CHECK(after.committed==before.committed && after.reserved==before.reserved);
    printf("claims: %u granted, %u refused\n",atomic_load(&yes),atomic_load(&no));
    rig_workloads_shut(&w);
}

/* A workload that computes on the lane it holds. The sampler sees its processor time as load
   of others; counting it there and as a lane was wrong. */
static aios_entitlement busy(double external) {
    pass(SECOND/10);
    uint64_t t=atomic_fetch_add(&rig_clock,1)+1;
    aios_resource_sample s={t,t+w.g.validity,2048*MIB,2,external,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    aios_entitlement e;MUST(aios_fms_tick(w.g.fms,&s,NULL,t,&e)==AIOS_OK);
    return e;
}
static void test_processor(void) {
    open_rig(2,1);busy(0);
    script burns={.cpu_milli=1000};
    aios_workload h=rig_running(&w,NULL,&burns);
    pass(2*SECOND);MUST(aios_workload_step(w.t,h,NULL)==AIOS_OK);
    aios_workload_usage u;CHECK(aios_workload_get_usage(w.t,h,&u)==AIOS_OK && (u.known&AIOS_USAGE_KNOWS_CPU) && u.busy_milli>990 && u.busy_milli<1010);
    CHECK(busy(0).lane_ceiling==2);
    /* Without a lane it is load like any other. */
    CHECK(busy(1).lane_ceiling==1);
    CHECK(aios_workload_send(w.t,h,0,"x",1,60*SECOND)==AIOS_OK);
    CHECK(busy(1).lane_ceiling==2);
    CHECK(busy(2).lane_ceiling==1);                 /* one of these is somebody else's */
    /* Only while it was measured not long ago... the horizon of the rig never ends, so: no lane, no credit. */
    pass(61*SECOND);MUST(aios_workload_step(w.t,h,NULL)==AIOS_OK);
    CHECK(!rig_look(&w,h).outstanding && busy(1).lane_ceiling==1);
    /* The soft limit reaches the adapter and is read back. */
    CHECK(aios_workload_set_soft_limit(w.t,h,0)==AIOS_INVALID && aios_workload_set_soft_limit(w.t,h,5*MIB)==AIOS_OK);
    pass(2*SECOND);MUST(aios_workload_step(w.t,h,NULL)==AIOS_OK);
    CHECK(aios_workload_get_usage(w.t,h,&u)==AIOS_OK && u.soft_limit_bytes==5*MIB && rig_process(&w,h)->soft==5*MIB);
    rig_process(&w,h)->is.no_soft_limit=1;CHECK(aios_workload_set_soft_limit(w.t,h,5*MIB)==AIOS_REFUSED);
    CHECK(aios_workload_terminate(w.t,h)==AIOS_OK);rig_until(&w,h,AIOS_WORKLOAD_ENDED);
    CHECK(aios_workload_set_soft_limit(w.t,h,MIB)==AIOS_INVALID && aios_workload_retire(w.t,h)==AIOS_OK && aios_workload_get_usage(w.t,h,&u)==AIOS_STALE);
    rig_workloads_shut(&w);
}
/* An adapter as it was before this had been added. */
static void test_old_adapter(void) {
    workloads_rig_config c;memset(&c,0,sizeof(c));c.base.lanes=1;c.base.pool.queue_capacity=4;c.base.pool.deferrable_capacity=4;c.no_table=1;
    rig_workloads_open(&w,&c);rig_sample(&w.g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
    aios_workloads_config t;aios_workloads_defaults(&t);
    w.adapter.size=AIOS_WORKLOAD_ADAPTER_FIRST;
    memset(&w.adapter.usage,0xee,sizeof(w.adapter)-AIOS_WORKLOAD_ADAPTER_FIRST);     /* not to be looked at */
    CHECK(aios_workloads_create(&w.g.platform,&t,&w.adapter,w.g.authority,&w.t)==AIOS_OK);
    aios_workload h=rig_running(&w,NULL,NULL);
    pass(2*SECOND);MUST(aios_workload_step(w.t,h,NULL)==AIOS_OK);
    aios_workload_usage u;CHECK(aios_workload_get_usage(w.t,h,&u)==AIOS_OK && !u.known && aios_workload_set_soft_limit(w.t,h,MIB)==AIOS_REFUSED);
    CHECK(aios_workload_terminate(w.t,h)==AIOS_OK);rig_until(&w,h,AIOS_WORKLOAD_ENDED);CHECK(aios_workload_retire(w.t,h)==AIOS_OK);
    rig_workloads_shut(&w);
}
int main(void) {
    test_figures();test_defaults();test_hysteresis();test_fms();test_together();test_processor();test_old_adapter();
    SUITE_END("breaker");
    return 0;
}
