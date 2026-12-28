/* aios-topology: what a computer is made of, in one short receipt on standard output, to
 * send back from hardware that nobody here has.
 *
 * It takes the inventory twice and holds it against what the system says by other ways. It
 * starts no work on a device, writes no file, keeps nothing, needs no rights and ends by
 * itself. The receipt has models, counts and relations; no serial number, no network name or
 * address, no user, no bus address and no fingerprint of the machine.
 *
 * Every line is KEY=VALUE. A number that is not known has the reason in its place. */
#include "aios/inventory.h"
#include "aios/version.h"
#include "topology_observe.h"
#include <inttypes.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {MANY=8192,LINE=400,ROOM=48<<10,SECONDS=40};
static char page[ROOM];static size_t used;static int cut;      /* the whole receipt, or nothing */
static char gathered[LINE*2];
static unsigned agrees,differs,skipped;

static void say(const char *key,const char *format,...) __attribute__((format(printf,2,3)));
static void say(const char *key,const char *format,...) {
    char v[LINE];va_list a;
    va_start(a,format);const int n=vsnprintf(v,sizeof(v),format,a);va_end(a);
    if(n<0)return;
    if((size_t)n>=sizeof(v))memcpy(v+sizeof(v)-5," ...",5);
    for(char *p=v;*p;p++)if(*p<' ' || *p>'~')*p='?';
    const size_t need=strlen(key)+strlen(v)+2;
    if(used+need>=sizeof(page)){cut=1;return;}
    used+=(size_t)snprintf(page+used,sizeof(page)-used,"%s=%s\n",key,v);
}
/* Into one value, piece by piece. */
static void more(const char *format,...) __attribute__((format(printf,1,2)));
static void more(const char *format,...) {
    const size_t n=strlen(gathered);va_list a;
    if(n && n+2<sizeof(gathered))(void)strcpy(gathered+n,", ");
    va_start(a,format);(void)vsnprintf(gathered+strlen(gathered),sizeof(gathered)-strlen(gathered),format,a);va_end(a);
}
static void told(const char *key){say(key,"%s",gathered[0]?gathered:"none");gathered[0]=0;}

/* --- the graph -------------------------------------------------------------------------- */
static const aios_inventory *g;
static uint32_t ids[AIOS_UNIT_KINDS][MANY];
static uint32_t count[AIOS_UNIT_KINDS];
static int known(uint32_t id,const char *name,aios_fact *f){return aios_inventory_get(g,id,name,f)==AIOS_OK && f->state<=AIOS_FACT_DERIVED;}
static uint64_t number(uint32_t id,const char *name,uint64_t otherwise){aios_fact f;return known(id,name,&f) && !f.text?f.value:otherwise;}
/* The value as text, or in what way it is not known. A line may have eight of them. */
static const char *value(uint32_t id,const char *name) {
    static const char *const states[]={"","","unavailable","denied","unsupported","contradictory","truncated"};
    static char b[8][96];static unsigned turn;
    char *t=b[turn++%8];aios_fact f;
    if(aios_inventory_get(g,id,name,&f)!=AIOS_OK)(void)strcpy(t,"unknown");
    else if(f.state>AIOS_FACT_DERIVED)(void)snprintf(t,sizeof(b[0]),"unknown(%s)",f.state<AIOS_FACT_STATES?states[f.state]:"?");
    else if(f.text)(void)snprintf(t,sizeof(b[0]),"%.95s",f.text);
    else (void)snprintf(t,sizeof(b[0]),"%" PRIu64,f.value);
    return t;
}
static uint32_t inside(uint32_t id,uint32_t kind,uint32_t *out,uint32_t max){uint32_t n=0;return aios_inventory_inside(g,id,kind,out,max,&n)==AIOS_OK?n:0;}
static int is_text(uint32_t id,const char *name,const char *t){aios_fact f;return known(id,name,&f) && f.text && !strcmp(f.text,t);}

static uint32_t device_of(uint32_t gpu) {      /* the PCI function that a GPU is, or NONE */
    for(aios_unit u;aios_inventory_unit(g,gpu,&u)==AIOS_OK && u.parent!=AIOS_INVENTORY_NONE;gpu=u.parent)if(u.kind==AIOS_UNIT_PCI_FUNCTION)return gpu;
    return AIOS_INVENTORY_NONE;
}
static void compare(const char *what,const char *missing,uint64_t graph,int has,uint64_t other) {
    char key[64];(void)snprintf(key,sizeof(key),"COMPARE_%s",what);
    if(missing || !has){skipped++;say(key,"NOT_COMPARED (%s)",missing?missing:"the graph has no number");return;}
    if(graph==other){agrees++;say(key,"AGREES (%" PRIu64 ")",graph);}
    else {differs++;say(key,"DIFFERS (graph %" PRIu64 ", system %" PRIu64 ")",graph,other);}
}
static void compare_fact(const char *what,seen_number s,const char *fact){aios_fact f;const int has=known(0,fact,&f) && !f.text;compare(what,s.missing,has?f.value:0,has,s.value);}

static void processors(const observed *o) {
    say("CPU","%s, %s",value(0,"cpu.model"),value(0,"machine.architecture"));
    say("CPU_COUNTS","packages %s, dies %u, cores %s, logical %s, for this process %s",value(0,"cpu.packages"),count[AIOS_UNIT_DIE],value(0,"cpu.cores"),value(0,"cpu.online"),value(0,"cpu.allowed"));
    for(uint32_t i=0;i<count[AIOS_UNIT_CORE_CLASS];i++){aios_unit u;(void)aios_inventory_unit(g,ids[AIOS_UNIT_CORE_CLASS][i],&u);more("%s: %s logical",u.key,value(u.id,"class.processors"));}
    told("CORE_CLASSES");
    /* The same cache many times is one entry. */
    static struct {char what[96];uint32_t times;} c[64];uint32_t n=0;
    for(uint32_t i=0;i<count[AIOS_UNIT_CACHE];i++) {
        const uint32_t id=ids[AIOS_UNIT_CACHE][i];char t[96];uint32_t k=0;
        (void)snprintf(t,sizeof(t),"L%.4s %.12s %" PRIu64 " KiB for %.8s",value(id,"cache.level"),value(id,"cache.type"),number(id,"cache.bytes",0)/1024,value(id,"cache.sharing"));
        while(k<n && strcmp(c[k].what,t))k++;
        if(k==n){if(n==64)break;(void)strcpy(c[n].what,t);c[n++].times=0;}
        c[k].times++;
    }
    for(uint32_t k=0;k<n;k++)more("%ux %s",c[k].times,c[k].what);
    told("CACHES");
    say("MEMORY","%s bytes, %u memory nodes",value(0,"memory.bytes"),count[AIOS_UNIT_MEMORY_NODE]);
    compare_fact("PROCESSORS",o->processors,"cpu.online");
    compare_fact("PACKAGES",o->packages,"cpu.packages");
    compare_fact("CORES",o->cores,"cpu.cores");
    compare_fact("ALLOWED",o->allowed,"cpu.allowed");
    uint64_t found=0;
    for(uint32_t k=0;k<o->caches;k++) {
        int hit=0;
        for(uint32_t i=0;i<count[AIOS_UNIT_CACHE] && !hit;i++) {
            const uint32_t id=ids[AIOS_UNIT_CACHE][i];
            hit=number(id,"cache.level",0)==o->cache[k].level && number(id,"cache.bytes",0)==o->cache[k].bytes &&
                is_text(id,"cache.type",o->cache[k].type=='d'?"data":o->cache[k].type=='i'?"instruction":"unified");
        }
        found+=(uint64_t)hit;
        if(!hit)more("L%u %c %" PRIu64 " KiB",o->cache[k].level,o->cache[k].type,o->cache[k].bytes/1024);
    }
    if(gathered[0])told("CACHES_ONLY_IN_CPUID");
    compare("CACHES_OF_ONE_PROCESSOR",o->no_caches,found,count[AIOS_UNIT_CACHE]!=0,o->caches);
}

static void bus(const observed *o) {
    uint32_t bridges=0,unbound=0,hidden=0,deepest=0,more_than_one=0;
    const uint32_t n=count[AIOS_UNIT_PCI_FUNCTION];
    for(uint32_t i=0;i<n;i++) {
        const uint32_t id=ids[AIOS_UNIT_PCI_FUNCTION][i];aios_fact f;aios_unit u;uint32_t deep=0,functions=0;
        const int bridge=number(id,"pci.class",0)>>16==6;
        bridges+=(uint32_t)bridge;
        if(!bridge && aios_inventory_get(g,id,"pci.driver",&f)==AIOS_OK){unbound+=f.state==AIOS_FACT_UNAVAILABLE;hidden+=f.state==AIOS_FACT_DENIED;}
        for(uint32_t at=id;aios_inventory_unit(g,at,&u)==AIOS_OK && u.parent!=AIOS_INVENTORY_NONE;at=u.parent)deep+=u.kind==AIOS_UNIT_PCI_FUNCTION;
        if(deep>deepest)deepest=deep;
        aios_relation r[64];
        if(aios_inventory_relations(g,id,AIOS_RELATION_FUNCTION,r,64,&functions)==AIOS_OK && functions && r[0].to==id)more_than_one++;
    }
    say("PCI","%u functions below %u roots, %u bridges, %u levels, %u devices with several functions",n,count[AIOS_UNIT_PCI_ROOT],bridges,deepest,more_than_one);
    say("PCI_WITHOUT_DRIVER","%u besides bridges%s",unbound,hidden?", and for some it could not be read":"");
    /* Place, vendor and device of each against the other list; without the domain, which that does not have. */
    static uint8_t taken[SEEN_PCI];uint64_t same=0,drivers=0,named=0;
    memset(taken,0,sizeof(taken));
    for(uint32_t i=0;i<n && !o->no_pci;i++) {
        aios_unit u;unsigned domain,b,d,f;aios_fact driver;
        (void)aios_inventory_unit(g,ids[AIOS_UNIT_PCI_FUNCTION][i],&u);
        if(sscanf(u.key,"%x:%x:%x.%x",&domain,&b,&d,&f)!=4)continue;
        for(uint32_t k=0;k<o->pcis;k++) {
            if(taken[k] || o->pci[k].place!=(b<<8|d<<3|f) || o->pci[k].vendor!=number(u.id,"pci.vendor",UINT64_MAX) || o->pci[k].device!=number(u.id,"pci.device",UINT64_MAX))continue;
            taken[k]=1;same++;
            const int bound=known(u.id,"pci.driver",&driver) && driver.text;
            named++;drivers+=(bound && !strncmp(driver.text,o->pci[k].driver,sizeof(o->pci[k].driver)-1)) || (!bound && !o->pci[k].driver[0]);
            break;
        }
    }
    /* Without sysfs, as in some containers, an empty bus is no bus that was read. */
    aios_fact read;const int has=known(0,"pci.functions",&read);
    compare("PCI_FUNCTIONS",o->no_pci,n,has,o->pcis);
    compare("PCI_IDENTITIES",o->no_pci,same,has,o->pcis);
    compare("PCI_DRIVERS",o->no_pci,drivers,has,named);
}

static void mask_groups(const char *key,uint32_t gpu,uint32_t kind,const char *on,const char *most) {
    static uint32_t of[MANY];static struct {char what[128];uint32_t times;} c[32];uint32_t n=0,left=0;
    const uint32_t have=inside(gpu,kind,of,MANY);
    if(!have){say(key,"not exposed");return;}
    for(uint32_t i=0;i<have && i<MANY;i++) {
        char t[128];uint32_t k=0;
        (void)snprintf(t,sizeof(t),"%.80s of %.20s",value(of[i],on),value(of[i],most));
        while(k<n && strcmp(c[k].what,t))k++;
        if(k==n){if(n==32){left++;continue;}(void)strcpy(c[n].what,t);c[n++].times=0;}
        c[k].times++;
    }
    for(uint32_t k=0;k<n;k++)more("%ux {%s}",c[k].times,c[k].what);
    if(left)more("%u others",left);
    told(key);
}
static void hidden(const char *key,uint32_t id) {
    aios_unit u;
    if(aios_inventory_unit(g,id,&u)!=AIOS_OK)return;
    for(uint32_t i=0;i<u.facts;i++){aios_fact f;if(aios_inventory_fact(g,id,i,&f)==AIOS_OK && f.state>AIOS_FACT_DERIVED)more("%s %s",f.name,value(id,f.name)+7);}
    told(key);
}
static void one_gpu(const char *name,uint32_t id) {
    char key[64];static uint32_t some[MANY];
#define KEY(s) ((void)snprintf(key,sizeof(key),"%s_%s",name,s),key)
    const uint32_t pci=device_of(id);
    uint32_t bridges=0;aios_unit u;
    if(pci!=AIOS_INVENTORY_NONE) {
        (void)aios_inventory_unit(g,pci,&u);
        for(uint32_t at=u.parent;aios_inventory_unit(g,at,&u)==AIOS_OK && u.parent!=AIOS_INVENTORY_NONE;at=u.parent)bridges+=u.kind==AIOS_UNIT_PCI_FUNCTION;
        say(name,"%04x:%04x, driver %s, %s, %s, behind %u bridges, firmware's display %s",(unsigned)number(pci,"pci.vendor",0),(unsigned)number(pci,"pci.device",0),
            value(id,"gpu.driver"),value(id,"gpu.nature"),value(id,"gpu.attachment"),bridges,value(pci,"pci.boot_vga"));
    } else say(name,"not on PCI, driver %s, %s, %s",value(id,"gpu.driver"),value(id,"gpu.nature"),value(id,"gpu.attachment"));
    uint32_t n=inside(id,AIOS_UNIT_ENDPOINT,some,MANY);
    for(uint32_t i=0;i<n;i++)if(aios_inventory_unit(g,some[i],&u)==AIOS_OK)more("%s %s",u.label[0]?u.label:"entry",value(u.id,"endpoint.access"));
    told(KEY("ENTRIES"));
    n=inside(id,AIOS_UNIT_ENGINE,some,MANY);
    if(!n)say(KEY("ENGINES"),"not exposed (engine.count %s)",value(id,"engine.count"));
    else {
        for(uint32_t i=0;i<n;i++) {
            char what[96];uint32_t same=0,before=0;
            (void)aios_inventory_unit(g,some[i],&u);(void)snprintf(what,sizeof(what),"%s",u.label[0]?u.label:value(some[i],"engine.class"));
            for(uint32_t k=0;k<n;k++){(void)aios_inventory_unit(g,some[k],&u);if(!strcmp(u.label[0]?u.label:value(some[k],"engine.class"),what)){same++;before+=k<i;}}
            if(!before)more("%u %s",same,what);
        }
        told(KEY("ENGINES"));
    }
    say(KEY("UNIT_COUNTS"),"slices %s, subslices %s, dual subslices %s, units %s, threads of a unit %s",value(id,"slice.count"),value(id,"subslice.count"),value(id,"dss.count"),value(id,"eu.count"),value(id,"eu.threads"));
    say(KEY("SLICE_MASK"),"%s of %s",value(id,"slice.enabled"),value(id,"slice.maximum"));
    mask_groups(KEY("SUBSLICE_MASKS"),id,AIOS_UNIT_SLICE,"subslice.enabled","subslice.maximum");
    mask_groups(KEY("UNIT_MASKS"),id,AIOS_UNIT_SUBSLICE,"eu.enabled","eu.maximum");
    n=inside(id,AIOS_UNIT_CONNECTOR,some,MANY);
    uint32_t on=0,active=0;
    for(uint32_t i=0;i<n;i++){on+=number(some[i],"connector.connected",0)==1;active+=number(some[i],"connector.active",0)==1;}
    if(n)say(KEY("CONNECTORS"),"%u, with a display %u, showing a picture %u",n,on,active);
    else say(KEY("CONNECTORS"),"not listed one by one; connected %s, active %s",value(id,"display.connected"),value(id,"display.active"));
    hidden(KEY("HIDDEN"),id);
#undef KEY
}
static const char *name_of(uint32_t id) {
    static char b[4][24];static unsigned turn;
    char *t=b[turn++%4];(void)strcpy(t,"none");
    for(uint32_t kind=AIOS_UNIT_GPU;kind<=AIOS_UNIT_ACCELERATOR;kind++)for(uint32_t i=0;i<count[kind];i++)
        if(ids[kind][i]==id)(void)snprintf(t,sizeof(b[0]),"%s%u",kind==AIOS_UNIT_GPU?"GPU":"ACCELERATOR",i);
    return t;
}
static int graphics(const observed *o) {
    say("GRAPHICS","%u graphics devices, %u accelerators",count[AIOS_UNIT_GPU],count[AIOS_UNIT_ACCELERATOR]);
    for(uint32_t kind=AIOS_UNIT_GPU;kind<=AIOS_UNIT_ACCELERATOR;kind++)for(uint32_t i=0;i<count[kind];i++)one_gpu(name_of(ids[kind][i]),ids[kind][i]);
    static aios_graphics_candidate c[256];aios_graphics_choice pick;uint32_t n=0;
    static const char *const words[]={"unknown","excluded","eligible","working"},*const roles[]={"DISPLAY_CONTINUITY","DISPLAY_ELIGIBLE","RENDER_ELIGIBLE","COMPUTE_ELIGIBLE"};
    if(aios_graphics_assess(g,&pick,c,256,&n)!=AIOS_OK)n=0,memset(&pick,0,sizeof(pick));
    /* Who shows a picture now, and apart from it who could compute. One says nothing about the other. */
    for(uint32_t r=0;r<AIOS_GRAPHICS_ROLES;r++) {
        for(uint32_t i=0;i<n && i<256;i++)if(c[i].role==r)more("%s %s%s",name_of(c[i].device),c[i].verdict<4?words[c[i].verdict]:"?",c[i].software?" (by the processor)":"");
        if(r==AIOS_GRAPHICS_CONTINUE && !gathered[0])more("no display is active, or none can be seen");
        told(roles[r]);
    }
    say("GRAPHICS_EVIDENCE","%s; how reliable a device is was not tested",pick.complete?"complete":"incomplete");
    static uint32_t entries[MANY];aios_fact drm;
    const int listed=aios_inventory_get(g,0,"graphics.drm",&drm)!=AIOS_OK || drm.state<=AIOS_FACT_DERIVED;     /* there if the list was not */
    compare("GRAPHICS_ENTRIES",o->endpoints.missing,inside(0,AIOS_UNIT_ENDPOINT,entries,MANY),listed,o->endpoints.value);
    compare("GRAPHICS_DEVICES",o->gpus.missing,count[AIOS_UNIT_GPU],1,o->gpus.value);
    uint64_t same=0,displays=0;int any=0;
    for(uint32_t k=0;k<o->gpu_models;k++)for(uint32_t i=0;i<count[AIOS_UNIT_GPU];i++) {
        const uint32_t pci=device_of(ids[AIOS_UNIT_GPU][i]);
        if(pci!=AIOS_INVENTORY_NONE && number(pci,"pci.device",UINT64_MAX)==o->gpu[k].device && (!o->gpu[k].vendor || number(pci,"pci.vendor",UINT64_MAX)==o->gpu[k].vendor)){same++;break;}
    }
    compare("GRAPHICS_MODELS",o->no_gpu_models,same,1,o->gpu_models);
    for(uint32_t i=0;i<count[AIOS_UNIT_GPU];i++){aios_fact f;if(known(ids[AIOS_UNIT_GPU][i],"display.connected",&f)){any=1;displays+=f.value;}}
    compare("DISPLAYS",o->displays.missing,displays,any,o->displays.value);
    uint32_t one=AIOS_INVENTORY_NONE,intel=0;
    for(uint32_t i=0;i<count[AIOS_UNIT_GPU];i++)if(is_text(ids[AIOS_UNIT_GPU][i],"gpu.driver","i915")){one=ids[AIOS_UNIT_GPU][i];intel++;}
    aios_fact f;const int has=intel==1 && known(one,"eu.count",&f);
    compare("EXECUTION_UNITS",o->units.missing,has?f.value:0,has,o->units.value);
    return pick.complete!=0;
}
static void levels(void) {
    static const char *const by[]={"unknown","name only","affinity","device","engine","subdevice"};
    for(uint32_t k=1;k<AIOS_UNIT_KINDS;k++) {
        uint32_t n[6]={0};
        for(uint32_t i=0;i<count[k] && i<MANY;i++){aios_unit u;if(aios_inventory_unit(g,ids[k][i],&u)==AIOS_OK && u.address<6)n[u.address]++;}
        for(uint32_t a=0;a<6;a++)if(n[a])more("%s %u %s",aios_unit_name(k),n[a],by[a]);
    }
    told("ADDRESSABLE");
    say("UNIT_DISPATCH","not claimed: a unit in a list is a name, and a grouping is only what a driver's mask says");
}

static void late(int s){static const char t[]="RESULT=INCOMPLETE (it did not end in time)\n";(void)s;(void)!write(1,t,sizeof(t)-1);_exit(1);}
static int usage(void){(void)fputs("usage: aios-topology [--root DIR]\n\n  Reads this computer, or one recorded below DIR (Linux), and prints a receipt.\n  Exit status: 0 consistent, 1 not, or incomplete, 2 wrong usage or no inventory.\n",stderr);return 2;}
int main(int argc,char **argv) {
    const char *root=NULL;
    if(argc==3 && !strcmp(argv[1],"--root"))root=argv[2];else if(argc!=1)return usage();
    (void)signal(SIGALRM,late);(void)alarm(SECONDS);
    aios_inventory_config c;memset(&c,0,sizeof(c));c.root=root;
    aios_inventory *scan[2]={NULL,NULL};aios_inventory_info info[2];
    static observed o;
    for(int i=0;i<2;i++) {
        if(aios_inventory_create(&c,&scan[i])!=AIOS_OK || aios_inventory_describe(scan[i],&info[i])!=AIOS_OK){(void)fputs("aios-topology: this machine can not be read\n",stderr);return 2;}
        if(!i){aios_fact f;g=scan[0];observe(&o,root,known(0,"machine.virtual",&f)?f.value!=0:-1);}
    }
    g=scan[1];
    int large=0;
    for(uint32_t k=0;k<AIOS_UNIT_KINDS;k++){(void)aios_inventory_list(g,k,ids[k],MANY,&count[k]);if(count[k]>MANY){large=1;count[k]=MANY;}}
    say("RECEIPT","aios-topology 1, aios %s, inventory %u",AIOS_VERSION_STRING,info[1].version);
    say("EVIDENCE","%s",o.evidence);
    const int physical=!strcmp(o.evidence,"linux-physical") || !strcmp(o.evidence,"darwin-native");
    say("PHYSICAL_HARDWARE",physical?"yes":strstr(o.evidence,"unknown")?"unknown":"no");
    const char *release=value(0,"os.release");
    say("SYSTEM","%s %.*s",value(0,"os.name"),(int)strspn(release,"0123456789."),release);     /* the rest may be somebody's own words */
    processors(&o);bus(&o);
    const int whole=graphics(&o);
    levels();
    hidden("MACHINE_HIDDEN",0);
    say("GRAPH","%u nodes, %u relations, %u facts",info[1].nodes,info[1].relations,info[1].facts);
    const int stable=info[0].fingerprint==info[1].fingerprint && !info[0].changing && !info[1].changing,truncated=(info[0].truncated|info[1].truncated)!=0 || large;
    say("SCANS","2, %s, restarted %u times",stable?"the same":"NOT THE SAME",info[0].restarts+info[1].restarts);
    say("TRUNCATED",truncated?"yes":"no");
    say("RESOURCES","%" PRIu64 " bytes of graph at most, %u files read, %u ms",info[0].peak_bytes>info[1].peak_bytes?info[0].peak_bytes:info[1].peak_bytes,
        info[0].files+info[1].files,(unsigned)((info[0].elapsed_ns+info[1].elapsed_ns)/1000000));
    say("WRITTEN","nothing");
    say("COMPARED","%u agree, %u differ, %u not compared",agrees,differs,skipped);
    /* The processors and either the bus or the graphics devices are the least to have a second opinion of. */
    aios_fact f;
    const int bare=o.processors.missing || !known(0,"cpu.online",&f) || ((o.no_pci || !known(0,"pci.functions",&f)) && o.gpus.missing);
    const char *result=differs?"INCONSISTENT":!stable?"UNSTABLE":truncated || cut || bare?"INCOMPLETE":"CONSISTENT";
    say("RESULT","%s%s",result,whole?"":" (graphics evidence is incomplete)");
    say("QUALIFICATION","%s; PRODUCTION_QUALIFIED=false",physical?"physical inventory only, no load was run":"none, this is no physical evidence");
    (void)aios_inventory_destroy(scan[0]);(void)aios_inventory_destroy(scan[1]);
    (void)alarm(0);
    return fwrite(page,1,used,stdout)==used && fflush(stdout)==0 && !strcmp(result,"CONSISTENT")?0:1;
}
