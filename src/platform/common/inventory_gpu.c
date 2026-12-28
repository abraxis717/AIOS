/* What the i915 and xe drivers answer to their documented read-only queries, as nodes.
   Bytes in, nodes out: no header of a system, no call of one, so the same code reads
   recorded answers on every system. The layouts are those of the kernel's drm/i915_drm.h
   and drm/xe_drm.h; linux_drm.c compares them with the headers it is built with.

   The two drivers mean different things by their masks. Neither is read as the other. */
#include "inventory.h"
#include <stdio.h>
#include <string.h>

static uint32_t u16(const unsigned char *b){return (uint32_t)b[0]|(uint32_t)b[1]<<8;}
static uint32_t u32(const unsigned char *b){return u16(b)|u16(b+2)<<16;}
static uint64_t u64(const unsigned char *b){return (uint64_t)u32(b)|(uint64_t)u32(b+4)<<32;}
static int bit(const unsigned char *mask,uint32_t i){return mask[i/8]>>(i%8)&1;}
static int malformed(aios_inventory *g,uint32_t device,const char *name,const char *source,const char *reason) {
    aios_graph_missing(g,device,name,AIOS_FACT_CONTRADICTORY,source,AIOS_SCOPE_HARDWARE,reason);
    return -1;
}
enum {SETS=1024};                          /* bits of one mask that are looked at */
/* The numbers of the bits that are set, and of those that are not, as facts. */
static uint32_t masks(aios_inventory *g,uint32_t id,const char *enabled,const char *disabled,const unsigned char *mask,uint32_t bits,const char *source) {
    unsigned char on[SETS],off[SETS];char text[2048];uint32_t n=0;
    for(uint32_t i=0;i<bits;i++){on[i]=(unsigned char)bit(mask,i);off[i]=!on[i];n+=on[i];}
    if(aios_graph_set_text(on,bits,text,sizeof(text))==0)aios_graph_text(g,id,enabled,text,source,AIOS_SCOPE_HARDWARE);
    if(disabled && aios_graph_set_text(off,bits,text,sizeof(text))==0)aios_graph_text(g,id,disabled,text,source,AIOS_SCOPE_HARDWARE);
    return n;
}
static const char bits_set[]="the number of bits that are set";
static const char no_way[]="the hardware spreads work over these units; no interface sends work to one of them";

int aios_i915_topology(aios_inventory *g,uint32_t device,const unsigned char *b,size_t n) {
    static const char source[]="i915 topology query";
    if(n<16)return malformed(g,device,"eu.count",source,"the answer is shorter than its header");
    const uint32_t slices=u16(b+2),subs=u16(b+4),eus=u16(b+6),sub_at=u16(b+8),sub_step=u16(b+10),eu_at=u16(b+12),eu_step=u16(b+14);
    const unsigned char *data=b+16;const size_t left=n-16;
    if(!slices || !subs || !eus || slices>SETS || subs>SETS || eus>SETS)return malformed(g,device,"eu.count",source,"a maximum is 0 or absurd");
    if(sub_step<(subs+7)/8 || eu_step<(eus+7)/8)return malformed(g,device,"eu.count",source,"a stride is shorter than its mask");
    if((slices+7)/8>left || (size_t)sub_at+(size_t)slices*sub_step>left || (size_t)eu_at+(size_t)slices*subs*eu_step>left)
        return malformed(g,device,"eu.count",source,"a mask lies outside of the answer");
    if(sub_at<(slices+7)/8 || eu_at<sub_at+slices*sub_step)return malformed(g,device,"eu.count",source,"two masks overlap");
    uint32_t all_subs=0,all_eus=0,stray=0;
    const uint32_t on=masks(g,device,"slice.enabled","slice.disabled",data,slices,source);
    aios_graph_number(g,device,"slice.maximum",slices,"slices",source,AIOS_SCOPE_HARDWARE);
    aios_graph_derived(g,device,"slice.count",on,"slices",source,AIOS_SCOPE_HARDWARE,bits_set);
    for(uint32_t s=0;s<slices;s++) {
        const unsigned char *sub_mask=data+sub_at+(size_t)s*sub_step;
        char key[40];uint32_t slice=NONE;
        (void)snprintf(key,sizeof(key),"%u",s);
        if(bit(data,s)) {
            slice=aios_graph_node(g,AIOS_UNIT_SLICE,device,key,"slice");
            aios_graph_address(g,slice,AIOS_ADDRESS_INVENTORY,source,no_way);
            const uint32_t c=masks(g,slice,"subslice.enabled","subslice.disabled",sub_mask,subs,source);
            aios_graph_number(g,slice,"subslice.maximum",subs,"subslices",source,AIOS_SCOPE_HARDWARE);
            aios_graph_derived(g,slice,"subslice.count",c,"subslices",source,AIOS_SCOPE_HARDWARE,bits_set);
        }
        for(uint32_t u=0;u<subs;u++) {
            const unsigned char *eu_mask=data+eu_at+((size_t)s*subs+u)*eu_step;
            const int there=bit(data,s) && bit(sub_mask,u);
            if(!there) {
                stray+=bit(sub_mask,u);
                for(uint32_t e=0;e<eus;e++)stray+=bit(eu_mask,e);
                continue;
            }
            all_subs++;
            (void)snprintf(key,sizeof(key),"%u/%u",s,u);
            const uint32_t sub=aios_graph_node(g,AIOS_UNIT_SUBSLICE,slice,key,"subslice");
            aios_graph_address(g,sub,AIOS_ADDRESS_INVENTORY,source,no_way);
            const uint32_t c=masks(g,sub,"eu.enabled","eu.disabled",eu_mask,eus,source);
            aios_graph_number(g,sub,"eu.maximum",eus,"execution units",source,AIOS_SCOPE_HARDWARE);
            aios_graph_derived(g,sub,"eu.count",c,"execution units",source,AIOS_SCOPE_HARDWARE,bits_set);
            all_eus+=c;
            for(uint32_t e=0;e<eus;e++) {
                if(!bit(eu_mask,e))continue;
                (void)snprintf(key,sizeof(key),"%u/%u/%u",s,u,e);
                aios_graph_address(g,aios_graph_node(g,AIOS_UNIT_EU,sub,key,"execution unit"),AIOS_ADDRESS_INVENTORY,source,no_way);
            }
        }
    }
    aios_graph_derived(g,device,"subslice.count",all_subs,"subslices",source,AIOS_SCOPE_HARDWARE,bits_set);
    aios_graph_derived(g,device,"eu.count",all_eus,"execution units",source,AIOS_SCOPE_HARDWARE,bits_set);
    aios_graph_missing(g,device,"eu.threads",AIOS_FACT_UNAVAILABLE,source,AIOS_SCOPE_HARDWARE,"the query has no number of hardware threads per execution unit");
    aios_graph_missing(g,device,"subslice.generation",AIOS_FACT_UNAVAILABLE,source,AIOS_SCOPE_HARDWARE,
        "from generation 12 on a subslice of this driver is a dual subslice of the hardware documents, and from Xe_HP on there is always one slice; the query does not say which generation this is");
    if(stray)aios_graph_missing(g,device,"units.consistent",AIOS_FACT_CONTRADICTORY,source,AIOS_SCOPE_HARDWARE,"units are marked as there inside of a slice or subslice that is not; they are not counted");
    return 0;
}
/* Names by class, or "class9". Keys are "render0". */
static uint32_t engine(aios_inventory *g,uint32_t parent,const char *const *names,uint32_t known,uint32_t class,uint32_t instance,const char *source,const char *by) {
    char key[48];
    if(class<known)(void)snprintf(key,sizeof(key),"%s%u",names[class],instance);
    else (void)snprintf(key,sizeof(key),"class%u.%u",class,instance);
    const uint32_t id=aios_graph_node(g,AIOS_UNIT_ENGINE,parent,key,class<known?names[class]:"");
    aios_graph_address(g,id,AIOS_ADDRESS_ENGINE,by,"work goes to the engine; which units it runs on is not a choice of the program");
    aios_graph_number(g,id,"engine.class",class,"",source,AIOS_SCOPE_HARDWARE);
    aios_graph_number(g,id,"engine.instance",instance,"",source,AIOS_SCOPE_HARDWARE);
    return id;
}
int aios_i915_engines(aios_inventory *g,uint32_t device,const unsigned char *b,size_t n) {
    static const char source[]="i915 engine query";
    static const char *const names[]={"render","copy","video","video-enhance","compute"};
    enum {EACH=56};
    if(n<16 || u32(b)>(n-16)/EACH)return malformed(g,device,"engine.count",source,"more engines than the answer has room for");
    const uint32_t count=u32(b);uint32_t compute=0;
    for(uint32_t i=0;i<count;i++) {
        const unsigned char *e=b+16+(size_t)i*EACH;
        const uint32_t id=engine(g,device,names,5,u16(e),u16(e+2),source,"i915: engine class and instance in a context");
        aios_graph_number(g,id,"engine.capabilities",u64(e+16),"bits",source,AIOS_SCOPE_HARDWARE);
        if(u64(e+8)&1)aios_graph_number(g,id,"engine.logical_instance",u16(e+24),"",source,AIOS_SCOPE_HARDWARE);
        compute+=u16(e)==0 || u16(e)==4;
    }
    aios_graph_number(g,device,"engine.count",count,"engines",source,AIOS_SCOPE_HARDWARE);
    aios_graph_derived(g,device,"compute.engines",compute,"engines",source,AIOS_SCOPE_HARDWARE,"engines of the classes render and compute; whether software for them is installed is not known");
    return 0;
}
/* One region. The memory of the machine is one node, whoever uses it. */
static uint64_t region(aios_inventory *g,uint32_t device,uint32_t machine,int own,uint32_t instance,uint64_t bytes,uint64_t visible,const char *source) {
    char key[40];
    (void)snprintf(key,sizeof(key),"%s%u",own?"device":"system",instance);
    const uint32_t id=aios_graph_node(g,AIOS_UNIT_MEMORY_REGION,device,key,own?"memory of the device":"memory of the machine");
    aios_graph_address(g,id,AIOS_ADDRESS_SUBDEVICE,source,"a place for buffers, not for work");
    aios_graph_number(g,id,"memory.bytes",bytes,"bytes",source,AIOS_SCOPE_HARDWARE);
    if(own && visible)aios_graph_number(g,id,"memory.visible_bytes",visible,"bytes",source,AIOS_SCOPE_HARDWARE);
    if(!own)aios_graph_relate(g,AIOS_RELATION_BACKED,id,machine,0);
    return own?bytes:0;
}
static void attachment(aios_inventory *g,uint32_t device,uint64_t own,const char *source) {
    if(own)aios_graph_derived(g,device,"memory.own_bytes",own,"bytes",source,AIOS_SCOPE_HARDWARE,"the sum of the device's own regions; the memory of the machine is not in it");
    aios_graph_derived_text(g,device,"gpu.attachment",own?"discrete":"integrated",source,AIOS_SCOPE_HARDWARE,
        own?"the driver reports memory of the device's own":"the driver reports no memory but that of the machine");
}
int aios_i915_memory(aios_inventory *g,uint32_t device,uint32_t machine,const unsigned char *b,size_t n) {
    static const char source[]="i915 memory region query";
    enum {EACH=88};
    if(n<16 || u32(b)>(n-16)/EACH)return malformed(g,device,"memory.own_bytes",source,"more regions than the answer has room for");
    uint64_t own=0;uint32_t known=0;
    for(uint32_t i=0;i<u32(b);i++) {
        const unsigned char *r=b+16+(size_t)i*EACH;
        if(u16(r)>1)continue;
        own+=region(g,device,machine,u16(r)==1,u16(r+2),u64(r+8),u64(r+24),source);known++;
    }
    if(known)attachment(g,device,own,source);
    return 0;
}

/* --- xe ------------------------------------------------------------------------------ */
int aios_xe_config(aios_inventory *g,uint32_t device,const unsigned char *b,size_t n) {
    static const char source[]="xe configuration query";
    if(n<8 || u32(b)>(n-8)/8)return malformed(g,device,"gpu.address_bits",source,"more values than the answer has room for");
    const uint32_t count=u32(b);
    if(count>1)aios_graph_derived_text(g,device,"gpu.attachment",u64(b+16)&1?"discrete":"integrated",source,AIOS_SCOPE_HARDWARE,
        "the driver's flag for usable memory of the device's own");
    if(count>3)aios_graph_number(g,device,"gpu.address_bits",u64(b+32),"bits",source,AIOS_SCOPE_HARDWARE);
    return 0;
}
int aios_xe_memory(aios_inventory *g,uint32_t device,uint32_t machine,const unsigned char *b,size_t n) {
    static const char source[]="xe memory region query";
    enum {EACH=88};
    if(n<8 || u32(b)>(n-8)/EACH)return malformed(g,device,"memory.own_bytes",source,"more regions than the answer has room for");
    uint64_t own=0;uint32_t known=0;
    for(uint32_t i=0;i<u32(b);i++) {
        const unsigned char *r=b+8+(size_t)i*EACH;
        if(u16(r)>1)continue;
        own+=region(g,device,machine,u16(r)==1,u16(r+2),u64(r+8),u64(r+24),source);known++;
    }
    if(known)attachment(g,device,own,source);
    return 0;
}
/* The node of a GT, which is inside of a tile. */
static uint32_t gt_node(const aios_inventory *g,uint32_t device,uint32_t gt) {
    char key[16];
    (void)snprintf(key,sizeof(key),"gt%u",gt);
    for(uint32_t t=g->node[device].child;t!=NONE;t=g->node[t].next)
        if(g->node[t].kind==AIOS_UNIT_TILE)
            for(uint32_t x=g->node[t].child;x!=NONE;x=g->node[x].next)
                if(g->node[x].kind==AIOS_UNIT_GT && !strcmp(g->node[x].key,key))return x;
    return NONE;
}
int aios_xe_gts(aios_inventory *g,uint32_t device,const unsigned char *b,size_t n) {
    static const char source[]="xe GT query";
    enum {EACH=96};
    if(device>=g->info.nodes)return -1;
    if(n<8 || u32(b)>(n-8)/EACH)return malformed(g,device,"gt.count",source,"more GTs than the answer has room for");
    for(uint32_t i=0;i<u32(b);i++) {
        const unsigned char *t=b+8+(size_t)i*EACH;char key[16];
        (void)snprintf(key,sizeof(key),"tile%u",u16(t+2));
        const uint32_t tile=aios_graph_node(g,AIOS_UNIT_TILE,device,key,"tile");
        aios_graph_address(g,tile,AIOS_ADDRESS_INVENTORY,source,"the driver gives the number of the tile for information only");
        (void)snprintf(key,sizeof(key),"gt%u",u16(t+4));
        const uint32_t gt=aios_graph_node(g,AIOS_UNIT_GT,tile,key,u16(t)==0?"main":u16(t)==1?"media":"");
        aios_graph_address(g,gt,AIOS_ADDRESS_INVENTORY,source,"work goes to an engine of it");
        aios_graph_number(g,gt,"gt.type",u16(t),"",source,AIOS_SCOPE_HARDWARE);
        /* Near memory by instance, whatever its class. */
        for(uint32_t r=g->node[device].child;r!=NONE;r=g->node[r].next) {
            const char *digits=g->node[r].key+strcspn(g->node[r].key,"0123456789");uint32_t at=0;
            if(g->node[r].kind!=AIOS_UNIT_MEMORY_REGION)continue;
            while(*digits>='0' && *digits<='9')at=at*10+(uint32_t)(*digits++-'0');
            if(at<64 && u64(t+16)>>at&1)aios_graph_relate(g,AIOS_RELATION_LOCAL,gt,r,0);
        }
    }
    aios_graph_number(g,device,"gt.count",u32(b),"GTs",source,AIOS_SCOPE_HARDWARE);
    return 0;
}
int aios_xe_engines(aios_inventory *g,uint32_t device,const unsigned char *b,size_t n) {
    static const char source[]="xe engine query";
    static const char *const names[]={"render","copy","video-decode","video-enhance","compute"};
    enum {EACH=32};
    if(device>=g->info.nodes)return -1;
    if(n<8 || u32(b)>(n-8)/EACH)return malformed(g,device,"engine.count",source,"more engines than the answer has room for");
    uint32_t hardware=0,compute=0;
    for(uint32_t i=0;i<u32(b);i++) {
        const unsigned char *e=b+8+(size_t)i*EACH;
        if(u16(e)==5)continue;             /* binds addresses; no engine of the hardware */
        const uint32_t gt=gt_node(g,device,u16(e+4));
        (void)engine(g,gt==NONE?device:gt,names,5,u16(e),u16(e+2),source,"xe: engine class, instance and GT of an execution queue");
        hardware++;compute+=u16(e)==0 || u16(e)==4;
    }
    aios_graph_number(g,device,"engine.count",hardware,"engines",source,AIOS_SCOPE_HARDWARE);
    aios_graph_derived(g,device,"compute.engines",compute,"engines",source,AIOS_SCOPE_HARDWARE,"engines of the classes render and compute; whether software for them is installed is not known");
    return 0;
}
static uint32_t count_bits(const unsigned char *mask,uint32_t bits){uint32_t n=0;for(uint32_t i=0;i<bits;i++)n+=(uint32_t)bit(mask,i);return n;}
int aios_xe_topology(aios_inventory *g,uint32_t device,const unsigned char *b,size_t n) {
    static const char source[]="xe topology query";
    enum {GEOMETRY=1,COMPUTE=2,EUS=4,WIDE_EUS=16};
    if(device>=g->info.nodes)return -1;
    size_t at=0;
    while(at<n) {                          /* all of it, before anything is added */
        if(n-at<8 || u32(b+at+4)>n-at-8)return malformed(g,device,"eu.count",source,"a mask lies outside of the answer");
        if(u32(b+at+4)*8>SETS)return malformed(g,device,"eu.count",source,"a mask is absurdly long");
        at+=8+u32(b+at+4);
    }
    uint32_t all=0,all_eus=0,whole=1;
    for(uint32_t t=g->node[device].child;t!=NONE;t=g->node[t].next) {
        if(g->node[t].kind!=AIOS_UNIT_TILE)continue;
        for(uint32_t gt=g->node[t].child;gt!=NONE;gt=g->node[gt].next) {
            if(g->node[gt].kind!=AIOS_UNIT_GT)continue;
            unsigned char any[SETS/8]={0},geometry[SETS/8]={0},compute[SETS/8]={0};
            uint32_t bits=0,per=0,seen=0;
            for(at=0;at<n;at+=8+u32(b+at+4)) {
                char key[16];
                (void)snprintf(key,sizeof(key),"gt%u",u16(b+at));
                if(strcmp(key,g->node[gt].key))continue;
                const uint32_t type=u16(b+at+2),bytes=u32(b+at+4);const unsigned char *mask=b+at+8;
                if(type==GEOMETRY || type==COMPUTE) {
                    memcpy(type==GEOMETRY?geometry:compute,mask,bytes);
                    for(uint32_t i=0;i<bytes;i++)any[i]|=mask[i];
                    if(bytes*8>bits)bits=bytes*8;
                    (void)masks(g,gt,type==GEOMETRY?"dss.geometry":"dss.compute",NULL,mask,bytes*8,source);
                    seen=1;
                } else if((type==EUS || type==WIDE_EUS) && !per) {
                    per=count_bits(mask,bytes*8);
                    if(per)(void)masks(g,gt,type==EUS?"eu.mask_per_dss":"eu.wide_mask_per_dss",NULL,mask,bytes*8,source);
                }
            }
            if(!seen)continue;
            const uint32_t count=count_bits(any,bits);
            all+=count;
            aios_graph_derived(g,gt,"dss.count",count,"dual subslices",source,AIOS_SCOPE_HARDWARE,"bits set for geometry or compute");
            for(uint32_t i=0;i<bits;i++) {
                char key[16];
                if(!bit(any,i))continue;
                (void)snprintf(key,sizeof(key),"%u",i);
                const uint32_t dss=aios_graph_node(g,AIOS_UNIT_SUBSLICE,gt,key,"dual subslice");
                aios_graph_address(g,dss,AIOS_ADDRESS_INVENTORY,source,no_way);
                aios_graph_number(g,dss,"dss.for_geometry",(uint64_t)bit(geometry,i),"",source,AIOS_SCOPE_HARDWARE);
                aios_graph_number(g,dss,"dss.for_compute",(uint64_t)bit(compute,i),"",source,AIOS_SCOPE_HARDWARE);
            }
            if(!count)continue;
            if(!per){whole=0;continue;}
            /* One mask for all of them is a number of units, not a list of them. */
            const uint32_t eus=aios_graph_node(g,AIOS_UNIT_AGGREGATE,gt,"execution units","execution unit");
            aios_graph_address(g,eus,AIOS_ADDRESS_INVENTORY,source,no_way);
            aios_graph_derived(g,eus,"count",(uint64_t)count*per,"execution units",source,AIOS_SCOPE_HARDWARE,"one mask holds for every dual subslice; single units are not listed");
            all_eus+=count*per;
        }
    }
    if(all)aios_graph_derived(g,device,"dss.count",all,"dual subslices",source,AIOS_SCOPE_HARDWARE,"the sum over the GTs");
    if(all && whole)aios_graph_derived(g,device,"eu.count",all_eus,"execution units",source,AIOS_SCOPE_HARDWARE,"dual subslices times the units that the mask for all of them has");
    else aios_graph_missing(g,device,"eu.count",AIOS_FACT_UNAVAILABLE,source,AIOS_SCOPE_HARDWARE,"no mask of execution units for a GT with dual subslices");
    aios_graph_missing(g,device,"eu.threads",AIOS_FACT_UNAVAILABLE,source,AIOS_SCOPE_HARDWARE,"the query has no number of hardware threads per execution unit");
    return 0;
}
