/* Managed workloads: the states of processes that others run. One lock guards the table; no
 * function of the adapter is called while it is held. Whoever is at a workload alone has
 * marked it working, whoever uses one of its links has marked that used. */
#include "internal.h"
#include "aios/context.h"
#include "link.h"
#include <string.h>

#define SECOND UINT64_C(1000000000)
#define SOON UINT64_C(1000000)         /* between looks at something that is about to be over */
#define AGAIN UINT64_C(50000000)       /* between two attempts to kill */
#define CHUNK 2048u
#define ROUNDS 8                       /* reads of a diagnostic stream at one go */
#define LAST_ROUNDS 64                 /* of one whose process is over: more than a pipe holds */
#define LINE 64u

enum {IDLE=0,ASKED=1,TELLING=2};       /* a link: nothing, waiting for an answer, for the end of writing */
typedef struct {
    aios_link link;
    aios_workloads *table;uint32_t slot,index;
    uint32_t state,used,given_up;
    uint64_t answer_by,goal,expired;   /* goal: frames sent when the present one is */
    aios_link_status seen;             /* as whoever used it last has left it */
} lane;
typedef struct {
    unsigned char *text;uint32_t at,have;
    uint64_t total,dropped,dropped_lines;
} tail;
typedef struct {
    aios_place at;
    uint32_t state,cause,working,users;
    aios_workload_spec spec;char name[AIOS_WORKLOAD_NAME+1],ready_line[LINE];
    aios_drone context;int pinned;
    aios_reservation reservation;uint64_t drawn,reclaimed;
    void *process;
    aios_workload_observation seen;uint64_t measured_ns;
    aios_workload_usage usage;uint32_t credit;             /* credit: its part of managed_milli */
    uint64_t since_ns,until_ns,again_ns;
    int ready,escalate,asked,killed,frozen,overdue;
    aios_ticket ticket;uint32_t outstanding,answered;      /* held while any request is outstanding */
    uint32_t ready_bytes,line_bytes;
    char line[LINE];
    lane lanes[AIOS_WORKLOAD_LINKS];
    tail out[AIOS_WORKLOAD_OUTPUTS];
} load;
struct aios_workloads {
    aios_platform platform;void *mutex;
    aios_workloads_config config;aios_workload_adapter adapter;
    aios_authority *authority;aios_registry *registry;aios_ledger *ledger;
    uint64_t id;
    aios_table table;
    unsigned char *storage;uint64_t each;  /* buffers; bytes of them for one place */
    aios_reservation overhead;
    aios_workloads_stats stats;
    uint64_t credit;
};
static atomic_uint_fast64_t next_workloads=1;

#define LOAD(t,i) ((load*)(t)->table.rows+(i))
#define ONE(state) (1u<<(state))
#define BEFORE_START (ONE(AIOS_WORKLOAD_REGISTERED)|ONE(AIOS_WORKLOAD_ADMITTED))
#define AT_WORK (ONE(AIOS_WORKLOAD_STARTING)|ONE(AIOS_WORKLOAD_RUNNING)|ONE(AIOS_WORKLOAD_DRAINING))
#define ALIVE (AT_WORK|ONE(AIOS_WORKLOAD_STOPPING)|ONE(AIOS_WORKLOAD_CLEARING))
#define DONE (ONE(AIOS_WORKLOAD_ENDED)|ONE(AIOS_WORKLOAD_FAILED))
#define IN(e,states) (ONE((e)->state)&(states))

static int lock(aios_workloads *t){return t->platform.mutex_lock(t->platform.context,t->mutex)==0?AIOS_OK:AIOS_INTERNAL;}
static int unlock(aios_workloads *t,int rc){return t->platform.mutex_unlock(t->platform.context,t->mutex)==0?rc:AIOS_INTERNAL;}
/* Around a call to the adapter. GONE: a mutex has failed, and nobody may touch the table any more. */
#define GONE (-100)
static int away(aios_workloads *t){return unlock(t,AIOS_OK)==AIOS_OK?AIOS_OK:GONE;}
static int back(aios_workloads *t){return lock(t)==AIOS_OK?AIOS_OK:GONE;}
static int leave(aios_workloads *t,int rc){return rc==GONE?AIOS_INTERNAL:unlock(t,rc);}
static void bump(uint64_t *c){if(*c<UINT64_MAX)(*c)++;}
static uint64_t later(uint64_t a,uint64_t b){return a>UINT64_MAX-b?UINT64_MAX:a+b;}
static uint64_t clock_of(aios_workloads *t) {
    uint64_t now;
    return t->platform.monotonic_ns(t->platform.context,&now)==0?now:0;
}
static void sooner(uint64_t *next,uint64_t ns){if(ns<*next)*next=ns;}

/* The lock is held on return if the answer is AIOS_OK. */
static int find(aios_workloads *t,aios_workload h,load **out) {
    if(!t)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    rc=h.table_id!=t->id?AIOS_FOREIGN:aios_table_find(&t->table,h.slot,h.generation);
    if(rc!=AIOS_OK)return unlock(t,rc);
    *out=LOAD(t,h.slot);return AIOS_OK;
}
static int illegal(aios_workloads *t) {
    bump(&t->stats.invalid_transitions);
    return unlock(t,AIOS_INVALID);
}
static void become(aios_workloads *t,load *e,uint32_t state) {
    e->state=state;e->since_ns=clock_of(t);bump(&t->stats.transitions);
}
static void because(load *e,uint32_t cause){if(e->cause==AIOS_CAUSE_NONE)e->cause=cause;}

/* --- the table ---------------------------------------------------------------- */
void aios_workloads_defaults(aios_workloads_config *c) {
    if(!c)return;
    *c=(aios_workloads_config){8,2,AIOS_LINK_FRAME_MAX-AIOS_LINK_PREFIX,4096,UINT64_C(100000000)};
}
static void dispose(aios_workloads *t) {
    if(t->mutex)t->platform.mutex_destroy(t->platform.context,t->mutex);
    AIOS_FREE(t->storage);AIOS_FREE(t->table.rows);AIOS_FREE(t);
}
int aios_workloads_create(const aios_platform *p,const aios_workloads_config *config,
                          const aios_workload_adapter *adapter,aios_authority *a,aios_workloads **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    aios_workloads_config c;aios_workloads_defaults(&c);
    if(config)c=*config;
    if(!aios_valid_platform(p) || !p->monotonic_ns || !a || !adapter || (adapter->size!=sizeof(*adapter) && adapter->size!=AIOS_WORKLOAD_ADAPTER_FIRST) ||
       !adapter->start || !adapter->observe || !adapter->ask || !adapter->read || !adapter->write || !adapter->clear ||
       !c.capacity || c.capacity>AIOS_WORKLOADS_MAX || c.links>AIOS_WORKLOAD_LINKS ||
       (c.links && (!c.payload_bytes || c.payload_bytes>AIOS_LINK_FRAME_MAX-AIOS_LINK_PREFIX)) ||
       c.output_bytes<256 || c.output_bytes>65536)return AIOS_INVALID;
    aios_workloads *t=AIOS_CALLOC(1,sizeof(*t));if(!t)return AIOS_NOMEM;
    t->platform=*p;t->config=c;memcpy(&t->adapter,adapter,adapter->size);t->authority=a;
    t->each=(uint64_t)c.links*2*(AIOS_LINK_PREFIX+c.payload_bytes)+(uint64_t)AIOS_WORKLOAD_OUTPUTS*c.output_bytes;
    int attached=0,rc=aios_table_create(&t->table,c.capacity,sizeof(load));
    if(rc!=AIOS_OK)goto fail;
    if(!(t->storage=AIOS_CALLOC(c.capacity,(size_t)t->each))){rc=AIOS_NOMEM;goto fail;}
    t->id=atomic_fetch_add_explicit(&next_workloads,1,memory_order_relaxed);
    if(!t->id || t->id==UINT64_MAX){rc=AIOS_OVERFLOW;goto fail;}
    if(p->mutex_create(p->context,&t->mutex)!=0){t->mutex=NULL;rc=AIOS_INTERNAL;goto fail;}
    t->stats.capacity=c.capacity;
    t->stats.bytes_per_workload=sizeof(load)+t->each;
    t->stats.overhead_bytes=sizeof(*t)+c.capacity*t->stats.bytes_per_workload;
    rc=aios_authority_lock(a);if(rc!=AIOS_OK)goto fail;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->closing)rc=AIOS_REFUSED;
    else if(a->workloads)rc=AIOS_BUSY;
    else if(!a->registry || !a->ledger)rc=AIOS_INVALID;
    else {
        t->registry=a->registry;t->ledger=a->ledger;
        rc=aios_ledger_take(t->ledger,AIOS_MEMORY_RUNTIME_METADATA,t->stats.overhead_bytes,&t->overhead);
        if(rc==AIOS_OK){a->workloads=t;attached=1;}
    }
    rc=aios_authority_unlock(a,rc);
    if(rc==AIOS_OK)rc=aios_ledger_commit(t->ledger,&t->overhead);
    if(rc!=AIOS_OK)goto fail;
    *out=t;return AIOS_OK;
fail:
    if(attached)a->workloads=NULL;
    if(t->overhead.serial)(void)aios_ledger_rollback(t->ledger,&t->overhead);
    dispose(t);
    return rc;
}
int aios_workloads_destroy(aios_workloads *t) {
    if(!t)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    if(t->table.count)return unlock(t,AIOS_BUSY);
    aios_authority *a=t->authority;
    rc=aios_authority_lock(a);
    if(rc==AIOS_OK) {
        if(a->onlookers)rc=AIOS_BUSY;
        else a->workloads=NULL;
        rc=aios_authority_unlock(a,rc);
    }
    rc=unlock(t,rc);if(rc!=AIOS_OK)return rc;
    rc=aios_ledger_release(t->ledger,&t->overhead);if(rc!=AIOS_OK)return rc;
    dispose(t);
    return AIOS_OK;
}
aios_workloads *aios_workloads_visit(aios_authority *a) {
    if(aios_authority_lock(a)!=AIOS_OK)return NULL;
    aios_workloads *t=a->workloads;
    if(t)a->onlookers++;
    return aios_authority_unlock(a,AIOS_OK)==AIOS_OK?t:NULL;
}
void aios_workloads_leave(aios_authority *a) {
    if(aios_authority_lock(a)!=AIOS_OK)return;
    a->onlookers--;
    (void)aios_authority_unlock(a,AIOS_OK);
}

/* --- registration --------------------------------------------------------------- */
static size_t text_length(const char *s,size_t most,int (*fits)(char)) {
    size_t n=0;
    while(n<=most && s[n]){if(!fits(s[n]))return 0;n++;}
    return n<=most?n:0;
}
static int in_name(char c){return (c>='a' && c<='z') || (c>='0' && c<='9') || c=='-';}
static int in_line(char c){return c>=0x20 && c<0x7f;}
static int no_read(void *c,void *to,uint32_t n,uint32_t *done){(void)c;(void)to;(void)n;(void)done;return AIOS_LOST;}
static int no_write(void *c,const void *from,uint32_t n,uint32_t *done){(void)c;(void)from;(void)n;(void)done;return AIOS_LOST;}
static int valid(const aios_workloads *t,const aios_workload_spec *s) {
    static const aios_link_io none={NULL,no_read,no_write};
    if(!s->name || !text_length(s->name,AIOS_WORKLOAD_NAME,in_name) || !s->reserve_bytes ||
       s->ceiling_bytes>s->reserve_bytes || s->links>t->config.links || s->ready>AIOS_READY_DECLARED || !s->ready_ns ||
       !s->stop || (s->stop&~(AIOS_STOP_BY_INPUT|AIOS_STOP_BY_SIGNAL)) ||
       (s->ready==AIOS_READY_LINE)!=(s->ready_line!=NULL) ||
       (s->ready_line && !text_length(s->ready_line,LINE-1,in_line)))return 0;
    for(uint32_t i=0;i<s->links;i++)
        if(!aios_link_valid(&s->link[i],&none) || s->link[i].payload_max>t->config.payload_bytes)return 0;
    return 1;
}
int aios_workload_register(aios_workloads *t,const aios_workload_spec *s,aios_workload *out) {
    if(out)*out=(aios_workload){0};
    if(!t || !s || !out || !valid(t,s))return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    uint32_t i=aios_table_take(&t->table);
    if(i==AIOS_TABLE_NONE)return unlock(t,AIOS_BUSY);
    load *e=LOAD(t,i);
    e->spec=*s;
    memcpy(e->name,s->name,text_length(s->name,AIOS_WORKLOAD_NAME,in_name));e->spec.name=e->name;
    if(s->ready_line) {
        e->ready_bytes=(uint32_t)text_length(s->ready_line,LINE-1,in_line);
        memcpy(e->ready_line,s->ready_line,e->ready_bytes);e->spec.ready_line=e->ready_line;
    }
    if(!e->spec.ceiling_bytes)e->spec.ceiling_bytes=s->reserve_bytes;
    unsigned char *room=t->storage+(size_t)t->each*i;
    for(uint32_t k=0;k<AIOS_WORKLOAD_OUTPUTS;k++,room+=t->config.output_bytes)e->out[k].text=room;
    become(t,e,AIOS_WORKLOAD_REGISTERED);
    bump(&t->stats.registrations);
    *out=(aios_workload){i,e->at.generation,t->id};
    rc=unlock(t,AIOS_OK);
    if(rc!=AIOS_OK){aios_table_give(&t->table,i);*out=(aios_workload){0};}
    return rc;
}

/* --- what a workload holds in the registry and the ledger ------------------------- */
int aios_workload_admit(aios_workloads *t,aios_workload h) {
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(e->state!=AIOS_WORKLOAD_REGISTERED)return illegal(t);
    if(e->working)return unlock(t,AIOS_BUSY);
    aios_drone d;aios_reservation r;
    rc=aios_registry_admit_clocked(t->registry,&d);
    if(rc==AIOS_OK) {
        rc=aios_ledger_reserve_clocked(t->ledger,AIOS_MEMORY_PRIVATE_CONTEXT,&d,e->spec.reserve_bytes,&r);
        if(rc==AIOS_OK && (rc=aios_registry_pin(t->registry,d))!=AIOS_OK)(void)aios_ledger_rollback(t->ledger,&r);
        if(rc!=AIOS_OK && aios_registry_lock(t->registry)==AIOS_OK) {
            /* Nobody has seen the handle: undo the admission itself. */
            aios_registry_rollback_locked(t->registry,d);
            (void)aios_registry_unlock(t->registry,AIOS_OK);
        }
    }
    if(rc!=AIOS_OK){bump(&t->stats.refusals);return unlock(t,rc);}
    e->context=d;e->pinned=1;e->reservation=r;e->drawn=0;
    t->stats.reserved_bytes+=r.bytes;t->stats.active++;
    bump(&t->stats.admissions);
    become(t,e,AIOS_WORKLOAD_ADMITTED);
    /* Lanes come with the next sample, once there is somebody to use them. */
    aios_authority *a=t->authority;
    if(aios_authority_lock(a)==AIOS_OK) {
        if(a->control && !a->publication.lane_ceiling)(void)aios_control_poke(a->control);
        (void)aios_authority_unlock(a,AIOS_OK);
    }
    return unlock(t,AIOS_OK);
}
/* What is in use, as part of the reservation: the two change places in the ledger. File pages
   that the system can take back are still available to everybody, and so not in use. */
static void draw(aios_workloads *t,load *e,uint64_t bytes) {
    if(bytes>e->reservation.bytes)bytes=e->reservation.bytes;
    uint64_t *all=&t->stats.drawn_bytes;
    if(bytes>e->drawn && aios_ledger_draw(t->ledger,&e->reservation,bytes-e->drawn)==AIOS_OK)*all+=bytes-e->drawn;
    else if(bytes<e->drawn && aios_ledger_undraw(t->ledger,&e->reservation,e->drawn-bytes)==AIOS_OK)*all-=e->drawn-bytes;
    else return;
    e->drawn=bytes;
    atomic_store_explicit(&t->authority->managed_bytes,*all,memory_order_relaxed);
}
/* Processor time that it uses on the lane it holds is counted by the lane. The FMS takes it off
   what the sampler took for the load of others; the rest of it stays there. */
static void lend(aios_workloads *t,load *e) {
    uint32_t most=atomic_load(&t->authority->lane_milli),now=e->outstanding?e->usage.busy_milli:0;
    if(now>most)now=most;
    if(now==e->credit)return;
    t->credit=t->credit-e->credit+now;e->credit=now;
    atomic_store_explicit(&t->authority->managed_milli,t->credit,memory_order_relaxed);
}
static void used(aios_workloads *t,load *e,const aios_workload_usage *u,uint64_t now) {
    aios_workload_usage last=e->usage;uint64_t since=e->measured_ns;
    e->usage=*u;e->usage.busy_milli=0;
    if((u->known&AIOS_USAGE_KNOWS_CPU) && (last.known&AIOS_USAGE_KNOWS_CPU) && since && now>since && u->cpu_ns>=last.cpu_ns) {
        uint64_t spent=u->cpu_ns-last.cpu_ns,wall=now-since;
        uint64_t milli=spent>UINT64_MAX/1000?UINT32_MAX:spent*1000/wall;
        e->usage.busy_milli=milli<UINT32_MAX?(uint32_t)milli:UINT32_MAX;
    }
    lend(t,e);
    atomic_store_explicit(&t->authority->managed_at,now,memory_order_release);
}
/* The lock is held; the workload is marked working, and its process is gone or never was. Each
   part is done once, however often this is repeated. AIOS_BUSY: the application still uses
   the context. */
static int give_back(aios_workloads *t,load *e) {
    int rc;
    if(e->reservation.serial) {
        draw(t,e,0);
        if(e->drawn)return AIOS_INTERNAL;
        rc=aios_ledger_rollback(t->ledger,&e->reservation);
        if(rc!=AIOS_OK && rc!=AIOS_STALE)return rc;
        if(e->state==AIOS_WORKLOAD_CLEARING) {
            e->reclaimed=e->reservation.bytes;
            t->stats.reclaimed_bytes=later(t->stats.reclaimed_bytes,e->reclaimed);
        }
        t->stats.reserved_bytes-=e->reservation.bytes;t->stats.active--;
        e->reservation=(aios_reservation){0};
    }
    if(e->pinned){aios_registry_unpin(t->registry,e->context);e->pinned=0;}
    if(e->context.generation) {
        /* Of the services it may have been given something by, some call the host. */
        rc=away(t);if(rc!=AIOS_OK)return rc;
        rc=aios_context_retire(t->authority,e->context);
        if(back(t)!=AIOS_OK)return GONE;
        if(rc!=AIOS_OK && rc!=AIOS_STALE)return rc;
        e->context=(aios_drone){0};
    }
    return AIOS_OK;
}
int aios_workload_retire(aios_workloads *t,aios_workload h) {
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(!IN(e,BEFORE_START|DONE) || e->working || e->users)return unlock(t,AIOS_BUSY);
    e->working=1;
    rc=give_back(t,e);
    if(rc==GONE)return AIOS_INTERNAL;
    e->working=0;
    if(rc==AIOS_OK){e->state=AIOS_WORKLOAD_NONE;aios_table_give(&t->table,h.slot);bump(&t->stats.retirements);}
    return unlock(t,rc);
}

/* --- links ------------------------------------------------------------------------ */
static int link_read(void *context,void *to,uint32_t bytes,uint32_t *done) {
    lane *k=context;aios_workloads *t=k->table;
    return t->adapter.read(t->adapter.context,LOAD(t,k->slot)->process,k->index,to,bytes,done);
}
static int link_write(void *context,const void *from,uint32_t bytes,uint32_t *done) {
    lane *k=context;aios_workloads *t=k->table;
    return t->adapter.write(t->adapter.context,LOAD(t,k->slot)->process,k->index,from,bytes,done);
}
/* The request on a link is over. With the last one the execution lane is free again. */
static void settled(aios_workloads *t,load *e,lane *k,int answered) {
    k->state=IDLE;
    if(answered)e->answered=1;
    bump(answered?&t->stats.answers:&t->stats.abandoned);
    if(--e->outstanding)return;
    lend(t,e);
    (void)aios_authority_retire(t->authority,&e->ticket,e->answered);
    e->ticket=(aios_ticket){0};e->answered=0;
}
/* One more request of a workload that has a lane already: it needs no other, but the
   permission of now. A ceiling below what is executing takes effect here too. */
static int permitted(aios_workloads *t) {
    aios_authority *a=t->authority;uint64_t now;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    rc=a->poisoned?AIOS_INTERNAL:aios_authority_time_locked(a,NULL,&now);
    if(rc==AIOS_OK) {
        uint32_t open=aios_authority_open_lanes_locked(a);
        rc=!open || now>=a->publication.expires_ns?AIOS_REFUSED:a->executing>open?AIOS_BUSY:AIOS_OK;
    }
    return aios_authority_unlock(a,rc);
}
/* After anything has happened on a link, or some time. The caller has it to itself. */
static void settle(aios_workloads *t,load *e,lane *k,uint64_t now) {
    aios_link *l=&k->link;
    if(k->state!=IDLE) {
        int written=l->status.sent>=k->goal;
        if(l->status.expired!=k->expired){k->given_up=1;settled(t,e,k,0);}
        else if(!written) {
            if(l->no_output)settled(t,e,k,0);
        } else if(k->state==TELLING || l->status.arrived)settled(t,e,k,1);
        else if(l->no_input)settled(t,e,k,0);
        else if(now>=k->answer_by) {
            aios_link_end(l,AIOS_LINK_TOO_SLOW);
            k->given_up=1;settled(t,e,k,0);
        }
    }
    k->expired=l->status.expired;
    k->seen=l->status;
}
static void release(aios_workloads *t,load *e,lane *k,uint64_t now) {
    settle(t,e,k,now);k->used=0;e->users--;
}
int aios_workload_send(aios_workloads *t,aios_workload h,uint32_t link,const void *payload,uint32_t bytes,
                       uint64_t answer_ns) {
    if(!payload)return AIOS_INVALID;
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(link>=e->spec.links)return unlock(t,AIOS_INVALID);
    if(e->state!=AIOS_WORKLOAD_RUNNING)return illegal(t);
    lane *k=&e->lanes[link];
    if(bytes<k->link.config.payload_min || bytes>k->link.config.payload_max)return unlock(t,AIOS_INVALID);
    if(k->used || k->state!=IDLE || k->seen.arrived)return unlock(t,k->seen.condition==AIOS_LINK_OPEN?AIOS_BUSY:AIOS_LOST);
    if(k->seen.condition!=AIOS_LINK_OPEN)return unlock(t,AIOS_LOST);
    uint64_t lane_generation,now=clock_of(t);
    rc=e->outstanding?permitted(t):aios_authority_acquire_clocked(t->authority,1,&e->ticket,&lane_generation);
    if(rc!=AIOS_OK){bump(&t->stats.dispatch_refusals);return unlock(t,rc);}
    k->state=answer_ns?ASKED:TELLING;k->given_up=0;
    k->answer_by=later(now,answer_ns?answer_ns:SECOND);k->goal=k->link.status.sent+1;
    k->used=1;e->users++;e->outstanding++;
    lend(t,e);
    bump(&t->stats.requests);
    int u=unlock(t,AIOS_OK);
    if(u!=AIOS_OK){release(t,e,k,UINT64_MAX);return u;}     /* still the owner of the lock */
    rc=aios_link_send(&k->link,payload,bytes,now,k->answer_by);
    u=lock(t);if(u!=AIOS_OK)return u;
    release(t,e,k,now);
    return unlock(t,rc);
}
int aios_workload_receive(aios_workloads *t,aios_workload h,uint32_t link,void *payload,uint32_t capacity,
                          uint32_t *bytes) {
    if(bytes)*bytes=0;
    if(!bytes || (!payload && capacity))return AIOS_INVALID;
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(link>=e->spec.links)return unlock(t,AIOS_INVALID);
    if(IN(e,BEFORE_START))return illegal(t);
    lane *k=&e->lanes[link];
    if(k->used)return unlock(t,AIOS_BUSY);
    k->used=1;e->users++;
    /* While it is counted among the users its process is not cleared away. */
    if(e->process && !k->seen.arrived) {
        uint64_t now=clock_of(t);
        rc=unlock(t,AIOS_OK);if(rc!=AIOS_OK){k->used=0;e->users--;return rc;}
        (void)aios_link_service(&k->link,now);
        rc=lock(t);if(rc!=AIOS_OK)return rc;
        settle(t,e,k,now);
    }
    rc=aios_link_receive(&k->link,payload,capacity,bytes);
    if(k->given_up && (rc==AIOS_BUSY || rc==AIOS_LOST)){k->given_up=0;rc=AIOS_EXPIRED;}
    k->seen=k->link.status;k->used=0;e->users--;
    return unlock(t,rc);
}

/* --- diagnostic streams ------------------------------------------------------------- */
/* Not memcmp: of a comparison with 0 some compilers make a call of bcmp, which not every C library has. */
static int same(const char *a,const char *b,uint32_t n) {
    for(uint32_t i=0;i<n;i++)if(a[i]!=b[i])return 0;
    return 1;
}
static void keep(aios_workloads *t,load *e,uint32_t stream,const char *s,uint32_t n) {
    tail *o=&e->out[stream];uint32_t size=t->config.output_bytes;
    int listening=stream==0 && e->spec.ready==AIOS_READY_LINE && !e->ready;
    o->total=later(o->total,n);
    for(uint32_t i=0;i<n;i++) {
        if(o->have==size) {
            bump(&o->dropped);
            if(o->text[o->at]=='\n')bump(&o->dropped_lines);
        } else o->have++;
        o->text[o->at]=(unsigned char)s[i];
        o->at=o->at+1==size?0:o->at+1;
        if(!listening)continue;
        if(s[i]=='\n') {
            if(e->line_bytes==e->ready_bytes && same(e->line,e->ready_line,e->line_bytes)){e->ready=1;listening=0;}
            e->line_bytes=0;
        } else if(e->line_bytes<LINE)e->line[e->line_bytes++]=s[i];
    }
}
int aios_workload_output(aios_workloads *t,aios_workload h,uint32_t stream,char *text,uint32_t capacity,
                         uint32_t *bytes) {
    if(bytes)*bytes=0;
    if(!bytes || (!text && capacity) || stream>=AIOS_WORKLOAD_OUTPUTS)return AIOS_INVALID;
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    const tail *o=&e->out[stream];uint32_t size=t->config.output_bytes,n=o->have<capacity?o->have:capacity;
    for(uint32_t i=0;i<n;i++)text[i]=(char)o->text[(o->at+size-n+i)%size];
    *bytes=n;
    return unlock(t,AIOS_OK);
}

/* --- what the application asks for ---------------------------------------------------- */
static int growing(aios_workloads *t) {
    aios_authority *a=t->authority;uint64_t now;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    rc=a->poisoned?AIOS_INTERNAL:aios_authority_time_locked(a,NULL,&now);
    if(rc==AIOS_OK && now>=aios_authority_growth_locked(a))rc=AIOS_REFUSED;
    return aios_authority_unlock(a,rc);
}
static int turn(aios_workloads *t,load *e,uint64_t *next);
int aios_workload_start(aios_workloads *t,aios_workload h,const void *launch) {
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(e->state!=AIOS_WORKLOAD_ADMITTED)return illegal(t);
    if(e->working)return unlock(t,AIOS_BUSY);
    rc=growing(t);
    if(rc!=AIOS_OK){if(rc==AIOS_REFUSED)bump(&t->stats.refusals);return unlock(t,rc);}
    unsigned char *room=t->storage+(size_t)t->each*h.slot+(size_t)AIOS_WORKLOAD_OUTPUTS*t->config.output_bytes;
    for(uint32_t i=0;i<e->spec.links;i++) {
        lane *k=&e->lanes[i];
        k->table=t;k->slot=h.slot;k->index=i;
        aios_link_init(&k->link,&e->spec.link[i],&(aios_link_io){k,link_read,link_write},room);
        room+=2*((size_t)AIOS_LINK_PREFIX+t->config.payload_bytes);
    }
    e->working=1;
    become(t,e,AIOS_WORKLOAD_STARTING);
    e->until_ns=later(e->since_ns,e->spec.ready_ns);
    bump(&t->stats.starts);
    aios_workload_start_info s={e->name,e->spec.ceiling_bytes,e->spec.tasks,e->spec.links,launch};
    void *process=NULL;
    rc=unlock(t,AIOS_OK);if(rc!=AIOS_OK)return rc;
    int started=t->adapter.start(t->adapter.context,&s,&process);
    aios_workload_observation o;memset(&o,0,sizeof(o));
    if(started!=AIOS_OK && process &&          /* it may know why */
       (t->adapter.observe(t->adapter.context,process,0,&o)!=AIOS_OK || o.end!=AIOS_END_NOT_STARTED))o.code=0;
    rc=lock(t);if(rc!=AIOS_OK)return rc;
    e->process=process;
    if(started==AIOS_OK && !process)started=AIOS_INTERNAL;
    if(started!=AIOS_OK) {
        if(started>0)started=AIOS_INTERNAL;
        bump(&t->stats.adapter_errors);
        because(e,AIOS_CAUSE_NOT_STARTED);e->seen.end=AIOS_END_NOT_STARTED;e->seen.code=o.code;
        become(t,e,AIOS_WORKLOAD_CLEARING);
        e->working=0;
        uint64_t next;
        return leave(t,turn(t,e,&next)==GONE?GONE:started);
    }
    e->working=0;
    return unlock(t,AIOS_OK);
}
int aios_workload_declare_ready(aios_workloads *t,aios_workload h) {
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(e->state!=AIOS_WORKLOAD_STARTING || e->spec.ready!=AIOS_READY_DECLARED)return illegal(t);
    e->ready=1;
    return unlock(t,AIOS_OK);
}
int aios_workload_drain(aios_workloads *t,aios_workload h,uint64_t grace,int escalate) {
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(!IN(e,ONE(AIOS_WORKLOAD_STARTING)|ONE(AIOS_WORKLOAD_RUNNING)))return illegal(t);
    become(t,e,AIOS_WORKLOAD_DRAINING);
    e->until_ns=later(e->since_ns,grace);e->escalate=escalate!=0;
    return unlock(t,AIOS_OK);
}
int aios_workload_terminate(aios_workloads *t,aios_workload h) {
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(!IN(e,AT_WORK))return illegal(t);
    because(e,AIOS_CAUSE_TERMINATED);
    become(t,e,AIOS_WORKLOAD_STOPPING);
    if(e->working)return unlock(t,AIOS_OK);    /* the next step does it */
    uint64_t next;
    return leave(t,turn(t,e,&next)==GONE?GONE:AIOS_OK);
}
int aios_workload_freeze(aios_workloads *t,aios_workload h,int frozen) {
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(!IN(e,ONE(AIOS_WORKLOAD_STARTING)|ONE(AIOS_WORKLOAD_RUNNING)))return illegal(t);
    if(e->working)return unlock(t,AIOS_BUSY);
    e->working=1;
    rc=unlock(t,AIOS_OK);if(rc!=AIOS_OK)return rc;
    int asked=t->adapter.ask(t->adapter.context,e->process,frozen?AIOS_ASK_FREEZE:AIOS_ASK_THAW);
    rc=lock(t);if(rc!=AIOS_OK)return rc;
    e->working=0;
    if(asked==AIOS_OK)e->frozen=frozen!=0;
    return unlock(t,asked);
}

int aios_workload_set_soft_limit(aios_workloads *t,aios_workload h,uint64_t bytes) {
    if(!bytes)return AIOS_INVALID;
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    if(!IN(e,AT_WORK))return illegal(t);
    if(!t->adapter.soft_limit)return unlock(t,AIOS_REFUSED);
    if(e->working)return unlock(t,AIOS_BUSY);
    e->working=1;
    rc=unlock(t,AIOS_OK);if(rc!=AIOS_OK)return rc;
    int set=t->adapter.soft_limit(t->adapter.context,e->process,bytes);
    rc=lock(t);if(rc!=AIOS_OK)return rc;
    e->working=0;
    return unlock(t,set);
}

/* --- one round ------------------------------------------------------------------------ */
/* Its end has been collected: why. */
static void ended(load *e) {
    const aios_workload_observation *o=&e->seen;
    uint32_t cause=o->end==AIOS_END_NOT_STARTED?AIOS_CAUSE_NOT_STARTED:
        o->end==AIOS_END_EXIT?o->code?AIOS_CAUSE_EXIT_CODE:AIOS_CAUSE_COMPLETED:
        o->end==AIOS_END_ASKED?AIOS_CAUSE_STOPPED:
        o->end==AIOS_END_SIGNAL?o->memory_kills?AIOS_CAUSE_MEMORY:AIOS_CAUSE_SIGNAL:AIOS_CAUSE_UNKNOWN;
    /* A program that was to say when it is ready, and ended well without having done so. */
    if(cause==AIOS_CAUSE_COMPLETED && e->state==AIOS_WORKLOAD_STARTING && e->spec.ready!=AIOS_READY_AT_ONCE && !e->ready)
        cause=AIOS_CAUSE_NOT_READY;
    because(e,cause);
}
static void note(aios_workloads *t,load *e,const aios_workload_observation *o,int measured,uint64_t now) {
    if(measured || o->state==AIOS_PROCESS_OVER) {
        /* What is no longer known when it is over was still true before. */
        aios_workload_observation last=e->seen;
        e->seen=*o;
        if(o->state==AIOS_PROCESS_OVER) {
            e->seen.known|=last.known;
            if(!(o->known&AIOS_WORKLOAD_KNOWS_PID))e->seen.pid=last.pid;
            if(!(o->known&AIOS_WORKLOAD_KNOWS_CEILING))e->seen.ceiling_bytes=last.ceiling_bytes;
            if(!(o->known&AIOS_WORKLOAD_KNOWS_CURRENT))e->seen.current_bytes=0;
            if(!(o->known&AIOS_WORKLOAD_KNOWS_CACHED))e->seen.cached_bytes=0;
            if(!(o->known&AIOS_WORKLOAD_KNOWS_RESIDENT))e->seen.resident_bytes=0;
            if(!(o->known&AIOS_WORKLOAD_KNOWS_PEAK) || o->peak_bytes<last.peak_bytes)e->seen.peak_bytes=last.peak_bytes;
            if(!(o->known&AIOS_WORKLOAD_KNOWS_TASKS))e->seen.tasks=0;
            if(o->memory_kills<last.memory_kills)e->seen.memory_kills=last.memory_kills;
        }
        e->measured_ns=now;
        const aios_workload_observation *s=&e->seen;
        if(o->state!=AIOS_PROCESS_OVER) {
            if(s->known&AIOS_WORKLOAD_KNOWS_CURRENT)
                draw(t,e,s->current_bytes-(!(s->known&AIOS_WORKLOAD_KNOWS_CACHED)?0:
                     s->cached_bytes<s->current_bytes?s->cached_bytes:s->current_bytes));
            else if(s->known&AIOS_WORKLOAD_KNOWS_RESIDENT)draw(t,e,s->resident_bytes);
        }
    } else {e->seen.state=o->state;e->seen.end=o->end;e->seen.code=o->code;}
}
static void kill_it(aios_workloads *t,load *e,uint32_t cause) {
    because(e,cause);become(t,e,AIOS_WORKLOAD_STOPPING);
}
/* The process, as far as it is known now, against its state. Returns what to ask of the
   adapter, or 0. */
static uint32_t decide(aios_workloads *t,load *e,uint64_t now) {
    if(e->state!=AIOS_WORKLOAD_CLEARING && e->seen.state==AIOS_PROCESS_OVER) {
        ended(e);become(t,e,AIOS_WORKLOAD_CLEARING);
        return 0;
    }
    if(IN(e,AT_WORK) && (e->seen.known&AIOS_WORKLOAD_KNOWS_CEILING) && e->seen.ceiling_bytes>e->reservation.bytes) {
        bump(&t->stats.adapter_errors);        /* it may use more than has been kept for it */
        kill_it(t,e,AIOS_CAUSE_NOT_STARTED);
    }
    if(e->state==AIOS_WORKLOAD_STARTING) {
        if(e->seen.state==AIOS_PROCESS_RUNNING && (e->ready || e->spec.ready==AIOS_READY_AT_ONCE))become(t,e,AIOS_WORKLOAD_RUNNING);
        else if(now>=e->until_ns)kill_it(t,e,AIOS_CAUSE_NOT_READY);
    }
    if(e->state==AIOS_WORKLOAD_DRAINING) {
        if(e->frozen)return AIOS_ASK_THAW;
        if(now>=e->until_ns) {
            e->overdue=1;
            if(e->escalate)kill_it(t,e,AIOS_CAUSE_OVERDUE);
        }
    }
    if(e->state==AIOS_WORKLOAD_DRAINING && !e->outstanding) {
        uint32_t left=e->spec.stop&~(uint32_t)e->asked;
        return left&AIOS_STOP_BY_INPUT?AIOS_ASK_END_INPUT:left&AIOS_STOP_BY_SIGNAL?AIOS_ASK_STOP:0;
    }
    if(e->state==AIOS_WORKLOAD_STOPPING && now>=e->again_ns){e->again_ns=later(now,AGAIN);return AIOS_ASK_KILL;}
    return 0;
}
static void answered(aios_workloads *t,load *e,uint32_t request,int rc) {
    if(rc!=AIOS_OK){bump(&t->stats.adapter_errors);return;}
    switch(request) {
    case AIOS_ASK_END_INPUT:e->asked|=(int)AIOS_STOP_BY_INPUT;break;
    case AIOS_ASK_STOP:e->asked|=(int)AIOS_STOP_BY_SIGNAL;break;
    case AIOS_ASK_THAW:e->frozen=0;break;
    case AIOS_ASK_KILL:if(!e->killed){e->killed=1;bump(&t->stats.kills);}break;
    default:break;
    }
}
/* Those that somebody else is at are left alone. */
static int serve_links(aios_workloads *t,load *e,uint64_t now) {
    for(uint32_t i=0;i<e->spec.links;i++) {
        lane *k=&e->lanes[i];
        if(k->used)continue;
        k->used=1;e->users++;
        int rc=away(t);if(rc!=AIOS_OK)return rc;
        (void)aios_link_service(&k->link,now);
        rc=back(t);if(rc!=AIOS_OK)return rc;
        release(t,e,k,now);
    }
    return AIOS_OK;
}
static int serve_outputs(aios_workloads *t,load *e,int rounds) {
    char some[CHUNK];
    for(uint32_t i=0;i<AIOS_WORKLOAD_OUTPUTS;i++)
        for(int r=0;r<rounds;r++) {
            uint32_t n=0;
            int rc=away(t);if(rc!=AIOS_OK)return rc;
            int got=t->adapter.read(t->adapter.context,e->process,AIOS_WORKLOAD_OUTPUT+i,some,CHUNK,&n);
            rc=back(t);if(rc!=AIOS_OK)return rc;
            if(got!=AIOS_OK || !n || n>CHUNK)break;
            keep(t,e,i,some,n);
        }
    return AIOS_OK;
}
static int clear(aios_workloads *t,load *e,uint64_t now) {
    if(e->users)return AIOS_BUSY;
    for(uint32_t i=0;i<e->spec.links;i++) {
        aios_link_end(&e->lanes[i].link,AIOS_LINK_HUNG_UP);
        settle(t,e,&e->lanes[i],now);
    }
    if(e->process) {
        int rc=away(t);if(rc!=AIOS_OK)return rc;
        int cleared=t->adapter.clear(t->adapter.context,e->process);
        rc=back(t);if(rc!=AIOS_OK)return rc;
        if(cleared!=AIOS_OK){if(cleared!=AIOS_BUSY)bump(&t->stats.adapter_errors);return AIOS_BUSY;}
        e->process=NULL;
    }
    int rc=give_back(t,e);
    if(rc!=AIOS_OK)return rc;
    int well=e->cause==AIOS_CAUSE_COMPLETED || e->cause==AIOS_CAUSE_STOPPED || e->cause==AIOS_CAUSE_TERMINATED;
    become(t,e,well?AIOS_WORKLOAD_ENDED:AIOS_WORKLOAD_FAILED);
    bump(well?&t->stats.ended:&t->stats.failed);
    return AIOS_OK;
}
static void when(const aios_workloads *t,const load *e,uint64_t now,uint64_t *next) {
    if(!IN(e,ALIVE))return;
    if(IN(e,ONE(AIOS_WORKLOAD_STOPPING)|ONE(AIOS_WORKLOAD_CLEARING))){sooner(next,SOON);return;}
    sooner(next,t->config.measure_ns?t->config.measure_ns:UINT64_C(100000000));
    if(e->state!=AIOS_WORKLOAD_RUNNING && !e->overdue)sooner(next,e->until_ns>now?e->until_ns-now:0);
    for(uint32_t i=0;i<e->spec.links;i++) {
        const lane *k=&e->lanes[i];
        if(k->state!=IDLE)sooner(next,k->answer_by>now?k->answer_by-now:0);
        if(k->seen.stored)sooner(next,SOON);
    }
}
/* What an application may be waiting for: a state, and answers that have arrived. */
static uint32_t visible(const load *e) {
    uint32_t v=(uint32_t)e->state<<AIOS_WORKLOAD_LINKS;
    for(uint32_t i=0;i<e->spec.links;i++)v|=(uint32_t)(e->lanes[i].seen.arrived!=0)<<i;
    return v;
}
/* The lock is held, and held again on return unless that is GONE. */
static int turn(aios_workloads *t,load *e,uint64_t *next) {
    *next=UINT64_MAX;
    if(!IN(e,ALIVE))return AIOS_OK;
    if(e->working){*next=SOON;return AIOS_BUSY;}
    e->working=1;
    const uint32_t before=visible(e);
    uint64_t now=clock_of(t);
    int rc;
    if(e->state!=AIOS_WORKLOAD_CLEARING) {
        aios_workload_observation o;memset(&o,0,sizeof(o));
        int due=!e->measured_ns || now-e->measured_ns>=t->config.measure_ns;
        rc=away(t);if(rc!=AIOS_OK)return rc;
        int seen=t->adapter.observe(t->adapter.context,e->process,due,&o);
        aios_workload_usage u;memset(&u,0,sizeof(u));
        int counted=seen==AIOS_OK && due && o.state!=AIOS_PROCESS_OVER && t->adapter.usage &&
            t->adapter.usage(t->adapter.context,e->process,&u)==AIOS_OK;
        rc=back(t);if(rc!=AIOS_OK)return rc;
        if(counted)used(t,e,&u,now);           /* before the time of the last measurement is changed */
        else if(due){e->usage.busy_milli=0;lend(t,e);}
        if(seen==AIOS_OK)note(t,e,&o,due,now);
        else bump(&t->stats.adapter_errors);
        rc=serve_outputs(t,e,e->seen.state==AIOS_PROCESS_OVER?LAST_ROUNDS:ROUNDS);if(rc!=AIOS_OK)return rc;
        rc=serve_links(t,e,now);if(rc!=AIOS_OK)return rc;
        for(int i=0;i<4;i++) {                 /* thaw, two ways to stop, and nothing */
            uint32_t request=decide(t,e,now);
            if(!request)break;
            rc=away(t);if(rc!=AIOS_OK)return rc;
            int asked=t->adapter.ask(t->adapter.context,e->process,request);
            rc=back(t);if(rc!=AIOS_OK)return rc;
            answered(t,e,request,asked);
            if(asked!=AIOS_OK || request==AIOS_ASK_KILL)break;
        }
    }
    if(e->state==AIOS_WORKLOAD_CLEARING) {
        rc=clear(t,e,now);
        if(rc==GONE)return rc;
    }
    e->working=0;
    when(t,e,now,next);
    if(visible(e)!=before)*next=0;
    return AIOS_OK;
}
int aios_workload_step(aios_workloads *t,aios_workload h,uint64_t *next) {
    uint64_t ns=UINT64_MAX;
    if(!next)next=&ns;
    *next=UINT64_MAX;
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    return leave(t,turn(t,e,next));
}
int aios_workloads_step(aios_workloads *t,uint64_t *next) {
    if(next)*next=UINT64_MAX;
    if(!t)return AIOS_INVALID;
    uint64_t least=UINT64_MAX,ns;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    for(uint32_t i=0;i<t->table.capacity;i++) {
        if(!LOAD(t,i)->at.used)continue;
        rc=turn(t,LOAD(t,i),&ns);
        if(rc==GONE)return AIOS_INTERNAL;
        sooner(&least,ns);
    }
    if(next)*next=least;
    return unlock(t,AIOS_OK);
}

/* --- looking ---------------------------------------------------------------------------- */
int aios_workload_get_snapshot(aios_workloads *t,aios_workload h,aios_workload_snapshot *s) {
    if(s)memset(s,0,sizeof(*s));
    if(!s)return AIOS_INVALID;
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    aios_authority *a=t->authority;
    rc=aios_authority_lock(a);
    if(rc==AIOS_OK) {
        uint64_t now;
        if(aios_authority_time_locked(a,NULL,&now)==AIOS_OK) {
            s->may_admit=now<aios_authority_growth_locked(a) && a->publication.resident_ceiling>0;
            s->may_dispatch=now<a->publication.expires_ns && aios_authority_open_lanes_locked(a)>0;
        }
        s->publication=a->publication.generation;
        rc=aios_authority_unlock(a,AIOS_OK);
    }
    if(rc!=AIOS_OK)return unlock(t,rc);
    const aios_workload_observation *o=&e->seen;
    s->id=h;s->context=e->context;memcpy(s->name,e->name,sizeof(s->name));
    s->state=e->state;s->cause=e->cause;s->end=o->end;s->code=o->code;
    s->known=o->known|(e->spec.declared_bytes?AIOS_WORKLOAD_KNOWS_DECLARED:0);
    s->pid=o->pid;s->reserved_bytes=e->reservation.bytes;s->drawn_bytes=e->drawn;
    s->ceiling_bytes=o->ceiling_bytes;s->current_bytes=o->current_bytes;s->peak_bytes=o->peak_bytes;
    s->cached_bytes=o->cached_bytes;s->resident_bytes=o->resident_bytes;s->declared_bytes=e->spec.declared_bytes;
    s->reclaimed_bytes=e->reclaimed;
    s->charge=!e->reservation.serial?e->reclaimed?AIOS_CHARGE_RETURNED:AIOS_CHARGE_NONE:
        IN(e,ONE(AIOS_WORKLOAD_STOPPING)|ONE(AIOS_WORKLOAD_CLEARING))?AIOS_CHARGE_PENDING:AIOS_CHARGE_HELD;
    s->tasks=o->tasks;s->memory_kills=o->memory_kills;
    s->frozen=(uint32_t)e->frozen;s->overdue=(uint32_t)e->overdue;
    s->outstanding=e->outstanding;s->links=e->spec.links;
    for(uint32_t i=0;i<e->spec.links;i++) {
        const lane *k=&e->lanes[i];
        s->link[i]=(aios_workload_link_status){k->seen.condition,k->state!=IDLE,k->seen.arrived,0,
            k->seen.sent,k->seen.received,k->seen.later,k->seen.expired};
    }
    for(uint32_t i=0;i<AIOS_WORKLOAD_OUTPUTS;i++) {
        s->output_bytes[i]=e->out[i].total;
        s->dropped_bytes[i]=e->out[i].dropped;s->dropped_lines[i]=e->out[i].dropped_lines;
    }
    s->now_ns=clock_of(t);s->since_ns=e->since_ns;s->measured_ns=e->measured_ns;
    return unlock(t,AIOS_OK);
}
int aios_workload_get_usage(aios_workloads *t,aios_workload h,aios_workload_usage *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!out)return AIOS_INVALID;
    load *e;int rc=find(t,h,&e);if(rc!=AIOS_OK)return rc;
    *out=e->usage;
    return unlock(t,AIOS_OK);
}
int aios_workloads_list(aios_workloads *t,aios_workload *out,uint32_t capacity,uint32_t *count) {
    if(count)*count=0;
    if(!t || !count || (!out && capacity))return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    for(uint32_t i=0,n=0;i<t->table.capacity && n<capacity;i++) {
        const load *e=LOAD(t,i);
        if(e->at.used)out[n++]=(aios_workload){i,e->at.generation,t->id};
    }
    *count=t->table.count;
    return unlock(t,AIOS_OK);
}
int aios_workloads_get_stats(aios_workloads *t,aios_workloads_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!t || !out)return AIOS_INVALID;
    int rc=lock(t);if(rc!=AIOS_OK)return rc;
    *out=t->stats;
    out->registered=t->table.count;out->exhausted=aios_table_exhausted(&t->table);
    return unlock(t,AIOS_OK);
}
