/* A snapshot as text: the interchange format, and a summary for people. */
#include "inventory.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Counts and hashes everything, and keeps what fits. */
typedef struct {char *out;size_t room,n;uint64_t hash;} writer;
static void bytes(writer *w,const char *t,size_t n) {
    for(size_t i=0;i<n;i++,w->n++) {
        w->hash=(w->hash^(unsigned char)t[i])*UINT64_C(1099511628211);
        if(w->n+1<w->room)w->out[w->n]=t[i];
    }
}
static void put(writer *w,const char *t){bytes(w,t,strlen(t));}
static void number(writer *w,uint64_t v){char t[24];(void)snprintf(t,sizeof(t),"%" PRIu64,v);put(w,t);}
/* The store holds printable ASCII only. */
static void quoted(writer *w,const char *t) {
    put(w,"\"");
    for(;*t;t++){if(*t=='"' || *t=='\\')put(w,"\\");bytes(w,t,1);}
    put(w,"\"");
}
static void member(writer *w,const char *key,const char *value){if(value[0]){put(w,",\"");put(w,key);put(w,"\":");quoted(w,value);}}
static const char *const states[AIOS_FACT_STATES]={"reported","derived","unavailable","denied","unsupported","contradictory","truncated"};
static const char *const scopes[AIOS_SCOPES]={"hardware","boot","process","moment"};
static const char *const ways[]={"unknown","inventory","affinity","device","engine","subdevice"};

static void body(const aios_inventory *g,writer *w,uint32_t flags) {
    static const char *const cuts[]={"processors","pci","graphics","time"};int first=1;
    put(w,"\"truncated\":[");
    for(uint32_t i=0;i<4;i++)if(g->info.truncated>>i&1){if(!first)put(w,",");quoted(w,cuts[i]);first=0;}
    put(w,"],\"nodes\":[");
    for(uint32_t i=0;i<g->info.nodes;i++) {
        const graph_node *x=&g->node[i];
        put(w,i?",\n{\"id\":":"\n{\"id\":");number(w,i);
        member(w,"kind",aios_unit_name(x->kind));
        if(x->parent!=NONE){put(w,",\"in\":");number(w,x->parent);}
        member(w,"key",x->key);member(w,"label",x->label);
        put(w,",\"address\":{\"as\":");quoted(w,ways[x->address]);member(w,"by",x->by);member(w,"not",x->restriction);
        put(w,"},\"facts\":{");first=1;
        for(uint32_t k=x->fact;k!=NONE;k=g->fact[k].next) {
            const graph_fact *f=&g->fact[k];
            if((flags&AIOS_INVENTORY_STABLE) && f->scope==AIOS_SCOPE_MOMENT)continue;
            if(!first)put(w,",");
            first=0;
            quoted(w,f->name);put(w,":{\"state\":");quoted(w,states[f->state]);
            if(f->state<=AIOS_FACT_DERIVED){put(w,",\"value\":");if(f->text)quoted(w,f->text);else number(w,f->value);}
            member(w,"unit",f->unit);member(w,"source",f->source);member(w,"scope",scopes[f->scope]);member(w,"reason",f->reason);
            put(w,"}");
        }
        put(w,"}}");
    }
    put(w,"],\n\"relations\":[");
    for(uint32_t i=0;i<g->info.relations;i++) {
        const aios_relation *r=&g->relation[i];
        put(w,i?",\n{\"kind\":":"\n{\"kind\":");quoted(w,aios_relation_name(r->kind));
        put(w,",\"from\":");number(w,r->from);put(w,",\"to\":");number(w,r->to);
        if(r->value){put(w,",\"value\":");number(w,r->value);}
        put(w,"}");
    }
    put(w,"]");
}
static int done(writer *w,char *buffer,size_t capacity,size_t *length) {
    *length=w->n;
    if(capacity && buffer)buffer[w->n<capacity?w->n:capacity-1]=0;
    return w->n>AIOS_INVENTORY_JSON_MAX?AIOS_OVERFLOW:w->n<capacity?AIOS_OK:AIOS_NOMEM;
}
int aios_graph_close(aios_inventory *g) {
    writer w={.hash=UINT64_C(14695981039346656037)};
    body(g,&w,0);
    const size_t all=w.n;
    w=(writer){.hash=UINT64_C(14695981039346656037)};
    body(g,&w,AIOS_INVENTORY_STABLE);
    g->info.fingerprint=w.hash;
    return all+256>AIOS_INVENTORY_JSON_MAX?-1:0;
}
int aios_inventory_json(const aios_inventory *g,uint32_t flags,char *buffer,size_t capacity,size_t *length) {
    if(length)*length=0;
    if(!g || !length || (capacity && !buffer) || flags>AIOS_INVENTORY_STABLE)return AIOS_INVALID;
    writer w={.out=buffer,.room=capacity};char print[24];
    put(&w,"{\"schema\":\"aios-inventory\",\"version\":");number(&w,AIOS_INVENTORY_VERSION);
    (void)snprintf(print,sizeof(print),"%016" PRIx64,g->info.fingerprint);
    member(&w,"fingerprint",print);
    put(&w,g->info.recorded?",\"recorded\":true":",\"recorded\":false");
    put(&w,g->info.changing?",\"changing\":true,":",\"changing\":false,");
    body(g,&w,flags);
    put(&w,"}\n");
    return done(&w,buffer,capacity,length);
}

/* --- for people ------------------------------------------------------------------------ */
static void say(writer *w,const char *format,...) {
    char t[1024];va_list v;
    va_start(v,format);(void)vsnprintf(t,sizeof(t),format,v);va_end(v);
    put(w,t);
}
static void size_text(uint64_t b,char *out,size_t n) {
    static const char *const unit[]={"B","KiB","MiB","GiB","TiB"};int i=0;double v=(double)b;
    while(v>=1024 && i<4){v/=1024;i++;}
    (void)snprintf(out,n,v>=100 || v-(double)(uint64_t)v<0.05?"%.0f %s":"%.1f %s",v,unit[i]);
}
/* The value of a fact, or why there is none. */
static void value(const aios_inventory *g,uint32_t id,const char *name,char *out,size_t n) {
    aios_fact f;
    if(aios_inventory_get(g,id,name,&f)!=AIOS_OK)(void)snprintf(out,n,"not looked at");
    else if(f.state>AIOS_FACT_DERIVED)(void)snprintf(out,n,"%s (%s)",f.state==AIOS_FACT_UNAVAILABLE?"unknown":states[f.state],f.reason);
    else if(f.text)(void)snprintf(out,n,"%s",f.text);
    else if(!strcmp(f.unit,"bytes"))size_text(f.value,out,n);
    else (void)snprintf(out,n,"%" PRIu64,f.value);
}
static uint32_t kinds_of(const aios_inventory *g,uint32_t kind){uint32_t n=0;for(uint32_t i=0;i<g->info.nodes;i++)n+=g->node[i].kind==kind;return n;}
static uint32_t inside(const aios_inventory *g,uint32_t id,uint32_t kind){uint32_t n;return aios_inventory_inside(g,id,kind,NULL,0,&n)==AIOS_OK?n:0;}
static void line(writer *w,const aios_inventory *g,uint32_t id,const char *label,const char *name) {
    char t[512];value(g,id,name,t,sizeof(t));say(w,"  %-28s %s\n",label,t);
}
static void device(writer *w,const aios_inventory *g,uint32_t u) {
    char a[512],b[512],c[512];const uint32_t up=g->node[u].parent;
    value(g,up,"pci.vendor",a,sizeof(a));
    const graph_fact *v=aios_graph_known(g,up,"pci.vendor"),*d=aios_graph_known(g,up,"pci.device");
    say(w,"\n%s %s",g->node[u].kind==AIOS_UNIT_GPU?"Graphics processor":"Accelerator",g->node[u].key);
    if(v && d)say(w,"  (vendor %04" PRIx64 ", device %04" PRIx64 ")",v->value,d->value);
    put(w,"\n");
    line(w,g,u,"Driver","gpu.driver");
    value(g,u,"gpu.nature",a,sizeof(a));value(g,u,"gpu.attachment",b,sizeof(b));
    say(w,"  %-28s %s, %s\n","Kind",a,b);
    say(w,"  %-28s ","Attached");
    if(g->node[up].kind==AIOS_UNIT_PCI_FUNCTION) {
        for(uint32_t p=g->node[up].parent;p!=NONE && p;p=g->node[p].parent)say(w,"%s%s",p==g->node[up].parent?"below ":", below ",g->node[p].key);
        value(g,up,"pci.link_width",a,sizeof(a));value(g,up,"pci.link_width_maximum",b,sizeof(b));value(g,up,"pci.link_speed_maximum",c,sizeof(c));
        if(aios_graph_known(g,up,"pci.link_width_maximum"))say(w,"; link of %s lanes, at most %s, at most %s MT/s",a,b,c);
        put(w,"\n");
    } else say(w,"%s\n",g->node[up].kind==AIOS_UNIT_PLATFORM_DEVICE?"on no bus that can be enumerated":"unknown");
    line(w,g,u,"Memory of its own","memory.own_bytes");
    for(uint32_t i=g->node[u].child;i!=NONE;i=g->node[i].next)
        if(g->node[i].kind==AIOS_UNIT_MEMORY_REGION) {
            uint32_t shared=0;(void)aios_inventory_relations(g,i,AIOS_RELATION_BACKED,NULL,0,&shared);
            value(g,i,"memory.bytes",a,sizeof(a));say(w,"  %-28s %s: %s%s\n","Memory it can use",g->node[i].key,a,shared?", the machine's; not to be added to it":"");
        }
    line(w,g,u,"Engines","engine.count");
    const uint32_t eus=inside(g,u,AIOS_UNIT_EU),subs=inside(g,u,AIOS_UNIT_SUBSLICE),slices=inside(g,u,AIOS_UNIT_SLICE);
    if(slices || subs) {
        say(w,"  %-28s %u slices, %u %s, %u execution units listed one by one\n","Units inside",slices,subs,aios_graph_known(g,u,"dss.count")?"dual subslices":"subslices",eus);
        line(w,g,u,"Execution units","eu.count");
        for(uint32_t i=0;i<g->info.nodes;i++) {
            if(g->node[i].kind!=AIOS_UNIT_SUBSLICE || !aios_graph_known(g,i,"eu.count"))continue;
            uint32_t p=g->node[i].parent;
            while(p!=NONE && p>u)p=g->node[p].parent;
            if(p!=u)continue;
            value(g,i,"eu.count",a,sizeof(a));value(g,i,"eu.maximum",b,sizeof(b));value(g,i,"eu.disabled",c,sizeof(c));
            say(w,"    %-26s %s of %s%s%s\n",g->node[i].key,a,b,c[0]?"; without ":"",c);
        }
    }
    for(uint32_t i=u+1;i<g->info.nodes;i++) {
        uint32_t p=g->node[i].parent;
        if(g->node[i].kind!=AIOS_UNIT_AGGREGATE)continue;
        while(p!=NONE && p>u)p=g->node[p].parent;
        if(p==u){value(g,i,"count",a,sizeof(a));say(w,"  %-28s %s (a number; they are not listed)\n",g->node[i].key,a);}
    }
    if(!slices && !subs && !aios_graph_known(g,u,"units"))line(w,g,u,"Units inside",aios_inventory_get(g,u,"units",&(aios_fact){0})==AIOS_OK?"units":"eu.count");
    if(eus || subs)line(w,g,u,"Hardware threads of a unit","eu.threads");
    const uint32_t caches=inside(g,u,AIOS_UNIT_CACHE);
    if(caches)say(w,"  %-28s %u\n","Caches listed",caches);
    else if(aios_inventory_get(g,u,"cache.levels",&(aios_fact){0})==AIOS_OK)line(w,g,u,"Caches","cache.levels");
    say(w,"  %-28s %s; %s\n","Work can be given to",g->node[u].address==AIOS_ADDRESS_DEVICE?(inside(g,u,AIOS_UNIT_ENGINE)?"the device, or one of its engines":"the device as a whole"):"nothing here",
        g->node[u].restriction[0]?g->node[u].restriction:"");
    for(uint32_t i=g->node[u].child;i!=NONE;i=g->node[i].next) {
        if(g->node[i].kind==AIOS_UNIT_ENDPOINT){value(g,i,"endpoint.access",a,sizeof(a));say(w,"  %-28s %s, %s node: %s\n","Offered as",g->node[i].key,g->node[i].label,a);}
        if(g->node[i].kind==AIOS_UNIT_CONNECTOR) {
            const graph_fact *on=aios_graph_known(g,i,"connector.active"),*there=aios_graph_known(g,i,"connector.connected");
            say(w,"  %-28s %s: %s, %s\n","Connector",g->node[i].key,!there?"not known whether connected":there->value?"connected":"nothing connected",!on?"not known whether in use":on->value?"in use":"not in use");
        }
    }
}
int aios_inventory_summary(const aios_inventory *g,char *buffer,size_t capacity,size_t *length) {
    if(length)*length=0;
    if(!g || !length || (capacity && !buffer))return AIOS_INVALID;
    writer out={.out=buffer,.room=capacity},*w=&out;char a[512],b[512];
    say(w,"Machine%s\n",g->info.recorded?" (from a recording)":"");
    value(g,0,"os.name",a,sizeof(a));value(g,0,"machine.architecture",b,sizeof(b));say(w,"  %-28s %s on %s\n","System",a,b);
    const graph_fact *virtual=aios_graph_known(g,0,"machine.virtual");
    say(w,"  %-28s %s\n","Virtual machine",!virtual?"unknown":virtual->value?"yes: what follows is what the hypervisor shows":"no sign of one");
    line(w,g,0,"Processor","cpu.model");line(w,g,0,"Memory","memory.bytes");
    if(g->info.truncated)put(w,"  INCOMPLETE: a limit of the scan was reached; what is missing is not known to be absent\n");
    if(g->info.changing)put(w,"  Devices came or went while this was read\n");
    put(w,"\nProcessors\n");
    line(w,g,0,"Packages","cpu.packages");line(w,g,0,"Cores","cpu.cores");
    line(w,g,0,"Logical, at most","cpu.maximum");line(w,g,0,"Logical, online","cpu.online");line(w,g,0,"Logical, for this process","cpu.allowed");
    const graph_fact *quota=aios_graph_known(g,0,"cpu.quota");
    if(quota)say(w,"  %-28s %.3g processors' worth, which is no number of processors\n","Time, at most",(double)quota->value/1000);
    else line(w,g,0,"Time, at most","cpu.quota");
    for(uint32_t i=0;i<g->info.nodes;i++)if(g->node[i].kind==AIOS_UNIT_CORE_CLASS){value(g,i,"class.processors",a,sizeof(a));say(w,"  %-28s %s: %s logical processors\n","Kind of core",g->node[i].key,a);}
    uint32_t shown=0,caches=0;
    for(uint32_t i=0;i<g->info.nodes;i++) {
        if(g->node[i].kind!=AIOS_UNIT_CACHE || !aios_graph_known(g,i,"cache.type"))continue;
        caches++;
        if(shown==16)continue;
        shown++;value(g,i,"cache.bytes",a,sizeof(a));value(g,i,"cache.shared_by",b,sizeof(b));
        say(w,"  %-28s %s, for %s\n",g->node[i].key,a,b);
    }
    if(caches>shown)say(w,"  %-28s %u more\n","Caches",caches-shown);
    if(!caches)line(w,g,0,"Caches","cache.levels");
    for(uint32_t i=0;i<g->info.nodes;i++)if(g->node[i].kind==AIOS_UNIT_MEMORY_NODE) {
        value(g,i,"memory.bytes",a,sizeof(a));value(g,i,"memory.processors",b,sizeof(b));say(w,"  Memory %-21s %s, %s logical processors\n",g->node[i].key,a,b);
    }
    uint32_t bridges=0;
    for(uint32_t i=0;i<g->info.nodes;i++){const graph_fact *c=aios_graph_known(g,i,"pci.class");bridges+=c && c->value>>8==0x0604;}
    put(w,"\nPCI\n");line(w,g,0,"Functions","pci.functions");
    say(w,"  %-28s %u\n  %-28s %u\n","of these bridges",bridges,"below roots",kinds_of(g,AIOS_UNIT_PCI_ROOT));
    const uint32_t gpus=kinds_of(g,AIOS_UNIT_GPU),others=kinds_of(g,AIOS_UNIT_ACCELERATOR);
    for(uint32_t i=0;i<g->info.nodes;i++)if(g->node[i].kind==AIOS_UNIT_GPU || g->node[i].kind==AIOS_UNIT_ACCELERATOR)device(w,g,i);
    if(!gpus && !others)say(w,"\nNo graphics processor and no accelerator is visible%s\n",g->info.truncated?", as far as this was read":"");
    aios_graphics_choice c;aios_graphics_candidate list[64];uint32_t n;
    if(aios_graphics_assess(g,&c,list,64,&n)!=AIOS_OK)n=0;
    if(gpus || others) {
        static const char *const role[AIOS_GRAPHICS_ROLES]={"Drives a display now","Could drive one","Could draw","Could compute"};
        static const char *const verdict[]={"unknown","no","provisionally","working"};
        put(w,"\nWhich for what (reliability is untested for all of them)\n");
        for(uint32_t r=0;r<AIOS_GRAPHICS_ROLES;r++) {
            say(w,"  %-28s %s",role[r],c.choice[r]!=NONE?g->node[c.choice[r]].key:"undecided");
            if(c.ties[r])say(w,": %u that nothing distinguishes",c.ties[r]);
            put(w,"\n");
            for(uint32_t i=0;i<n && i<64;i++)if(list[i].role==r)
                say(w,"    %s%s%s: %s, %s%s\n",g->node[list[i].device].key,list[i].display!=NONE?" ":"",list[i].display!=NONE?g->node[list[i].display].key:"",
                    verdict[list[i].verdict],list[i].reason,list[i].software?"; the processor does the work":"");
        }
        if(!c.complete)put(w,"  Something that could change this could not be read; the way that works now should be kept\n");
    }
    char x[32],y[32];
    size_text(g->info.bytes,x,sizeof(x));size_text(g->info.peak_bytes,y,sizeof(y));
    say(w,"\nThis snapshot: %u nodes, %u relations, %u facts, %s (%s while it was read), %u files, %.1f ms, fingerprint %016" PRIx64 "\n",
        g->info.nodes,g->info.relations,g->info.facts,x,y,g->info.files,(double)g->info.elapsed_ns/1e6,g->info.fingerprint);
    return done(w,buffer,capacity,length);
}
