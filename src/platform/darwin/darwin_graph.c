#include "darwin_graph.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char sysctl_[]="sysctl",registry[]="IORegistry";
static const char gone[]="this system has no such value",denied[]="this process may not read it";

static int number(aios_inventory *g,const darwin_source *s,uint32_t id,const char *fact,const char *name,const char *unit,uint32_t scope,uint64_t *out) {
    uint64_t v=0;
    const darwin_answer a=s->number(s->user,name,&v);
    if(a==DARWIN_GOT)aios_graph_number(g,id,fact,v,unit,name,scope);
    else aios_graph_missing(g,id,fact,a==DARWIN_DENIED?AIOS_FACT_DENIED:AIOS_FACT_UNAVAILABLE,name,scope,a==DARWIN_DENIED?denied:gone);
    if(out)*out=v;
    return a==DARWIN_GOT;
}
static int text(aios_inventory *g,const darwin_source *s,uint32_t id,const char *fact,const char *name,uint32_t scope) {
    char t[2048];
    const darwin_answer a=s->text(s->user,name,t,sizeof(t));
    if(a==DARWIN_GOT && t[0])aios_graph_text(g,id,fact,t,name,scope);
    else aios_graph_missing(g,id,fact,a==DARWIN_DENIED?AIOS_FACT_DENIED:AIOS_FACT_UNAVAILABLE,name,scope,a==DARWIN_DENIED?denied:gone);
    return a==DARWIN_GOT;
}
static void processors(aios_inventory *g,const darwin_source *s,uint32_t m) {
    static const char hw[]="hw";uint64_t levels=0;
    (void)number(g,s,m,"cpu.maximum","hw.logicalcpu_max","logical processors",AIOS_SCOPE_BOOT,NULL);
    (void)number(g,s,m,"cpu.online","hw.logicalcpu","logical processors",AIOS_SCOPE_BOOT,NULL);
    (void)number(g,s,m,"cpu.cores","hw.physicalcpu","cores",AIOS_SCOPE_BOOT,NULL);
    (void)number(g,s,m,"cpu.packages","hw.packages","packages",AIOS_SCOPE_HARDWARE,NULL);
    aios_graph_missing(g,m,"cpu.allowed",AIOS_FACT_UNSUPPORTED,sysctl_,AIOS_SCOPE_PROCESS,"Darwin confines no process to some processors");
    aios_graph_missing(g,m,"cpu.quota",AIOS_FACT_UNSUPPORTED,sysctl_,AIOS_SCOPE_PROCESS,"Darwin has no control groups");
    aios_graph_missing(g,m,"cpu.online_set",AIOS_FACT_UNSUPPORTED,sysctl_,AIOS_SCOPE_BOOT,"Darwin gives numbers of processors and does not name them");
    /* No nodes for single processors: which one belongs to which core is not said. */
    if(s->number(s->user,"hw.nperflevels",&levels)!=DARWIN_GOT){aios_graph_missing(g,m,"cpu.classes",AIOS_FACT_UNAVAILABLE,"hw.nperflevels",AIOS_SCOPE_HARDWARE,"absent before macOS 12");return;}
    aios_graph_number(g,m,"cpu.classes",levels,"kinds of core","hw.nperflevels",AIOS_SCOPE_HARDWARE);
    for(uint32_t i=0;i<levels && i<8;i++) {
        char name[64],key[24];
        (void)snprintf(key,sizeof(key),"perflevel%u",i);
        const uint32_t c=aios_graph_node(g,AIOS_UNIT_CORE_CLASS,m,key,"performance level");
        aios_graph_address(g,c,AIOS_ADDRESS_INVENTORY,hw,"a thread can ask for a quality of service, not for a kind of core");
        static const struct {const char *fact,*name,*unit;} each[]={{"class.processors","logicalcpu","logical processors"},{"class.cores","physicalcpu","cores"}};
        for(size_t k=0;k<2;k++) {
            uint64_t v;(void)snprintf(name,sizeof(name),"hw.perflevel%u.%s",i,each[k].name);
            if(s->number(s->user,name,&v)==DARWIN_GOT)aios_graph_number(g,c,each[k].fact,v,each[k].unit,"hw.perflevel",AIOS_SCOPE_BOOT);
            else aios_graph_missing(g,c,each[k].fact,AIOS_FACT_UNAVAILABLE,"hw.perflevel",AIOS_SCOPE_BOOT,gone);
        }
        char t[64];(void)snprintf(name,sizeof(name),"hw.perflevel%u.name",i);
        if(s->text(s->user,name,t,sizeof(t))==DARWIN_GOT && t[0])aios_graph_text(g,c,"class.name",t,"hw.perflevel",AIOS_SCOPE_HARDWARE);
    }
}
/* hw.cacheconfig: how many logical processors share the memory, each first level, each second... */
static void caches(aios_inventory *g,const darwin_source *s,uint32_t m) {
    static const struct {const char *key,*type,*bytes;uint32_t level;} all[]={{"L1-data","data","hw.l1dcachesize",1},{"L1-instruction","instruction","hw.l1icachesize",1},
        {"L2-unified","unified","hw.l2cachesize",2},{"L3-unified","unified","hw.l3cachesize",3}};
    uint64_t share[10]={0},line=0,logical=0;uint32_t n=0;int any=0;
    if(s->list(s->user,"hw.cacheconfig",share,10,&n)!=DARWIN_GOT)n=0;
    if(n>10)n=10;
    const int has_line=s->number(s->user,"hw.cachelinesize",&line)==DARWIN_GOT && line,counted=s->number(s->user,"hw.logicalcpu_max",&logical)==DARWIN_GOT;
    for(size_t i=0;i<sizeof(all)/sizeof(all[0]);i++) {
        uint64_t bytes=0;
        if(s->number(s->user,all[i].bytes,&bytes)!=DARWIN_GOT || !bytes)continue;
        any=1;
        const uint32_t c=aios_graph_node(g,AIOS_UNIT_AGGREGATE,m,all[i].key,"caches"),level=all[i].level;
        aios_graph_address(g,c,AIOS_ADDRESS_INVENTORY,"hw.cacheconfig","which processors share one is not said");
        aios_graph_number(g,c,"cache.level",level,"",all[i].bytes,AIOS_SCOPE_HARDWARE);
        aios_graph_text(g,c,"cache.type",all[i].type,all[i].bytes,AIOS_SCOPE_HARDWARE);
        aios_graph_number(g,c,"cache.bytes",bytes,"bytes",all[i].bytes,AIOS_SCOPE_HARDWARE);
        if(has_line)aios_graph_number(g,c,"cache.line_bytes",line,"bytes","hw.cachelinesize",AIOS_SCOPE_HARDWARE);
        if(level<n && share[level]) {
            aios_graph_number(g,c,"cache.sharing",share[level],"logical processors","hw.cacheconfig",AIOS_SCOPE_HARDWARE);
            if(counted && logical && logical%share[level]==0)aios_graph_derived(g,c,"count",logical/share[level],"caches","hw.cacheconfig",AIOS_SCOPE_HARDWARE,"logical processors by those that share one");
            else aios_graph_missing(g,c,"count",AIOS_FACT_CONTRADICTORY,"hw.cacheconfig",AIOS_SCOPE_HARDWARE,"the processors can not be divided by those that share one");
        } else {
            aios_graph_missing(g,c,"cache.sharing",AIOS_FACT_UNAVAILABLE,"hw.cacheconfig",AIOS_SCOPE_HARDWARE,"the list says nothing about this level");
            aios_graph_missing(g,c,"count",AIOS_FACT_UNAVAILABLE,"hw.cacheconfig",AIOS_SCOPE_HARDWARE,"how many share one is not known");
        }
    }
    if(!any)aios_graph_missing(g,m,"cache.levels",AIOS_FACT_UNAVAILABLE,sysctl_,AIOS_SCOPE_HARDWARE,"no size of a cache is given");
}
uint32_t aios_darwin_machine(aios_inventory *g,const darwin_source *s) {
    const uint32_t m=aios_graph_node(g,AIOS_UNIT_MACHINE,NONE,"machine","");
    uint64_t v=0;
    aios_graph_address(g,m,AIOS_ADDRESS_INVENTORY,"","");
    aios_graph_text(g,m,"os.name","darwin","the collector",AIOS_SCOPE_BOOT);
    /* A program that is translated sees the other architecture. */
    if(s->number(s->user,"sysctl.proc_translated",&v)==DARWIN_GOT && v==1)
        aios_graph_derived_text(g,m,"machine.architecture","arm64","sysctl.proc_translated",AIOS_SCOPE_HARDWARE,"this program is translated, so hw.machine is not the machine's");
    else (void)text(g,s,m,"machine.architecture","hw.machine",AIOS_SCOPE_HARDWARE);
    (void)text(g,s,m,"machine.model","hw.model",AIOS_SCOPE_HARDWARE);
    (void)text(g,s,m,"os.release","kern.osrelease",AIOS_SCOPE_BOOT);
    (void)text(g,s,m,"cpu.model","machdep.cpu.brand_string",AIOS_SCOPE_HARDWARE);
    (void)text(g,s,m,"cpu.isa","machdep.cpu.features",AIOS_SCOPE_HARDWARE);
    (void)text(g,s,m,"cpu.isa_more","machdep.cpu.leaf7_features",AIOS_SCOPE_HARDWARE);
    if(s->number(s->user,"kern.hv_vmm_present",&v)==DARWIN_GOT)aios_graph_number(g,m,"machine.virtual",v!=0,"","kern.hv_vmm_present",AIOS_SCOPE_BOOT);
    else aios_graph_missing(g,m,"machine.virtual",AIOS_FACT_UNAVAILABLE,"kern.hv_vmm_present",AIOS_SCOPE_BOOT,gone);
    (void)number(g,s,m,"memory.bytes","hw.memsize","bytes",AIOS_SCOPE_BOOT,NULL);
    processors(g,s,m);caches(g,s,m);
    return m;
}

static void link_of(aios_inventory *g,uint32_t id,uint32_t reg,int has,const char *speed,const char *width,const char *source,uint32_t scope) {
    /* Bits 0-3 and 4-9 of the two registers, as the PCI Express specification has them. */
    static const uint32_t mts[]={0,2500,5000,8000,16000,32000,64000};
    const uint32_t s=reg&15,w=reg>>4&63;
    if(has && s && s<7)aios_graph_number(g,id,speed,mts[s],"MT/s",source,scope);
    else aios_graph_missing(g,id,speed,AIOS_FACT_UNAVAILABLE,source,scope,"the entry has no such property, or no link is up");
    if(has && w)aios_graph_number(g,id,width,w,"lanes",source,scope);
    else aios_graph_missing(g,id,width,AIOS_FACT_UNAVAILABLE,source,scope,"the entry has no such property, or no link is up");
}
static void property(aios_inventory *g,uint32_t id,const char *fact,int has,uint32_t v,const char *source) {
    if(has)aios_graph_number(g,id,fact,v,"",source,AIOS_SCOPE_HARDWARE);
    else aios_graph_missing(g,id,fact,AIOS_FACT_UNAVAILABLE,source,AIOS_SCOPE_HARDWARE,"the entry has no such property");
}
static void key_of(const darwin_pci *p,char *key,size_t room) {
    unsigned bus,device,func;
    /* No segment is given, so the key does not claim one: it is not Linux's address. */
    if(sscanf(p->place,"%u:%u:%u",&bus,&device,&func)==3 && bus<256 && device<32 && func<8)(void)snprintf(key,room,"%02x:%02x.%x",bus,device,func);
    else (void)snprintf(key,room,"entry-%" PRIx64,p->id);
}
/* The node of an entry of the registry, or NONE. */
static uint32_t entry(const aios_inventory *g,const darwin_pci *pci,uint32_t n,uint64_t id,char *key,size_t room) {
    uint32_t at=NONE;
    for(uint32_t i=0;i<n && id;i++)if(pci[i].id==id){key_of(&pci[i],key,room);(void)aios_inventory_find(g,AIOS_UNIT_PCI_FUNCTION,key,&at);break;}
    return at;
}
static uint32_t function(aios_inventory *g,const darwin_pci *p,uint32_t up,uint32_t *functions) {
    char key[48];
    key_of(p,key,sizeof(key));
    const uint32_t id=aios_graph_node(g,AIOS_UNIT_PCI_FUNCTION,up,key,"");
    if(id==NONE)return id;
    ++*functions;
    aios_graph_address(g,id,AIOS_ADDRESS_INVENTORY,registry,"a driver decides what can be done with it");
    property(g,id,"pci.vendor",p->has_vendor,p->vendor,"vendor-id");property(g,id,"pci.device",p->has_device,p->device,"device-id");
    property(g,id,"pci.class",p->has_class,p->class_code&0xffffff,"class-code");property(g,id,"pci.revision",p->has_revision,p->revision,"revision-id");
    if(p->driver[0])aios_graph_text(g,id,"pci.driver",p->driver,registry,AIOS_SCOPE_BOOT);
    else aios_graph_missing(g,id,"pci.driver",AIOS_FACT_UNAVAILABLE,registry,AIOS_SCOPE_BOOT,"no driver is attached to it");
    link_of(g,id,p->link_status,p->has_status,"pci.link_speed","pci.link_width","IOPCIExpressLinkStatus",AIOS_SCOPE_MOMENT);
    link_of(g,id,p->link_capabilities,p->has_capabilities,"pci.link_speed_maximum","pci.link_width_maximum","IOPCIExpressLinkCapabilities",AIOS_SCOPE_HARDWARE);
    return id;
}
void aios_darwin_devices(aios_inventory *g,uint32_t m,const darwin_pci *pci,uint32_t pcis,const darwin_gpu *gpu,uint32_t gpus) {
    uint32_t functions=0,shown=0;
    const uint32_t root=pcis?aios_graph_node(g,AIOS_UNIT_PCI_ROOT,m,"IOPCI","PCI domain"):NONE;
    aios_graph_address(g,root,AIOS_ADDRESS_INVENTORY,registry,"");
    for(uint32_t i=0;i<pcis;i++) {
        char key[48];
        const uint32_t up=entry(g,pci,i,pci[i].up,key,sizeof(key));
        (void)function(g,&pci[i],up==NONE?root:up,&functions);
    }
    aios_graph_derived(g,m,"pci.functions",functions,"functions",registry,AIOS_SCOPE_BOOT,"those that are visible here");
    for(uint32_t k=0;k<gpus;k++) {
        const darwin_gpu *x=&gpu[k];char key[48];
        uint32_t up=entry(g,pci,pcis,x->pci,key,sizeof(key));
        if(up==NONE) {
            (void)snprintf(key,sizeof(key),"%.40s",x->name[0]?x->name:"gpu");
            up=aios_graph_node(g,AIOS_UNIT_PLATFORM_DEVICE,m,key,"");
            aios_graph_address(g,up,AIOS_ADDRESS_INVENTORY,registry,"on no bus that can be enumerated");
        }
        const uint32_t before=g->info.nodes,u=aios_graph_node(g,AIOS_UNIT_GPU,up,key,"");
        if(u==NONE)continue;
        shown+=g->info.nodes!=before;
        aios_graph_address(g,u,AIOS_ADDRESS_UNKNOWN,registry,"Metal gives it work and is not asked here; nothing inside of it is known to be a target");
        if(x->class_name[0])aios_graph_text(g,u,"gpu.driver",x->class_name,"IOAccelerator",AIOS_SCOPE_BOOT);
        aios_graph_text(g,u,"gpu.nature","hardware",registry,AIOS_SCOPE_BOOT);
        if(x->has_vram)aios_graph_number(g,u,"memory.own_bytes",x->vram_mib<<20,"bytes","VRAM,totalMB",AIOS_SCOPE_HARDWARE);
        if(x->has_cores)aios_graph_number(g,u,"units",x->cores,"GPU cores","gpu-core-count, which is not documented",AIOS_SCOPE_HARDWARE);
        if(x->framebuffers) {
            aios_graph_derived(g,u,"display.capable",1,"","IOFramebuffer",AIOS_SCOPE_BOOT,"it has outputs");
            aios_graph_number(g,u,"display.connectors",x->framebuffers,"outputs","IOFramebuffer",AIOS_SCOPE_BOOT);
            aios_graph_derived(g,u,"display.connected",x->displays,"displays","IODisplayConnect",AIOS_SCOPE_MOMENT,"outputs that a display is attached to");
            aios_graph_missing(g,u,"display.active",AIOS_FACT_UNAVAILABLE,registry,AIOS_SCOPE_MOMENT,"which output shows a picture is known to the window server, which is not asked");
        }
    }
    /* After all entries of a device are in, what none of them said. */
    for(uint32_t u=0;u<g->info.nodes;u++) {
        if(g->node[u].kind!=AIOS_UNIT_GPU)continue;
        aios_graph_missing(g,u,"gpu.driver",AIOS_FACT_UNAVAILABLE,"IOAccelerator",AIOS_SCOPE_BOOT,"no accelerator is attached to it");
        aios_graph_missing(g,u,"display.capable",AIOS_FACT_UNAVAILABLE,"IOFramebuffer",AIOS_SCOPE_BOOT,"no output is listed below it, which does not say that it has none");
        aios_graph_missing(g,u,"memory.own_bytes",AIOS_FACT_UNAVAILABLE,"VRAM,totalMB",AIOS_SCOPE_HARDWARE,"the entry has no such property; it may use the machine's memory");
        aios_graph_missing(g,u,"gpu.attachment",AIOS_FACT_UNAVAILABLE,registry,AIOS_SCOPE_HARDWARE,"whether it is a part of the processor is not said");
        aios_graph_missing(g,u,"eu.count",AIOS_FACT_UNSUPPORTED,registry,AIOS_SCOPE_HARDWARE,"no documented property lists units or a mask of them; on Linux i915 or xe does");
        aios_graph_missing(g,u,"engine.count",AIOS_FACT_UNSUPPORTED,registry,AIOS_SCOPE_HARDWARE,"no documented property lists engines");
        aios_graph_missing(g,u,"compute.capable",AIOS_FACT_UNSUPPORTED,registry,AIOS_SCOPE_BOOT,"Metal knows, and is not asked here");
    }
    aios_graph_derived(g,m,"graphics.gpus",shown,"graphics processors","IOAccelerator, IOFramebuffer",AIOS_SCOPE_BOOT,"devices, not their entries");
}
