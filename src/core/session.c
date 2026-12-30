/* The session residency graph. One lock guards the table; no function of the contract, the
 * codec or the FMS is called while it is held. Whoever moves a session has marked it working. */
#include "internal.h"
#include "aios/breaker.h"
#include <string.h>

/* In the qualification build there is no smaller allocation to be had. */
#ifndef AIOS_SHRINK
#if defined(AIOS_TEST_ALLOCATOR)
#define AIOS_SHRINK(pointer,size) (pointer)
#else
#define AIOS_SHRINK realloc
#endif
#endif
#define NONE AIOS_TABLE_NONE
#define MIB (UINT64_C(1)<<20)
#define SECOND UINT64_C(1000000000)
#define CHOICE 32u                     /* most candidates of one reclaiming */

typedef struct {
    aios_place at;
    uint32_t chain;                    /* next with the same place in the index */
    uint32_t out,in,outs,ins;          /* its links */
    uint32_t guards;                   /* links of those that need it now */
    uint32_t owner;                    /* the session that owns it, or NONE */
    uint32_t mark;                     /* of the latest search that has seen it */
    uint32_t descriptor;               /* place of it, or NONE */
    uint32_t descriptor_bytes;
    uint32_t initial;                  /* relevance at touched_ns */
    uint8_t kind,state,capabilities,working;
    uint8_t touch,streak,incompressible,unused;
    uint32_t flags,restorations,failures;
    uint64_t logical;
    int64_t pid;uint64_t started;
    uint64_t resident,reclaimable,shared;
    uint64_t half_life,restore_peak,restore_cost;
    uint64_t since_ns,touched_ns,settled_ns,woken_ns;
    void *user;
    void *object;uint64_t state_bytes,object_bytes,sum;
    aios_reservation reservation;
    char name[AIOS_SESSION_NAME+1];
} node;
typedef struct {
    aios_place at;
    uint32_t from,to,relation;
    uint32_t out_next,out_before,in_next,in_before;
} edge;
typedef struct {aios_place at;} blank;
struct aios_sessions {
    aios_platform platform;void *mutex;
    aios_sessions_config config;aios_session_contract contract;aios_codec codec;
    aios_fms *fms;aios_authority *authority;aios_ledger *ledger;
    uint64_t id,next_logical;
    aios_table nodes,edges,places;     /* places: of descriptors */
    unsigned char *descriptors;
    uint32_t *index,mask;              /* by logical number */
    uint32_t mark,working,front;       /* front: which has the keyboard */
    uint64_t pending;                  /* bytes of the store promised to compressions under way */
    aios_reservation overhead;
    aios_sessions_stats stats;
};
static atomic_uint_fast64_t next_sessions=1;

#define NODE(t,i) ((node*)(t)->nodes.rows+(i))
#define EDGE(t,i) ((edge*)(t)->edges.rows+(i))
#define DORMANT(e) ((e)->state>=AIOS_RESIDENCY_COMPRESSED)

static int lock(aios_sessions *t){return t->platform.mutex_lock(t->platform.context,t->mutex)==0?AIOS_OK:AIOS_INTERNAL;}
static int unlock(aios_sessions *t,int rc){return t->platform.mutex_unlock(t->platform.context,t->mutex)==0?rc:AIOS_INTERNAL;}
static void bump(uint64_t *c){if(*c<UINT64_MAX)(*c)++;}
static uint64_t add(uint64_t a,uint64_t b){return a>UINT64_MAX-b?UINT64_MAX:a+b;}
static uint64_t sub(uint64_t a,uint64_t b){return a>b?a-b:0;}
static uint64_t clock_of(aios_sessions *t) {
    uint64_t now;
    return t->platform.monotonic_ns(t->platform.context,&now)==0?now:0;
}
/* The lock is held on return if the answer is AIOS_OK. */
static int find(aios_sessions *t,aios_session h,node **out) {
    if(!t)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    rc=h.table_id!=t->id?AIOS_FOREIGN:aios_table_find(&t->nodes,h.slot,h.generation);
    if(rc!=AIOS_OK){bump(&t->stats.stale);return unlock(t,rc);}
    *out=NODE(t,h.slot);return AIOS_OK;
}
static aios_session handle(const aios_sessions *t,uint32_t i){return (aios_session){i,NODE(t,i)->at.generation,t->id};}

/* --- the table --------------------------------------------------------------------- */
int aios_sessions_defaults(aios_sessions_config *c,uint32_t size) {
    if(!c || size!=sizeof(*c))return AIOS_INVALID;
    memset(c,0,sizeof(*c));
    c->size=size;c->sessions=1024;c->links=4096;c->descriptors=512;c->descriptor_bytes=2048;
    c->saving_permille=125;c->store_bytes=64*MIB;c->object_bytes=64*MIB;
    c->half_life_ns=600*SECOND;c->min_residency_ns=30*SECOND;c->restore_interval_ns=SECOND;
    c->reclaim_below=AIOS_RELEVANCE_ONE/2;
    c->weight[AIOS_TOUCH_FOCUS]=AIOS_RELEVANCE_ONE*3/4;c->weight[AIOS_TOUCH_OPEN]=AIOS_RELEVANCE_ONE;
    c->weight[AIOS_TOUCH_INPUT]=AIOS_RELEVANCE_ONE;c->weight[AIOS_TOUCH_ACTIVATE]=AIOS_RELEVANCE_ONE;
    c->weight[AIOS_TOUCH_RESTORE]=AIOS_RELEVANCE_ONE;
    return AIOS_OK;
}
static int valid(const aios_sessions_config *c) {
    if(c->size!=sizeof(*c) || !c->sessions || c->sessions>AIOS_SESSIONS_MAX || c->links>AIOS_SESSION_LINKS_MAX ||
       c->descriptors>c->sessions || c->descriptor_bytes>65536 || (c->descriptors && !c->descriptor_bytes) ||
       c->saving_permille>=1000 || c->object_bytes>INT32_MAX || !c->half_life_ns || c->reserved ||
       c->reclaim_below>AIOS_RELEVANCE_ONE)return 0;
    for(int i=1;i<AIOS_TOUCH_KINDS;i++)if(c->weight[i]>AIOS_RELEVANCE_ONE)return 0;
    return 1;
}
static void dispose(aios_sessions *t) {
    if(t->mutex)t->platform.mutex_destroy(t->platform.context,t->mutex);
    AIOS_FREE(t->nodes.rows);AIOS_FREE(t->edges.rows);AIOS_FREE(t->places.rows);
    AIOS_FREE(t->descriptors);AIOS_FREE(t->index);AIOS_FREE(t);
}
int aios_sessions_create(const aios_platform *p,const aios_sessions_config *config,const aios_session_contract *contract,
                         const aios_codec *codec,aios_fms *fms,aios_sessions **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    aios_sessions_config c;(void)aios_sessions_defaults(&c,sizeof(c));
    if(config)c=*config;
    if(!codec)codec=aios_codec_builtin();
    if(!aios_valid_platform(p) || !p->monotonic_ns || !fms || !valid(&c) || (contract && contract->size!=sizeof(*contract)) ||
       codec->size!=sizeof(*codec) || !codec->compress || !codec->expand)return AIOS_INVALID;
    aios_sessions *t=AIOS_CALLOC(1,sizeof(*t));if(!t)return AIOS_NOMEM;
    t->platform=*p;t->config=c;t->codec=*codec;t->fms=fms;t->authority=aios_fms_authority(fms);
    if(contract)t->contract=*contract;
    aios_authority *a=t->authority;
    int attached=0,rc=AIOS_NOMEM;
    uint32_t buckets=1;
    while(buckets<c.sessions)buckets<<=1;
    t->mask=buckets-1;t->front=NONE;t->next_logical=1;
    if((rc=aios_table_create(&t->nodes,c.sessions,sizeof(node)))!=AIOS_OK ||
       (rc=aios_table_create(&t->edges,c.links?c.links:1,sizeof(edge)))!=AIOS_OK ||
       (rc=aios_table_create(&t->places,c.descriptors?c.descriptors:1,sizeof(blank)))!=AIOS_OK)goto fail;
    if(!(t->index=AIOS_CALLOC(buckets,sizeof(uint32_t))) ||
       (c.descriptors && !(t->descriptors=AIOS_CALLOC(c.descriptors,c.descriptor_bytes)))){rc=AIOS_NOMEM;goto fail;}
    for(uint32_t i=0;i<buckets;i++)t->index[i]=NONE;
    t->id=atomic_fetch_add_explicit(&next_sessions,1,memory_order_relaxed);
    if(!t->id || t->id==UINT64_MAX){rc=AIOS_OVERFLOW;goto fail;}
    if(p->mutex_create(p->context,&t->mutex)!=0){t->mutex=NULL;rc=AIOS_INTERNAL;goto fail;}
    aios_sessions_stats *s=&t->stats;
    s->capacity=c.sessions;s->links_capacity=c.links;s->store_limit_bytes=c.store_bytes;
    s->bytes_per_session=sizeof(node)+sizeof(uint32_t);s->bytes_per_link=sizeof(edge);
    s->bytes_per_descriptor=sizeof(blank)+c.descriptor_bytes;
    s->overhead_bytes=sizeof(*t)+(uint64_t)c.sessions*sizeof(node)+(uint64_t)buckets*sizeof(uint32_t)+
        (uint64_t)t->edges.capacity*sizeof(edge)+(uint64_t)t->places.capacity*sizeof(blank)+(uint64_t)c.descriptors*c.descriptor_bytes;
    rc=aios_authority_lock(a);if(rc!=AIOS_OK)goto fail;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->closing)rc=AIOS_REFUSED;
    else if(a->sessions)rc=AIOS_BUSY;
    else if(!a->ledger)rc=AIOS_INVALID;
    else {
        t->ledger=a->ledger;
        rc=aios_ledger_take(t->ledger,AIOS_MEMORY_RUNTIME_METADATA,s->overhead_bytes,&t->overhead);
        if(rc==AIOS_OK){a->sessions=t;attached=1;}
    }
    rc=aios_authority_unlock(a,rc);
    if(rc==AIOS_OK)rc=aios_ledger_commit(t->ledger,&t->overhead);
    if(rc!=AIOS_OK)goto fail;
    *out=t;return AIOS_OK;
fail:
    if(attached)a->sessions=NULL;
    if(t->overhead.serial)(void)aios_ledger_rollback(t->ledger,&t->overhead);
    dispose(t);
    return rc;
}
aios_sessions *aios_sessions_visit(aios_authority *a) {
    if(aios_authority_lock(a)!=AIOS_OK)return NULL;
    aios_sessions *t=a->sessions;
    if(t)a->spectators++;
    return aios_authority_unlock(a,AIOS_OK)==AIOS_OK?t:NULL;
}
void aios_sessions_leave(aios_authority *a) {
    if(aios_authority_lock(a)!=AIOS_OK)return;
    a->spectators--;
    (void)aios_authority_unlock(a,AIOS_OK);
}
/* The compressed state of a session that has some. */
static void drop_object(aios_sessions *t,node *e) {
    if(!e->object)return;
    AIOS_FREE(e->object);
    (void)aios_ledger_release(t->ledger,&e->reservation);
    t->stats.store_bytes-=e->object_bytes;t->stats.state_bytes-=e->state_bytes;t->stats.objects--;
    e->object=NULL;e->object_bytes=e->state_bytes=0;e->reservation=(aios_reservation){0};
}
int aios_sessions_destroy(aios_sessions *t) {
    if(!t)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    if(t->working)return unlock(t,AIOS_BUSY);
    aios_authority *a=t->authority;
    rc=aios_authority_lock(a);
    if(rc==AIOS_OK) {
        if(a->spectators)rc=AIOS_BUSY;else a->sessions=NULL;
        rc=aios_authority_unlock(a,rc);
    }
    if(rc==AIOS_OK)for(uint32_t i=0;i<t->nodes.capacity;i++)if(NODE(t,i)->at.used)drop_object(t,NODE(t,i));
    rc=unlock(t,rc);if(rc!=AIOS_OK)return rc;
    rc=aios_ledger_release(t->ledger,&t->overhead);if(rc!=AIOS_OK)return rc;
    dispose(t);
    return AIOS_OK;
}

/* --- sessions ------------------------------------------------------------------------ */
static uint32_t bucket(const aios_sessions *t,uint64_t logical) {
    return (uint32_t)((logical*UINT64_C(0x9e3779b97f4a7c15))>>32)&t->mask;
}
static uint32_t lookup(const aios_sessions *t,uint64_t logical) {
    uint32_t i=t->index[bucket(t,logical)];
    while(i!=NONE && NODE(t,i)->logical!=logical)i=NODE(t,i)->chain;
    return i;
}
static void name_it(node *e,const char *name) {
    memset(e->name,0,sizeof(e->name));
    for(uint32_t i=0;name && i<AIOS_SESSION_NAME && name[i];i++) {
        unsigned char c=(unsigned char)name[i];
        e->name[i]=(char)(c<0x20 || c==0x7f?'?':c);
    }
}
static uint32_t possible(const aios_session_contract *c) {
    uint32_t can=0;
    if(c->quiesce && c->resume)can|=AIOS_SESSION_CAN_QUIESCE;
    if(can && c->compact)can|=AIOS_SESSION_CAN_COMPACT;
    if(can && c->view && c->release && c->restore)can|=AIOS_SESSION_CAN_COMPRESS;
    if(can && c->release && c->restore)can|=AIOS_SESSION_CAN_RECONSTRUCT;
    return can;
}
static void count_state(aios_sessions *t,const node *e,int by) {
    t->stats.in_state[e->state]+=(uint32_t)by;
    if(DORMANT(e))t->stats.dormant+=(uint32_t)by;else t->stats.resident+=(uint32_t)by;
}
/* Whether a link of this one keeps its other end where it is. */
static int needs(const node *e,uint32_t relation) {
    return relation==AIOS_BOND_DEPENDS?e->state==AIOS_RESIDENCY_ACTIVE:relation==AIOS_BOND_PROTECTS && !DORMANT(e);
}
static void become(aios_sessions *t,node *e,uint32_t state) {
    if(e->state==state)return;
    for(uint32_t i=e->out;i!=NONE;i=EDGE(t,i)->out_next)
        if(needs(e,EDGE(t,i)->relation))NODE(t,EDGE(t,i)->to)->guards--;
    count_state(t,e,-1);
    e->state=(uint8_t)state;e->since_ns=clock_of(t);
    count_state(t,e,1);
    for(uint32_t i=e->out;i!=NONE;i=EDGE(t,i)->out_next)
        if(needs(e,EDGE(t,i)->relation))NODE(t,EDGE(t,i)->to)->guards++;
    bump(&t->stats.transitions);
}
static void remember(aios_sessions *t,node *e,uint64_t resident,uint64_t reclaimable,uint64_t shared) {
    if(shared>resident)shared=resident;
    if(reclaimable>resident)reclaimable=resident;
    t->stats.resident_bytes=add(sub(t->stats.resident_bytes,e->resident-e->shared),resident-shared);
    t->stats.reclaimable_bytes=add(sub(t->stats.reclaimable_bytes,e->reclaimable),reclaimable);
    e->resident=resident;e->reclaimable=reclaimable;e->shared=shared;
}
int aios_session_add(aios_sessions *t,const aios_session_spec *s,aios_session *out) {
    if(out)*out=(aios_session){0};
    if(!t || !out || !s || s->size!=sizeof(*s) || !s->kind || s->kind>=AIOS_SESSION_KINDS || (s->capabilities&~possible(&t->contract)) ||
       (s->flags&~(AIOS_SESSION_FLAGS&~AIOS_SESSION_FOREGROUND)))return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    uint64_t logical=s->logical;
    if(logical && lookup(t,logical)!=NONE)return unlock(t,AIOS_BUSY);
    if(!logical) {
        while(lookup(t,t->next_logical)!=NONE)t->next_logical++;      /* at most as often as there are sessions */
        logical=t->next_logical++;
    }
    uint32_t i=aios_table_take(&t->nodes);
    if(i==NONE){bump(&t->stats.capacity_refusals);return unlock(t,AIOS_NOMEM);}
    node *e=NODE(t,i);
    e->out=e->in=e->owner=e->descriptor=NONE;
    e->kind=(uint8_t)s->kind;e->state=AIOS_RESIDENCY_ACTIVE;e->capabilities=(uint8_t)s->capabilities;
    e->flags=s->flags;e->logical=logical;e->user=s->user;
    e->half_life=s->half_life_ns?s->half_life_ns:t->config.half_life_ns;
    e->restore_peak=s->restore_peak_bytes;e->restore_cost=s->restore_cost_ns;
    e->since_ns=e->touched_ns=clock_of(t);e->initial=t->config.weight[AIOS_TOUCH_OPEN];
    name_it(e,s->name);
    uint32_t b=bucket(t,logical);
    e->chain=t->index[b];t->index[b]=i;
    count_state(t,e,1);t->stats.registered++;bump(&t->stats.added);
    *out=handle(t,i);
    return unlock(t,AIOS_OK);
}
static void cut(aios_sessions *t,uint32_t i) {
    edge *k=EDGE(t,i);
    node *from=NODE(t,k->from),*to=NODE(t,k->to);
    if(k->out_before!=NONE)EDGE(t,k->out_before)->out_next=k->out_next;else from->out=k->out_next;
    if(k->out_next!=NONE)EDGE(t,k->out_next)->out_before=k->out_before;
    if(k->in_before!=NONE)EDGE(t,k->in_before)->in_next=k->in_next;else to->in=k->in_next;
    if(k->in_next!=NONE)EDGE(t,k->in_next)->in_before=k->in_before;
    from->outs--;to->ins--;
    if(needs(from,k->relation))to->guards--;
    if(k->relation==AIOS_BOND_OWNS)to->owner=NONE;
    aios_table_give(&t->edges,i);t->stats.links--;
}
static void forget_descriptor(aios_sessions *t,node *e) {
    if(e->descriptor==NONE)return;
    memset(t->descriptors+(size_t)e->descriptor*t->config.descriptor_bytes,0,t->config.descriptor_bytes);
    aios_table_give(&t->places,e->descriptor);t->stats.descriptors--;
    e->descriptor=NONE;e->descriptor_bytes=0;
}
int aios_session_retire(aios_sessions *t,aios_session h) {
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(e->working || e->guards)return unlock(t,AIOS_BUSY);
    while(e->out!=NONE)cut(t,e->out);
    while(e->in!=NONE)cut(t,e->in);
    drop_object(t,e);forget_descriptor(t,e);remember(t,e,0,0,0);
    uint32_t *at=&t->index[bucket(t,e->logical)];
    while(*at!=h.slot)at=&NODE(t,*at)->chain;
    *at=e->chain;
    if(t->front==h.slot)t->front=NONE;
    count_state(t,e,-1);t->stats.registered--;bump(&t->stats.retired);bump(&t->stats.transitions);
    aios_table_give(&t->nodes,h.slot);
    return unlock(t,AIOS_OK);
}
int aios_session_find(aios_sessions *t,uint64_t logical,aios_session *out) {
    if(out)*out=(aios_session){0};
    if(!t || !out || !logical)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    uint32_t i=lookup(t,logical);
    if(i==NONE)return unlock(t,AIOS_STALE);
    *out=handle(t,i);
    return unlock(t,AIOS_OK);
}
int aios_sessions_list(aios_sessions *t,uint32_t *cursor,aios_session *out,uint32_t capacity,uint32_t *count) {
    if(count)*count=0;
    if(!t || !cursor || !count || !out || !capacity)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    uint32_t i=*cursor,n=0;
    for(;i<t->nodes.capacity && n<capacity;i++)if(NODE(t,i)->at.used)out[n++]=handle(t,i);
    while(i<t->nodes.capacity && !NODE(t,i)->at.used)i++;
    *cursor=i<t->nodes.capacity?i:0;*count=n;
    return unlock(t,AIOS_OK);
}

/* --- links ----------------------------------------------------------------------------- */
/* Levels of owned ones below it, at most left+1. */
static uint32_t height(const aios_sessions *t,uint32_t i,uint32_t left) {
    uint32_t most=0;
    for(uint32_t k=NODE(t,i)->out;k!=NONE;k=EDGE(t,k)->out_next) {
        if(EDGE(t,k)->relation!=AIOS_BOND_OWNS)continue;
        if(!left)return 1;
        uint32_t n=1+height(t,EDGE(t,k)->to,left-1);
        if(n>most)most=n;
    }
    return most;
}
/* Whether from may own to. */
static int may_own(const aios_sessions *t,uint32_t from,uint32_t to) {
    uint32_t above=1;
    for(uint32_t i=from;i!=NONE;i=NODE(t,i)->owner)if(i==to || above++>AIOS_SESSION_DEPTH)return 0;
    return above+height(t,to,AIOS_SESSION_DEPTH)<=AIOS_SESSION_DEPTH+1;
}
int aios_session_relate(aios_sessions *t,aios_session from,aios_session_bond relation,aios_session to,aios_session_link *out) {
    if(out)*out=(aios_session_link){0};
    if(!out || (unsigned)relation<1 || (unsigned)relation>=AIOS_BOND_KINDS)return AIOS_INVALID;
    node *a;int rc=find(t,from,&a);if(rc!=AIOS_OK)return rc;
    if(to.table_id!=t->id)return unlock(t,AIOS_FOREIGN);
    rc=aios_table_find(&t->nodes,to.slot,to.generation);
    if(rc!=AIOS_OK){bump(&t->stats.stale);return unlock(t,rc);}
    node *b=NODE(t,to.slot);
    if(a==b)return unlock(t,AIOS_INVALID);
    /* Look from the side that has fewer. */
    int by_out=a->outs<=b->ins;
    for(uint32_t i=by_out?a->out:b->in;i!=NONE;i=by_out?EDGE(t,i)->out_next:EDGE(t,i)->in_next)
        if(EDGE(t,i)->from==from.slot && EDGE(t,i)->to==to.slot && EDGE(t,i)->relation==(uint32_t)relation)return unlock(t,AIOS_BUSY);
    if(relation==AIOS_BOND_OWNS) {
        if(b->owner!=NONE)return unlock(t,AIOS_BUSY);
        if(!may_own(t,from.slot,to.slot))return unlock(t,AIOS_INVALID);
    }
    uint32_t i=t->stats.links<t->config.links?aios_table_take(&t->edges):NONE;
    if(i==NONE){bump(&t->stats.capacity_refusals);return unlock(t,AIOS_NOMEM);}
    edge *k=EDGE(t,i);
    k->from=from.slot;k->to=to.slot;k->relation=(uint32_t)relation;
    k->out_before=k->in_before=NONE;k->out_next=a->out;k->in_next=b->in;
    if(a->out!=NONE)EDGE(t,a->out)->out_before=i;
    if(b->in!=NONE)EDGE(t,b->in)->in_before=i;
    a->out=b->in=i;a->outs++;b->ins++;
    if(relation==AIOS_BOND_OWNS)b->owner=from.slot;
    if(needs(a,k->relation))b->guards++;
    t->stats.links++;
    *out=(aios_session_link){i,k->at.generation,t->id};
    return unlock(t,AIOS_OK);
}
int aios_session_unrelate(aios_sessions *t,aios_session_link h) {
    if(!t)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    rc=h.table_id!=t->id?AIOS_FOREIGN:aios_table_find(&t->edges,h.slot,h.generation);
    if(rc==AIOS_OK)cut(t,h.slot);else bump(&t->stats.stale);
    return unlock(t,rc);
}
static int search(aios_sessions *t,aios_session h,uint32_t relation,int backwards,int far,aios_session *out,uint32_t capacity,uint32_t *count) {
    if(count)*count=0;
    if(!count || !out || !capacity || relation>=AIOS_BOND_KINDS)return AIOS_INVALID;
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(!++t->mark) {                           /* once in 2^32 searches */
        for(uint32_t i=0;i<t->nodes.capacity;i++)NODE(t,i)->mark=0;
        t->mark=1;
    }
    uint32_t n=0;
    if(far)out[n++]=h;
    e->mark=t->mark;
    for(uint32_t at=0;rc==AIOS_OK;at++) {      /* out is also the queue */
        for(uint32_t i=backwards?e->in:e->out;i!=NONE && rc==AIOS_OK;i=backwards?EDGE(t,i)->in_next:EDGE(t,i)->out_next) {
            const edge *k=EDGE(t,i);
            uint32_t other=backwards?k->from:k->to;
            if((relation && k->relation!=relation) || NODE(t,other)->mark==t->mark)continue;
            if(n==capacity)rc=AIOS_BUSY;
            else {NODE(t,other)->mark=t->mark;out[n++]=handle(t,other);}
        }
        if(!far || at+1>=n)break;
        e=NODE(t,out[at+1].slot);
    }
    *count=n;
    return unlock(t,rc);
}
int aios_session_neighbours(aios_sessions *t,aios_session h,uint32_t relation,int backwards,aios_session *out,uint32_t capacity,uint32_t *count) {
    return search(t,h,relation,backwards,0,out,capacity,count);
}
int aios_session_reach(aios_sessions *t,aios_session h,uint32_t relation,int backwards,aios_session *out,uint32_t capacity,uint32_t *count) {
    return search(t,h,relation,backwards,1,out,capacity,count);
}

/* --- facts ------------------------------------------------------------------------------- */
int aios_session_set_flags(aios_sessions *t,aios_session h,uint32_t set,uint32_t clear) {
    if(((set|clear)&~(AIOS_SESSION_FLAGS&~AIOS_SESSION_FOREGROUND)) || (set&clear))return AIOS_INVALID;
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    e->flags=(e->flags|set)&~clear;
    return unlock(t,AIOS_OK);
}
int aios_session_set_process(aios_sessions *t,aios_session h,int64_t pid,uint64_t started) {
    if(pid<0 || (pid && !started))return AIOS_INVALID;
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    e->pid=pid;e->started=pid?started:0;
    return unlock(t,AIOS_OK);
}
int aios_session_is_process(aios_sessions *t,aios_session h,int64_t pid,uint64_t started) {
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    rc=pid>0 && started && e->pid==pid && e->started==started?AIOS_OK:AIOS_STALE;
    if(rc!=AIOS_OK)bump(&t->stats.stale);
    return unlock(t,rc);
}
int aios_session_by_process(aios_sessions *t,int64_t pid,uint64_t started,aios_session *out) {
    if(out)*out=(aios_session){0};
    if(!t || !out || pid<=0 || !started)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    for(uint32_t i=0;i<t->nodes.capacity;i++) {
        const node *e=NODE(t,i);
        if(e->at.used && e->pid==pid && e->started==started){*out=handle(t,i);return unlock(t,AIOS_OK);}
    }
    return unlock(t,AIOS_STALE);
}
int aios_session_set_memory(aios_sessions *t,aios_session h,uint64_t resident,uint64_t reclaimable,uint64_t shared) {
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    remember(t,e,resident,reclaimable,shared);
    return unlock(t,AIOS_OK);
}
int aios_session_set_user(aios_sessions *t,aios_session h,void *user) {
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(e->working)return unlock(t,AIOS_BUSY);
    e->user=user;
    return unlock(t,AIOS_OK);
}
int aios_session_rename(aios_sessions *t,aios_session h,const char *name) {
    if(!name)return AIOS_INVALID;
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    name_it(e,name);
    return unlock(t,AIOS_OK);
}
int aios_session_describe(aios_sessions *t,aios_session h,const void *from,uint32_t bytes) {
    if(!from && bytes)return AIOS_INVALID;
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(bytes>t->config.descriptor_bytes)return unlock(t,AIOS_INVALID);
    /* It is all there is of one that is not resident, and being read while one is made anew. */
    if(e->working || (!bytes && e->state==AIOS_RESIDENCY_RECONSTRUCTIBLE))return unlock(t,AIOS_BUSY);
    if(!bytes){forget_descriptor(t,e);return unlock(t,AIOS_OK);}
    if(e->descriptor==NONE) {
        uint32_t i=t->config.descriptors?aios_table_take(&t->places):NONE;
        if(i==NONE){bump(&t->stats.capacity_refusals);return unlock(t,AIOS_NOMEM);}
        e->descriptor=i;t->stats.descriptors++;
    }
    unsigned char *to=t->descriptors+(size_t)e->descriptor*t->config.descriptor_bytes;
    memcpy(to,from,bytes);memset(to+bytes,0,t->config.descriptor_bytes-bytes);
    e->descriptor_bytes=bytes;
    return unlock(t,AIOS_OK);
}
int aios_session_descriptor(aios_sessions *t,aios_session h,void *to,uint32_t capacity,uint32_t *bytes) {
    if(bytes)*bytes=0;
    if(!bytes || (!to && capacity))return AIOS_INVALID;
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    *bytes=e->descriptor_bytes;
    if(e->descriptor_bytes>capacity)return unlock(t,AIOS_NOMEM);
    if(e->descriptor_bytes)memcpy(to,t->descriptors+(size_t)e->descriptor*t->config.descriptor_bytes,e->descriptor_bytes);
    return unlock(t,AIOS_OK);
}

/* --- relevance ----------------------------------------------------------------------------- */
static uint32_t relevance(const node *e,uint64_t now){return aios_relevance_after(e->initial,sub(now,e->touched_ns),e->half_life);}
static void touch(aios_sessions *t,node *e,uint32_t kind,uint64_t now) {
    uint32_t left=relevance(e,now),fresh=t->config.weight[kind];
    e->initial=left>fresh?left:fresh;e->touched_ns=now;e->touch=(uint8_t)kind;e->incompressible=0;
    if(e->state==AIOS_RESIDENCY_IDLE && !e->working)become(t,e,AIOS_RESIDENCY_ACTIVE);
}
static void touch_all(aios_sessions *t,uint32_t at,uint32_t kind) {
    uint64_t now=clock_of(t);
    node *e=NODE(t,at);
    for(uint32_t k=e->out,n=0;k!=NONE && n<64;k=EDGE(t,k)->out_next,n++)
        if(EDGE(t,k)->relation==AIOS_BOND_PRESENTS)touch(t,NODE(t,EDGE(t,k)->to),kind,now);
    for(uint32_t n=0;at!=NONE && n<=AIOS_SESSION_DEPTH;at=NODE(t,at)->owner,n++)touch(t,NODE(t,at),kind,now);
}
int aios_session_touched(aios_sessions *t,aios_session h,aios_session_touch kind) {
    if((unsigned)kind<1 || (unsigned)kind>=AIOS_TOUCH_KINDS)return AIOS_INVALID;
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    (void)e;touch_all(t,h.slot,(uint32_t)kind);
    return unlock(t,AIOS_OK);
}
int aios_session_focus(aios_sessions *t,aios_session h) {
    if(!t)return AIOS_INVALID;
    int none=!h.table_id && !h.slot && !h.generation;
    node *e=NULL;int rc=none?lock(t):find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(t->front!=NONE)NODE(t,t->front)->flags&=~AIOS_SESSION_FOREGROUND;
    t->front=none?NONE:h.slot;
    if(e){e->flags|=AIOS_SESSION_FOREGROUND;touch_all(t,h.slot,AIOS_TOUCH_FOCUS);}
    return unlock(t,AIOS_OK);
}

/* --- residency ------------------------------------------------------------------------------- */
#define ALWAYS (AIOS_SESSION_PINNED|AIOS_SESSION_FOREGROUND|AIOS_SESSION_DIRTY|AIOS_SESSION_BUSY|AIOS_SESSION_ESSENTIAL)
/* How far something may go that nobody asked for by name, as far as its relevance has a say. Who
 * matters now is left alone; when memory is really short he loses what can be made again but keeps
 * his state; in an emergency relevance decides nothing but the order. */
static uint32_t permitted(const aios_sessions *t,const node *e,uint64_t now) {
    aios_breaker_status b[AIOS_BREAKER_COUNT];
    if(relevance(e,now)<t->config.reclaim_below)return AIOS_RESIDENCY_RECONSTRUCTIBLE;
    if(aios_fms_get_breakers(t->fms,b)!=AIOS_OK)return AIOS_RESIDENCY_ACTIVE;
    if(b[AIOS_BREAKER_EMERGENCY].state==AIOS_BREAKER_OPEN)return AIOS_RESIDENCY_RECONSTRUCTIBLE;
    return b[AIOS_BREAKER_HARD].state==AIOS_BREAKER_OPEN?AIOS_RESIDENCY_COMPRESSED:AIOS_RESIDENCY_ACTIVE;
}
/* What speaks against taking it as far as deepest. */
static uint32_t protection(const aios_sessions *t,const node *e,uint32_t deepest,int unasked,uint64_t now) {
    uint32_t why=e->flags&ALWAYS;
    if(deepest>AIOS_RESIDENCY_COMPACTED)why|=e->flags&AIOS_SESSION_EXTERNAL;
    if(e->guards)why|=AIOS_PROTECTED_BY_DEPENDENT;
    if(!e->capabilities)why|=AIOS_PROTECTED_NO_CONTRACT;
    if(!unasked)return why;
    if(!(e->flags&AIOS_SESSION_AUTHORIZED))why|=AIOS_PROTECTED_UNAUTHORIZED;
    if(now<e->settled_ns)why|=AIOS_PROTECTED_BY_TIME;
    if(deepest>permitted(t,e,now))why|=AIOS_PROTECTED_RELEVANT;
    return why;
}
static uint32_t deepest_of(const aios_sessions *t,const node *e) {
    int external=(e->flags&AIOS_SESSION_EXTERNAL)!=0;
    if(!external && (e->capabilities&AIOS_SESSION_CAN_RECONSTRUCT) && e->descriptor_bytes)return AIOS_RESIDENCY_RECONSTRUCTIBLE;
    if(!external && (e->capabilities&AIOS_SESSION_CAN_COMPRESS) && t->config.store_bytes && !e->incompressible)return AIOS_RESIDENCY_COMPRESSED;
    if(e->capabilities&AIOS_SESSION_CAN_COMPACT)return AIOS_RESIDENCY_COMPACTED;
    return e->state;
}
/* The same for what nobody asked for: less, if less is permitted and it can do that. */
static uint32_t aim_of(const aios_sessions *t,const node *e,uint64_t now) {
    const uint32_t deepest=deepest_of(t,e),most=permitted(t,e,now);
    if(deepest<=most || most<AIOS_RESIDENCY_COMPACTED)return deepest;
    if((e->capabilities&AIOS_SESSION_CAN_COMPRESS) && t->config.store_bytes && !e->incompressible)return AIOS_RESIDENCY_COMPRESSED;
    return e->capabilities&AIOS_SESSION_CAN_COMPACT?AIOS_RESIDENCY_COMPACTED:deepest;
}
/* FNV-1a over eight bytes at a time. */
static uint64_t digest(const void *data,uint64_t bytes) {
    const unsigned char *p=data;uint64_t h=UINT64_C(0xcbf29ce484222325)^bytes,v;
    for(;bytes>=8;bytes-=8,p+=8){memcpy(&v,p,8);h=(h^v)*UINT64_C(0x100000001b3);h^=h>>29;}
    while(bytes--)h=(h^*p++)*UINT64_C(0x100000001b3);
    return h^(h>>32);
}
/* From begin on the session is this caller's alone, until finish. */
static void begin(aios_sessions *t,node *e){e->working=1;t->working++;}
static void finish(aios_sessions *t,node *e){e->working=0;t->working--;}
/* A mutex that failed: nobody may touch the table any more. */
#define GONE (-100)
static int away(aios_sessions *t){return unlock(t,AIOS_OK)==AIOS_OK?AIOS_OK:GONE;}
static int back(aios_sessions *t,int rc){return lock(t)==AIOS_OK?rc:GONE;}

static int measure(aios_sessions *t,node *e,aios_session h) {
    uint64_t resident=0,reclaimable=0;
    if(!t->contract.measure)return AIOS_OK;
    void *user=e->user;
    int rc=away(t);if(rc!=AIOS_OK)return rc;
    int told=t->contract.measure(t->contract.context,h,user,&resident,&reclaimable);
    rc=back(t,AIOS_OK);if(rc!=AIOS_OK)return rc;
    if(told==AIOS_OK)remember(t,e,resident,reclaimable,e->shared);
    return AIOS_OK;
}
typedef int (*act)(void *,aios_session,void *);
static int call(aios_sessions *t,node *e,aios_session h,act f) {
    void *user=e->user;
    int rc=away(t);if(rc!=AIOS_OK)return rc;
    rc=f(t->contract.context,h,user);
    if(rc<0)rc=AIOS_INTERNAL;
    return back(t,rc);
}
/* The state of a quiet session becomes a checked, compressed copy in the table. Its original
   is still there afterwards. */
static int pack(aios_sessions *t,node *e,aios_session h) {
    const void *state=NULL;uint64_t n=0,done=0;void *user=e->user;
    int rc=away(t);if(rc!=AIOS_OK)return rc;
    int shown=t->contract.view(t->contract.context,h,user,&state,&n);
    rc=back(t,shown);if(rc!=AIOS_OK)return rc==GONE?GONE:rc;
    if(!state || !n || n>t->config.object_bytes)return AIOS_REFUSED;
    uint64_t most=n-n/1000*t->config.saving_permille-n%1000*t->config.saving_permille/1000;
    uint64_t left=sub(t->config.store_bytes,t->stats.store_bytes+t->pending);
    if(most>left)most=left;
    if(!most){bump(&t->stats.refused_memory);return AIOS_REFUSED;}
    /* Room for the result, for the work, and for checking it. */
    const uint64_t scratch=t->codec.scratch_bytes,check=t->codec.verify?0:n,peak=most+scratch+check;
    t->pending+=most;
    rc=away(t);if(rc!=AIOS_OK)return rc;
    aios_reservation r;unsigned char *to=NULL,*work=NULL;
    int limited=most<n-n/1000*t->config.saving_permille-n%1000*t->config.saving_permille/1000,small=0;
    rc=aios_fms_claim(t->fms,AIOS_BREAKER_COMPRESSION,AIOS_MEMORY_COMPRESSED,peak,&r);
    int claimed=rc==AIOS_OK;
    if(claimed)rc=aios_ledger_commit(t->ledger,&r);
    if(rc==AIOS_OK) {
        to=AIOS_CALLOC(1,(size_t)most);
        work=scratch+check?AIOS_CALLOC(1,(size_t)(scratch>check?scratch:check)):NULL;
        if(!to || (scratch+check && !work))rc=AIOS_NOMEM;
    }
    if(rc==AIOS_OK) {
        rc=t->codec.compress(t->codec.context,state,n,to,most,work,&done);
        if(rc==AIOS_REFUSED)small=!limited;
        else if(rc==AIOS_OK && (!done || done>most))rc=AIOS_INTERNAL;
    }
    if(rc==AIOS_OK) {
        if(t->codec.verify)rc=t->codec.verify(t->codec.context,to,done,state,n);
        else if((rc=t->codec.expand(t->codec.context,to,done,work,n))==AIOS_OK && memcmp(work,state,(size_t)n)!=0)rc=AIOS_INTERNAL;
        if(rc!=AIOS_OK)rc=AIOS_INTERNAL;
    }
    AIOS_FREE(work);
    uint64_t sum=rc==AIOS_OK?digest(state,n):0;
    if(rc==AIOS_OK) {
        void *smaller=AIOS_SHRINK(to,(size_t)done);
        if(smaller)to=smaller;
        rc=aios_ledger_shrink(t->ledger,&r,done);
    }
    if(rc!=AIOS_OK) {
        AIOS_FREE(to);
        if(claimed && aios_ledger_release(t->ledger,&r)!=AIOS_OK)(void)aios_ledger_rollback(t->ledger,&r);
    }
    int seen=back(t,AIOS_OK);
    if(seen!=AIOS_OK) {
        /* Nobody knows of the copy yet. */
        if(rc==AIOS_OK){AIOS_FREE(to);(void)aios_ledger_release(t->ledger,&r);}
        return seen;
    }
    t->pending-=most;
    if(claimed && peak>t->stats.peak_scratch_bytes)t->stats.peak_scratch_bytes=peak;
    if(rc!=AIOS_OK) {
        if(small){e->incompressible=1;bump(&t->stats.incompressible);}
        else if(rc==AIOS_REFUSED || rc==AIOS_NOMEM){bump(&t->stats.refused_memory);rc=AIOS_REFUSED;}
        return rc;
    }
    e->object=to;e->object_bytes=done;e->state_bytes=n;e->sum=sum;e->reservation=r;
    t->stats.store_bytes+=done;t->stats.state_bytes+=n;t->stats.objects++;bump(&t->stats.compressions);
    return AIOS_OK;
}
/* One session, which the caller has to itself, down to target or as far as it goes. */
static int descend(aios_sessions *t,node *e,aios_session h,uint32_t target) {
    const uint32_t can=e->capabilities;
    const uint64_t before=e->resident,touched=e->touched_ns;
    int rc=AIOS_OK;
    if(e->state==AIOS_RESIDENCY_ACTIVE)become(t,e,AIOS_RESIDENCY_IDLE);
    if(target==AIOS_RESIDENCY_IDLE)return AIOS_OK;
    int possible_at_all=target==AIOS_RESIDENCY_QUIESCED?(can&AIOS_SESSION_CAN_QUIESCE)!=0:
        target==AIOS_RESIDENCY_COMPACTED?(can&AIOS_SESSION_CAN_COMPACT)!=0:
        target==AIOS_RESIDENCY_COMPRESSED?(can&AIOS_SESSION_CAN_COMPRESS) && !e->incompressible:
        (can&AIOS_SESSION_CAN_RECONSTRUCT) && e->descriptor_bytes;
    if(!possible_at_all)return AIOS_REFUSED;
#define SETTLED(call) do{rc=(call);if(rc==GONE)return GONE;}while(0)
    if(e->state==AIOS_RESIDENCY_IDLE) {
        SETTLED(call(t,e,h,t->contract.quiesce));
        if(rc!=AIOS_OK)return rc==AIOS_BUSY?AIOS_BUSY:AIOS_REFUSED;
        become(t,e,AIOS_RESIDENCY_QUIESCED);
    }
    /* Whoever has been touched since is wanted after all, and what has become dirty stays. */
#define WANTED (e->touched_ns!=touched || (e->flags&ALWAYS) || e->guards)
    if(target>=AIOS_RESIDENCY_COMPACTED && e->state==AIOS_RESIDENCY_QUIESCED && (can&AIOS_SESSION_CAN_COMPACT) && !WANTED) {
        SETTLED(call(t,e,h,t->contract.compact));
        if(rc==AIOS_OK){become(t,e,AIOS_RESIDENCY_COMPACTED);SETTLED(measure(t,e,h));}
        else rc=AIOS_REFUSED;
    }
    if(rc==AIOS_OK && target==AIOS_RESIDENCY_COMPRESSED && e->state<AIOS_RESIDENCY_COMPRESSED && !WANTED) {
        SETTLED(pack(t,e,h));
        if(rc==AIOS_OK) {
            if(WANTED)rc=AIOS_BUSY;
            else SETTLED(call(t,e,h,t->contract.release));
            if(rc==AIOS_OK){become(t,e,AIOS_RESIDENCY_COMPRESSED);remember(t,e,0,0,0);}
            else drop_object(t,e);
        }
    }
    if(rc==AIOS_OK && target==AIOS_RESIDENCY_RECONSTRUCTIBLE && !WANTED) {
        if(e->state<AIOS_RESIDENCY_COMPRESSED)SETTLED(call(t,e,h,t->contract.release));
        if(rc==AIOS_OK){drop_object(t,e);become(t,e,AIOS_RESIDENCY_RECONSTRUCTIBLE);remember(t,e,0,0,0);}
    }
    if(e->state<target && rc==AIOS_OK)rc=AIOS_BUSY;       /* wanted */
    /* Standing still without having given anything back helps nobody. */
    if(rc!=AIOS_OK && e->state==AIOS_RESIDENCY_QUIESCED) {
        int woken=call(t,e,h,t->contract.resume);
        if(woken==GONE)return GONE;
        if(woken==AIOS_OK)become(t,e,e->touched_ns!=touched?AIOS_RESIDENCY_ACTIVE:AIOS_RESIDENCY_IDLE);
    }
    if(e->resident<before)t->stats.reclaimed_bytes=add(t->stats.reclaimed_bytes,before-e->resident);
    return rc==AIOS_OK || rc==AIOS_BUSY?rc:rc==AIOS_REFUSED?AIOS_REFUSED:AIOS_INTERNAL;
#undef WANTED
#undef SETTLED
}
/* The lock is held, and given back. */
static int take_from(aios_sessions *t,node *e,aios_session h,uint32_t target,int unasked,aios_residency *reached,uint64_t *gave) {
    int rc;
    if(e->working)return unlock(t,AIOS_BUSY);
    if(e->state>=target || protection(t,e,target,unasked,clock_of(t))) {
        rc=e->state>=target?AIOS_OK:AIOS_REFUSED;
        if(rc!=AIOS_OK && target==AIOS_RESIDENCY_IDLE && !(e->flags&(AIOS_SESSION_FOREGROUND|AIOS_SESSION_BUSY))) {
            become(t,e,AIOS_RESIDENCY_IDLE);   /* that takes nothing */
            rc=AIOS_OK;
        }
        if(rc!=AIOS_OK){bump(&t->stats.refused_protected);bump(&t->stats.invalid_transitions);}
        if(reached)*reached=(aios_residency)e->state;
        return unlock(t,rc);
    }
    begin(t,e);
    if(measure(t,e,h)==GONE)return AIOS_INTERNAL;
    uint64_t before=add(e->resident,e->object_bytes);
    rc=descend(t,e,h,target);
    if(rc==GONE)return AIOS_INTERNAL;
    finish(t,e);
    if(gave)*gave=sub(before,add(e->resident,e->object_bytes));
    if(reached)*reached=(aios_residency)e->state;
    return unlock(t,rc);
}
int aios_session_shrink(aios_sessions *t,aios_session h,aios_residency target,aios_residency *reached) {
    if(reached)*reached=AIOS_RESIDENCY_NONE;
    if((int)target<AIOS_RESIDENCY_IDLE || (int)target>AIOS_RESIDENCY_RECONSTRUCTIBLE)return AIOS_INVALID;
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    return take_from(t,e,h,(uint32_t)target,0,reached,NULL);
}
/* Expanded, compared with what it was, and handed over. The compressed copy stays until then. */
static int unpack(aios_sessions *t,node *e,aios_session h) {
    void *user=e->user;const void *from=e->object;
    const uint64_t bytes=e->object_bytes,sum=e->sum,small=t->config.descriptor_bytes;
    const int anew=e->state==AIOS_RESIDENCY_RECONSTRUCTIBLE;
    const uint64_t n=anew?e->descriptor_bytes:e->state_bytes,peak=add(anew?small:n,e->restore_peak);
    /* A descriptor stays where it is while its session is working. */
    if(anew)from=t->descriptors+(size_t)e->descriptor*t->config.descriptor_bytes;
    int rc=away(t);if(rc!=AIOS_OK)return rc;
    aios_reservation r;unsigned char *to=NULL;
    rc=aios_fms_claim(t->fms,AIOS_BREAKER_RESTORATION,AIOS_MEMORY_COMPRESSED,peak,&r);
    int claimed=rc==AIOS_OK,tried=0;
    if(claimed)rc=aios_ledger_commit(t->ledger,&r);
    if(rc==AIOS_OK && !anew) {
        to=AIOS_CALLOC(1,(size_t)n);
        if(!to)rc=AIOS_NOMEM;
        else if(t->codec.expand(t->codec.context,from,bytes,to,n)!=AIOS_OK || digest(to,n)!=sum)rc=AIOS_INTERNAL;
    }
    if(rc==AIOS_OK){tried=1;rc=t->contract.restore(t->contract.context,h,user,anew?from:to,n);if(rc<0)rc=AIOS_INTERNAL;}
    AIOS_FREE(to);
    if(claimed && aios_ledger_release(t->ledger,&r)!=AIOS_OK)(void)aios_ledger_rollback(t->ledger,&r);
    int seen=back(t,AIOS_OK);if(seen!=AIOS_OK)return seen;
    if(claimed && peak>t->stats.peak_restore_bytes)t->stats.peak_restore_bytes=peak;
    if(rc!=AIOS_OK) {
        if(!claimed || rc==AIOS_NOMEM){bump(&t->stats.refused_memory);rc=AIOS_REFUSED;}
        else {if(e->failures<UINT32_MAX)e->failures++;bump(&t->stats.restore_failures);}
        (void)tried;
        return rc;
    }
    drop_object(t,e);
    return AIOS_OK;
}
int aios_session_wake(aios_sessions *t,aios_session h) {
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(e->working)return unlock(t,AIOS_BUSY);
    uint64_t now=clock_of(t);
    const int gone=DORMANT(e);
    if(gone && e->woken_ns && now-e->woken_ns<t->config.restore_interval_ns)return unlock(t,AIOS_BUSY);
    if(e->state>AIOS_RESIDENCY_IDLE) {
        begin(t,e);
        rc=gone?unpack(t,e,h):call(t,e,h,t->contract.resume);
        if(rc==AIOS_OK)rc=measure(t,e,h);
        if(rc==GONE)return AIOS_INTERNAL;
        finish(t,e);
        if(rc!=AIOS_OK)return unlock(t,rc);
        if(gone) {
            now=clock_of(t);
            uint64_t wait=t->config.min_residency_ns;
            e->streak=(uint8_t)(e->woken_ns && now-e->woken_ns<add(add(wait,wait<<2),wait<<1)+wait?e->streak<6?e->streak+1:6:0);
            e->woken_ns=now;e->settled_ns=add(now,wait<<e->streak);
            if(e->restorations<UINT32_MAX)e->restorations++;
            bump(&t->stats.restorations);
        }
    }
    become(t,e,AIOS_RESIDENCY_ACTIVE);
    touch_all(t,h.slot,AIOS_TOUCH_RESTORE);
    return unlock(t,AIOS_OK);
}
/* What it would give back; of a compressed one that is its place in the store. */
static uint64_t gives(const node *e,uint32_t deepest) {
    return deepest>=AIOS_RESIDENCY_COMPRESSED?add(e->resident-e->shared,e->object_bytes):e->reclaimable;
}
/* Much memory, little relevance, quickly made again. */
static uint64_t priority(const node *e,uint32_t r,uint32_t deepest) {
    uint64_t kib=add(gives(e,deepest),1023)>>10;
    if(kib>>40)kib=UINT64_C(1)<<40;
    return kib*(AIOS_RELEVANCE_ONE+1-r)/(1+e->restore_cost/(64*UINT64_C(1000000)));
}
/* limit: how far the caller would go; who is there already is not asked. */
static uint32_t rank(aios_sessions *t,aios_session_candidate *out,uint32_t capacity,uint32_t limit) {
    uint64_t now=clock_of(t);uint32_t n=0;
    for(uint32_t i=0;i<t->nodes.capacity;i++) {
        const node *e=NODE(t,i);
        if(!e->at.used || e->working)continue;
        uint32_t deepest=aim_of(t,e,now);
        if((deepest<limit?deepest:limit)<=e->state || deepest<AIOS_RESIDENCY_COMPACTED || protection(t,e,deepest,1,now))continue;
        uint32_t r=relevance(e,now);
        uint64_t p=priority(e,r,deepest);
        if(!p)continue;
        uint32_t at=n;
        while(at && (out[at-1].priority<p || (out[at-1].priority==p && out[at-1].logical>e->logical)))at--;
        if(at==capacity)continue;
        if(n<capacity)n++;
        memmove(&out[at+1],&out[at],(n-1-at)*sizeof(*out));
        out[at]=(aios_session_candidate){handle(t,i),e->logical,gives(e,deepest),p,r,deepest};
    }
    return n;
}
int aios_sessions_rank(aios_sessions *t,aios_session_candidate *out,uint32_t capacity,uint32_t *count) {
    if(count)*count=0;
    if(!t || !count || !out || !capacity)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    *count=rank(t,out,capacity,AIOS_RESIDENCY_RECONSTRUCTIBLE);
    return unlock(t,AIOS_OK);
}
int aios_sessions_reclaim(aios_sessions *t,uint64_t bytes,uint32_t most,aios_residency deepest,aios_reclaim_result *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!t || !out || !most || (int)deepest<AIOS_RESIDENCY_COMPACTED || (int)deepest>AIOS_RESIDENCY_RECONSTRUCTIBLE)return AIOS_INVALID;
    aios_session_candidate c[CHOICE];uint32_t n;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    n=rank(t,c,most<CHOICE?most:CHOICE,(uint32_t)deepest);rc=unlock(t,AIOS_OK);
    for(uint32_t i=0;i<n && rc==AIOS_OK && out->reclaimed_bytes<bytes;i++) {
        node *e;uint64_t gave=0;
        rc=find(t,c[i].session,&e);
        if(rc==AIOS_STALE){rc=AIOS_OK;continue;}
        if(rc!=AIOS_OK)break;
        out->considered++;
        uint32_t target=c[i].deepest<(uint32_t)deepest?c[i].deepest:(uint32_t)deepest;
        /* What can only be made anew, or only be compacted, when that is as far as it may go. */
        if(target==AIOS_RESIDENCY_COMPRESSED && !(e->capabilities&AIOS_SESSION_CAN_COMPRESS))target=AIOS_RESIDENCY_COMPACTED;
        if(target==AIOS_RESIDENCY_COMPACTED && !(e->capabilities&AIOS_SESSION_CAN_COMPACT)){out->refused++;rc=unlock(t,AIOS_OK);continue;}
        rc=take_from(t,e,c[i].session,target,1,NULL,&gave);
        if(rc==AIOS_OK){out->shrunk++;out->reclaimed_bytes=add(out->reclaimed_bytes,gave);}
        else if(rc==AIOS_REFUSED || rc==AIOS_BUSY){out->refused++;rc=AIOS_OK;}
    }
    return rc;
}
int aios_sessions_age(aios_sessions *t,uint64_t after,uint32_t *changed) {
    if(changed)*changed=0;
    if(!t || !changed)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    uint64_t now=clock_of(t);
    for(uint32_t i=0;i<t->nodes.capacity;i++) {
        node *e=NODE(t,i);
        if(!e->at.used || e->working || e->state!=AIOS_RESIDENCY_ACTIVE || (e->flags&(AIOS_SESSION_FOREGROUND|AIOS_SESSION_BUSY)) ||
           sub(now,e->touched_ns)<after)continue;
        become(t,e,AIOS_RESIDENCY_IDLE);(*changed)++;
    }
    return unlock(t,AIOS_OK);
}

/* --- looking ------------------------------------------------------------------------------------ */
int aios_session_get(aios_sessions *t,aios_session h,aios_session_view *v,uint32_t size) {
    if(!v || size!=sizeof(*v))return AIOS_INVALID;
    memset(v,0,sizeof(*v));
    node *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    uint64_t now=clock_of(t);
    v->id=h;v->logical=e->logical;memcpy(v->name,e->name,sizeof(v->name));
    v->kind=e->kind;v->state=e->state;v->capabilities=e->capabilities;v->flags=e->flags;
    v->protection=DORMANT(e)?0:protection(t,e,aim_of(t,e,now),1,now);v->relevance=relevance(e,now);v->last_touch=e->touch;
    v->links_out=e->outs;v->links_in=e->ins;v->active_dependents=e->guards;
    v->restorations=e->restorations;v->failures=e->failures;v->pid=e->pid;v->started=e->started;
    v->resident_bytes=e->resident;v->reclaimable_bytes=e->reclaimable;v->shared_bytes=e->shared;
    v->state_bytes=e->state_bytes;v->compressed_bytes=e->object_bytes;v->restore_peak_bytes=e->restore_peak;
    v->descriptor_bytes=e->descriptor_bytes;v->incompressible=e->incompressible;
    v->now_ns=now;v->since_ns=e->since_ns;v->touched_ns=e->touched_ns;
    return unlock(t,AIOS_OK);
}
int aios_sessions_get_stats(aios_sessions *t,aios_sessions_stats *out,uint32_t size) {
    if(!out || size!=sizeof(*out))return AIOS_INVALID;
    memset(out,0,sizeof(*out));
    if(!t)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    *out=t->stats;
    return unlock(t,AIOS_OK);
}
#define NAMED(table,i) ((i)<sizeof(table)/sizeof(table[0])?table[i]:"unknown")
const char *aios_session_kind_name(uint32_t i) {
    static const char *const names[]={"none","application","instance","process","process_group","window","document","browser","website","resource","descriptor"};
    return NAMED(names,i);
}
const char *aios_residency_name(uint32_t i) {
    static const char *const names[]={"none","active","idle","quiesced","compacted","compressed","reconstructible","retired"};
    return NAMED(names,i);
}
const char *aios_bond_name(uint32_t i) {
    static const char *const names[]={"none","owns","depends","shares","presents","executes","restores","protects"};
    return NAMED(names,i);
}
