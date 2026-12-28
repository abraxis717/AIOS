/* Graphics processors and accelerators: which there are, what of them the system offers,
   and what their drivers answer. One device is one node, however many entries it has:
   a card, a render node and a sound function are not three devices. */
#define _GNU_SOURCE
#include "linux_inventory.h"
#include "linux_parse.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The system's file for an entry, from its uevent; the usual place if that says nothing. */
static void device_file(scan *s,const char *class,const char *name,char *out,size_t room) {
    const char *at=NULL;
    if(scan_read(s,"sys","class/%s/%s/uevent",class,name)==FILE_GOT) {
        at=!strncmp(s->text,"DEVNAME=",8)?s->text:strstr(s->text,"\nDEVNAME=");
        if(at)at+=*at=='\n'?9:8;
    }
    if(at && *at!='/' && !strstr(at,".."))(void)snprintf(out,room,"%.*s",(int)strcspn(at,"\n"),at);
    else (void)snprintf(out,room,"%s/%s",!strcmp(class,"drm")?"dri":class,name);
}
/* 1 granted, 0 denied, -1 not known */
static int may_open(scan *s,uint32_t node,const char *name,const char *file) {
    aios_inventory *g=s->g;int may=-1;
    if(s->root) {
        if(scan_read(s,"query","%s/access",name)==FILE_GOT)may=!strcmp(s->text,"granted")?1:!strcmp(s->text,"denied")?0:-1;
    } else {
        char path[SCAN_PATH];
        if(scan_path(s,path,sizeof(path),"dev",file)==0 && access(path,F_OK)==0)may=access(path,R_OK|W_OK)==0;
    }
    if(may<0)aios_graph_missing(g,node,"endpoint.access",AIOS_FACT_UNAVAILABLE,"access",AIOS_SCOPE_PROCESS,s->root?"not in the recording":"the file is not there");
    else if(!may)aios_graph_missing(g,node,"endpoint.access",AIOS_FACT_DENIED,"access",AIOS_SCOPE_PROCESS,"this process may not open it");
    else aios_graph_text(g,node,"endpoint.access","granted","access",AIOS_SCOPE_PROCESS);
    return may;
}
/* The device that an entry of a class belongs to: a PCI function, or a node of its own. */
static uint32_t owner(scan *s,const char *class,const char *name) {
    char link[256],where[SCAN_PATH],*save;uint32_t pci=NONE;
    if((size_t)snprintf(link,sizeof(link),"class/%s/%s/device",class,name)>=sizeof(link))return NONE;
    if(scan_resolve(s,link,where,sizeof(where))!=0) {
        /* Without a parent, as a driver may have it that is only software. */
        (void)snprintf(link,sizeof(link),"class/%s/%s",class,name);
        if(scan_resolve(s,link,where,sizeof(where))!=0)return NONE;
    }
    const char *last="unknown";
    for(char *part=strtok_r(where,"/",&save);part;part=strtok_r(NULL,"/",&save)) {
        if(scan_pci_address(part))for(uint32_t i=0;i<s->pci_count;i++)if(!strcmp(s->pci[i].address,part))pci=s->pci[i].node;
        last=part;
    }
    if(pci!=NONE)return pci;
    const uint32_t id=aios_graph_node(s->g,AIOS_UNIT_PLATFORM_DEVICE,0,last,"");
    aios_graph_address(s->g,id,AIOS_ADDRESS_INVENTORY,"class/drm","a driver decides what can be done with it");
    return id;
}
static uint32_t unit_of(scan *s,uint32_t owner_node,uint32_t kind) {
    aios_inventory *g=s->g;
    if(owner_node>=g->info.nodes)return NONE;
    for(uint32_t c=g->node[owner_node].child;c!=NONE;c=g->node[c].next)
        if(g->node[c].kind==AIOS_UNIT_GPU || g->node[c].kind==AIOS_UNIT_ACCELERATOR)return c;
    const uint32_t id=aios_graph_node(g,kind,owner_node,g->node[owner_node].key,"");
    aios_graph_address(g,id,AIOS_ADDRESS_INVENTORY,"class/drm, class/accel","no driver offers an interface for it here");
    return id;
}
static int one_of(const char *name,const char *const *list){for(;*list;list++)if(!strcmp(name,*list))return 1;return 0;}
/* Real, made up by a hypervisor, by the processor, or a picture the firmware left. */
static void nature(scan *s,uint32_t unit,const char *driver) {
    static const char *const virtual[]={"virtio_gpu","virtio-pci","bochs-drm","cirrus","cirrus-qemu","qxl","vmwgfx","vboxvideo","hyperv_drm","xen-drm-front",NULL};
    static const char *const software[]={"vkms","vgem","amdgpu_vkms",NULL};
    static const char *const firmware[]={"simple-framebuffer","simpledrm","ofdrm","efidrm","vesadrm","efi-framebuffer","vesa-framebuffer",NULL};
    static const uint32_t made_up[]={0x1af4,0x1234,0x1b36,0x15ad,0x80ee,0x1414};
    aios_inventory *g=s->g;
    const graph_fact *vendor=aios_graph_known(g,g->node[unit].parent,"pci.vendor");
    const char *what="hardware",*why="neither its driver nor its vendor's number is one of an emulated device";
    if(driver && one_of(driver,virtual)){what="virtual";why="its driver is for devices that a hypervisor makes up";}
    else if(driver && one_of(driver,software)){what="software";why="its driver makes it up";}
    else if(driver && one_of(driver,firmware)){what="firmware-framebuffer";why="its driver only shows the picture that the firmware set up";}
    else if(vendor)for(size_t i=0;i<sizeof(made_up)/sizeof(made_up[0]);i++)
        if(vendor->value==made_up[i]){what="virtual";why="its vendor's number is one of a hypervisor";}
    if(!vendor && !driver)aios_graph_missing(g,unit,"gpu.nature",AIOS_FACT_UNAVAILABLE,"driver, vendor",AIOS_SCOPE_BOOT,"no driver and no vendor are known");
    else aios_graph_derived_text(g,unit,"gpu.nature",what,"driver, vendor",AIOS_SCOPE_BOOT,why);
}
/* virtio-pci only carries a virtio device, which is below it and has the driver that draws. */
static int beneath(scan *s,const char *class,const char *name,uint32_t unit) {
    char path[SCAN_PATH],at[256],to[SCAN_PATH];int found=0;
    (void)snprintf(at,sizeof(at),"class/%s/%s/device",class,name);
    if(scan_path(s,path,sizeof(path),"sys",at)!=0)return 0;
    listing l=scan_list(s,path);
    for(uint32_t i=0;i<l.count && !found;i++) {
        const char *n=scan_name(&l,i);
        if(strncmp(n,"virtio",6) || snprintf(at,sizeof(at),"class/%s/%s/device/%.64s/driver",class,name,n)>=(int)sizeof(at) || scan_path(s,path,sizeof(path),"sys",at)!=0)continue;
        const ssize_t got=readlink(path,to,sizeof(to)-1);
        if(got<=0)continue;
        to[got]=0;
        const char *last=strrchr(to,'/');
        aios_graph_text(s->g,unit,"gpu.driver",last?last+1:to,"device/virtio/driver",AIOS_SCOPE_BOOT);found=1;
    }
    scan_release(s,&l);
    return found;
}
static void driver_of(scan *s,const char *class,const char *name,uint32_t unit) {
    char path[SCAN_PATH],to[SCAN_PATH];
    char link[256];(void)snprintf(link,sizeof(link),"class/%s/%s/device/driver",class,name);
    if(scan_path(s,path,sizeof(path),"sys",link)!=0)return;
    const ssize_t n=readlink(path,to,sizeof(to)-1);
    if(n<=0)return;
    to[n]=0;
    const char *last=strrchr(to,'/');
    last=last?last+1:to;
    if(strcmp(last,"virtio-pci") || !beneath(s,class,name,unit))aios_graph_text(s->g,unit,"gpu.driver",last,"device/driver",AIOS_SCOPE_BOOT);
}

/* --- what the drivers answer -------------------------------------------------------- */
static void ask(scan *s,uint32_t unit,const char *entry,const char *file,ask_what what) {
    static const struct {const char *name,*fact,*source;} q[ASKS]={
        {"i915.topology","eu.count","i915 topology query"},{"i915.engines","engine.count","i915 engine query"},{"i915.memory","memory.own_bytes","i915 memory region query"},
        {"xe.config","gpu.address_bits","xe configuration query"},{"xe.memory","memory.own_bytes","xe memory region query"},{"xe.gts","gt.count","xe GT query"},
        {"xe.engines","engine.count","xe engine query"},{"xe.topology","eu.count","xe topology query"}};
    aios_inventory *g=s->g;
    const size_t room=g->limits.response_bytes;size_t n=0;ask_state got;
    if(!s->answer) {
        if(g->info.bytes+room>g->limits.arena_bytes || !(s->answer=malloc(room))){aios_graph_cut(g);return;}
        aios_graph_work(g,room,0);
    }
    char path[SCAN_PATH],name[128];
    if(s->root) {
        (void)snprintf(name,sizeof(name),"%s/%s",entry,q[what].name);
        if(scan_path(s,path,sizeof(path),"query",name)!=0)return;
        const file_state f=scan_bytes(s,path,s->answer,room,&n);
        got=f==FILE_GOT?ASKED:f==FILE_CUT?ASK_TOO_LONG:f==FILE_DENIED?ASK_DENIED:ASK_UNSUPPORTED;
    } else {
        if(scan_path(s,path,sizeof(path),"dev",file)!=0)return;
        g->info.files++;
        if(!g->info.peak_descriptors)g->info.peak_descriptors=1;
        got=aios_drm_ask(path,what,s->answer,room,&n);
        if(n>g->info.largest_response)g->info.largest_response=n;
    }
    if(got!=ASKED) {
        static const char *const why[]={"","this process may not ask the driver","the driver does not have this query, or not for this device",
            "the answer is longer than may be read","the driver did not answer it","built without the kernel's headers for it"};
        if(got==ASK_TOO_LONG)aios_graph_cut(g);
        aios_graph_missing(g,unit,q[what].fact,got==ASK_DENIED?AIOS_FACT_DENIED:got==ASK_TOO_LONG?AIOS_FACT_TRUNCATED:got==ASK_FAILED?AIOS_FACT_UNAVAILABLE:AIOS_FACT_UNSUPPORTED,
            q[what].source,AIOS_SCOPE_HARDWARE,why[got]);
        return;
    }
    const unsigned char *b=s->answer;
    switch(what) {
    case ASK_I915_TOPOLOGY:(void)aios_i915_topology(g,unit,b,n);break;
    case ASK_I915_ENGINES:(void)aios_i915_engines(g,unit,b,n);break;
    case ASK_I915_MEMORY:(void)aios_i915_memory(g,unit,0,b,n);break;
    case ASK_XE_CONFIG:(void)aios_xe_config(g,unit,b,n);break;
    case ASK_XE_MEMORY:(void)aios_xe_memory(g,unit,0,b,n);break;
    case ASK_XE_GTS:(void)aios_xe_gts(g,unit,b,n);break;
    case ASK_XE_ENGINES:(void)aios_xe_engines(g,unit,b,n);break;
    case ASK_XE_TOPOLOGY:(void)aios_xe_topology(g,unit,b,n);break;
    default:break;
    }
}
/* Only through the render node. The first who opens the card node becomes the master of the
   display, and a display server that starts at that moment would be refused. */
static void question(scan *s,uint32_t unit) {
    aios_inventory *g=s->g;
    /* The text stays where it is; the fact itself may move when others are added. */
    const graph_fact *known=aios_graph_known(g,unit,"gpu.driver");
    const char *d=known?known->text:NULL;
    const int i915=d && !strcmp(d,"i915"),xe=d && !strcmp(d,"xe");
    uint32_t entry=NONE;
    for(uint32_t c=g->node[unit].child;c!=NONE;c=g->node[c].next) {
        if(g->node[c].kind==AIOS_UNIT_ENDPOINT && !strncmp(g->node[c].key,"renderD",7)){entry=c;break;}
    }
    if(!i915 && !xe) {
        const int amd=d && !strcmp(d,"amdgpu");
        aios_graph_missing(g,unit,"units",AIOS_FACT_UNSUPPORTED,d?"driver":"",AIOS_SCOPE_HARDWARE,
            !d?"without a driver nothing tells what is inside":amd?"asked through /sys/class/kfd only, which has no entry for it here":
            "this collector knows no documented read-only query of the driver for its units");
        return;
    }
    if(entry==NONE){aios_graph_missing(g,unit,"eu.count",AIOS_FACT_UNAVAILABLE,i915?"i915":"xe",AIOS_SCOPE_HARDWARE,"the driver has no render node, and the card node is not opened: that could take the display");return;}
    known=aios_graph_known(g,entry,"endpoint.file");
    const char *key=g->node[entry].key,*file=known?known->text:NULL;
    if(!file)return;
    for(int q=i915?ASK_I915_TOPOLOGY:ASK_XE_CONFIG;q<(i915?ASK_XE_CONFIG:ASKS) && !scan_late(s);q++)ask(s,unit,key,file,(ask_what)q);
    aios_graph_missing(g,unit,"cache.levels",AIOS_FACT_UNAVAILABLE,i915?"i915":"xe",AIOS_SCOPE_HARDWARE,"none of the queries that are asked describes the caches of the device, or who shares them");
}

/* --- AMD, from the files of its compute driver: nothing is opened that would wake a device ---- */
static uint64_t property(const char *text,const char *key){uint64_t v;return aios_linux_parse_key(text,key,&v)==0?v:0;}
static void kfd(scan *s) {
    aios_inventory *g=s->g;char path[SCAN_PATH];
    static const char source[]="class/kfd topology";
    (void)scan_path(s,path,sizeof(path),"sys","class/kfd/kfd/topology/nodes");
    listing nodes=scan_list(s,path);
    for(uint32_t i=0;i<nodes.count && !scan_late(s);i++) {
        const char *n=scan_name(&nodes,i);char key[64];uint32_t entry,unit;
        if(scan_read(s,"sys","class/kfd/kfd/topology/nodes/%s/properties",n)!=FILE_GOT)continue;
        const char *t=s->text;
        const uint64_t simds=property(t,"simd_count"),per=property(t,"simd_per_cu"),waves=property(t,"max_waves_per_simd"),cpus=property(t,"cpu_cores_count");
        (void)snprintf(key,sizeof(key),"renderD%u",(unsigned)property(t,"drm_render_minor"));
        if(!simds || aios_inventory_find(g,AIOS_UNIT_ENDPOINT,key,&entry)!=AIOS_OK)continue;
        unit=g->node[entry].parent;
        aios_graph_number(g,unit,"units",simds,"SIMD units",source,AIOS_SCOPE_HARDWARE);
        const struct {const char *fact,*key,*unit;} what[]={{"amd.simd_arrays","array_count","arrays"},{"amd.arrays_per_engine","simd_arrays_per_engine","arrays"},
            {"amd.cus_per_array","cu_per_simd_array","compute units at most"},{"amd.simd_per_cu","simd_per_cu","SIMD units"},{"amd.lds_kib","lds_size_in_kb","KiB per compute unit"},
            {"amd.sdma_engines","num_sdma_engines","engines"},{"amd.compute_queues","num_cp_queues","queues"},{"amd.xgmi_sdma_engines","num_sdma_xgmi_engines","engines"}};
        for(size_t k=0;k<sizeof(what)/sizeof(what[0]);k++) {
            uint64_t v;
            if(aios_linux_parse_key(t,what[k].key,&v)==0)aios_graph_number(g,unit,what[k].fact,v,what[k].unit,source,AIOS_SCOPE_HARDWARE);
        }
        const uint32_t all=aios_graph_node(g,AIOS_UNIT_AGGREGATE,unit,"SIMD units","SIMD unit");
        aios_graph_number(g,all,"count",simds,"SIMD units",source,AIOS_SCOPE_HARDWARE);
        aios_graph_address(g,all,AIOS_ADDRESS_INVENTORY,source,"the hardware spreads work over them; which are missing in which array is not reported");
        if(per && simds%per==0) {
            const uint32_t cus=aios_graph_node(g,AIOS_UNIT_AGGREGATE,unit,"compute units","compute unit");
            aios_graph_derived(g,cus,"count",simds/per,"compute units",source,AIOS_SCOPE_HARDWARE,"SIMD units divided by those of one compute unit");
            aios_graph_address(g,cus,AIOS_ADDRESS_INVENTORY,source,"a queue may have a mask of them, which is a limit and no address");
        }
        if(waves) {
            const uint32_t w=aios_graph_node(g,AIOS_UNIT_AGGREGATE,unit,"wave slots","wave slot");
            aios_graph_derived(g,w,"count",simds*waves,"waves that may be resident",source,AIOS_SCOPE_HARDWARE,"SIMD units times the waves that each may hold; not how many run");
            aios_graph_address(g,w,AIOS_ADDRESS_INVENTORY,source,"filled by the hardware");
        }
        aios_graph_number(g,unit,"compute.capable",1,"",source,AIOS_SCOPE_BOOT);
        aios_graph_derived_text(g,unit,"gpu.attachment",cpus?"integrated":"discrete",source,AIOS_SCOPE_HARDWARE,cpus?"its entry has processor cores as well":"its entry has no processor cores");
        (void)scan_path(s,path,sizeof(path),"sys","class/kfd/kfd/topology/nodes");
        const size_t used=strlen(path);
        (void)snprintf(path+used,sizeof(path)-used,"/%s/caches",n);
        listing c=scan_list(s,path);
        for(uint32_t k=0;k<c.count && !scan_late(s);k++) {
            if(scan_read(s,"sys","class/kfd/kfd/topology/nodes/%s/caches/%s/properties",n,scan_name(&c,k))!=FILE_GOT)continue;
            uint32_t sharing=0;const char *map=strstr(s->text,"sibling_map");
            if(map)for(map+=11;*map && *map!='\n';map++)sharing+=*map=='1' && (map[1]==',' || map[1]=='\n' || !map[1]);
            (void)snprintf(key,sizeof(key),"kfd%s",scan_name(&c,k));
            const uint32_t cache=aios_graph_node(g,AIOS_UNIT_CACHE,unit,key,"");
            aios_graph_address(g,cache,AIOS_ADDRESS_INVENTORY,source,"");
            aios_graph_number(g,cache,"cache.level",property(s->text,"level"),"",source,AIOS_SCOPE_HARDWARE);
            aios_graph_number(g,cache,"cache.bytes",property(s->text,"size")*1024,"bytes",source,AIOS_SCOPE_HARDWARE);
            aios_graph_number(g,cache,"cache.line_bytes",property(s->text,"cache_line_size"),"bytes",source,AIOS_SCOPE_HARDWARE);
            if(sharing)aios_graph_derived(g,cache,"cache.sharing",sharing,"entries of its map of siblings",source,AIOS_SCOPE_HARDWARE,"the marks in the map; what an entry stands for depends on the generation");
        }
        scan_release(s,&c);
    }
    scan_release(s,&nodes);
}

/* --- entries of the system ---------------------------------------------------------------------- */
static void connector(scan *s,uint32_t unit,const char *card,const char *full) {
    aios_inventory *g=s->g;uint32_t modes=0;
    const char *name=full+strlen(card)+1;
    const uint32_t id=aios_graph_node(g,AIOS_UNIT_CONNECTOR,unit,name,"");
    aios_graph_address(g,id,AIOS_ADDRESS_SUBDEVICE,"DRM: connector of a card","shows pictures; takes no work. This interface needs the rights of the program that owns the display");
    aios_graph_text(g,id,"connector.card",card,"class/drm",AIOS_SCOPE_BOOT);
    aios_graph_derived(g,id,"connector.internal",!strncmp(name,"eDP",3) || !strncmp(name,"LVDS",4) || !strncmp(name,"DSI",3),"","class/drm",AIOS_SCOPE_HARDWARE,"by the kind of the connector");
    file_state f=scan_read(s,"sys","class/drm/%s/status",full);
    if(f==FILE_GOT && (!strcmp(s->text,"connected") || !strcmp(s->text,"disconnected")))aios_graph_number(g,id,"connector.connected",s->text[0]=='c',"","status",AIOS_SCOPE_MOMENT);
    else aios_graph_missing(g,id,"connector.connected",f==FILE_GOT?AIOS_FACT_UNAVAILABLE:scan_state(f),"status",AIOS_SCOPE_MOMENT,f==FILE_GOT?"the driver does not know":scan_reason(f));
    f=scan_read(s,"sys","class/drm/%s/enabled",full);
    if(f==FILE_GOT && (!strcmp(s->text,"enabled") || !strcmp(s->text,"disabled")))aios_graph_number(g,id,"connector.active",s->text[0]=='e',"","enabled",AIOS_SCOPE_MOMENT);
    else aios_graph_missing(g,id,"connector.active",f==FILE_GOT?AIOS_FACT_UNAVAILABLE:scan_state(f),"enabled",AIOS_SCOPE_MOMENT,f==FILE_GOT?"neither enabled nor disabled":scan_reason(f));
    f=scan_read(s,"sys","class/drm/%s/modes",full);
    if(f!=FILE_GOT && f!=FILE_CUT)aios_graph_missing(g,id,"connector.modes",scan_state(f),"modes",AIOS_SCOPE_MOMENT,scan_reason(f));
    else {
        for(const char *c=s->text;*c;c++)modes+=c==s->text || c[-1]=='\n';
        aios_graph_number(g,id,"connector.modes",modes,"modes","modes",AIOS_SCOPE_MOMENT);
        if(modes){s->text[strcspn(s->text,"\n")]=0;aios_graph_text(g,id,"connector.first_mode",s->text,"modes",AIOS_SCOPE_MOMENT);}
    }
}
/* What the kernel still has of an accident of the device. */
static void accidents(scan *s,uint32_t unit,const char *card) {
    aios_inventory *g=s->g;char name[128];
    static const char *const file[]={"error","device/devcoredump"};
    (void)snprintf(name,sizeof(name),"class/drm/%s/%s",card,file[1]);
    if(scan_there(s,"sys",name)){aios_graph_number(g,unit,"gpu.accident",1,"","devcoredump",AIOS_SCOPE_MOMENT);return;}
    const file_state f=scan_read(s,"sys","class/drm/%s/%s",card,file[0]);
    if(f==FILE_GOT || f==FILE_CUT)aios_graph_number(g,unit,"gpu.accident",strncmp(s->text,"No error state collected",24)!=0,"","error",AIOS_SCOPE_MOMENT);
    else aios_graph_missing(g,unit,"gpu.accident",scan_state(f),"error, devcoredump",AIOS_SCOPE_MOMENT,f==FILE_ABSENT?"no record of one, and no file that would say that there was none":scan_reason(f));
}
static void entries(scan *s,const char *class) {
    aios_inventory *g=s->g;char path[SCAN_PATH],name[64];
    const int drm=!strcmp(class,"drm");
    (void)snprintf(name,sizeof(name),"class/%s",class);
    (void)scan_path(s,path,sizeof(path),"sys",name);
    listing l=scan_list(s,path);
    if(drm && l.state!=FILE_GOT && l.state!=FILE_CUT)
        aios_graph_missing(g,0,"graphics.drm",scan_state(l.state),"class/drm",AIOS_SCOPE_BOOT,l.state==FILE_ABSENT?"the kernel has no graphics subsystem, or no driver has registered":scan_reason(l.state));
    char card[32]="";uint32_t unit=NONE;
    for(uint32_t i=0;i<l.count && !scan_late(s);i++) {
        const char *n=scan_name(&l,i),*dash=strchr(n,'-');
        const int is_card=drm && !strncmp(n,"card",4),render=drm && !strncmp(n,"renderD",7),accel=!drm && !strncmp(n,"accel",5);
        if(strlen(n)>=sizeof(name)-8 || (!is_card && !render && !accel))continue;
        if(is_card && dash) {              /* sorted: after its card */
            if(unit!=NONE && !strncmp(n,card,strlen(card)) && n+strlen(card)==dash)connector(s,unit,card,n);
            continue;
        }
        const uint32_t of=owner(s,class,n);
        if(of==NONE)continue;
        unit=unit_of(s,of,accel?AIOS_UNIT_ACCELERATOR:AIOS_UNIT_GPU);
        driver_of(s,class,n,unit);
        const uint32_t id=aios_graph_node(g,AIOS_UNIT_ENDPOINT,unit,n,is_card?"card":render?"render":"accel");
        char file[128];
        device_file(s,class,n,file,sizeof(file));
        aios_graph_text(g,id,"endpoint.file",file,"uevent",AIOS_SCOPE_BOOT);
        const int may=may_open(s,id,n,file);
        aios_graph_address(g,id,AIOS_ADDRESS_DEVICE,render?"DRM render node":is_card?"DRM card node":"accel node",
            may==0?"this process may not open it":"how work is submitted differs from driver to driver; it takes the driver's own library");
        aios_graph_address(g,unit,AIOS_ADDRESS_DEVICE,"its endpoints","work goes to the device or to an engine of it, never to a unit inside");
        if(render)aios_graph_derived(g,unit,"render.capable",1,"","class/drm",AIOS_SCOPE_BOOT,"it has a render node");
        if(accel)aios_graph_derived(g,unit,"compute.capable",1,"","class/accel",AIOS_SCOPE_BOOT,"it is registered as a compute accelerator");
        if(is_card){
            (void)snprintf(card,sizeof(card),"%.31s",n);
            aios_graph_number(g,unit,"display.modesetting",1,"","class/drm",AIOS_SCOPE_BOOT);
            accidents(s,unit,n);
            uint64_t bytes;
            if(scan_read(s,"sys","class/drm/%s/device/mem_info_vram_total",n)==FILE_GOT && scan_whole(s->text,&bytes)==0)
                aios_graph_number(g,unit,"memory.own_bytes",bytes,"bytes","mem_info_vram_total",AIOS_SCOPE_HARDWARE);
        }
    }
    scan_release(s,&l);
}
static void finish(scan *s,uint32_t unit) {
    aios_inventory *g=s->g;uint32_t connectors=0,cards=0;
    const graph_fact *bound=aios_graph_known(g,g->node[unit].parent,"pci.driver");
    if(bound)aios_graph_text(g,unit,"gpu.driver",bound->text,bound->source,AIOS_SCOPE_BOOT);
    else {
        aios_fact of;
        const int hidden=aios_inventory_get(g,g->node[unit].parent,"pci.driver",&of)==AIOS_OK && of.state==AIOS_FACT_DENIED;
        aios_graph_missing(g,unit,"gpu.driver",hidden?AIOS_FACT_DENIED:AIOS_FACT_UNAVAILABLE,"driver",AIOS_SCOPE_BOOT,hidden?"the link to it could not be read":"no driver is bound to it");
    }
    const graph_fact *driver=aios_graph_known(g,unit,"gpu.driver");
    nature(s,unit,driver?driver->text:NULL);
    for(uint32_t c=g->node[unit].child;c!=NONE;c=g->node[c].next) {
        connectors+=g->node[c].kind==AIOS_UNIT_CONNECTOR;
        cards+=g->node[c].kind==AIOS_UNIT_ENDPOINT && !strcmp(g->node[c].label,"card");
    }
    if(cards) {
        aios_graph_number(g,unit,"display.connectors",connectors,"connectors","class/drm",AIOS_SCOPE_BOOT);
        aios_graph_derived(g,unit,"display.capable",connectors>0,"","class/drm",AIOS_SCOPE_BOOT,connectors?"it has connectors":"its driver is there and has no connectors: a headless device");
    } else aios_graph_missing(g,unit,"display.capable",AIOS_FACT_UNAVAILABLE,"class/drm",AIOS_SCOPE_BOOT,"it has no card node that would list connectors");
    if(cards)aios_graph_derived(g,unit,"render.capable",0,"","class/drm",AIOS_SCOPE_BOOT,"it has a card node and no render node");
    else aios_graph_missing(g,unit,"render.capable",AIOS_FACT_UNAVAILABLE,"class/drm",AIOS_SCOPE_BOOT,"it has no entry in class/drm");
    question(s,unit);
    if(aios_graph_known(g,unit,"compute.engines") && !aios_graph_is(g,unit,"compute.engines",0))
        aios_graph_derived(g,unit,"compute.capable",1,"","engine query",AIOS_SCOPE_BOOT,"it has engines that take compute work");
}
void scan_graphics(scan *s) {
    aios_inventory *g=s->g;
    /* By class, so that a device without a driver is there as well. */
    for(uint32_t i=0;i<s->pci_count;i++) {
        const graph_fact *c=aios_graph_known(g,s->pci[i].node,"pci.class");
        if(!c)continue;
        const uint32_t base=(uint32_t)(c->value>>16);
        if(base==0x03)(void)unit_of(s,s->pci[i].node,AIOS_UNIT_GPU);
        else if(base==0x12 || c->value>>8==0x0b40)(void)unit_of(s,s->pci[i].node,AIOS_UNIT_ACCELERATOR);
    }
    entries(s,"drm");
    entries(s,"accel");
    const uint32_t n=g->info.nodes;
    for(uint32_t i=0;i<n && !scan_late(s);i++)if(g->node[i].kind==AIOS_UNIT_GPU || g->node[i].kind==AIOS_UNIT_ACCELERATOR)finish(s,i);
    kfd(s);
    uint32_t gpus=0;
    for(uint32_t i=0;i<n;i++) {
        if(g->node[i].kind!=AIOS_UNIT_GPU && g->node[i].kind!=AIOS_UNIT_ACCELERATOR)continue;
        gpus+=g->node[i].kind==AIOS_UNIT_GPU;
        const uint32_t up=g->node[i].parent;
        aios_graph_missing(g,i,"gpu.attachment",AIOS_FACT_UNAVAILABLE,"",AIOS_SCOPE_HARDWARE,"no source that was asked says whether it is a part of the processor's package or a board");
        aios_graph_missing(g,i,"memory.own_bytes",AIOS_FACT_UNAVAILABLE,"",AIOS_SCOPE_HARDWARE,"no source that was asked says how much memory it has");
        aios_graph_missing(g,i,"compute.capable",AIOS_FACT_UNAVAILABLE,"",AIOS_SCOPE_BOOT,"no interface that was asked says so");
        if(aios_graph_known(g,up,"pci.virtual_function"))aios_graph_number(g,i,"gpu.virtual_function",1,"","physfn",AIOS_SCOPE_BOOT);
        /* A graphics processor inside the processor's package that has memory "of its own" has
           a part of the machine's. */
        const graph_fact *a=aios_graph_known(g,i,"gpu.attachment"),*own=aios_graph_known(g,i,"memory.own_bytes");
        if(own && !strcmp(own->source,"mem_info_vram_total")) {
            const int shared=a && !strcmp(a->text,"integrated");
            const uint32_t r=aios_graph_node(g,AIOS_UNIT_MEMORY_REGION,i,"device0",shared?"set aside from the memory of the machine":"memory of the device");
            aios_graph_address(g,r,AIOS_ADDRESS_SUBDEVICE,"amdgpu","a place for buffers, not for work");
            aios_graph_number(g,r,"memory.bytes",own->value,"bytes","mem_info_vram_total",AIOS_SCOPE_HARDWARE);
            if(shared)aios_graph_relate(g,AIOS_RELATION_BACKED,r,0,0);
        }
    }
    aios_graph_derived(g,0,"graphics.gpus",gpus,"graphics processors","PCI class, class/drm",AIOS_SCOPE_BOOT,"devices, not their entries; virtual functions count");
}
