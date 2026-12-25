/* Devices, their domains and their memory, one behaviour at a time, on a clock that only
   moves when told to. */
#include "support/aios_test.h"
#include "support/device_rig.h"
#include <string.h>

static devices_rig_config config(uint32_t devices) {
    devices_rig_config c;memset(&c,0,sizeof(c));
    c.base.lanes=2;c.base.contexts=4;c.base.pool.queue_capacity=64;c.base.pool.deferrable_capacity=32;
    c.base.memory=(aios_memory_config){MIB,64,0};c.base.private_bytes=65536;
    c.base.directory=(aios_directory_config){8,16};
    c.devices=devices;
    return c;
}
static int same(aios_domain a,aios_domain b){return a.slot==b.slot && a.generation==b.generation && a.devices_id==b.devices_id;}

/* A runtime on a machine without anything: one processor, and all of it works. */
static void test_none(void) {
    devices_rig r;devices_rig_config c=config(0);
    unsigned threads=atomic_load(&rig_threads_created);
    rig_devices_open(&r,&c);
    CHECK(atomic_load(&rig_threads_created)==threads+2);           /* the workers */
    aios_device d,none[1];uint32_t n=9;
    CHECK(aios_devices_list(r.d,&d,1,&n)==AIOS_OK && n==1 && d.slot==0);
    aios_device_info i;
    CHECK(aios_device_describe(r.d,d,&i)==AIOS_OK && i.device_class==AIOS_DEVICE_CPU && i.domains==1);
    CHECK(i.domain[0].kind==AIOS_DOMAIN_HOST && !strcmp(i.name,"processor") && !i.known);
    aios_device_status s;
    rig_capacity(&r.g,2);
    CHECK(aios_device_get_status(r.d,d,&s)==AIOS_OK && s.entitlement.permitted && s.entitlement.operations==2 && s.live);
    rig_capacity(&r.g,0);
    CHECK(aios_device_get_status(r.d,d,&s)==AIOS_OK && !s.entitlement.permitted && s.pressure==AIOS_PRESSURE_CRITICAL);
    /* The memory of the host is there to look at. */
    aios_domain h;aios_domain_status m;aios_ledger_usage u;
    CHECK(aios_device_domain(r.d,d,0,&h)==AIOS_OK && aios_domain_get_status(r.d,h,&m)==AIOS_OK);
    CHECK(aios_ledger_get_usage(r.g.ledger,&u)==AIOS_OK && m.coupled && m.budget_bytes==u.budget_bytes);
    CHECK(m.committed_bytes==rig_class(&r.g,AIOS_MEMORY_ALL).committed && m.committed_bytes);
    aios_allocation a;aios_allocation_spec want={.domain=h,.bytes=64,.purpose=AIOS_ALLOCATION_PRIVATE};
    CHECK(aios_allocation_create(r.d,&want,&a)==AIOS_REFUSED);
    aios_queue q;aios_queue_spec on={d,0,1,0,0};
    CHECK(aios_queue_create(r.d,&on,&q)==AIOS_INVALID && aios_device_report_lost(r.d,d)==AIOS_INVALID);
    CHECK(aios_device_remove(r.d,d)==AIOS_REFUSED && aios_device_set_limits(r.d,d,&RIG_LIMITS)==AIOS_INVALID);
    CHECK(aios_fms_tick_device(r.d,d,NULL,5,NULL)==AIOS_INVALID);
    CHECK(aios_devices_observe(r.d)==AIOS_OK && aios_devices_scan(r.d,&n)==AIOS_OK && n==0);
    CHECK(aios_devices_step(r.d,&n)==AIOS_OK && n==0 && rig_devices(&r).rounds==1);
    (void)none;
    rig_devices_shut(&r);
}
static void test_arguments(void) {
    devices_rig r;devices_rig_config c=config(0);
    rig_open(&r.g,&c.base);r.sim=NULL;r.count=0;
    aios_devices *d=(aios_devices*)1;
    aios_devices_config good;aios_devices_defaults(&good);
#define BAD(change) do { aios_devices_config t=good;change;d=(aios_devices*)1; \
        CHECK(aios_devices_create(NULL,&t,r.g.fms,&d)==AIOS_INVALID && !d); } while(0)
    BAD(t.devices=0);BAD(t.devices=65);BAD(t.queues=0);BAD(t.queues=4097);BAD(t.allocations=0);BAD(t.operations=0);
    BAD(t.fences=0);BAD(t.reserved=1);BAD(t.poll_min_ns=5;t.poll_max_ns=4);
#undef BAD
    CHECK(aios_devices_create(NULL,&good,NULL,&d)==AIOS_INVALID && aios_devices_create(NULL,NULL,r.g.fms,&d)==AIOS_INVALID);
    CHECK(aios_devices_create(NULL,&good,r.g.fms,NULL)==AIOS_INVALID);
    aios_thread_ops broken=r.g.ops;broken.cond_timedwait=NULL;
    CHECK(aios_devices_create(&broken,&good,r.g.fms,&d)==AIOS_INVALID);
    CHECK(aios_devices_create(NULL,&good,r.g.fms,&r.d)==AIOS_OK);
    CHECK(aios_devices_create(NULL,&good,r.g.fms,&d)==AIOS_BUSY && !d);         /* one for each authority */
    /* Everything they depend on refuses to go first. */
    CHECK(aios_fms_destroy(r.g.fms)==AIOS_BUSY && aios_ledger_destroy(r.g.ledger)==AIOS_BUSY);
    CHECK(aios_memory_destroy(r.g.memory)==AIOS_BUSY && aios_directory_destroy(r.g.directory)==AIOS_BUSY);
    CHECK(aios_registry_destroy(r.g.registry)==AIOS_BUSY);

    aios_simulated_device is;rig_describe(0,&is);
    aios_simulation_config s={.name="simulated",.device=&is,.devices=1,.allocations=4,.queues=4,.operations=4};
#define BAD(change) do { aios_simulation_config t=s;change;r.sim=(aios_simulation*)1; \
        CHECK(aios_simulation_create(&r.g.platform,&t,&r.sim)==AIOS_INVALID && !r.sim); } while(0)
    BAD(t.name=NULL);BAD(t.name="");BAD(t.device=NULL);BAD(t.devices=0);BAD(t.devices=17);BAD(t.allocations=0);
    BAD(t.queues=0);BAD(t.operations=0);BAD(t.offers=16);BAD(t.offers=AIOS_SIMULATED_WAIT);BAD(t.reserved=1);
#undef BAD
    CHECK(aios_simulation_create(&r.g.platform,&s,&r.sim)==AIOS_OK && aios_simulation_backend(r.sim,&r.backend)==AIOS_OK);
    uint32_t n=7;
#define BAD(change) do { aios_backend b=r.backend;aios_device_limits l=RIG_LIMITS;change; \
        CHECK(aios_devices_attach(r.d,&b,&l,&n)==AIOS_INVALID && n==0); } while(0)
    BAD(b.size--);BAD(b.version=2);BAD(b.name=NULL);BAD(b.name="");BAD(b.name="Upper");BAD(b.name="sixteen-letters-");
    BAD(b.count=NULL);BAD(b.describe=NULL);BAD(b.sample=NULL);BAD(b.free=NULL);BAD(b.queue_destroy=NULL);
    BAD(b.fence_query=NULL);BAD(l.warning_operations=17);BAD(l.unmeasured=2);
    BAD(l.warning_available_bytes=1;l.critical_available_bytes=2);
#undef BAD
    CHECK(aios_devices_attach(r.d,NULL,&RIG_LIMITS,&n)==AIOS_INVALID && aios_devices_attach(r.d,&r.backend,NULL,&n)==AIOS_INVALID);
    CHECK(aios_devices_attach(r.d,&r.backend,&RIG_LIMITS,&n)==AIOS_OK && n==1);
    CHECK(aios_devices_attach(r.d,&r.backend,&RIG_LIMITS,&n)==AIOS_BUSY && n==0);          /* the name is taken */
    CHECK(aios_devices_detach(r.d,"other")==AIOS_INVALID && aios_devices_detach(r.d,"simulated")==AIOS_OK);
    CHECK(aios_devices_detach(r.d,"simulated")==AIOS_INVALID);
    CHECK(aios_devices_attach(r.d,&r.backend,&RIG_LIMITS,&n)==AIOS_OK && n==1);
    rig_devices_shut(&r);
}
static void test_descriptions(void) {
    devices_rig r;devices_rig_config c=config(4);
    rig_devices_open(&r,&c);
    aios_device_info i;aios_simulated_device is;
    for(uint32_t k=0;k<4;k++) {
        rig_describe(k,&is);
        CHECK(aios_device_describe(r.d,r.device[k],&i)==AIOS_OK && !strcmp(i.name,is.info.name));
        CHECK(!strcmp(i.backend,"simulated") && !memcmp(i.identity,is.info.identity,16) && i.vendor_id==0x1a10);
        CHECK(i.known==(AIOS_KNOWN_IDENTITY|AIOS_KNOWN_VENDOR) && i.domains==is.info.domains && i.engines==2);
        aios_device_status s=rig_device(&r,k);
        CHECK(s.state==AIOS_DEVICE_AVAILABLE && s.health==AIOS_HEALTH_GOOD && s.live && s.reason==AIOS_FMS_GRANTED);
        CHECK(!(s.sample.known&AIOS_KNOWN_LOAD) && !s.sample.load_permille);     /* not said, which is not 0 */
    }
    /* Names: of another object, never issued, over. */
    aios_device h=r.device[0];h.devices_id++;
    CHECK(aios_device_describe(r.d,h,&i)==AIOS_FOREIGN && !i.name[0]);
    h=r.device[0];h.generation++;CHECK(aios_device_describe(r.d,h,&i)==AIOS_FOREIGN);
    h=r.device[0];h.slot=99;CHECK(aios_device_describe(r.d,h,&i)==AIOS_FOREIGN);
    memset(&h,0,sizeof(h));CHECK(aios_device_describe(r.d,h,&i)==AIOS_FOREIGN);
    aios_domain m;
    CHECK(aios_device_domain(r.d,r.device[RIG_UNIFIED],1,&m)==AIOS_INVALID);
    CHECK(aios_device_domain(r.d,r.device[0],0,&m)==AIOS_OK && same(m,r.memory[0]) && !same(m,r.memory[1]));
    aios_domain_status s=rig_domain(&r,r.memory[0]);
    CHECK(s.info.kind==AIOS_DOMAIN_DEVICE && s.devices==1 && !s.coupled && s.known==AIOS_KNOWN_AVAILABLE);
    CHECK(s.available_bytes==64*MIB && s.budget_bytes==63*MIB);                  /* less the reserve */
    s=rig_domain(&r,r.memory[RIG_UNIFIED]);CHECK(s.info.kind==AIOS_DOMAIN_UNIFIED && s.coupled);
    s=rig_domain(&r,r.pinned[0]);CHECK(s.info.kind==AIOS_DOMAIN_PINNED && s.coupled);
    uint32_t n=0;aios_device few[2];
    CHECK(aios_devices_list(r.d,few,2,&n)==AIOS_OK && n==5 && few[1].slot==r.device[0].slot);
    CHECK(aios_devices_list(r.d,NULL,0,&n)==AIOS_OK && n==5);
    rig_devices_shut(&r);
}
/* Adapters that find nothing, fail, or say what cannot be. */
static struct {int count,describe,sample;uint32_t devices;aios_device_info info;} odd;
static int odd_count(void *x,uint32_t *n){(void)x;*n=odd.devices;return odd.count;}
static int odd_describe(void *x,uint32_t i,aios_device_info *out){(void)x;(void)i;*out=odd.info;return odd.describe;}
static int odd_sample(void *x,uint32_t i,aios_device_sample *s) {
    (void)x;(void)i;s->state=AIOS_DEVICE_AVAILABLE;return odd.sample;
}
static void test_adapters(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    aios_backend b={.size=sizeof(b),.version=1,.name="odd",.count=odd_count,.describe=odd_describe,.sample=odd_sample};
    uint32_t n=9;
    CHECK(aios_devices_attach(r.d,&b,&RIG_LIMITS,&n)==AIOS_OK && n==0);           /* no device is no error */
    CHECK(aios_devices_detach(r.d,"odd")==AIOS_OK);
    odd.count=AIOS_REFUSED;                                                     /* no driver, or no permission */
    CHECK(aios_devices_attach(r.d,&b,&RIG_LIMITS,&n)==AIOS_REFUSED && n==0);
    CHECK(aios_devices_detach(r.d,"odd")==AIOS_INVALID);                          /* it did not stay */
    odd.count=AIOS_OK;odd.devices=3;odd.describe=AIOS_INTERNAL;
    CHECK(aios_devices_attach(r.d,&b,&RIG_LIMITS,&n)==AIOS_OK && n==0);
    /* It learns to describe them, but nonsense is not believed. */
    odd.describe=AIOS_OK;
    CHECK(aios_devices_scan(r.d,&n)==AIOS_OK && n==0);
    odd.info.device_class=AIOS_DEVICE_VIRTUAL;odd.info.domains=5;
    CHECK(aios_devices_scan(r.d,&n)==AIOS_OK && n==0);
    odd.info.domains=1;odd.info.domain[0].kind=AIOS_DOMAIN_HOST;
    CHECK(aios_devices_scan(r.d,&n)==AIOS_OK && n==0);
    odd.info.domain[0].kind=AIOS_DOMAIN_DEVICE;odd.info.domain[0].alignment=3;
    CHECK(aios_devices_scan(r.d,&n)==AIOS_OK && n==0);
    odd.info.domain[0].alignment=0;odd.sample=AIOS_LOST;
    CHECK(aios_devices_scan(r.d,&n)==AIOS_OK && n==0);
    odd.sample=AIOS_REFUSED;memset(odd.info.name,'x',sizeof(odd.info.name));
    CHECK(aios_devices_scan(r.d,&n)==AIOS_OK && n==3);
    aios_device all[8];
    CHECK(aios_devices_list(r.d,all,8,&n)==AIOS_OK && n==5);
    aios_device_info i;aios_device_status s;
    CHECK(aios_device_describe(r.d,all[4],&i)==AIOS_OK && strlen(i.name)==63 && !strcmp(i.backend,"odd"));
    rig_devices_observe(&r);
    CHECK(aios_device_get_status(r.d,all[4],&s)==AIOS_OK && !s.live && s.reason==AIOS_FMS_NO_SAMPLE && s.sample_failures==1);
    /* It has neither queues nor memory to give, nor fences to ask about. */
    aios_queue q;aios_queue_spec on={all[4],0,1,0,0};
    CHECK(aios_queue_create(r.d,&on,&q)==AIOS_INVALID);
    aios_domain m;aios_allocation a;aios_fence f;
    CHECK(aios_device_domain(r.d,all[4],0,&m)==AIOS_OK);
    aios_allocation_spec want={.domain=m,.bytes=64,.purpose=AIOS_ALLOCATION_PRIVATE};
    CHECK(aios_allocation_create(r.d,&want,&a)==AIOS_REFUSED);
    CHECK(aios_fence_import(r.d,all[4],(aios_native){{1,1}},0,&f)==AIOS_REFUSED);
    CHECK(rig_device(&r,0).live);                                               /* the other one does not mind */
    CHECK(aios_devices_detach(r.d,"odd")==AIOS_OK && aios_device_describe(r.d,all[4],&i)==AIOS_STALE);
    memset(&odd,0,sizeof(odd));
    rig_devices_shut(&r);
}
/* No place for all of them: those that found one stay. */
static void test_full(void) {
    devices_rig r;devices_rig_config c=config(0);
    aios_devices_defaults(&c.table);c.table.devices=3;
    rig_devices_open(&r,&c);
    aios_simulated_device is[4];
    for(uint32_t i=0;i<4;i++)rig_describe(i,&is[i]);
    aios_simulation_config s={.name="simulated",.device=is,.devices=4,.allocations=4,.queues=4,.operations=4};
    CHECK(aios_simulation_create(&r.g.platform,&s,&r.sim)==AIOS_OK && aios_simulation_backend(r.sim,&r.backend)==AIOS_OK);
    uint32_t n=0;
    CHECK(aios_devices_attach(r.d,&r.backend,&RIG_LIMITS,&n)==AIOS_BUSY && n==2);
    CHECK(aios_devices_list(r.d,NULL,0,&n)==AIOS_OK && n==3);
    rig_devices_shut(&r);
}
/* The same hardware through two adapters is one memory and one device to be shared. */
static void test_same_hardware(void) {
    devices_rig r;devices_rig_config c=config(2);
    rig_devices_open(&r,&c);
    aios_simulated_device is;rig_describe(0,&is);
    aios_simulation *other;aios_backend b;
    aios_simulation_config s={.name="other",.device=&is,.devices=1,.allocations=4,.queues=4,.operations=4};
    CHECK(aios_simulation_create(&r.g.platform,&s,&other)==AIOS_OK && aios_simulation_backend(other,&b)==AIOS_OK);
    aios_device_limits l=RIG_LIMITS;l.memory_bytes=8*MIB;l.operations=3;l.warning_operations=0;
    uint32_t n;aios_device all[4];
    CHECK(aios_devices_attach(r.d,&b,&l,&n)==AIOS_OK && n==1);
    CHECK(aios_devices_list(r.d,all,4,&n)==AIOS_OK && n==4);
    aios_domain m,p;
    CHECK(aios_device_domain(r.d,all[3],0,&m)==AIOS_OK && same(m,r.memory[0]) && !same(m,r.memory[1]));
    CHECK(aios_device_domain(r.d,all[3],1,&p)==AIOS_OK && !same(p,r.pinned[0]));  /* pinned memory is the adapter's */
    CHECK(rig_domain(&r,m).devices==2 && rig_domain(&r,m).budget_bytes==0);      /* the least of both */
    rig_devices_observe(&r);rig_devices_observe(&r);
    CHECK(rig_domain(&r,m).budget_bytes==8*MIB);
    aios_allocation a=rig_allocate(&r,m,6*MIB,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation_spec want={.domain=m,.bytes=3*MIB,.purpose=AIOS_ALLOCATION_PRIVATE,.device=all[3]};
    aios_allocation x;
    CHECK(aios_allocation_create(r.d,&want,&x)==AIOS_REFUSED);                   /* whoever asks */
    want.bytes=MIB;CHECK(aios_allocation_create(r.d,&want,&x)==AIOS_OK);
    aios_allocation_info i;
    CHECK(aios_allocation_describe(r.d,x,&i)==AIOS_OK && i.device.slot==all[3].slot);
    /* Memory made by one adapter means nothing to the other. */
    aios_queue q;aios_queue_spec on={all[3],0,8,0,0};
    CHECK(aios_queue_create(r.d,&on,&q)==AIOS_OK);
    aios_allocation_use use={a,AIOS_ACCESS_READ,0};
    aios_operation_spec o={.queue=q,.kind=AIOS_OPERATION_COMPUTE,.uses=&use,.use_count=1};
    aios_operation id,more;
    CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_INVALID);
    /* What runs through one counts for the other: three at once is the stricter word. */
    o.use_count=0;
    aios_operation first[3];
    for(int k=0;k<3;k++)first[k]=rig_work(&r,0,1000,NULL);
    CHECK(aios_operation_begin(r.d,&o,&more)==AIOS_BUSY);
    rig_pass(1000);CHECK(rig_step(&r)==3);
    CHECK(aios_operation_begin(r.d,&o,&more)==AIOS_OK && aios_operation_withdraw(r.d,more,0)==AIOS_OK);
    (void)first;
    rig_release(&r,a,NULL);rig_release(&r,x,NULL);
    CHECK(aios_devices_detach(r.d,"other")==AIOS_BUSY && aios_queue_destroy(r.d,q)==AIOS_OK);
    CHECK(aios_devices_detach(r.d,"other")==AIOS_OK && rig_domain(&r,m).devices==1);
    CHECK(aios_simulation_destroy(other)==AIOS_OK);
    rig_devices_shut(&r);
}

/* --- memory --------------------------------------------------------------------- */
static void test_allocation(void) {
    devices_rig r;devices_rig_config c=config(3);
    rig_devices_open(&r,&c);
    aios_allocation a,b;aios_native x,y;void *host;
    aios_allocation_spec s={.domain=r.memory[0],.bytes=1000,.purpose=AIOS_ALLOCATION_PRIVATE};
#define BAD(change) do { aios_allocation_spec t=s;change; \
        CHECK(aios_allocation_create(r.d,&t,&a)==AIOS_INVALID && !a.generation); } while(0)
    BAD(t.bytes=0);BAD(t.alignment=3);BAD(t.purpose=0);BAD(t.purpose=4);BAD(t.reserved=1);BAD(t.queue=r.queue[0]);
    BAD(t.bytes=UINT64_MAX);BAD(t.device=r.device[1]);
#undef BAD
    CHECK(aios_allocation_create(r.d,&s,&a)==AIOS_OK);
    aios_domain_status m=rig_domain(&r,r.memory[0]);
    CHECK(m.committed_bytes==1024 && m.private_bytes==1024 && m.allocations==1 && !m.in_flight_bytes);
    /* The address of a device is not one of the host, and the host does not get one. */
    CHECK(aios_allocation_native(r.d,a,&x)==AIOS_OK && aios_allocation_host(r.d,a,&host)==AIOS_REFUSED && !host);
    /* The system's memory is not counted for the discrete device, that of the unified one is. */
    CHECK(rig_class(&r.g,AIOS_MEMORY_DEVICE).committed==0);
    b=rig_allocate(&r,r.memory[RIG_UNIFIED],4096,AIOS_ALLOCATION_SHARED,NULL);
    CHECK(rig_class(&r.g,AIOS_MEMORY_DEVICE).committed==4096 && rig_domain(&r,r.memory[RIG_UNIFIED]).committed_bytes==4096);
    CHECK(aios_allocation_host(r.d,b,&host)==AIOS_OK && host && (uintptr_t)host%256==0);
    memset(host,1,4096);
    /* The name stays the same until the end, whatever else happens. */
    for(int i=0;i<20;i++)rig_release(&r,rig_allocate(&r,r.memory[0],(uint64_t)i*777+1,AIOS_ALLOCATION_PRIVATE,NULL),NULL);
    CHECK(aios_allocation_native(r.d,a,&y)==AIOS_OK && x.word[0]==y.word[0] && x.word[1]==y.word[1]);
    /* Another name for the same. */
    aios_allocation c2;
    CHECK(aios_allocation_share(r.d,NULL,a,NULL,&c2)==AIOS_REFUSED);             /* private */
    CHECK(aios_allocation_share(r.d,NULL,b,NULL,&c2)==AIOS_OK);
    CHECK(aios_allocation_native(r.d,b,&x)==AIOS_OK && aios_allocation_native(r.d,c2,&y)==AIOS_OK && x.word[1]==y.word[1]);
    CHECK(rig_domain(&r,r.memory[RIG_UNIFIED]).committed_bytes==4096 && rig_domain(&r,r.memory[RIG_UNIFIED]).allocations==1);
    aios_allocation_info i;
    CHECK(aios_allocation_describe(r.d,c2,&i)==AIOS_OK && i.handles==2 && i.bytes==4096 && !i.pins && !i.adopted && !i.lost);
    rig_release(&r,b,NULL);
    CHECK(aios_allocation_release(r.d,NULL,b)==AIOS_STALE && aios_allocation_native(r.d,b,&x)==AIOS_STALE);
    CHECK(rig_simulation(&r).allocations==2 && aios_allocation_native(r.d,c2,&x)==AIOS_OK);
    rig_release(&r,c2,NULL);
    CHECK(rig_class(&r.g,AIOS_MEMORY_DEVICE).committed==0 && rig_simulation(&r).allocations==1);
    /* Beyond the budget: the runtime says no. Within it, but the device has none: no memory. */
    s.bytes=63*MIB;CHECK(aios_allocation_create(r.d,&s,&b)==AIOS_REFUSED);
    CHECK(aios_simulation_fail(r.sim,0,AIOS_SIMULATED_ALLOCATE,0,1,AIOS_NOMEM)==AIOS_OK);
    s.bytes=MIB;CHECK(aios_allocation_create(r.d,&s,&b)==AIOS_NOMEM && !b.generation);
    CHECK(rig_domain(&r,r.memory[0]).committed_bytes==1024 && !rig_domain(&r,r.memory[0]).reserved_bytes);
    CHECK(aios_allocation_create(r.d,&s,&b)==AIOS_OK);
    rig_release(&r,b,NULL);rig_release(&r,a,NULL);
    rig_devices_shut(&r);
}
static void test_owners(void) {
    devices_rig r;devices_rig_config c=config(3);
    rig_devices_open(&r,&c);
    const aios_drone *who=r.g.context;
    aios_allocation a=rig_allocate(&r,r.memory[0],100,AIOS_ALLOCATION_SHARED,&who[0]),b,x;
    CHECK(aios_allocation_release(r.d,NULL,a)==AIOS_FOREIGN && aios_allocation_release(r.d,&who[1],a)==AIOS_FOREIGN);
    CHECK(aios_allocation_share(r.d,&who[1],a,&who[1],&b)==AIOS_FOREIGN);
    CHECK(aios_allocation_share(r.d,&who[0],a,&who[1],&b)==AIOS_OK);
    aios_drone nobody=who[0];nobody.generation+=5;
    CHECK(aios_allocation_share(r.d,&who[0],a,&nobody,&x)==AIOS_FOREIGN && rig_devices(&r).handles==2);
    /* The end of a context gives back what is its own, and only that. */
    aios_allocation own=rig_allocate(&r,r.memory[RIG_UNIFIED],8192,AIOS_ALLOCATION_PRIVATE,&who[0]);
    CHECK(aios_registry_retire(r.g.registry,who[0])==AIOS_BUSY);                /* it has something */
    CHECK(aios_context_retire(r.g.authority,who[0])==AIOS_OK);
    CHECK(aios_allocation_release(r.d,&who[0],own)==AIOS_STALE && aios_allocation_release(r.d,&who[0],a)==AIOS_STALE);
    CHECK(rig_devices(&r).handles==1 && rig_simulation(&r).allocations==1);
    CHECK(rig_class(&r.g,AIOS_MEMORY_DEVICE).committed==0);
    rig_release(&r,b,&who[1]);
    CHECK(rig_simulation(&r).allocations==0);
    aios_context_config again={65536};
    rig_capacity(&r.g,2);
    CHECK(aios_context_admit(r.g.authority,&again,&r.g.context[0])==AIOS_OK);
    rig_capacity(&r.g,0);
    rig_devices_shut(&r);
}
/* Unified memory, pinned memory and the arena are one budget: they do not exceed it
   together, and no byte is counted twice. */
static void test_coupled(void) {
    devices_rig r;devices_rig_config c=config(4);
    rig_devices_open(&r,&c);
    uint64_t metadata=rig_class(&r.g,AIOS_MEMORY_ALL).committed;
    /* The host lends out 10 MiB more than is taken now. */
    uint64_t t=atomic_fetch_add(&rig_clock,1)+1;
    aios_resource_sample s={t,t+(UINT64_C(1)<<40),74*MIB,2.0,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    aios_entitlement e;
    CHECK(aios_fms_tick(r.g.fms,&s,NULL,t,&e)==AIOS_OK);
    aios_ledger_usage u;CHECK(aios_ledger_get_usage(r.g.ledger,&u)==AIOS_OK);
    uint64_t left=u.budget_bytes-metadata;
    CHECK(left>=8*MIB && left<=12*MIB);
    aios_allocation a=rig_allocate(&r,r.memory[RIG_UNIFIED],5*MIB,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation b=rig_allocate(&r,r.pinned[0],2*MIB,AIOS_ALLOCATION_PRIVATE,NULL),x;
    aios_allocation_spec want={.domain=r.pinned[1],.bytes=left-7*MIB+1,.purpose=AIOS_ALLOCATION_PRIVATE};
    CHECK(aios_allocation_create(r.d,&want,&x)==AIOS_REFUSED);
    CHECK(rig_class(&r.g,AIOS_MEMORY_DEVICE).committed==7*MIB && rig_class(&r.g,AIOS_MEMORY_DEVICE).reserved==0);
    CHECK(rig_class(&r.g,AIOS_MEMORY_ALL).committed==metadata+7*MIB);
    /* The memory of a discrete device has nothing to do with it. */
    aios_allocation own=rig_allocate(&r,r.memory[0],40*MIB,AIOS_ALLOCATION_PRIVATE,NULL);
    CHECK(rig_class(&r.g,AIOS_MEMORY_ALL).committed==metadata+7*MIB);
    rig_release(&r,b,NULL);
    want.bytes=left-7*MIB;CHECK(aios_allocation_create(r.d,&want,&x)==AIOS_OK);
    rig_release(&r,x,NULL);rig_release(&r,a,NULL);rig_release(&r,own,NULL);
    CHECK(rig_class(&r.g,AIOS_MEMORY_ALL).committed==metadata);
    rig_capacity(&r.g,0);
    rig_devices_shut(&r);
}
static void given_back(void *user,aios_native memory,uint64_t bytes) {
    MUST(memory.word[0]==77 && bytes==1000);
    atomic_fetch_add((atomic_uint*)user,1);
}
static void test_adopted(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    atomic_uint back;atomic_init(&back,0);
    char here[8];
    aios_foreign_memory m={{{77,0}},here,given_back,&back};
    aios_allocation_spec s={.domain=r.memory[0],.bytes=1000,.purpose=AIOS_ALLOCATION_SCRATCH};
    aios_allocation a,b;void *host;
    CHECK(aios_allocation_adopt(r.d,&s,&m,&a)==AIOS_INVALID);                    /* not ours to throw away */
    s.purpose=AIOS_ALLOCATION_SHARED;
    CHECK(aios_allocation_adopt(r.d,&s,NULL,&a)==AIOS_INVALID && aios_allocation_adopt(r.d,&s,&m,&a)==AIOS_OK);
    aios_domain_status t=rig_domain(&r,r.memory[0]);
    CHECK(t.registered_bytes==1000 && !t.committed_bytes && t.allocations==1);
    CHECK(aios_allocation_host(r.d,a,&host)==AIOS_OK && host==here);
    CHECK(aios_allocation_share(r.d,NULL,a,NULL,&b)==AIOS_OK);
    rig_release(&r,a,NULL);CHECK(atomic_load(&back)==0);
    rig_release(&r,b,NULL);CHECK(atomic_load(&back)==1 && !rig_domain(&r,r.memory[0]).registered_bytes);
    /* Lent rather than given, and larger than any budget. */
    m.release=NULL;s.bytes=UINT64_C(1)<<40;
    CHECK(aios_allocation_adopt(r.d,&s,&m,&a)==AIOS_OK);
    rig_release(&r,a,NULL);
    CHECK(atomic_load(&back)==1 && rig_simulation(&r).allocated==0);              /* the adapter never saw it */
    rig_devices_shut(&r);
}
static void test_scratch(void) {
    devices_rig r;devices_rig_config c=config(2);
    rig_devices_open(&r,&c);
    aios_queue_spec on={r.device[0],0,4,0,0};aios_queue other;
    CHECK(aios_queue_create(r.d,&on,&other)==AIOS_OK);
    aios_allocation_spec s={.domain=r.memory[0],.bytes=20*MIB,.purpose=AIOS_ALLOCATION_SCRATCH,.queue=r.queue[0]};
    aios_allocation a,b,x;
    s.domain=r.memory[1];CHECK(aios_allocation_create(r.d,&s,&a)==AIOS_INVALID);  /* the queue is elsewhere */
    s.domain=r.memory[0];CHECK(aios_allocation_create(r.d,&s,&a)==AIOS_OK && aios_allocation_create(r.d,&s,&b)==AIOS_OK);
    CHECK(rig_domain(&r,r.memory[0]).reclaimable_bytes==40*MIB && aios_allocation_share(r.d,NULL,a,NULL,&x)==AIOS_REFUSED);
    aios_allocation_use use={a,AIOS_ACCESS_WRITE,0};
    aios_operation_spec o={.queue=other,.kind=AIOS_OPERATION_COMPUTE,.uses=&use,.use_count=1};
    aios_operation id;
    CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_REFUSED);                       /* bound to the first queue */
    rig_work(&r,0,1000,&o);
    aios_domain_status m=rig_domain(&r,r.memory[0]);
    CHECK(m.in_flight_bytes==20*MIB && m.reclaimable_bytes==20*MIB);
    /* Want of memory takes what is idle, never what is in use. */
    s.purpose=AIOS_ALLOCATION_PRIVATE;s.queue=(aios_queue){0,0,0};s.bytes=45*MIB;
    CHECK(aios_allocation_create(r.d,&s,&x)==AIOS_REFUSED);
    CHECK(aios_allocation_release(r.d,NULL,b)==AIOS_STALE && rig_domain(&r,r.memory[0]).committed_bytes==20*MIB);
    s.bytes=40*MIB;CHECK(aios_allocation_create(r.d,&s,&x)==AIOS_OK);
    CHECK(rig_device(&r,0).reclaimed_bytes==20*MIB);
    rig_pass(1000);CHECK(rig_step(&r)==1);
    CHECK(rig_domain(&r,r.memory[0]).reclaimable_bytes==20*MIB);
    rig_release(&r,x,NULL);rig_release(&r,a,NULL);
    CHECK(aios_queue_destroy(r.d,other)==AIOS_OK);
    rig_devices_shut(&r);
}
/* Whatever is released while the device works stays until it is done. */
static void test_pins(void) {
    devices_rig r;devices_rig_config c=config(1);
    rig_devices_open(&r,&c);
    aios_allocation a=rig_allocate(&r,r.memory[0],4096,AIOS_ALLOCATION_SHARED,NULL),b;
    CHECK(aios_allocation_share(r.d,NULL,a,NULL,&b)==AIOS_OK);
    aios_allocation_use use={a,AIOS_ACCESS_WRITE,0};
    aios_operation_spec o={.queue=r.queue[0],.kind=AIOS_OPERATION_COMPUTE,.uses=&use,.use_count=1};
    aios_operation id;
    CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_REFUSED);                       /* shared: nobody writes */
    use.access=0;CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_INVALID);
    use.access=AIOS_ACCESS_READ;
    rig_work(&r,0,1000,&o);rig_work(&r,0,3000,&o);
    CHECK(rig_domain(&r,r.memory[0]).in_flight_bytes==4096);                    /* once, however many use it */
    rig_release(&r,a,NULL);rig_release(&r,b,NULL);
    CHECK(rig_simulation(&r).allocations==1 && rig_devices(&r).handles==0 && rig_devices(&r).allocations==1);
    CHECK(aios_devices_detach(r.d,"simulated")==AIOS_BUSY);
    rig_pass(1000);CHECK(rig_step(&r)==1 && rig_simulation(&r).allocations==1);
    rig_pass(2000);CHECK(rig_step(&r)==1 && rig_simulation(&r).allocations==0);
    CHECK(rig_domain(&r,r.memory[0]).committed_bytes==0 && rig_domain(&r,r.memory[0]).in_flight_bytes==0);
    /* While somebody writes, nobody else gets a name for it. */
    a=rig_allocate(&r,r.memory[0],4096,AIOS_ALLOCATION_SHARED,NULL);
    use=(aios_allocation_use){a,AIOS_ACCESS_WRITE,0};
    rig_work(&r,0,1000,&o);
    CHECK(aios_allocation_share(r.d,NULL,a,NULL,&b)==AIOS_BUSY);
    rig_pass(1000);CHECK(rig_step(&r)==1 && aios_allocation_share(r.d,NULL,a,NULL,&b)==AIOS_OK);
    rig_release(&r,a,NULL);rig_release(&r,b,NULL);
    rig_devices_shut(&r);
}

/* --- loss ---------------------------------------------------------------------------- */
static atomic_uint changes;
static void changed(void *user,aios_device d){(void)user;MUST(d.generation);atomic_fetch_add(&changes,1);}
static void test_loss(void) {
    devices_rig r;devices_rig_config c=config(2);
    aios_devices_defaults(&c.table);c.table.changed=changed;
    atomic_store(&changes,0);
    rig_devices_open(&r,&c);
    CHECK(atomic_load(&changes)==4);                                            /* found, then usable */
    aios_allocation a=rig_allocate(&r,r.memory[0],4096,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_allocation other=rig_allocate(&r,r.memory[1],4096,AIOS_ALLOCATION_PRIVATE,NULL);
    aios_fence f;CHECK(aios_fence_create(r.d,&f)==AIOS_OK);
    aios_allocation_use use={a,AIOS_ACCESS_WRITE,0};
    aios_operation_spec o={.uses=&use,.use_count=1,.fence=f};
    rig_work(&r,0,5000,&o);
    aios_operation safe=rig_work(&r,1,5000,NULL);
    CHECK(aios_device_remove(r.d,r.device[0])==AIOS_REFUSED);
    rig_condition(&r,0,AIOS_DEVICE_GONE,AIOS_PRESSURE_NORMAL);
    rig_devices_observe(&r);
    aios_device_status s=rig_device(&r,0);
    CHECK(s.state==AIOS_DEVICE_GONE && !s.live && s.reason==AIOS_FMS_LOST && !s.entitlement.permitted);
    CHECK(rig_step(&r)==1 && rig_device(&r,0).lost==1 && !rig_device(&r,0).outstanding);
    aios_fence_result how;
    CHECK(aios_fence_query(r.d,f,&how)==AIOS_OK && how.outcome==AIOS_TASK_FAILED && how.code==AIOS_LOST);
    /* Its memory says so, and can only be given back. */
    aios_native n;aios_operation id;aios_allocation x;
    CHECK(aios_allocation_native(r.d,a,&n)==AIOS_LOST && aios_allocation_share(r.d,NULL,a,NULL,&x)==AIOS_LOST);
    aios_allocation_spec want={.domain=r.memory[0],.bytes=64,.purpose=AIOS_ALLOCATION_PRIVATE};
    CHECK(aios_allocation_create(r.d,&want,&x)==AIOS_LOST);
    o.queue=r.queue[0];o.kind=AIOS_OPERATION_COMPUTE;o.fence=(aios_fence){0,0,0};
    CHECK(aios_operation_begin(r.d,&o,&id)==AIOS_LOST);
    aios_queue_spec on={r.device[0],0,1,0,0};aios_queue q;
    CHECK(aios_queue_create(r.d,&on,&q)==AIOS_LOST);
    /* The other device has not noticed anything. */
    CHECK(rig_device(&r,1).live && aios_allocation_native(r.d,other,&n)==AIOS_OK);
    aios_operation_info oi;CHECK(aios_operation_describe(r.d,safe,&oi)==AIOS_OK && oi.state==AIOS_OPERATION_OUTSTANDING);
    CHECK(aios_device_remove(r.d,r.device[0])==AIOS_BUSY);
    /* It comes back: the same hardware, another device. */
    uint32_t found=0;
    CHECK(aios_devices_scan(r.d,&found)==AIOS_OK && found==0);
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_NORMAL);
    CHECK(aios_devices_scan(r.d,&found)==AIOS_OK && found==1);
    aios_device all[4];uint32_t count;
    CHECK(aios_devices_list(r.d,all,4,&count)==AIOS_OK && count==4 && all[3].slot==3);
    aios_domain m;
    CHECK(aios_device_domain(r.d,all[3],0,&m)==AIOS_OK && !same(m,r.memory[0]));
    CHECK(aios_devices_scan(r.d,&found)==AIOS_OK && found==0);
    rig_devices_observe(&r);
    CHECK(aios_allocation_native(r.d,a,&n)==AIOS_LOST);
    rig_release(&r,a,NULL);
    CHECK(rig_simulation(&r).allocations==1);                                   /* freed, although it was gone */
    CHECK(aios_queue_destroy(r.d,r.queue[0])==AIOS_OK && aios_device_remove(r.d,r.device[0])==AIOS_OK);
    aios_device_info i;aios_domain_status gone;
    CHECK(aios_device_describe(r.d,r.device[0],&i)==AIOS_STALE && aios_domain_get_status(r.d,r.memory[0],&gone)==AIOS_STALE);
    r.device[0]=all[3];r.memory[0]=m;
    on.device=all[3];on.capacity=8;CHECK(aios_queue_create(r.d,&on,&r.queue[0])==AIOS_OK);
    rig_work(&r,0,10,NULL);rig_pass(5000);CHECK(rig_step(&r)==2);
    rig_release(&r,other,NULL);CHECK(aios_fence_release(r.d,f)==AIOS_OK);
    rig_devices_shut(&r);
}
static void lost(void *user,const aios_operation_result *o) {
    MUST(o->outcome==AIOS_TASK_FAILED && o->code==AIOS_LOST && o->outstanding==1);
    ++*(int*)user;
}
/* Reset without having been seen gone: told by the epoch. And reported by the application. */
static void test_reset(void) {
    devices_rig r;devices_rig_config c=config(2);
    rig_devices_open(&r,&c);
    aios_allocation a=rig_allocate(&r,r.memory[0],4096,AIOS_ALLOCATION_PRIVATE,NULL);
    rig_work(&r,0,5000,NULL);
    rig_condition(&r,0,AIOS_DEVICE_GONE,AIOS_PRESSURE_NORMAL);
    rig_condition(&r,0,AIOS_DEVICE_AVAILABLE,AIOS_PRESSURE_NORMAL);
    rig_devices_observe(&r);
    CHECK(rig_device(&r,0).state==AIOS_DEVICE_GONE && rig_step(&r)==1 && rig_device(&r,0).lost==1);
    rig_release(&r,a,NULL);CHECK(aios_queue_destroy(r.d,r.queue[0])==AIOS_OK);
    r.queue[0]=(aios_queue){0,0,0};
    /* A native call has failed: whoever sees it first says so, and everything ends at once. */
    a=rig_allocate(&r,r.memory[1],4096,AIOS_ALLOCATION_PRIVATE,NULL);
    int done=0;
    aios_allocation_use use={a,AIOS_ACCESS_WRITE,0};
    aios_operation_spec o={.uses=&use,.use_count=1,.done=lost,.user=&done};
    rig_work(&r,1,5000,&o);rig_work(&r,1,6000,&o);
    rig_release(&r,a,NULL);
    CHECK(aios_device_report_lost(r.d,r.device[1])==AIOS_OK);
    aios_device_status s=rig_device(&r,1);
    /* Told at once. But the device has not stopped, and what it uses is kept until then. */
    CHECK(s.state==AIOS_DEVICE_GONE && s.outstanding==2 && rig_devices(&r).devices_lost==2);
    CHECK(done==2 && aios_queue_destroy(r.d,r.queue[1])==AIOS_BUSY && rig_simulation(&r).allocations==1);
    rig_pass(6000);
    CHECK(rig_step(&r)==2 && done==2 && rig_device(&r,1).lost==2 && !rig_device(&r,1).outstanding);
    CHECK(rig_simulation(&r).allocations==0);
    CHECK(aios_device_report_lost(r.d,r.device[1])==AIOS_OK && rig_devices(&r).devices_lost==2);
    rig_devices_shut(&r);
}
int main(void) {
    test_none();
    test_arguments();
    test_descriptions();
    test_adapters();
    test_full();
    test_same_hardware();
    test_allocation();
    test_owners();
    test_coupled();
    test_adopted();
    test_scratch();
    test_pins();
    test_loss();
    test_reset();
    SUITE_END("device");
    return 0;
}
