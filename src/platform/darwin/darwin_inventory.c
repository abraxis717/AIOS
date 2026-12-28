/* The inventory of a Mac: sysctl, and the properties of the IORegistry that a process
 * without rights may read. Nothing is opened, no driver gets a call of its own.
 * NOT YET RUN ON A MAC: what is tested is darwin_graph.c and that this file compiles
 * against declarations written from Apple's documentation (docs/inventory.md). */
#include "darwin_graph.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <time.h>

enum {PCIS=1024,GPUS=64,DEEP=64};

static uint64_t now(void){struct timespec t;return clock_gettime(CLOCK_MONOTONIC,&t)==0?(uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec:0;}
static darwin_answer refused(void){return errno==EPERM || errno==EACCES?DARWIN_DENIED:DARWIN_ABSENT;}
static darwin_answer number(void *user,const char *name,uint64_t *v) {
    unsigned char b[8]={0};size_t n=sizeof(b);
    (void)user;*v=0;
    if(sysctlbyname(name,b,&n,NULL,0)!=0)return refused();
    if(n==4){int32_t x;memcpy(&x,b,4);*v=x<0?0:(uint64_t)x;return x<0?DARWIN_ABSENT:DARWIN_GOT;}
    if(n==8){memcpy(v,b,8);return DARWIN_GOT;}
    return DARWIN_ABSENT;
}
static darwin_answer text(void *user,const char *name,char *t,size_t room) {
    size_t n=room-1;
    (void)user;t[0]=0;
    if(sysctlbyname(name,t,&n,NULL,0)!=0){t[0]=0;return refused();}
    t[n<room?n:room-1]=0;return DARWIN_GOT;
}
static darwin_answer list(void *user,const char *name,uint64_t *v,uint32_t max,uint32_t *count) {
    size_t n=max*sizeof(*v);
    (void)user;*count=0;
    if(sysctlbyname(name,v,&n,NULL,0)!=0)return refused();
    *count=(uint32_t)(n/sizeof(*v));return DARWIN_GOT;
}

/* The number of a property: a CFNumber, or the four bytes of a device tree. */
static int property(io_registry_entry_t e,CFStringRef key,uint64_t *v) {
    CFTypeRef p=IORegistryEntryCreateCFProperty(e,key,kCFAllocatorDefault,0);int good=0;
    if(!p)return 0;
    if(CFGetTypeID(p)==CFNumberGetTypeID()){int64_t x=0;good=CFNumberGetValue((CFNumberRef)p,kCFNumberSInt64Type,&x) && x>=0;*v=(uint64_t)x;}
    else if(CFGetTypeID(p)==CFDataGetTypeID() && CFDataGetLength((CFDataRef)p)==4) {
        const uint8_t *b=CFDataGetBytePtr((CFDataRef)p);
        *v=(uint64_t)b[0]|(uint64_t)b[1]<<8|(uint64_t)b[2]<<16|(uint64_t)b[3]<<24;good=1;
    }
    CFRelease(p);
    return good;
}
static int small(io_registry_entry_t e,CFStringRef key,uint32_t *v){uint64_t x;if(!property(e,key,&x) || x>UINT32_MAX)return 0;*v=(uint32_t)x;return 1;}
static void words(io_registry_entry_t e,CFStringRef key,char *out,size_t room) {
    CFTypeRef p=IORegistryEntryCreateCFProperty(e,key,kCFAllocatorDefault,0);
    out[0]=0;
    if(!p)return;
    if(CFGetTypeID(p)==CFStringGetTypeID() && !CFStringGetCString((CFStringRef)p,out,(CFIndex)room,kCFStringEncodingUTF8))out[0]=0;
    CFRelease(p);
}
/* The PCI device that something is below, or 0. */
static uint64_t above(io_registry_entry_t e) {
    io_registry_entry_t at=e,next;uint64_t id=0;
    (void)IOObjectRetain(at);
    for(int i=0;i<DEEP && !id && IORegistryEntryGetParentEntry(at,kIOServicePlane,&next)==KERN_SUCCESS;i++) {
        (void)IOObjectRelease(at);at=next;
        if(IOObjectConformsTo(at,"IOPCIDevice"))(void)IORegistryEntryGetRegistryEntryID(at,&id);
    }
    (void)IOObjectRelease(at);
    return id;
}
static int has_below(io_registry_entry_t e,const char *class_name) {
    io_iterator_t it;io_registry_entry_t x;int found=0;
    if(IORegistryEntryCreateIterator(e,kIOServicePlane,kIORegistryIterateRecursively,&it)!=KERN_SUCCESS)return 0;
    for(int i=0;i<4096 && !found && (x=IOIteratorNext(it))!=0;i++){found=IOObjectConformsTo(x,class_name)!=0;(void)IOObjectRelease(x);}
    (void)IOObjectRelease(it);
    return found;
}
typedef struct {darwin_pci pci[PCIS];darwin_gpu gpu[GPUS];uint32_t pcis,gpus,most_pcis;int moved,cut_pci,cut_gpu;} found;

static void one_pci(found *f,io_registry_entry_t e) {
    if(f->pcis==f->most_pcis){f->cut_pci=1;return;}
    darwin_pci *p=&f->pci[f->pcis++];
    io_name_t name;
    memset(p,0,sizeof(*p));
    (void)IORegistryEntryGetRegistryEntryID(e,&p->id);p->up=above(e);
    p->has_vendor=(uint8_t)small(e,CFSTR("vendor-id"),&p->vendor);p->has_device=(uint8_t)small(e,CFSTR("device-id"),&p->device);
    p->has_class=(uint8_t)small(e,CFSTR("class-code"),&p->class_code);p->has_revision=(uint8_t)small(e,CFSTR("revision-id"),&p->revision);
    p->has_status=(uint8_t)small(e,CFSTR("IOPCIExpressLinkStatus"),&p->link_status);p->has_capabilities=(uint8_t)small(e,CFSTR("IOPCIExpressLinkCapabilities"),&p->link_capabilities);
    words(e,CFSTR("pcidebug"),p->place,sizeof(p->place));
    if(IORegistryEntryGetName(e,name)==KERN_SUCCESS)(void)strlcpy(p->name,name,sizeof(p->name));
    io_registry_entry_t child;
    if(IORegistryEntryGetChildEntry(e,kIOServicePlane,&child)==KERN_SUCCESS) {
        if(!IOObjectConformsTo(child,"IOPCIDevice") && IOObjectGetClass(child,name)==KERN_SUCCESS)(void)strlcpy(p->driver,name,sizeof(p->driver));
        (void)IOObjectRelease(child);
    }
}
static darwin_gpu *gpu_of(found *f,uint64_t pci,uint64_t id) {
    for(uint32_t i=0;i<f->gpus && pci;i++)if(f->gpu[i].pci==pci)return &f->gpu[i];
    if(f->gpus==GPUS){f->cut_gpu=1;return NULL;}
    darwin_gpu *x=&f->gpu[f->gpus++];
    memset(x,0,sizeof(*x));x->pci=pci;x->id=id;
    return x;
}
static void one_accelerator(found *f,io_registry_entry_t e) {
    uint64_t id=0;io_name_t name;
    (void)IORegistryEntryGetRegistryEntryID(e,&id);
    darwin_gpu *x=gpu_of(f,above(e),id);
    if(!x)return;
    if(IOObjectGetClass(e,name)==KERN_SUCCESS)(void)strlcpy(x->class_name,name,sizeof(x->class_name));
    if(IORegistryEntryGetName(e,name)==KERN_SUCCESS)(void)strlcpy(x->name,name,sizeof(x->name));
    x->has_vram=(uint8_t)property(e,CFSTR("VRAM,totalMB"),&x->vram_mib);
    x->has_cores=(uint8_t)property(e,CFSTR("gpu-core-count"),&x->cores);
}
static void one_output(found *f,io_registry_entry_t e) {
    uint64_t id=0;
    (void)IORegistryEntryGetRegistryEntryID(e,&id);
    const uint64_t pci=above(e);
    darwin_gpu *x=pci?gpu_of(f,pci,id):NULL;      /* without a device it can not be said whose it is */
    if(x){x->framebuffers++;x->displays+=(uint32_t)has_below(e,"IODisplayConnect");}
}
static void every(found *f,const char *class_name,uint32_t most,void (*one)(found *,io_registry_entry_t)) {
    io_iterator_t it;io_registry_entry_t e;
    CFMutableDictionaryRef match=IOServiceMatching(class_name);
    if(!match || IOServiceGetMatchingServices(MACH_PORT_NULL,match,&it)!=KERN_SUCCESS)return;      /* it consumes match */
    for(uint32_t i=0;i<most && (e=IOIteratorNext(it))!=0;i++){one(f,e);(void)IOObjectRelease(e);}
    if(!IOIteratorIsValid(it))f->moved=1;
    (void)IOObjectRelease(it);
}
/* Those that something else is below of come first. */
static void order(found *f) {
    uint32_t done=0;
    for(int again=1;again && done<f->pcis;) {
        again=0;
        for(uint32_t i=done;i<f->pcis;i++) {
            int waits=0;
            for(uint32_t k=done;k<f->pcis && f->pci[i].up;k++)waits|=k!=i && f->pci[k].id==f->pci[i].up;
            if(waits)continue;
            const darwin_pci x=f->pci[i];f->pci[i]=f->pci[done];f->pci[done++]=x;again=1;
        }
    }
}
int aios_inventory_create(const aios_inventory_config *c,aios_inventory **out) {
    static const aios_inventory_config usual={0};
    if(out)*out=NULL;
    if(!c)c=&usual;
    aios_inventory_limits limits;
    /* A recorded tree is Linux's; a Mac is taken elsewhere as JSON. */
    if(!out || aios_graph_limits(&c->limits,&limits)!=0 || c->root)return AIOS_INVALID;
    if(limits.arena_bytes<sizeof(found))return AIOS_NOMEM;
    found *f=malloc(sizeof(*f));
    if(!f)return AIOS_NOMEM;
    const uint64_t began=now();
    for(uint32_t restarts=0;;restarts++) {
        aios_inventory *g=aios_graph_open(&limits);
        if(!g){free(f);return AIOS_NOMEM;}
        aios_graph_work(g,sizeof(*f),0);
        memset(f,0,sizeof(*f));
        f->most_pcis=limits.entries<PCIS?limits.entries:PCIS;
        g->info.restarts=restarts;g->part=AIOS_INVENTORY_CUT_PROCESSORS;
        const uint32_t m=aios_darwin_machine(g,&(darwin_source){.number=number,.text=text,.list=list});
        if(c->after){c->after(c->user,"machine");c->after(c->user,"processors");}
        const int late=now()-began>limits.deadline_ns;
        if(!late) {
            g->part=AIOS_INVENTORY_CUT_PCI;every(f,"IOPCIDevice",PCIS+1,one_pci);order(f);
            if(f->cut_pci)aios_graph_cut(g);
            if(c->after)c->after(c->user,"pci");
            g->part=AIOS_INVENTORY_CUT_GRAPHICS;every(f,"IOAccelerator",GPUS+1,one_accelerator);every(f,"IOFramebuffer",1024,one_output);
            if(f->cut_gpu)aios_graph_cut(g);
            aios_darwin_devices(g,m,f->pci,f->pcis,f->gpu,f->gpus);
            if(c->after)c->after(c->user,"graphics");
        } else g->info.truncated|=AIOS_INVENTORY_CUT_TIME;
        aios_graph_work(g,0,sizeof(*f));
        if(!g->info.nodes){(void)aios_inventory_destroy(g);free(f);return AIOS_NOMEM;}
        if(f->moved && restarts<limits.retries && now()-began<limits.deadline_ns){(void)aios_inventory_destroy(g);continue;}
        g->info.changing=(uint32_t)f->moved;
        free(f);
        const int rc=aios_graph_close(g);
        g->info.elapsed_ns=now()-began;
        if(rc!=0){(void)aios_inventory_destroy(g);return AIOS_OVERFLOW;}
        *out=g;return AIOS_OK;
    }
}
