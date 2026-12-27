/* What the Mac collector makes of answers. The answers are written from what Apple
   documents and from public descriptions of such machines; none was taken on one. */
#include "../src/platform/darwin/darwin_graph.h"
#include "support/aios_test.h"
#include <stdlib.h>
#include <string.h>

typedef struct {const char *name;int64_t number;const char *text;} value;   /* number -1: denied, -2: only text */
typedef struct {const value *v;const uint64_t *share;uint32_t shares;} machine;
static const value *of(const machine *m,const char *name) {
    for(const value *v=m->v;v->name;v++)if(!strcmp(v->name,name))return v;
    return NULL;
}
static darwin_answer number(void *u,const char *name,uint64_t *out) {
    const value *v=of(u,name);
    if(!v || v->number==-2)return DARWIN_ABSENT;
    if(v->number==-1)return DARWIN_DENIED;
    *out=(uint64_t)v->number;return DARWIN_GOT;
}
static darwin_answer text(void *u,const char *name,char *out,size_t n) {
    const value *v=of(u,name);
    if(!v || !v->text)return v && v->number==-1?DARWIN_DENIED:DARWIN_ABSENT;
    (void)snprintf(out,n,"%s",v->text);return DARWIN_GOT;
}
static darwin_answer list(void *u,const char *name,uint64_t *out,uint32_t max,uint32_t *n) {
    const machine *m=u;
    if(strcmp(name,"hw.cacheconfig") || !m->shares)return DARWIN_ABSENT;
    for(*n=0;*n<m->shares && *n<max;++*n)out[*n]=m->share[*n];
    return DARWIN_GOT;
}
static aios_inventory *make(const machine *m,const darwin_pci *p,uint32_t np,const darwin_gpu *x,uint32_t nx) {
    aios_inventory_limits l;machine copy=*m;
    CHECK(aios_graph_limits(NULL,&l)==0);
    aios_inventory *g=aios_graph_open(&l);CHECK(g);
    const uint32_t id=aios_darwin_machine(g,&(darwin_source){.user=&copy,.number=number,.text=text,.list=list});
    CHECK(id==0);
    aios_darwin_devices(g,id,p,np,x,nx);
    CHECK(aios_graph_close(g)==0);
    return g;
}
static int is(const aios_inventory *g,uint32_t id,const char *name,uint64_t v) {
    aios_fact f;return aios_inventory_get(g,id,name,&f)==AIOS_OK && f.state<=AIOS_FACT_DERIVED && !f.text && f.value==v;
}
static int says(const aios_inventory *g,uint32_t id,const char *name,const char *v) {
    aios_fact f;return aios_inventory_get(g,id,name,&f)==AIOS_OK && f.state<=AIOS_FACT_DERIVED && f.text && !strcmp(f.text,v);
}
static int lacks(const aios_inventory *g,uint32_t id,const char *name,uint32_t state) {
    aios_fact f;return aios_inventory_get(g,id,name,&f)==AIOS_OK && f.state==state && f.reason[0];
}
static uint32_t find(const aios_inventory *g,uint32_t kind,const char *key){uint32_t id;CHECK(aios_inventory_find(g,kind,key,&id)==AIOS_OK);return id;}
static uint32_t count(const aios_inventory *g,uint32_t kind){uint32_t n;CHECK(aios_inventory_list(g,kind,NULL,0,&n)==AIOS_OK);return n;}
static uint32_t parent(const aios_inventory *g,uint32_t id){aios_unit u;CHECK(aios_inventory_unit(g,id,&u)==AIOS_OK);return u.parent;}

static void test_intel(void) {
    static const value v[]={{"hw.machine",-2,"x86_64"},{"hw.model",-2,"Example16,1"},{"kern.osrelease",-2,"22.6.0"},{"machdep.cpu.brand_string",-2,"Example CPU"},{"machdep.cpu.features",-2,"FPU SSE2 AVX1.0"},
        {"kern.hv_vmm_present",0,NULL},{"hw.memsize",INT64_C(17179869184),NULL},{"hw.logicalcpu_max",8,NULL},{"hw.logicalcpu",8,NULL},{"hw.physicalcpu",4,NULL},{"hw.packages",1,NULL},
        {"hw.l1dcachesize",32768,NULL},{"hw.l1icachesize",32768,NULL},{"hw.l2cachesize",262144,NULL},{"hw.l3cachesize",6291456,NULL},{"hw.cachelinesize",64,NULL},{NULL,0,NULL}};
    static const uint64_t share[]={8,2,2,8,0};
    static const darwin_pci pci[]={
        {.id=10,.vendor=0x8086,.device=0x1901,.class_code=0x060400,.has_vendor=1,.has_device=1,.has_class=1,.place="0:1:0(1:1)",.driver="IOPCI2PCIBridge"},
        {.id=11,.vendor=0x8086,.device=0x3ea6,.class_code=0x030000,.has_vendor=1,.has_device=1,.has_class=1,.place="0:2:0",.driver="AppleIntelFramebuffer"},
        {.id=12,.up=10,.vendor=0x1002,.device=0x7340,.has_vendor=1,.has_device=1,.link_status=0x1081,.link_capabilities=0x103,.has_status=1,.has_capabilities=1,.place="1:0:0"},
        {.id=13,.up=99,.place="nonsense"}};
    static const darwin_gpu gpu[]={{.id=20,.pci=11,.framebuffers=3,.displays=1,.name="IntelAccelerator",.class_name="IntelAccelerator"},{.id=21,.pci=12,.vram_mib=4096,.has_vram=1,.class_name="ExampleAccelerator"},
        {.id=22,.pci=12,.framebuffers=1}};
    aios_inventory *g=make(&(machine){v,share,5},pci,4,gpu,3);
    CHECK(says(g,0,"os.name","darwin") && says(g,0,"machine.architecture","x86_64") && is(g,0,"cpu.cores",4) && is(g,0,"cpu.online",8) && is(g,0,"machine.virtual",0) && is(g,0,"memory.bytes",UINT64_C(17179869184)));
    /* What is not said is not 0, and no processor is made up. */
    CHECK(!count(g,AIOS_UNIT_PROCESSOR) && !count(g,AIOS_UNIT_CORE) && lacks(g,0,"cpu.allowed",AIOS_FACT_UNSUPPORTED) && lacks(g,0,"cpu.classes",AIOS_FACT_UNAVAILABLE) && lacks(g,0,"cpu.isa_more",AIOS_FACT_UNAVAILABLE));
    const uint32_t l1=find(g,AIOS_UNIT_AGGREGATE,"L1-data"),l3=find(g,AIOS_UNIT_AGGREGATE,"L3-unified");
    CHECK(is(g,l1,"count",4) && is(g,l1,"cache.sharing",2) && is(g,l3,"count",1) && is(g,l3,"cache.bytes",6291456) && is(g,l3,"cache.line_bytes",64));
    const uint32_t in=find(g,AIOS_UNIT_GPU,"00:02.0"),out=find(g,AIOS_UNIT_GPU,"01:00.0"),card=parent(g,out);
    CHECK(count(g,AIOS_UNIT_GPU)==2 && is(g,0,"graphics.gpus",2) && is(g,0,"pci.functions",4) && parent(g,card)==find(g,AIOS_UNIT_PCI_FUNCTION,"00:01.0"));
    CHECK(is(g,parent(g,in),"pci.device",0x3ea6) && says(g,in,"gpu.driver","IntelAccelerator") && is(g,in,"display.capable",1) && is(g,in,"display.connected",1) && lacks(g,in,"display.active",AIOS_FACT_UNAVAILABLE));
    CHECK(lacks(g,in,"eu.count",AIOS_FACT_UNSUPPORTED) && lacks(g,in,"memory.own_bytes",AIOS_FACT_UNAVAILABLE) && is(g,out,"memory.own_bytes",UINT64_C(4)<<30) && says(g,out,"gpu.driver","ExampleAccelerator"));
    CHECK(is(g,card,"pci.link_speed",2500) && is(g,card,"pci.link_width",8) && is(g,card,"pci.link_speed_maximum",8000) && is(g,card,"pci.link_width_maximum",16) && lacks(g,parent(g,in),"pci.link_speed",AIOS_FACT_UNAVAILABLE));
    const uint32_t odd=find(g,AIOS_UNIT_PCI_FUNCTION,"entry-d");
    CHECK(lacks(g,odd,"pci.vendor",AIOS_FACT_UNAVAILABLE) && lacks(g,odd,"pci.driver",AIOS_FACT_UNAVAILABLE));
    aios_unit u;CHECK(aios_inventory_unit(g,in,&u)==AIOS_OK && u.address==AIOS_ADDRESS_UNKNOWN && u.restriction[0]);
    aios_graphics_choice c;aios_graphics_candidate l[8];uint32_t n;
    CHECK(aios_graphics_assess(g,&c,l,8,&n)==AIOS_OK && n==6 && c.choice[AIOS_GRAPHICS_CONTINUE]==AIOS_INVENTORY_NONE && c.choice[AIOS_GRAPHICS_COMPUTE]==AIOS_INVENTORY_NONE);
    /* For the planner's test, and for a look at the format. */
    size_t length;char *t=malloc(1<<20);
    CHECK(t && aios_inventory_json(g,0,t,1<<20,&length)==AIOS_OK && strstr(t,"\"value\":\"darwin\"") && aios_inventory_summary(g,t,1<<20,&length)==AIOS_OK);
    free(t);CHECK(aios_inventory_destroy(g)==AIOS_OK);
}
static void test_apple_silicon(void) {
    static const value v[]={{"hw.machine",-2,"x86_64"},{"sysctl.proc_translated",1,NULL},{"kern.hv_vmm_present",1,NULL},{"hw.memsize",-1,NULL},{"hw.logicalcpu_max",8,NULL},{"hw.nperflevels",2,NULL},
        {"hw.perflevel0.logicalcpu",4,NULL},{"hw.perflevel0.physicalcpu",4,NULL},{"hw.perflevel0.name",-2,"Performance"},{"hw.perflevel1.logicalcpu",4,NULL},{"hw.l1dcachesize",65536,NULL},{"hw.l2cachesize",4194304,NULL},{NULL,0,NULL}};
    static const uint64_t share[]={8,1,3};
    static const darwin_gpu gpu[]={{.id=5,.cores=8,.has_cores=1,.name="sgx",.class_name="AGXAccelerator"}};
    aios_inventory *g=make(&(machine){v,share,3},NULL,0,gpu,1);
    CHECK(says(g,0,"machine.architecture","arm64") && is(g,0,"machine.virtual",1) && lacks(g,0,"memory.bytes",AIOS_FACT_DENIED) && is(g,0,"cpu.classes",2) && is(g,0,"pci.functions",0));
    CHECK(says(g,find(g,AIOS_UNIT_CORE_CLASS,"perflevel0"),"class.name","Performance") && lacks(g,find(g,AIOS_UNIT_CORE_CLASS,"perflevel1"),"class.cores",AIOS_FACT_UNAVAILABLE));
    CHECK(lacks(g,find(g,AIOS_UNIT_AGGREGATE,"L2-unified"),"count",AIOS_FACT_CONTRADICTORY));
    const uint32_t x=find(g,AIOS_UNIT_GPU,"sgx");
    CHECK(is(g,x,"units",8) && parent(g,x)==find(g,AIOS_UNIT_PLATFORM_DEVICE,"sgx") && !count(g,AIOS_UNIT_EU) && !count(g,AIOS_UNIT_PCI_ROOT));
    CHECK(aios_inventory_destroy(g)==AIOS_OK);
    g=make(&(machine){v+12,NULL,0},NULL,0,NULL,0);
    CHECK(lacks(g,0,"cpu.online",AIOS_FACT_UNAVAILABLE) && lacks(g,0,"cache.levels",AIOS_FACT_UNAVAILABLE) && lacks(g,0,"machine.architecture",AIOS_FACT_UNAVAILABLE) && is(g,0,"graphics.gpus",0));
    CHECK(aios_inventory_destroy(g)==AIOS_OK);
}
int main(void) {
    test_intel();test_apple_silicon();
    SUITE_END("darwin_inventory");
    return 0;
}
