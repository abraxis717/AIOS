/* Sustained use of the whole runtime, with every account balanced again and again.
 *
 *   soak [seconds N] [operations N] [contexts N] [lanes N] [drivers N] [seed N] [report FILE]
 *
 * It ends when the time is over or that many requests have been accepted, whichever
 * comes first; both limits are always there. SIGINT and SIGTERM end it early, in order. Driver threads own some contexts each and
 * do at random what an application may do: ordered and free requests that finish, fail,
 * yield, defer and are cancelled, direct execution, private memory, shared resources,
 * adopted memory, messages with and without references, publications, and the end of a
 * context with all of that still attached. Meanwhile the host seems to run short of
 * memory, to lose its telemetry, and to recover; the control service works as always.
 *
 * Twice a second everything stops for a moment and is counted. After ten of these stops the
 * runtime is taken down, must leave nothing behind, and a new one takes its place. */
#include "bench.h"
#include "aios/control.h"
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>

#define CONTEXTS_MAX 1024
#define DRIVERS_MAX 16
#define PLACES 64                   /* requests under way per driver */
#define BLOCKS 6                    /* per context */
#define PRIVATE (64*1024)
#define ROUNDS 10                   /* stops per runtime */

static struct {uint64_t seconds,operations,seed;uint32_t contexts,lanes,drivers;const char *report;} o={30,UINT64_C(1000000000),1,64,4,3,NULL};
static uint64_t checks;
#define CHECK(x) do {checks++;MUST(x);} while(0)

/* --- the host, as the control service sees it ----------------------------- */
enum {PLENTY,WARNING,CRITICAL,LOST};
static atomic_int weather;
static int look_outside(void *u,aios_resource_sample *s) {
    (void)u;int w=atomic_load(&weather);
    if(w==LOST)return AIOS_INTERNAL;
    uint64_t t=ns();
    aios_resource_sample r={t,t+50000000,w==PLENTY?UINT64_C(8)<<30:w==WARNING?UINT64_C(768)<<20:UINT64_C(128)<<20,64,0.0,AIOS_PRESSURE_NORMAL,AIOS_SAMPLE_FRESH};
    *s=r;return AIOS_OK;
}

/* --- threads, counted ------------------------------------------------------ */
static aios_thread_ops host_threads;
static atomic_ullong created,joined;
static int counted_create(void *c,void (*f)(void*),void *a,void **t) {
    int rc=host_threads.thread_create(c,f,a,t);
    if(!rc)atomic_fetch_add(&created,1);
    return rc;
}
static int counted_join(void *c,void *t){int rc=host_threads.thread_join(c,t);if(!rc)atomic_fetch_add(&joined,1);return rc;}

/* --- the runtime ------------------------------------------------------------ */
static struct {
    aios_platform platform;aios_thread_ops threads;
    aios_authority *authority;aios_registry *registry;aios_ledger *ledger;aios_memory *memory;
    aios_directory *directory;aios_exchange *exchange;aios_fms *fms;aios_pool *pool;aios_async *async;aios_control *control;
    aios_resource common;aios_port news,queue;
} r;
typedef struct {
    aios_drone id;int resident,leaving,has_inbox;
    uint64_t next,last,runs;     /* ordered requests: given out, seen, run. Not atomic on purpose */
    uint64_t *state;             /* its home in private memory: [0] who, [1] as runs */
    aios_block home,block[BLOCKS];unsigned char *data[BLOCKS];size_t bytes[BLOCKS];
    aios_port inbox;
    uint32_t under_way;atomic_uint tasks;
} context;
enum {FREE,ACCEPTED,ENDED};
enum {PLAIN,FAILS,YIELDS,DEFERS,LONG,ENDLESS,KINDS};
typedef struct {
    atomic_uint state,runs;context *c;aios_request id;
    uint32_t kind;int ordered,deferred,cancelled;uint64_t turn;
    aios_completion end;
} place;
typedef struct {
    uint64_t accepted,completed,failed,cancelled,refused,tasks,direct,direct_refused;
    uint64_t blocks,blocks_refused,resources,adopted,sent,full,received,published,read,admitted,admission_refused,retired;
} tally;
typedef struct {
    pthread_t thread;uint64_t seed;context *c;uint32_t contexts,number;
    place p[PLACES];tally t;uint64_t held;           /* blocks of its contexts, homes included */
} driver;
static driver d[DRIVERS_MAX];
static context all[CONTEXTS_MAX];
static atomic_ullong executed,given_back,task_done,ordered_runs;
static atomic_uint inside;                           /* callbacks running now */
static atomic_int halt,quit,parked;

static int run(void *user,aios_lane_view *l) {
    place *p=user;context *c=p->c;int rc=AIOS_TASK_DONE;
    atomic_fetch_add(&inside,1);atomic_fetch_add(&executed,1);atomic_fetch_add(&p->runs,1);
    MUST(atomic_load(&p->state)==ACCEPTED && l->context.slot==c->id.slot && l->context.generation==c->id.generation);
    MUST(c->state[0]==(uint64_t)(uintptr_t)c);
    memset(l->scratch,(int)l->lane+1,256);
    if(p->ordered) {
        /* Only the order that the runtime keeps separates these; ThreadSanitizer looks on. */
        MUST(p->turn>=c->last && c->state[1]==c->runs);
        c->last=p->turn;c->runs++;c->state[1]++;atomic_fetch_add(&ordered_runs,1);
    }
    switch(p->kind) {
    case FAILS: rc=-7;break;
    case YIELDS: rc=l->attempt<4?AIOS_TASK_YIELD:AIOS_TASK_DONE;break;
    case DEFERS: rc=l->attempt<2?AIOS_TASK_DEFER:AIOS_TASK_DONE;break;
    case ENDLESS: rc=AIOS_TASK_YIELD;break;
    case LONG: for(uint64_t t=ns();ns()-t<50000 && !aios_lane_cancel_requested(l););break;
    default:;
    }
    for(int i=0;i<256;i++)MUST(((unsigned char*)l->scratch)[i]==l->lane+1);   /* nobody else is on this lane */
    l->operations=1;
    atomic_fetch_sub(&inside,1);
    return rc;
}
static int task(void *user,aios_lane_view *l) {
    (void)user;atomic_fetch_add(&inside,1);atomic_fetch_add(&executed,1);l->operations=1;atomic_fetch_sub(&inside,1);
    return AIOS_TASK_DONE;
}
static void task_ended(void *user,aios_task_id id,aios_task_outcome how,int code) {
    (void)id;MUST(how==AIOS_TASK_COMPLETED && code==0);
    atomic_fetch_add(&task_done,1);MUST(atomic_fetch_sub(&((context*)user)->tasks,1)>0);
}
static void give_back(void *user,const void *address,size_t bytes) {
    MUST(user==address && ((const unsigned char*)address)[bytes-1]==0x5a);
    free(user);atomic_fetch_add(&given_back,1);
}
static uint32_t draw(driver *v,uint32_t n){return (uint32_t)(bench_draw(&v->seed)%n);}
static const aios_drone *nobody=NULL;

/* What a resource holds: its length and one byte for all. */
static void fill(unsigned char *w,size_t n,unsigned char x){memset(w,x,n);memcpy(w,&n,sizeof(n));}
static void look_at(aios_reference ref) {
    const void *data;size_t n,said;
    OK(aios_reference_data(r.directory,ref,&data,&n));
    const unsigned char *b=data;
    memcpy(&said,b,sizeof(said));
    MUST(said==n && b[sizeof(n)]==b[n-1] && b[n/2+8<n?n/2+8:n-1]==b[n-1]);
}
static int make(driver *v,const aios_drone *owner,aios_reference *first) {
    size_t n=64+draw(v,draw(v,8)?2048:32768);
    aios_resource_spec s={1,n,0,{0,0,0},AIOS_RESOURCE_TRANSIENT,0};
    aios_resource made;void *w;int rc;
    if(owner)s.owner=*owner;
    if(!draw(v,4)) {                         /* memory of somebody else */
        unsigned char *mine=malloc(n);MUST(mine);
        fill(mine,n,0x5a);
        aios_external e={mine,give_back,mine};
        rc=aios_resource_adopt(r.directory,&s,&e,&made,first);
        if(rc==AIOS_OK){v->t.adopted++;return 1;}
        MUST(rc==AIOS_BUSY || rc==AIOS_REFUSED);free(mine);return 0;
    }
    rc=aios_resource_create(r.directory,&s,&made,&w);
    if(rc!=AIOS_OK){MUST(rc==AIOS_REFUSED || rc==AIOS_BUSY);return 0;}
    fill(w,n,(unsigned char)v->seed);
    rc=aios_resource_seal(r.directory,owner,made,first);
    if(rc!=AIOS_OK){MUST(rc==AIOS_BUSY);OK(aios_resource_retire(r.directory,owner,made));return 0;}
    v->t.resources++;
    return 1;
}

/* --- contexts ----------------------------------------------------------------- */
static void enter(driver *v,context *c) {
    aios_context_config cc={PRIVATE};void *w;
    int rc=aios_context_admit(r.authority,&cc,&c->id);
    if(rc!=AIOS_OK){MUST(rc==AIOS_REFUSED);v->t.admission_refused++;return;}
    rc=aios_memory_allocate(r.memory,c->id,4096,0,&c->home,&w);
    if(rc!=AIOS_OK) {
        MUST(rc==AIOS_REFUSED || rc==AIOS_BUSY);
        OK(aios_context_retire(r.authority,c->id));v->t.admitted++;v->t.retired++;return;
    }
    v->t.admitted++;v->t.blocks++;v->held++;
    c->resident=1;c->leaving=0;c->state=w;c->state[0]=(uint64_t)(uintptr_t)c;
    c->next=1;c->last=c->runs=0;c->under_way=0;c->has_inbox=0;memset(c->data,0,sizeof(c->data));
    aios_channel_config q={c->id,8,64,NULL,NULL};
    rc=aios_channel_create(r.exchange,&q,&c->inbox);
    MUST(rc==AIOS_OK || rc==AIOS_REFUSED || rc==AIOS_BUSY);c->has_inbox=rc==AIOS_OK;
    aios_reference ref;
    rc=aios_resource_acquire(r.directory,r.common,&c->id,AIOS_RIGHT_READ,&ref);
    MUST(rc==AIOS_OK || rc==AIOS_BUSY);
}
/* With blocks, references, messages and an inbox still there. */
static void leave(driver *v,context *c) {
    c->leaving=1;
    for(int i=0;i<PLACES;i++) {
        place *p=&v->p[i];
        if(p->c==c && atomic_load(&p->state)==ACCEPTED && !p->cancelled) {
            int rc=aios_async_cancel(r.async,p->id);
            MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_REFUSED || rc==AIOS_STALE);p->cancelled=1;
        }
    }
    if(c->under_way || atomic_load(&c->tasks))return;
    MUST(c->state[1]==c->runs);
    int rc=aios_context_retire(r.authority,c->id);
    if(rc==AIOS_BUSY)return;                 /* the pool is just closing the books on its last task */
    OK(rc);
    for(int i=0;i<BLOCKS;i++)if(c->data[i]) {
        MUST(aios_memory_free(r.memory,c->id,c->block[i])!=AIOS_OK);
        c->data[i]=NULL;v->held--;
    }
    v->held--;c->resident=0;v->t.retired++;
    MUST(aios_context_retire(r.authority,c->id)==AIOS_STALE);
}

/* --- requests ------------------------------------------------------------------ */
static void submit(driver *v,context *c) {
    place *p=NULL;
    for(uint32_t i=0,k=draw(v,PLACES);i<PLACES && !p;i++)if(atomic_load(&v->p[(k+i)%PLACES].state)==FREE)p=&v->p[(k+i)%PLACES];
    if(!p)return;
    p->c=c;p->kind=draw(v,3)?PLAIN:draw(v,KINDS);p->ordered=draw(v,2)==0;p->cancelled=0;p->deferred=p->kind==DEFERS;
    p->turn=c->next;atomic_store(&p->runs,0);
    aios_request_spec s;memset(&s,0,sizeof(s));
    s.context=c->id;s.run=run;s.user=p;s.width=1;
    s.flags=(p->ordered?AIOS_TASK_ORDERED:0)|(p->deferred?AIOS_TASK_DEFERRABLE:0);
    s.max_attempts=p->kind==ENDLESS?3:0;
    if(!draw(v,8))for(int i=0;i<PLACES && s.after_count<AIOS_REQUEST_AFTER;i++)
        if(!p->ordered && v->p[i].c==c && atomic_load(&v->p[i].state)==ACCEPTED && !v->p[i].deferred && &v->p[i]!=p)s.after[s.after_count++]=v->p[i].id;
    if(s.after_count)s.flags|=AIOS_TASK_DEFERRABLE;
    atomic_store(&p->state,ACCEPTED);
    int rc=aios_async_submit(r.async,&s,&p->id);
    if(rc!=AIOS_OK){MUST(rc==AIOS_BUSY);atomic_store(&p->state,FREE);v->t.refused++;return;}
    c->next++;c->under_way++;v->t.accepted++;
}
static void take(uint64_t wait) {
    aios_completion e[16];uint32_t n;
    int rc=aios_async_take(r.async,e,16,wait,&n);
    if(rc!=AIOS_OK){MUST(rc==AIOS_BUSY);return;}
    for(uint32_t i=0;i<n;i++) {              /* perhaps a request of another driver */
        place *p=e[i].user;p->end=e[i];
        MUST(atomic_exchange(&p->state,ENDED)==ACCEPTED);
    }
}
static uint32_t collect(driver *v) {
    uint32_t open=0;
    for(int i=0;i<PLACES;i++) {
        place *p=&v->p[i];unsigned s=atomic_load(&p->state);
        if(s==ACCEPTED) {
            open++;
            if(p->deferred && atomic_load(&p->runs)) {
                int rc=aios_async_resume(r.async,p->id);
                MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_STALE || rc==AIOS_REFUSED);
                if(rc!=AIOS_BUSY)p->deferred=0;
            }
        }
        if(s!=ENDED)continue;
        static const uint32_t times[KINDS]={1,1,4,2,1,3};
        uint32_t runs=atomic_load(&p->runs);
        MUST(p->end.request.serial==p->id.serial && p->end.context.generation==p->c->id.generation && p->c->under_way);
        if(p->end.outcome==AIOS_TASK_CANCELLED){MUST(p->cancelled && runs<=times[p->kind]);v->t.cancelled++;}
        else if(p->end.outcome==AIOS_TASK_FAILED) {
            MUST(p->end.code==(p->kind==FAILS?-7:AIOS_OVERFLOW) && (p->kind==FAILS || p->kind==ENDLESS) && runs==times[p->kind]);v->t.failed++;
        } else {MUST(p->end.outcome==AIOS_TASK_COMPLETED && p->end.code==0 && p->kind!=FAILS && p->kind!=ENDLESS && runs==times[p->kind]);v->t.completed++;}
        p->c->under_way--;p->c=NULL;atomic_store(&p->state,FREE);
    }
    return open;
}

/* --- what an application may do ------------------------------------------------ */
static void receive(driver *v,context *c,aios_port from) {
    aios_message m;uint64_t body[8];
    int rc=aios_channel_receive(r.exchange,from,&c->id,body,sizeof(body),&m);
    if(rc!=AIOS_OK){MUST(rc==AIOS_BUSY);return;}
    v->t.received++;
    for(size_t i=0;i<m.bytes/8;i++)MUST(body[i]==m.tag+i);
    if(!m.reference.serial)return;
    look_at(m.reference);
    if(draw(v,8))OK(aios_reference_release(r.directory,&c->id,m.reference));   /* else until it leaves */
}
static void step(driver *v) {
    context *c=&v->c[draw(v,v->contexts)];uint32_t what=draw(v,100);
    if(!c->resident){enter(v,c);return;}
    if(c->leaving){leave(v,c);return;}
    if(what<40)submit(v,c);
    else if(what<48) {                       /* a task of the pool itself */
        aios_task t={c->id,task,task_ended,c,1,0};aios_task_id id;
        atomic_fetch_add(&c->tasks,1);
        int rc=aios_pool_submit(r.pool,&t,&id);
        if(rc==AIOS_OK)v->t.tasks++;else{MUST(rc==AIOS_BUSY);atomic_fetch_sub(&c->tasks,1);v->t.refused++;}
    } else if(what<54) {                     /* on this thread */
        aios_task t={c->id,task,NULL,NULL,1,0};int code;
        int rc=aios_pool_execute(r.pool,&t,&code);
        if(rc==AIOS_OK){MUST(code==0);v->t.direct++;}
        else{MUST(rc==AIOS_BUSY || rc==AIOS_REFUSED || rc==AIOS_NOMEM);v->t.direct_refused++;}
    } else if(what<57) {
        place *p=&v->p[draw(v,PLACES)];
        if(atomic_load(&p->state)==ACCEPTED && !p->cancelled) {
            p->cancelled=1;int rc=aios_async_cancel(r.async,p->id);
            MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_REFUSED || rc==AIOS_STALE);
        }
    } else if(what<75) {                     /* private memory */
        int i=(int)draw(v,BLOCKS);
        if(c->data[i]) {
            for(size_t k=0;k<c->bytes[i];k+=61)MUST(c->data[i][k]==(unsigned char)(c->bytes[i]+(size_t)i));
            if(!draw(v,16)) {
                OK(aios_memory_pin(r.memory,c->block[i]));
                MUST(aios_memory_free(r.memory,c->id,c->block[i])==AIOS_BUSY);
                OK(aios_memory_unpin(r.memory,c->block[i]));
            }
            OK(aios_memory_free(r.memory,c->id,c->block[i]));c->data[i]=NULL;v->held--;
        } else {
            size_t n=1+draw(v,draw(v,8)?1024:24576);void *w;
            int rc=aios_memory_allocate(r.memory,c->id,n,0,&c->block[i],&w);
            if(rc!=AIOS_OK){MUST(rc==AIOS_REFUSED || rc==AIOS_BUSY);v->t.blocks_refused++;return;}
            for(size_t k=0;k<n;k+=61)MUST(((unsigned char*)w)[k]==0);
            memset(w,(int)(unsigned char)(n+(size_t)i),n);
            c->data[i]=w;c->bytes[i]=n;v->t.blocks++;v->held++;
        }
    } else if(what<87) {                     /* messages: to all, or to itself */
        aios_port to=c->has_inbox && draw(v,2)?c->inbox:r.queue;
        if(draw(v,2)){receive(v,c,to);return;}
        uint64_t body[8],tag=bench_draw(&v->seed);for(int i=0;i<8;i++)body[i]=tag+(uint64_t)i;
        aios_message_spec m;memset(&m,0,sizeof(m));
        m.data=body;m.bytes=8*(1+draw(v,8));m.tag=tag;m.expires_ns=draw(v,16)?0:ns()+draw(v,1000000);
        aios_reference ref;
        if(!draw(v,3) && make(v,&c->id,&ref)){m.reference=&ref;m.rights=AIOS_RIGHT_READ;}
        int rc=aios_channel_send(r.exchange,to,&c->id,&m,NULL);
        if(rc==AIOS_OK){v->t.sent++;return;}
        MUST(rc==AIOS_BUSY);v->t.full++;
        if(m.reference)OK(aios_reference_release(r.directory,&c->id,ref));
    } else if(what<91) {
        aios_reference ref;
        if(!make(v,nobody,&ref))return;
        OK(aios_publication_publish(r.exchange,r.news,nobody,ref,NULL));v->t.published++;
    } else if(what<99) {
        aios_reference ref;uint64_t version;
        int rc=aios_publication_acquire(r.exchange,r.news,&c->id,0,&ref,&version);
        if(rc!=AIOS_OK){MUST(rc==AIOS_BUSY);return;}
        look_at(ref);v->t.read++;
        if(draw(v,16))OK(aios_reference_release(r.directory,&c->id,ref));
    } else if(!draw(v,4))leave(v,c);
}
static void *drive(void *user) {
    driver *v=user;uint32_t n=0;
    while(!atomic_load(&quit)) {
        if(atomic_load(&halt)) {
            while(collect(v))take(200000);
            for(uint32_t i=0;i<v->contexts;i++)while(atomic_load(&v->c[i].tasks))pause_ns(20000);
            atomic_fetch_add(&parked,1);
            while(atomic_load(&halt))pause_ns(100000);
            atomic_fetch_sub(&parked,1);
            continue;
        }
        step(v);
        if(++n%8==0){take(0);if(collect(v)>PLACES*3/4)take(100000);}
    }
    while(collect(v))take(200000);
    for(uint32_t i=0;i<v->contexts;i++)while(v->c[i].resident){leave(v,&v->c[i]);if(v->c[i].resident)pause_ns(20000);}
    return NULL;
}

/* --- the accounts ---------------------------------------------------------------- */
static tally past,total;                     /* of runtimes that are gone; with this one */
static uint64_t zero_checks,zero_waits_max,stops,runtimes,messages[5],versions[2],owned[3],acquired,peak_rss;
static uint64_t control_cycles,contractions,recoveries;
static void add(tally *to,const tally *from){uint64_t *a=(uint64_t*)to;const uint64_t *b=(const uint64_t*)from;for(size_t i=0;i<sizeof(*to)/8;i++)a[i]+=b[i];}
static uint64_t resident(void) {
    unsigned long long size,pages=0;FILE *f=fopen("/proc/self/statm","r");MUST(f && fscanf(f,"%llu %llu",&size,&pages)==2);fclose(f);
    uint64_t b=pages*4096;if(b>peak_rss)peak_rss=b;
    return b;
}
static uint32_t strangers;                   /* threads of a tool, there before ours */
static uint32_t threads(void) {
    uint32_t n=0;DIR *dir=opendir("/proc/self/task");MUST(dir);
    for(struct dirent *e;(e=readdir(dir))!=NULL;)n+=e->d_name[0]!='.';
    closedir(dir);return n;
}
/* Everybody has stopped: every account must balance, now and not only at the end. */
static void balance(void) {
    tally t;memset(&t,0,sizeof(t));uint64_t held=0,here=0;
    for(uint32_t i=0;i<o.drivers;i++){add(&t,&d[i].t);held+=d[i].held;}
    for(uint32_t i=0;i<o.contexts;i++)here+=(uint64_t)all[i].resident;
    OK(aios_pool_wait_idle(r.pool,UINT64_C(60000000000)));
    aios_async_stats a;OK(aios_async_get_stats(r.async,&a));
    CHECK(a.accepted==t.accepted && a.completed==t.completed && a.failed==t.failed && a.cancelled==t.cancelled);
    CHECK(a.accepted==a.completed+a.failed+a.cancelled && a.taken==a.accepted && !a.pending && !a.ready && !a.waiting && !a.duplicates);
    aios_pool_stats p;OK(aios_pool_get_stats(r.pool,&p));aios_pool_direct_stats w;OK(aios_pool_get_direct_stats(r.pool,&w));
    CHECK(p.accepted==p.completed+p.failed+p.cancelled && !p.unfinished && !p.running && !p.contract_violations);
    CHECK(p.accepted==t.accepted+t.tasks && w.executed==t.direct && !w.failed);
    aios_counters c;uint32_t executing;OK(aios_authority_snapshot(r.authority,NULL,&c,&executing));
    CHECK(c.acquisitions==c.retirements && !executing && !c.invalid_retirements);
    aios_ledger_usage u;OK(aios_ledger_get_usage(r.ledger,&u));
    uint64_t reserved=0,committed=0;aios_ledger_class k;
    for(unsigned i=0;i<AIOS_MEMORY_CLASS_COUNT;i++){OK(aios_ledger_get_class(r.ledger,i,&k));reserved+=k.reserved;committed+=k.committed;}
    OK(aios_ledger_get_class(r.ledger,AIOS_MEMORY_ALL,&k));
    CHECK(k.reserved==reserved && k.committed==committed && reserved+committed<=u.limit_bytes && !u.invalid_transitions);
    CHECK(u.reservations-u.rollbacks-u.releases==u.outstanding);
    OK(aios_ledger_get_class(r.ledger,AIOS_MEMORY_PRIVATE_CONTEXT,&k));
    CHECK(k.reserved+k.committed==here*PRIVATE);
    aios_memory_stats m;OK(aios_memory_get_stats(r.memory,&m));
    CHECK(m.allocations-m.releases==m.blocks && m.allocated_bytes+m.free_bytes==m.capacity_bytes && m.blocks>=held);
    aios_directory_stats s;OK(aios_directory_get_stats(r.directory,&s));
    CHECK(s.created==s.destroyed+s.resources && s.acquired==s.released+s.references && !s.pins);
    aios_exchange_stats x;OK(aios_exchange_get_stats(r.exchange,&x));
    CHECK(x.messages_accepted==x.messages_delivered+x.messages_discarded+x.messages_expired+x.messages_queued);
    CHECK(x.messages_accepted==t.sent && x.messages_delivered==t.received);
    CHECK(x.versions_published==x.versions_discarded+x.versions_retained && x.versions_published==t.published && x.versions_read==t.read);
    CHECK(x.ports_created==x.ports_destroyed+x.ports);
    uint32_t count;OK(aios_registry_count(r.registry,&count));aios_admission_counters ac;OK(aios_registry_counters(r.registry,&ac));
    CHECK(count==here && t.admitted-t.retired==here && ac.admissions-ac.retirements==here);
    aios_external_stats e;OK(aios_directory_get_external_stats(r.directory,&e));
    CHECK(e.adopted==t.adopted && past.adopted+e.released==atomic_load(&given_back));
    CHECK(atomic_load(&inside)==0);
    CHECK(threads()==strangers+1+o.lanes+1+o.drivers);
    (void)resident();stops++;
    total=past;add(&total,&t);
}
/* Nothing may run without capacity. */
static void nothing_runs(void) {
    uint64_t t=ns();aios_entitlement e;uint32_t executing=1;
    do {
        OK(aios_authority_snapshot(r.authority,&e,NULL,&executing));
        if(e.permitted || executing)pause_ns(200000);
        MUST(ns()-t<UINT64_C(60000000000));
    } while(e.permitted || executing);
    uint64_t waited=ns()-t,seen=atomic_load(&executed);if(waited>zero_waits_max)zero_waits_max=waited;
    pause_ns(5000000);
    CHECK(atomic_load(&executed)==seen && atomic_load(&inside)==0);zero_checks++;
}
static void open_runtime(uint64_t round) {
    memset(&r,0,sizeof(r));memset(all,0,sizeof(all));memset(d,0,sizeof(d));
    atomic_store(&weather,PLENTY);
    OK(aios_posix_platform(&r.platform));OK(aios_posix_threads(&host_threads));
    r.threads=host_threads;r.threads.thread_create=counted_create;r.threads.thread_join=counted_join;
    OK(aios_authority_create_lanes(&r.platform,o.lanes,&r.authority));
    OK(aios_registry_create(&r.platform,o.contexts,&r.registry));OK(aios_registry_bind(r.registry,r.authority));
    uint32_t blocks=o.contexts*(BLOCKS+3)+1024;uint64_t arena=(uint64_t)o.contexts*PRIVATE+24*MIB;
    OK(aios_ledger_create(&r.platform,blocks+o.contexts*2+256,arena+16*MIB,&r.ledger));OK(aios_ledger_bind(r.ledger,r.authority));
    aios_memory_ops mo;OK(aios_posix_memory(&mo));aios_memory_config mc={arena,blocks,0};OK(aios_memory_create(&mo,&mc,r.authority,&r.memory));
    aios_directory_config dc={512,o.contexts*8+1024};OK(aios_directory_create(r.memory,&dc,&r.directory));
    aios_exchange_config xc={o.contexts+8,0};OK(aios_exchange_create(r.directory,&xc,&r.exchange));
    aios_fms_config fc={{arena+16*MIB,64*MIB,PRIVATE,16384,o.contexts,o.lanes,2,0.0,1.0,64},50000000,UINT64_C(1)<<30,UINT64_C(256)<<20};
    OK(aios_fms_create(&fc,r.authority,&r.fms));aios_fms_graduated g={4000000,1,0};OK(aios_fms_set_graduated(r.fms,&g));
    aios_pool_config pc={o.lanes,o.drivers*PLACES/2,o.drivers*16,0,16384};OK(aios_pool_create(&r.threads,&pc,r.authority,&r.pool));
    if(round%2)OK(aios_pool_set_spin(r.pool,20000));
    if(round%3)OK(aios_pool_set_lock(r.pool,aios_posix_lock_briefly));
    aios_async_config as;memset(&as,0,sizeof(as));as.capacity=o.drivers*PLACES;OK(aios_async_create(&r.threads,&as,r.pool,&r.async));
    aios_control_config cc={2000000,look_outside,NULL,NULL,NULL};OK(aios_control_create(&r.threads,&cc,r.fms,&r.control));
    aios_control_pace pace;memset(&pace,0,sizeof(pace));pace.trim_after_ns=20000000;pace.trim_bytes=MIB;OK(aios_control_set_pace(r.control,&pace));
    aios_resource_spec s={2,256*1024,0,{0,0,0},0,AIOS_RIGHT_READ};void *w;int rc;
    while((rc=aios_resource_create(r.directory,&s,&r.common,&w))==AIOS_REFUSED)pause_ns(500000);      /* until the first samples */
    OK(rc);fill(w,s.bytes,1);OK(aios_resource_seal(r.directory,NULL,r.common,NULL));
    aios_channel_config q;memset(&q,0,sizeof(q));q.capacity=128;q.message_bytes=64;
    while((rc=aios_channel_create(r.exchange,&q,&r.queue))==AIOS_REFUSED)pause_ns(500000);
    OK(rc);
    aios_publication_config pub;memset(&pub,0,sizeof(pub));pub.retain=4;pub.rights=AIOS_RIGHT_READ;OK(aios_publication_create(r.exchange,&pub,&r.news));
    atomic_store(&halt,0);atomic_store(&quit,0);
    for(uint32_t i=0,at=0;i<o.drivers;i++) {
        d[i].number=i;d[i].seed=(o.seed+round*64+i)*UINT64_C(0x9E3779B97F4A7C15)|1;
        d[i].c=&all[at];d[i].contexts=o.contexts/o.drivers+(i<o.contexts%o.drivers);at+=d[i].contexts;
        MUST(pthread_create(&d[i].thread,NULL,drive,&d[i])==0);
    }
}
static void close_runtime(void) {
    atomic_store(&weather,PLENTY);atomic_store(&quit,1);atomic_store(&halt,0);
    for(uint32_t i=0;i<o.drivers;i++)MUST(pthread_join(d[i].thread,NULL)==0);
    tally t;memset(&t,0,sizeof(t));for(uint32_t i=0;i<o.drivers;i++){add(&t,&d[i].t);CHECK(d[i].held==0);}
    add(&past,&t);total=past;
    aios_control_stats cs;OK(aios_control_get_stats(r.control,&cs));control_cycles+=cs.cycles;contractions+=cs.contractions;recoveries+=cs.recoveries;
    OK(aios_port_destroy(r.exchange,NULL,r.news));OK(aios_port_destroy(r.exchange,NULL,r.queue));
    OK(aios_resource_retire(r.directory,NULL,r.common));
    aios_exchange_stats x;OK(aios_exchange_get_stats(r.exchange,&x));
    CHECK(!x.ports && !x.messages_queued && !x.versions_retained && !x.storage_bytes);
    messages[0]+=x.messages_accepted;messages[1]+=x.messages_delivered;messages[2]+=x.messages_discarded;messages[3]+=x.messages_expired;messages[4]+=x.messages_refused;
    versions[0]+=x.versions_published;versions[1]+=x.versions_discarded;
    aios_directory_stats s;OK(aios_directory_get_stats(r.directory,&s));
    CHECK(!s.resources && !s.references && !s.resource_bytes);owned[0]+=s.created;owned[1]+=s.acquired;owned[2]+=s.released;
    CHECK(atomic_load(&given_back)==past.adopted);
    aios_counters c;OK(aios_authority_snapshot(r.authority,NULL,&c,NULL));CHECK(c.acquisitions==c.retirements);acquired+=c.acquisitions;
    OK(aios_control_destroy(r.control));
    int rc=aios_async_close(r.async,AIOS_POOL_DRAIN);CHECK(rc==AIOS_OK);OK(aios_async_destroy(r.async));
    OK(aios_pool_close(r.pool,AIOS_POOL_DRAIN));OK(aios_pool_destroy(r.pool));
    OK(aios_fms_destroy(r.fms));OK(aios_exchange_destroy(r.exchange));OK(aios_directory_destroy(r.directory));
    aios_memory_stats m;OK(aios_memory_get_stats(r.memory,&m));CHECK(!m.allocated_bytes && !m.blocks && m.allocations==m.releases);
    OK(aios_memory_destroy(r.memory));
    aios_ledger_usage u;OK(aios_ledger_get_usage(r.ledger,&u));CHECK(!u.outstanding);OK(aios_ledger_destroy(r.ledger));
    OK(aios_registry_destroy(r.registry));OK(aios_authority_close(r.authority));OK(aios_authority_destroy(r.authority));
    for(int i=0;i<1000 && threads()!=strangers+1;i++)pause_ns(1000000);      /* the system may count a joined one a moment longer */
    CHECK(threads()==strangers+1 && atomic_load(&created)==atomic_load(&joined));
    runtimes++;
}
static uint64_t accepted(void){return total.accepted+total.tasks+total.direct;}
static uint64_t middle(const uint64_t *v,size_t n){uint64_t s[4096];memcpy(s,v,n*8);qsort(s,n,8,bench_order);return s[n/2];}
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define WATCHED 1                    /* a tool keeps freed memory: its growth says nothing about ours */
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define WATCHED 1
#endif
#endif
#ifndef WATCHED
#define WATCHED 0
#endif

static void *nothing(void *u){return u;}
static volatile sig_atomic_t told;           /* to stop: in order, with everything counted */
static void stop(int s){(void)s;told=1;}

int main(int argc,char **argv) {
    for(int i=1;i+1<argc;i+=2) {
        uint64_t v=strtoull(argv[i+1],NULL,10);const char *a=argv[i];
        if(!strcmp(a,"seconds"))o.seconds=v;else if(!strcmp(a,"operations"))o.operations=v;
        else if(!strcmp(a,"contexts"))o.contexts=(uint32_t)v;else if(!strcmp(a,"lanes"))o.lanes=(uint32_t)v;
        else if(!strcmp(a,"drivers"))o.drivers=(uint32_t)v;else if(!strcmp(a,"seed"))o.seed=v;
        else if(!strcmp(a,"report"))o.report=argv[i+1];else argc=0;
    }
    if(!(argc%2) || !o.seconds || o.seconds>7*86400 || !o.operations || o.lanes<1 || o.lanes>64 || o.drivers<1 || o.drivers>DRIVERS_MAX ||
       o.contexts<o.drivers || o.contexts>CONTEXTS_MAX) {
        fputs("soak [seconds N] [operations N] [contexts N] [lanes N] [drivers N] [seed N] [report FILE]\n",stderr);return 2;
    }
    pthread_t first;MUST(pthread_create(&first,NULL,nothing,NULL)==0 && pthread_join(first,NULL)==0);   /* tools add theirs now */
    /* The kernel may count a thread that was joined a moment longer. */
    strangers=UINT32_MAX;
    for(int i=0;i<100;i++){uint32_t here=threads()-1;if(here<strangers)strangers=here;pause_ns(1000000);}
    (void)signal(SIGINT,stop);(void)signal(SIGTERM,stop);
    static uint64_t rss[4096];size_t n=0;uint64_t began=ns(),end=began+o.seconds*1000000000u,cpu=cpu_ns();uint64_t every=1;
    static const struct {int weather;uint32_t ms;int zero;} day[]={
        {PLENTY,150,0},{WARNING,40,0},{PLENTY,60,0},{CRITICAL,10,1},{PLENTY,120,0},{LOST,10,1},{PLENTY,60,0}};
    for(uint64_t round=0;!told && ns()<end && accepted()<o.operations;round++) {
        open_runtime(round);
        for(int stop=0;stop<ROUNDS && !told && ns()<end && accepted()<o.operations;stop++) {
            for(size_t i=0;i<sizeof(day)/sizeof(day[0]);i++) {
                atomic_store(&weather,day[i].weather);pause_ns(day[i].ms*UINT64_C(1000000));
                if(day[i].zero)nothing_runs();
            }
            atomic_store(&halt,1);while(atomic_load(&parked)<(int)o.drivers)pause_ns(200000);
            balance();
            atomic_store(&halt,0);while(atomic_load(&parked))pause_ns(100000);
        }
        close_runtime();
        if(n==4096){for(size_t i=0;i<2048;i++)rss[i]=rss[2*i];n=2048;every*=2;}      /* days */
        if(round%every==0)rss[n++]=resident();
        if(round%12==11){printf("%"PRIu64" s, %"PRIu64" operations, %"PRIu64" KiB\n",(ns()-began)/1000000000u,accepted(),resident()/1024);fflush(stdout);}
    }
    double took=(double)(ns()-began)/1e9;cpu=cpu_ns()-cpu;
    /* After the first tenth, which fills the allocator's own caches: the first and the last third. */
    int64_t growth=0;size_t from=n/10+1;
    if(n>=from+6){size_t third=(n-from)/3;growth=(int64_t)middle(rss+n-third,third)-(int64_t)middle(rss+from,third);if(!WATCHED)CHECK(growth<=(int64_t)MIB);}
    CHECK(total.accepted==total.completed+total.failed+total.cancelled && atomic_load(&task_done)==total.tasks);
    CHECK(messages[0]==messages[1]+messages[2]+messages[3] && versions[0]==versions[1] && owned[1]==owned[2] && (told || zero_checks>0));
    FILE *f=o.report?fopen(o.report,"w"):stdout;MUST(f);
    fprintf(f,"{\"seconds\": %.1f, \"cpu_seconds\": %.1f, \"limit_seconds\": %"PRIu64", \"limit_operations\": %"PRIu64", \"contexts\": %u, \"lanes\": %u, \"drivers\": %u, \"seed\": %"PRIu64", \"sanitized\": %s, \"interrupted\": %s,\n",
        took,(double)cpu/1e9,o.seconds,o.operations,o.contexts,o.lanes,o.drivers,o.seed,WATCHED?"true":"false",told?"true":"false");
    fprintf(f," \"operations\": %"PRIu64", \"requests_accepted\": %"PRIu64", \"requests_completed\": %"PRIu64", \"requests_failed\": %"PRIu64", \"requests_cancelled\": %"PRIu64", \"requests_refused\": %"PRIu64", \"duplicates\": 0,\n",
        accepted(),total.accepted,total.completed,total.failed,total.cancelled,total.refused);
    fprintf(f," \"tasks\": %"PRIu64", \"direct\": %"PRIu64", \"direct_refused\": %"PRIu64", \"runs\": %"PRIu64", \"ordered_runs\": %"PRIu64", \"tickets\": %"PRIu64",\n",
        total.tasks,total.direct,total.direct_refused,(uint64_t)atomic_load(&executed),(uint64_t)atomic_load(&ordered_runs),acquired);
    fprintf(f," \"private_blocks\": %"PRIu64", \"private_blocks_refused\": %"PRIu64", \"contexts_admitted\": %"PRIu64", \"contexts_retired\": %"PRIu64", \"admissions_refused\": %"PRIu64",\n",
        total.blocks,total.blocks_refused,total.admitted,total.retired,total.admission_refused);
    fprintf(f," \"resources_created\": %"PRIu64", \"adopted\": %"PRIu64", \"given_back\": %"PRIu64", \"references_acquired\": %"PRIu64", \"references_released\": %"PRIu64",\n",
        owned[0],total.adopted,(uint64_t)atomic_load(&given_back),owned[1],owned[2]);
    fprintf(f," \"messages_accepted\": %"PRIu64", \"messages_delivered\": %"PRIu64", \"messages_discarded\": %"PRIu64", \"messages_expired\": %"PRIu64", \"messages_refused\": %"PRIu64", \"versions_published\": %"PRIu64", \"versions_read\": %"PRIu64",\n",
        messages[0],messages[1],messages[2],messages[3],messages[4],versions[0],total.read);
    fprintf(f," \"control_cycles\": %"PRIu64", \"contractions\": %"PRIu64", \"recoveries\": %"PRIu64", \"zero_entitlement_checks\": %"PRIu64", \"zero_reached_ms_max\": %.1f,\n",
        control_cycles,contractions,recoveries,zero_checks,(double)zero_waits_max/1e6);
    fprintf(f," \"runtimes\": %"PRIu64", \"stops\": %"PRIu64", \"threads_created\": %"PRIu64", \"threads_joined\": %"PRIu64", \"rss_samples\": %zu, \"rss_first_bytes\": %"PRIu64", \"rss_last_bytes\": %"PRIu64", \"rss_peak_bytes\": %"PRIu64", \"rss_growth_bytes\": %"PRId64", \"checks\": %"PRIu64"}\n",
        runtimes,stops,(uint64_t)atomic_load(&created),(uint64_t)atomic_load(&joined),n,n?rss[0]:0,n?rss[n-1]:0,peak_rss,growth,checks);
    if(o.report)fclose(f);
    printf("SUITE=soak ASSERTIONS=%"PRIu64" RESULT=PASS\n",checks);
    return 0;
}
