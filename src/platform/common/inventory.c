/* The graph of a snapshot: a bounded store that collectors fill, and the questions that
   can be asked of it. */
#include "inventory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIB (UINT64_C(1)<<20)
#define CHUNK 16384u

int aios_graph_limits(const aios_inventory_limits *in,aios_inventory_limits *out) {
    static const aios_inventory_limits usual={8*MIB,32768,65536,131072,1u<<20,8192,2,UINT64_C(2000000000)},
        most={64*MIB,1u<<20,1u<<21,1u<<22,4u<<20,65536,8,UINT64_C(60000000000)};
    *out=usual;
    if(!in)return 0;
#define TAKE(field) do {if(in->field>most.field)return -1;if(in->field)out->field=in->field;} while(0)
    TAKE(arena_bytes);TAKE(nodes);TAKE(relations);TAKE(facts);TAKE(response_bytes);TAKE(entries);TAKE(retries);TAKE(deadline_ns);
#undef TAKE
    return 0;
}
aios_inventory *aios_graph_open(const aios_inventory_limits *limits) {
    aios_inventory *g=calloc(1,sizeof(*g));
    if(!g)return NULL;
    g->limits=*limits;
    g->info.version=AIOS_INVENTORY_VERSION;
    g->info.bytes=g->info.peak_bytes=sizeof(*g);
    return g;
}
void aios_graph_cut(aios_inventory *g){g->info.truncated|=g->part;}
void aios_graph_work(aios_inventory *g,size_t more,size_t less) {
    g->info.bytes+=more;
    if(g->info.bytes>g->info.peak_bytes)g->info.peak_bytes=g->info.bytes;
    g->info.bytes-=less;
}
static int fits(const aios_inventory *g,uint64_t more) {
    return more<=g->limits.arena_bytes && g->info.bytes<=g->limits.arena_bytes-more;
}
/* Room for one more of an array, at most limit of them. The old and the new array exist
   together for a moment, and both count. */
static int grow(aios_inventory *g,void **array,uint32_t *room,uint32_t used,uint32_t limit,size_t size) {
    if(used<*room)return 1;
    uint32_t want=*room?*room*2:64;
    if(want>limit)want=limit;
    if(want<=used || !fits(g,(uint64_t)want*size))return 0;
    void *more=malloc((size_t)want*size);
    if(!more)return 0;
    if(used)memcpy(more,*array,(size_t)used*size);
    aios_graph_work(g,(size_t)want*size,(size_t)*room*size);
    free(*array);*array=more;*room=want;
    return 1;
}
/* Printable ASCII only: names come from devices and firmware. */
static const char *keep(aios_inventory *g,const char *text) {
    const size_t n=strlen(text)+1;
    if(!g->text || g->text->size-g->text->used<n) {
        const size_t size=n>CHUNK?n:CHUNK;
        if(n>g->limits.response_bytes || !fits(g,sizeof(graph_text)+size))return NULL;
        graph_text *t=malloc(sizeof(*t)+size);
        if(!t)return NULL;
        t->next=g->text;t->used=0;t->size=size;g->text=t;
        aios_graph_work(g,sizeof(*t)+size,0);
    }
    char *at=g->text->at+g->text->used;
    for(size_t i=0;i<n-1;i++)at[i]=text[i]<0x20 || text[i]>0x7e?'?':text[i];
    at[n-1]=0;g->text->used+=n;
    return at;
}
static uint32_t slot_of(const aios_inventory *g,uint32_t kind,uint32_t parent,const char *key) {
    uint32_t h=2166136261u^kind;
    h=(h^parent)*16777619u;h=(h^(parent>>13))*16777619u;
    for(const char *c=key;*c;c++)h=(h^(unsigned char)*c)*16777619u;
    for(h^=h>>15;;h++) {
        const uint32_t at=g->hash[h&(g->room_hash-1)];
        if(!at)return h&(g->room_hash-1);
        const graph_node *x=&g->node[at-1];
        if(x->kind==kind && x->parent==parent && !strcmp(x->key,key))return h&(g->room_hash-1);
    }
}
static int rehash(aios_inventory *g) {
    if(g->room_hash/2>g->info.nodes)return 1;
    const uint32_t want=g->room_hash?g->room_hash*2:128;
    if(!fits(g,(uint64_t)want*sizeof(uint32_t)))return 0;
    uint32_t *more=calloc(want,sizeof(*more));
    if(!more)return 0;
    aios_graph_work(g,want*sizeof(*more),g->room_hash*sizeof(*more));
    free(g->hash);g->hash=more;g->room_hash=want;
    for(uint32_t i=0;i<g->info.nodes;i++)g->hash[slot_of(g,g->node[i].kind,g->node[i].parent,g->node[i].key)]=i+1;
    return 1;
}
uint32_t aios_graph_node(aios_inventory *g,uint32_t kind,uint32_t parent,const char *key,const char *label) {
    if(kind>=AIOS_UNIT_KINDS || (parent==NONE)!=(g->info.nodes==0) || (parent!=NONE && parent>=g->info.nodes))return NONE;
    if(!rehash(g)){aios_graph_cut(g);return NONE;}
    uint32_t slot=slot_of(g,kind,parent,key);
    if(g->hash[slot])return g->hash[slot]-1;
    const char *own=NULL;
    if(!grow(g,(void**)&g->node,&g->room_nodes,g->info.nodes,g->limits.nodes,sizeof(*g->node)) || !(own=keep(g,key))) {
        aios_graph_cut(g);return NONE;
    }
    /* Text that was cleaned differs from the key that was asked for. */
    slot=slot_of(g,kind,parent,own);
    if(g->hash[slot])return g->hash[slot]-1;
    const uint32_t id=g->info.nodes++;
    g->hash[slot]=id+1;
    g->node[id]=(graph_node){.key=own,.label=label?label:"",.by="",.restriction="",.parent=parent,.child=NONE,.last_child=NONE,
        .next=NONE,.fact=NONE,.last_fact=NONE,.kind=(uint8_t)kind};
    if(parent!=NONE) {
        graph_node *p=&g->node[parent];
        if(p->last_child==NONE)p->child=id;else g->node[p->last_child].next=id;
        p->last_child=id;p->children++;
    }
    return id;
}
void aios_graph_address(aios_inventory *g,uint32_t id,uint32_t how,const char *by,const char *restriction) {
    if(id>=g->info.nodes)return;
    g->node[id].address=(uint8_t)how;g->node[id].by=by;g->node[id].restriction=restriction;
}
static int valued(const graph_fact *f){return f->state==AIOS_FACT_REPORTED || f->state==AIOS_FACT_DERIVED;}
static void add(aios_inventory *g,uint32_t id,graph_fact f,const char *text) {
    if(id>=g->info.nodes)return;
    graph_node *x=&g->node[id];
    uint32_t at=x->fact;
    while(at!=NONE && strcmp(g->fact[at].name,f.name))at=g->fact[at].next;
    if(at!=NONE && (valued(&g->fact[at]) || !valued(&f)))return;
    if(at==NONE && !grow(g,(void**)&g->fact,&g->room_facts,g->info.facts,g->limits.facts,sizeof(*g->fact))){aios_graph_cut(g);return;}
    if(text && !(f.text=keep(g,text))){aios_graph_cut(g);f.state=AIOS_FACT_TRUNCATED;f.reason="no room for the text";}
    if(!f.unit)f.unit="";
    if(!f.source)f.source="";
    if(!f.reason)f.reason="";
    if(at!=NONE){f.next=g->fact[at].next;g->fact[at]=f;return;}
    f.next=NONE;at=g->info.facts++;g->fact[at]=f;
    if(x->last_fact==NONE)x->fact=at;else g->fact[x->last_fact].next=at;
    x->last_fact=at;x->facts++;
}
void aios_graph_number(aios_inventory *g,uint32_t id,const char *name,uint64_t value,const char *unit,const char *source,uint32_t scope) {
    add(g,id,(graph_fact){.name=name,.value=value,.unit=unit,.source=source,.scope=(uint8_t)scope},NULL);
}
void aios_graph_text(aios_inventory *g,uint32_t id,const char *name,const char *value,const char *source,uint32_t scope) {
    add(g,id,(graph_fact){.name=name,.source=source,.scope=(uint8_t)scope},value);
}
void aios_graph_derived(aios_inventory *g,uint32_t id,const char *name,uint64_t value,const char *unit,const char *source,uint32_t scope,const char *reason) {
    add(g,id,(graph_fact){.name=name,.value=value,.unit=unit,.source=source,.reason=reason,.state=AIOS_FACT_DERIVED,.scope=(uint8_t)scope},NULL);
}
void aios_graph_derived_text(aios_inventory *g,uint32_t id,const char *name,const char *value,const char *source,uint32_t scope,const char *reason) {
    add(g,id,(graph_fact){.name=name,.source=source,.reason=reason,.state=AIOS_FACT_DERIVED,.scope=(uint8_t)scope},value);
}
void aios_graph_missing(aios_inventory *g,uint32_t id,const char *name,uint32_t state,const char *source,uint32_t scope,const char *reason) {
    add(g,id,(graph_fact){.name=name,.source=source,.reason=reason,.state=(uint8_t)state,.scope=(uint8_t)scope},NULL);
}
void aios_graph_relate(aios_inventory *g,uint32_t kind,uint32_t from,uint32_t to,uint32_t value) {
    if(from>=g->info.nodes || to>=g->info.nodes || kind>=AIOS_RELATION_KINDS)return;
    if(!grow(g,(void**)&g->relation,&g->room_relations,g->info.relations,g->limits.relations,sizeof(*g->relation))){aios_graph_cut(g);return;}
    g->relation[g->info.relations++]=(aios_relation){kind,from,to,value};
    g->node[from].relations++;
    if(to!=from)g->node[to].relations++;
}
const graph_fact *aios_graph_known(const aios_inventory *g,uint32_t id,const char *name) {
    if(id>=g->info.nodes)return NULL;
    for(uint32_t f=g->node[id].fact;f!=NONE;f=g->fact[f].next)
        if(!strcmp(g->fact[f].name,name))return valued(&g->fact[f])?&g->fact[f]:NULL;
    return NULL;
}
int aios_graph_is(const aios_inventory *g,uint32_t id,const char *name,uint64_t value) {
    const graph_fact *f=aios_graph_known(g,id,name);
    return f && !f->text && f->value==value;
}
int aios_graph_set_text(const unsigned char *set,uint32_t size,char *out,size_t room) {
    size_t n=0;
    if(!room)return -1;
    out[0]=0;
    for(uint32_t i=0;i<size;i++) {
        if(!set[i])continue;
        uint32_t to=i;
        while(to+1<size && set[to+1])to++;
        const int w=to==i?snprintf(out+n,room-n,"%s%u",n?",":"",i):snprintf(out+n,room-n,"%s%u-%u",n?",":"",i,to);
        if(w<0 || (size_t)w>=room-n){out[n]=0;return -1;}
        n+=(size_t)w;i=to;
    }
    return 0;
}

/* --- questions -------------------------------------------------------------------- */
int aios_inventory_destroy(aios_inventory *g) {
    if(!g)return AIOS_INVALID;
    for(graph_text *t=g->text,*next;t;t=next){next=t->next;free(t);}
    free(g->node);free(g->fact);free(g->relation);free(g->hash);free(g);
    return AIOS_OK;
}
int aios_inventory_describe(const aios_inventory *g,aios_inventory_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!g || !out)return AIOS_INVALID;
    *out=g->info;return AIOS_OK;
}
static const char *const kinds[AIOS_UNIT_KINDS]={"machine","package","die","core","processor","core-class","cache","memory-node",
    "pci-root","pci-function","platform-device","gpu","accelerator","endpoint","connector","memory-region","engine","tile","gt",
    "slice","subslice","eu","aggregate"};
static const char *const relations[AIOS_RELATION_KINDS]={"shares","local","distance","class","backed","function","virtual"};
const char *aios_unit_name(uint32_t kind){return kind<AIOS_UNIT_KINDS?kinds[kind]:NULL;}
const char *aios_relation_name(uint32_t kind){return kind<AIOS_RELATION_KINDS?relations[kind]:NULL;}
int aios_inventory_unit(const aios_inventory *g,uint32_t id,aios_unit *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!g || !out || id>=g->info.nodes)return AIOS_INVALID;
    const graph_node *x=&g->node[id];
    *out=(aios_unit){id,x->kind,x->parent,x->children,x->relations,x->facts,x->address,x->key,x->label,x->by,x->restriction};
    return AIOS_OK;
}
#define BAD(g,array,max,count) (!(g) || !(count) || ((max) && !(array)))
int aios_inventory_list(const aios_inventory *g,uint32_t kind,uint32_t *ids,uint32_t max,uint32_t *count) {
    if(count)*count=0;
    if(BAD(g,ids,max,count) || kind>=AIOS_UNIT_KINDS)return AIOS_INVALID;
    for(uint32_t i=0;i<g->info.nodes;i++)if(g->node[i].kind==kind){if(*count<max)ids[*count]=i;(*count)++;}
    return AIOS_OK;
}
int aios_inventory_children(const aios_inventory *g,uint32_t id,uint32_t *ids,uint32_t max,uint32_t *count) {
    if(count)*count=0;
    if(BAD(g,ids,max,count) || id>=g->info.nodes)return AIOS_INVALID;
    for(uint32_t i=g->node[id].child;i!=NONE;i=g->node[i].next){if(*count<max)ids[*count]=i;(*count)++;}
    return AIOS_OK;
}
int aios_inventory_inside(const aios_inventory *g,uint32_t id,uint32_t kind,uint32_t *ids,uint32_t max,uint32_t *count) {
    if(count)*count=0;
    if(BAD(g,ids,max,count) || id>=g->info.nodes || kind>=AIOS_UNIT_KINDS)return AIOS_INVALID;
    /* What contains something has a lower number. */
    for(uint32_t i=id+1;i<g->info.nodes;i++) {
        if(g->node[i].kind!=kind)continue;
        uint32_t up=g->node[i].parent;
        while(up!=NONE && up>id)up=g->node[up].parent;
        if(up==id){if(*count<max)ids[*count]=i;(*count)++;}
    }
    return AIOS_OK;
}
int aios_inventory_find(const aios_inventory *g,uint32_t kind,const char *key,uint32_t *id) {
    if(id)*id=NONE;
    if(!g || !key || !id || kind>=AIOS_UNIT_KINDS)return AIOS_INVALID;
    for(uint32_t i=0;i<g->info.nodes;i++)if(g->node[i].kind==kind && !strcmp(g->node[i].key,key)){*id=i;return AIOS_OK;}
    return AIOS_INVALID;
}
int aios_inventory_relations(const aios_inventory *g,uint32_t id,uint32_t kind,aios_relation *out,uint32_t max,uint32_t *count) {
    if(count)*count=0;
    if(BAD(g,out,max,count) || id>=g->info.nodes || (kind>=AIOS_RELATION_KINDS && kind!=NONE))return AIOS_INVALID;
    for(uint32_t i=0;i<g->info.relations;i++) {
        const aios_relation *r=&g->relation[i];
        if((r->from!=id && r->to!=id) || (kind!=NONE && r->kind!=kind))continue;
        if(*count<max)out[*count]=*r;
        (*count)++;
    }
    return AIOS_OK;
}
static void give(const graph_fact *f,aios_fact *out) {
    *out=(aios_fact){f->name,f->text,f->value,f->unit,f->source,f->reason,f->state,f->scope};
}
int aios_inventory_fact(const aios_inventory *g,uint32_t id,uint32_t index,aios_fact *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!g || !out || id>=g->info.nodes || index>=g->node[id].facts)return AIOS_INVALID;
    uint32_t f=g->node[id].fact;
    while(index--)f=g->fact[f].next;
    give(&g->fact[f],out);return AIOS_OK;
}
int aios_inventory_get(const aios_inventory *g,uint32_t id,const char *name,aios_fact *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!g || !out || !name || id>=g->info.nodes)return AIOS_INVALID;
    for(uint32_t f=g->node[id].fact;f!=NONE;f=g->fact[f].next)
        if(!strcmp(g->fact[f].name,name)){give(&g->fact[f],out);return AIOS_OK;}
    return AIOS_INVALID;
}
