/* Topology: the parts that are the same on every system. */
#include "topology.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define NONE AIOS_TOPOLOGY_NONE

void aios_topology_count(aios_topology *t) {
    aios_topology_info *i=&t->info;
    const uint32_t classes=i->classes<AIOS_TOPOLOGY_CLASSES?i->classes:AIOS_TOPOLOGY_CLASSES;
    uint32_t cores=0,packages=0,most=0;
    i->allowed=0;i->allowed_cores=0;
    for(uint32_t k=0;k<i->online;k++) {
        const aios_processor *p=&t->processor[k];
        i->allowed+=p->allowed;
        if(p->core!=NONE && p->core>=cores)cores=p->core+1;
        if(p->package!=NONE && p->package>=packages)packages=p->package+1;
        if(p->node<i->nodes){t->node[p->node].processors++;t->node[p->node].allowed+=p->allowed;}
        if(p->processor_class<classes)t->kind[p->processor_class].processors++;
    }
    if(i->known&AIOS_TOPOLOGY_PACKAGES)i->packages=packages;
    if(!(i->known&AIOS_TOPOLOGY_CORES))return;
    i->cores=cores;
    /* One look per core: at its first processor, and whether any of them is allowed. */
    for(uint32_t c=0;c<cores;c++) {
        uint32_t members=0,allowed=0,first=NONE;
        for(uint32_t k=0;k<i->online;k++)if(t->processor[k].core==c) {
            if(first==NONE)first=k;
            members++;allowed|=t->processor[k].allowed;
        }
        if(members>most)most=members;
        i->allowed_cores+=allowed;
        if(first!=NONE && t->processor[first].processor_class<classes)t->kind[t->processor[first].processor_class].cores++;
    }
    i->smt=most>1?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO;
}
int aios_topology_destroy(aios_topology *t) {
    if(!t)return AIOS_INVALID;
    free(t->processor);free(t);return AIOS_OK;
}
int aios_topology_describe(const aios_topology *t,aios_topology_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!t || !out)return AIOS_INVALID;
    *out=t->info;return AIOS_OK;
}
int aios_topology_processor(const aios_topology *t,uint32_t index,aios_processor *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!t || !out || !(t->info.known&AIOS_TOPOLOGY_LISTED) || index>=t->info.online)return AIOS_INVALID;
    *out=t->processor[index];return AIOS_OK;
}
int aios_topology_get_node(const aios_topology *t,uint32_t index,aios_topology_node *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!t || !out || index>=t->info.nodes)return AIOS_INVALID;
    *out=t->node[index];return AIOS_OK;
}
int aios_topology_get_class(const aios_topology *t,uint32_t index,aios_processor_class *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!t || !out || index>=t->info.classes)return AIOS_INVALID;
    *out=t->kind[index];return AIOS_OK;
}
int aios_topology_device(const aios_topology *t,aios_device_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!t || !out)return AIOS_INVALID;
    memcpy(out->name,t->info.name,sizeof(out->name));
    if(!out->name[0])strcpy(out->name,"processor");
    out->device_class=AIOS_DEVICE_CPU;
    out->unified=AIOS_SUPPORT_YES;out->peer_transfers=out->cancellation=AIOS_SUPPORT_NO;
    out->domains=1;out->domain[0].kind=AIOS_DOMAIN_HOST;out->domain[0].host_access=AIOS_SUPPORT_YES;
    if(t->info.total_bytes){out->domain[0].known=AIOS_KNOWN_TOTAL;out->domain[0].total_bytes=t->info.total_bytes;}
    return AIOS_OK;
}

/* --- placement ------------------------------------------------------------------ */
struct aios_placement {
    aios_placement_info info;
    aios_thread_ops threads;aios_memory_ops memory;       /* the base ones */
    atomic_uint next,placed,refused,bound;
    uint32_t *ids,*from;           /* lane i has ids[from[i]] to ids[from[i+1]] */
    uint32_t numa;                 /* the system's number for the memory */
};
void aios_placement_defaults(aios_placement_config *c) {
    if(!c)return;
    memset(c,0,sizeof(*c));c->node=NONE;
}
/* The part that a lane may use: allowed, on the node, not reserved. */
static uint32_t node_of(const aios_topology *t,uint32_t wanted) {
    uint32_t best=NONE;
    for(uint32_t n=0;n<t->info.nodes;n++) {
        const aios_topology_node *x=&t->node[n];
        if(!x->allowed || (wanted!=NONE && x->id!=wanted))continue;
        if(best==NONE || x->allowed>t->node[best].allowed ||
           (x->allowed==t->node[best].allowed && x->free_bytes>t->node[best].free_bytes))best=n;
    }
    return best;
}
/* Takes whole cores out until enough processors are free of lanes, and leaves one. */
static uint32_t reserve(const aios_topology *t,unsigned char *use,uint32_t wanted) {
    uint32_t taken=0;
    while(taken<wanted) {
        uint32_t pick=NONE,left=0,together=0;
        for(uint32_t k=0;k<t->info.online;k++) {
            if(!use[k])continue;
            left++;
            const uint32_t kind=t->processor[k].processor_class;
            if(pick==NONE || (kind!=NONE && kind>t->processor[pick].processor_class))pick=k;
        }
        if(pick==NONE)break;
        const uint32_t core=t->processor[pick].core;
#define TOGETHER(k) ((k)==pick || (core!=NONE && t->processor[k].core==core))
        for(uint32_t k=0;k<t->info.online;k++)if(use[k] && TOGETHER(k))together++;
        if(together==left)break;                      /* the last core */
        for(uint32_t k=0;k<t->info.online;k++)if(use[k] && TOGETHER(k)){use[k]=0;taken++;}
#undef TOGETHER
    }
    return taken;
}
int aios_placement_create(const aios_topology *t,const aios_placement_config *c,uint32_t lanes,aios_placement **out) {
    if(out)*out=NULL;
    if(!t || !c || !out || !lanes || lanes>AIOS_TOPOLOGY_PROCESSORS || c->policy>AIOS_PLACE_NODE || c->reserved)return AIOS_INVALID;
    uint32_t policy=c->policy;
    const uint32_t online=t->info.online;
    if(policy!=AIOS_PLACE_SYSTEM && (!aios_topology_can_bind() || !(t->info.known&AIOS_TOPOLOGY_LISTED) || !t->info.allowed))
        return AIOS_REFUSED;
    uint32_t node=NONE;
    if(policy==AIOS_PLACE_NODE) {
        node=t->info.known&AIOS_TOPOLOGY_MEMORY?node_of(t,c->node):NONE;
        if(node==NONE)return AIOS_REFUSED;
    }
    aios_placement *p=calloc(1,sizeof(*p));
    unsigned char *use=calloc(online?online:1,1);
    if(!p || !use){free(p);free(use);return AIOS_NOMEM;}
    p->info.lanes=lanes;p->info.node=p->numa=NONE;
    if(policy!=AIOS_PLACE_SYSTEM) {
        uint32_t n=0,cores=0;
        for(uint32_t k=0;k<online;k++)
            use[k]=t->processor[k].allowed && (node==NONE || t->processor[k].node==node);
        p->info.reserved_processors=reserve(t,use,c->reserved_processors);
        for(uint32_t k=0;k<online;k++) {
            if(!use[k])continue;
            n++;
            int first=t->processor[k].core!=NONE;
            for(uint32_t m=0;m<k && first;m++)if(use[m] && t->processor[m].core==t->processor[k].core)first=0;
            cores+=(uint32_t)first;
        }
        if(policy==AIOS_PLACE_CORES && cores<lanes)policy=AIOS_PLACE_PROCESSORS;
        const size_t most=policy==AIOS_PLACE_CORES?n:(size_t)n*lanes;
        p->ids=calloc(most,sizeof(*p->ids));p->from=calloc((size_t)lanes+1,sizeof(*p->from));
        if(!p->ids || !p->from){free(p->ids);free(p->from);free(p);free(use);return AIOS_NOMEM;}
        uint32_t at=0;
        for(uint32_t lane=0;lane<lanes;lane++) {
            uint32_t core=NONE;
            if(policy==AIOS_PLACE_CORES) {            /* the most capable that is left */
                uint32_t pick=NONE;
                for(uint32_t k=0;k<online;k++)
                    if(use[k] && t->processor[k].core!=NONE &&
                       (pick==NONE || t->processor[k].processor_class<t->processor[pick].processor_class))pick=k;
                core=t->processor[pick].core;
            }
            for(uint32_t k=0;k<online;k++) {
                if(!use[k] || (core!=NONE && t->processor[k].core!=core))continue;
                p->ids[at++]=t->processor[k].id;
                if(core!=NONE)use[k]=0;
            }
            p->from[lane+1]=at;
        }
        p->info.processors=policy==AIOS_PLACE_CORES?at:n;
        if(node!=NONE)p->info.node=p->numa=t->node[node].id;
    }
    p->info.policy=policy;
    free(use);
    *out=p;return AIOS_OK;
}
int aios_placement_destroy(aios_placement *p) {
    if(!p)return AIOS_INVALID;
    free(p->ids);free(p->from);free(p);return AIOS_OK;
}
int aios_placement_describe(const aios_placement *p,aios_placement_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!p || !out)return AIOS_INVALID;
    *out=p->info;
    out->placed=atomic_load(&p->placed);out->refused=atomic_load(&p->refused);out->bound=atomic_load(&p->bound);
    return AIOS_OK;
}
int aios_placement_lane(const aios_placement *p,uint32_t lane,uint32_t *ids,uint32_t max,uint32_t *count) {
    if(count)*count=0;
    if(!p || !count || (max && !ids) || lane>=p->info.lanes)return AIOS_INVALID;
    if(!p->from)return AIOS_OK;
    const uint32_t n=p->from[lane+1]-p->from[lane];
    for(uint32_t i=0;i<n && i<max;i++)ids[i]=p->ids[p->from[lane]+i];
    *count=n;return AIOS_OK;
}

/* The base operations with the base context. */
#define P ((aios_placement*)context)
static int cond_create(void *context,void **out){return P->threads.cond_create(P->threads.context,out);}
static int cond_wait(void *context,void *c,void *m){return P->threads.cond_wait(P->threads.context,c,m);}
static int cond_timedwait(void *context,void *c,void *m,uint64_t ns){return P->threads.cond_timedwait(P->threads.context,c,m,ns);}
static int cond_signal(void *context,void *c){return P->threads.cond_signal(P->threads.context,c);}
static int cond_broadcast(void *context,void *c){return P->threads.cond_broadcast(P->threads.context,c);}
static void cond_destroy(void *context,void *c){P->threads.cond_destroy(P->threads.context,c);}
static int thread_join(void *context,void *t){return P->threads.thread_join(P->threads.context,t);}
typedef struct {aios_placement *p;uint32_t lane;void (*entry)(void *);void *argument;} starting;
static void start(void *argument) {
    starting s=*(starting*)argument;
    free(argument);
    const uint32_t from=s.p->from[s.lane],n=s.p->from[s.lane+1]-from;
    atomic_fetch_add(aios_topology_bind_thread(&s.p->ids[from],n)==0?&s.p->placed:&s.p->refused,1);
    s.entry(s.argument);
}
static int thread_create(void *context,void (*entry)(void *),void *argument,void **out) {
    *out=NULL;
    starting *s=malloc(sizeof(*s));if(!s)return -1;
    *s=(starting){P,atomic_fetch_add(&P->next,1)%P->info.lanes,entry,argument};
    const int rc=P->threads.thread_create(P->threads.context,start,s,out);
    if(rc!=0)free(s);
    return rc;
}
static void *acquire(void *context,size_t bytes) {
    void *at=P->memory.acquire(P->memory.context,bytes);
    /* Before the first use, which is what decides where a page goes. */
    if(at && aios_topology_bind_memory(at,bytes,P->numa)==0)atomic_store(&P->bound,1);
    return at;
}
static void release(void *context,void *at,size_t bytes){P->memory.release(P->memory.context,at,bytes);}
static int discard(void *context,void *at,size_t bytes){return P->memory.discard(P->memory.context,at,bytes);}
static int protect(void *context,void *at,size_t bytes,int read_only){return P->memory.protect(P->memory.context,at,bytes,read_only);}
#undef P

int aios_placement_threads(aios_placement *p,const aios_thread_ops *base,aios_thread_ops *out) {
    if(!p || !base || !out)return AIOS_INVALID;
    const aios_thread_ops b=*base;
    if(p->info.policy==AIOS_PLACE_SYSTEM){*out=b;return AIOS_OK;}
    p->threads=b;
    *out=(aios_thread_ops){p,b.cond_create?cond_create:NULL,b.cond_wait?cond_wait:NULL,b.cond_timedwait?cond_timedwait:NULL,
        b.cond_signal?cond_signal:NULL,b.cond_broadcast?cond_broadcast:NULL,b.cond_destroy?cond_destroy:NULL,
        b.thread_create?thread_create:NULL,b.thread_join?thread_join:NULL};
    return AIOS_OK;
}
int aios_placement_memory(aios_placement *p,const aios_memory_ops *base,aios_memory_ops *out) {
    if(!p || !base || !out)return AIOS_INVALID;
    const aios_memory_ops b=*base;
    if(p->info.policy!=AIOS_PLACE_NODE || !b.acquire){*out=b;return AIOS_OK;}
    p->memory=b;
    *out=(aios_memory_ops){p,b.granularity,acquire,b.release?release:NULL,b.discard?discard:NULL,b.protect?protect:NULL};
    return AIOS_OK;
}
