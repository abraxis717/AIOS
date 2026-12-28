/* Which graphics device for what: recommendations from the facts of one snapshot. Speed,
   memory, vendor, order and what the firmware started with are no reasons here. */
#include "inventory.h"
#include <stdlib.h>
#include <string.h>

typedef struct {aios_graphics_candidate c;int rank;} ranked;
static int compare(const aios_inventory *g,const ranked *a,const ranked *b) {
    if(a->c.role!=b->c.role)return a->c.role<b->c.role?-1:1;
    if(a->c.verdict!=b->c.verdict)return a->c.verdict>b->c.verdict?-1:1;
    const int k=strcmp(g->node[a->c.device].key,g->node[b->c.device].key);
    return k?k:a->c.device!=b->c.device?(a->c.device<b->c.device?-1:1):a->c.display<b->c.display?-1:a->c.display>b->c.display;
}
static int text_is(const aios_inventory *g,uint32_t id,const char *fact,const char *value) {
    const graph_fact *f=aios_graph_known(g,id,fact);
    return f && f->text && !strcmp(f->text,value);
}
static uint32_t state_of(const aios_inventory *g,uint32_t id,const char *fact) {
    aios_fact f;
    return aios_inventory_get(g,id,fact,&f)==AIOS_OK?f.state:(uint32_t)AIOS_FACT_UNAVAILABLE;
}
/* Whether an entry of the kind may be opened: 1, 0, or -1 if there is none or it is not known. */
static int open_to_us(const aios_inventory *g,uint32_t unit,const char *kind) {
    int best=-1;
    for(uint32_t c=g->node[unit].child;c!=NONE;c=g->node[c].next) {
        if(g->node[c].kind!=AIOS_UNIT_ENDPOINT || strcmp(g->node[c].label,kind))continue;
        const uint32_t s=state_of(g,c,"endpoint.access");
        if(s==AIOS_FACT_REPORTED)return 1;
        if(s==AIOS_FACT_DENIED)best=0;
    }
    return best;
}
int aios_graphics_assess(const aios_inventory *g,aios_graphics_choice *choice,aios_graphics_candidate *out,uint32_t max,uint32_t *count) {
    if(choice)memset(choice,0,sizeof(*choice));
    if(count)*count=0;
    if(!g || !choice || !count || (max && !out))return AIOS_INVALID;
    uint32_t room=0;
    for(uint32_t i=0;i<g->info.nodes;i++) {
        const uint32_t k=g->node[i].kind;
        room+=k==AIOS_UNIT_GPU || k==AIOS_UNIT_ACCELERATOR?3:k==AIOS_UNIT_CONNECTOR;
    }
    ranked *list=calloc(room?room:1,sizeof(*list));
    if(!list)return AIOS_NOMEM;
    choice->complete=!(g->info.truncated&(AIOS_INVENTORY_CUT_PCI|AIOS_INVENTORY_CUT_GRAPHICS|AIOS_INVENTORY_CUT_TIME)) && !g->info.changing;
    uint32_t n=0;
    for(uint32_t u=0;u<g->info.nodes;u++) {
        const uint32_t kind=g->node[u].kind;
        if(kind!=AIOS_UNIT_GPU && kind!=AIOS_UNIT_ACCELERATOR)continue;
        const uint32_t made_up=text_is(g,u,"gpu.nature","software") || text_is(g,u,"gpu.nature","firmware-framebuffer");
        const int driver=aios_graph_known(g,u,"gpu.driver")!=NULL;
        const graph_fact *hurt=aios_graph_known(g,u,"gpu.accident"),*fatal=aios_graph_known(g,g->node[u].parent,"pci.errors_fatal");
        const int accident=(hurt && hurt->value) || (fatal && fatal->value);
        uint32_t active=0,connected=0,unread=0;
        for(uint32_t c=g->node[u].child;c!=NONE;c=g->node[c].next) {
            if(g->node[c].kind!=AIOS_UNIT_CONNECTOR)continue;
            const graph_fact *on=aios_graph_known(g,c,"connector.active"),*there=aios_graph_known(g,c,"connector.connected");
            if(there && there->value)connected++;
            if(on && on->value) {
                const int seen=there && there->value;
                active++;choice->displays++;
                list[n++]=(ranked){{u,AIOS_GRAPHICS_CONTINUE,seen?AIOS_VERDICT_WORKING:AIOS_VERDICT_UNKNOWN,c,made_up,
                    seen?"it drives this connector now, and a display is connected":"it drives this connector, but whether a display is connected is not known"},2};
                if(!seen)choice->complete=0;
            } else if(!on || !there) {
                unread++;
                list[n++]=(ranked){{u,AIOS_GRAPHICS_CONTINUE,AIOS_VERDICT_UNKNOWN,c,made_up,"what this connector does could not be read"},0};
                choice->complete=0;
            }
        }
#define SAY(role,verdict,rank,reason) list[n++]=(ranked){{u,role,verdict,NONE,made_up,reason},rank}
        if(kind==AIOS_UNIT_ACCELERATOR)SAY(AIOS_GRAPHICS_DISPLAY,AIOS_VERDICT_EXCLUDED,0,"an accelerator without a display");
        else if(!driver){SAY(AIOS_GRAPHICS_DISPLAY,AIOS_VERDICT_UNKNOWN,0,"no driver is bound to it, so its connectors are not known");choice->complete=0;}
        else if(aios_graph_is(g,u,"display.capable",0))SAY(AIOS_GRAPHICS_DISPLAY,AIOS_VERDICT_EXCLUDED,0,"its driver is there and shows no connector: headless");
        else if(!aios_graph_known(g,u,"display.capable")){SAY(AIOS_GRAPHICS_DISPLAY,AIOS_VERDICT_UNKNOWN,0,"its driver offers no card node here, so its connectors are not known");choice->complete=0;}
        else if(active)SAY(AIOS_GRAPHICS_DISPLAY,AIOS_VERDICT_WORKING,4,"it drives a display now");
        else if(accident)SAY(AIOS_GRAPHICS_DISPLAY,AIOS_VERDICT_ELIGIBLE,1,"it has connectors, but the system has a record of an error of it");
        else if(connected)SAY(AIOS_GRAPHICS_DISPLAY,AIOS_VERDICT_ELIGIBLE,3,"a display is connected to it that is not in use");
        else if(unread)SAY(AIOS_GRAPHICS_DISPLAY,AIOS_VERDICT_UNKNOWN,0,"it has connectors, and what is on them could not be read");
        else SAY(AIOS_GRAPHICS_DISPLAY,AIOS_VERDICT_ELIGIBLE,2,"it has connectors, and nothing is connected now");
        const int render=open_to_us(g,u,"render");
        if(kind==AIOS_UNIT_ACCELERATOR && !aios_graph_is(g,u,"render.capable",1))SAY(AIOS_GRAPHICS_RENDER,AIOS_VERDICT_EXCLUDED,0,"an accelerator without a render node");
        else if(!driver)SAY(AIOS_GRAPHICS_RENDER,AIOS_VERDICT_UNKNOWN,0,"no driver is bound to it");
        else if(aios_graph_is(g,u,"render.capable",0))SAY(AIOS_GRAPHICS_RENDER,AIOS_VERDICT_EXCLUDED,0,"its driver has no render node: the processor draws, and it shows");
        else if(!aios_graph_known(g,u,"render.capable"))SAY(AIOS_GRAPHICS_RENDER,AIOS_VERDICT_UNKNOWN,0,"its driver offers no entry in the graphics subsystem here");
        else if(render==0)SAY(AIOS_GRAPHICS_RENDER,AIOS_VERDICT_EXCLUDED,0,"this process may not open its render node");
        else if(render<0)SAY(AIOS_GRAPHICS_RENDER,AIOS_VERDICT_UNKNOWN,0,"whether its render node can be opened is not known");
        else if(accident)SAY(AIOS_GRAPHICS_RENDER,AIOS_VERDICT_ELIGIBLE,1,"it has a render node, but the system has a record of an error of it");
        else if(active)SAY(AIOS_GRAPHICS_RENDER,AIOS_VERDICT_ELIGIBLE,3,"it has a render node and drives a display: nothing has to be copied to another device");
        else SAY(AIOS_GRAPHICS_RENDER,AIOS_VERDICT_ELIGIBLE,2,"it has a render node; what it draws would be copied to the device that shows it");
        const int accel=open_to_us(g,u,"accel"),may=render>accel?render:accel;
        if(!driver)SAY(AIOS_GRAPHICS_COMPUTE,AIOS_VERDICT_UNKNOWN,0,"no driver is bound to it");
        else if(!aios_graph_is(g,u,"compute.capable",1))SAY(AIOS_GRAPHICS_COMPUTE,AIOS_VERDICT_UNKNOWN,0,"no interface that was asked says that it takes compute work");
        else if(may==0)SAY(AIOS_GRAPHICS_COMPUTE,AIOS_VERDICT_EXCLUDED,0,"this process may not open it");
        else SAY(AIOS_GRAPHICS_COMPUTE,AIOS_VERDICT_ELIGIBLE,accident?1:2,accident?"it takes compute work, but the system has a record of an error of it":
            "it takes compute work; whether software for it is installed is not known");
#undef SAY
    }
    for(uint32_t i=1;i<n;i++) {
        const ranked x=list[i];uint32_t at=i;
        while(at && compare(g,&x,&list[at-1])<0){list[at]=list[at-1];at--;}
        list[at]=x;
    }
    for(uint32_t role=0;role<AIOS_GRAPHICS_ROLES;role++) {
        int best=0;uint32_t who=NONE,tied=0;
        for(uint32_t i=0;i<n;i++) {
            const ranked *x=&list[i];
            if(x->c.role!=role || x->c.verdict<AIOS_VERDICT_ELIGIBLE || x->rank<best)continue;
            if(x->rank>best){best=x->rank;who=x->c.device;tied=1;}
            else if(x->c.device!=who)tied++;
        }
        choice->choice[role]=tied==1?who:NONE;
        choice->ties[role]=tied>1?tied:0;
    }
    for(uint32_t i=0;i<n && i<max;i++)out[i]=list[i].c;
    *count=n;
    free(list);
    return AIOS_OK;
}
