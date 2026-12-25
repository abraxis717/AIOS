/* S9E: the application knows what needs what. It says when something is ready, or lets the
 * runtime wait for up to four things; it never waits for everything at once. */
#include "fixture.h"
#include <poll.h>
#include <sys/eventfd.h>

#define CONTEXTS 32
#define NODES 4000
#define INPUTS 12
#define ABSENT (-40)                            /* our own code: an input never came */
typedef struct graph graph;
typedef struct {
    graph *g;uint32_t id,context,inputs,input[INPUTS];
    int own;                                    /* also a step on the state of its context, in the order of ids */
    atomic_uint *gate;                          /* cannot finish before this is set */
    atomic_uint turned_away;                    /* how often it was not: from then on it waits to be continued */
    atomic_uint runs,present;uint64_t value;
    uint32_t missing,sent,over,outcome;
    aios_request request;
} node;
typedef struct {graph *g;node *n[8];uint32_t count,next;} batch;       /* compatible steps for one callback */
struct graph {
    uint32_t count,done;
    int32_t previous[NODES],following[NODES];   /* the steps on the same state before and after this one */
    uint32_t head[NODES],link[NODES][INPUTS];   /* who needs a node: edges as node*INPUTS+k+1 */
    uint32_t ready[NODES],readies,announced;    /* to be submitted, in this order */
    node n[NODES];batch b[NODES];
};
static host h;static table t;static actor a[CONTEXTS];
static graph g;static aios_async *service;static int bell=-1;
static atomic_uint total_runs;

/* --- the work ------------------------------------------------------------------ */
static int work(node *n) {
    uint64_t in[INPUTS];
    for(uint32_t i=0;i<n->inputs;i++) {
        const node *p=&n->g->n[n->input[i]];
        if(!atomic_load(&p->present))return ABSENT;
        in[i]=p->value;
    }
    NEED(atomic_fetch_add(&n->runs,1)==0);
    actor *x=&a[n->context];
    n->value=combine(x->table,n->id,in,n->inputs,24);
    if(n->own) {
        NEED(atomic_fetch_add(&x->inside,1)==0);
        state_step(x->table,x->s,24);n->value^=x->s->word[3];
        atomic_fetch_sub(&x->inside,1);
    }
    atomic_store(&n->present,1);atomic_fetch_add(&total_runs,1);
    return AIOS_TASK_DONE;
}
static int step(void *user,aios_lane_view *lane) {
    node *n=user;lane->operations=1;
    if(n->gate && !atomic_load(n->gate)){lane->operations=0;atomic_fetch_add(&n->turned_away,1);return AIOS_TASK_DEFER;}
    return work(n);
}
static int several(void *user,aios_lane_view *lane) {
    batch *b=user;const uint32_t n=b->count-b->next<lane->width?b->count-b->next:lane->width;
    for(uint32_t i=0;i<n;i++)NEED(work(b->n[b->next++])==AIOS_TASK_DONE);
    lane->operations=n;
    return b->next<b->count?AIOS_TASK_YIELD:AIOS_TASK_DONE;
}

/* --- what the application knows --------------------------------------------------- */
static void begin(uint32_t count) {
    NEED(count<=NODES);memset(&g,0,sizeof(g));g.count=count;
    for(uint32_t i=0;i<count;i++){g.n[i].g=&g;g.n[i].id=i;}
    for(uint32_t i=0;i<CONTEXTS;i++)state_begin(a[i].s,i);
}
static void need(uint32_t n,uint32_t input){node *x=&g.n[n];NEED(input<n && x->inputs<INPUTS);x->input[x->inputs++]=input;}
static void chain(uint32_t from,uint32_t to,uint32_t context){for(uint32_t i=from;i<to;i++){g.n[i].context=context;if(i>from)need(i,i-1);}}
static void random_graph(uint32_t count,uint32_t seed) {
    begin(count);
    for(uint32_t i=0;i<count;i++) {
        g.n[i].context=next_random(&seed)%CONTEXTS;g.n[i].own=next_random(&seed)%4==0;
        for(uint32_t k=next_random(&seed)%(INPUTS+1);k && i;k--) {
            const uint32_t p=i-1-next_random(&seed)%(i<200?i:200);int known=0;
            for(uint32_t j=0;j<g.n[i].inputs;j++)known|=g.n[i].input[j]==p;
            if(!known)need(i,p);
        }
    }
}
/* One after the other on this thread, with states and values of its own. */
static void compare(void) {
    static uint64_t value[NODES];static state s[CONTEXTS];
    for(uint32_t i=0;i<CONTEXTS;i++)state_begin(&s[i],i);
    for(uint32_t i=0;i<g.count;i++) {
        const node *n=&g.n[i];uint64_t in[INPUTS];
        for(uint32_t k=0;k<n->inputs;k++)in[k]=value[n->input[k]];
        value[i]=combine(t.words,i,in,n->inputs,24);
        if(n->own){state_step(t.words,&s[n->context],24);value[i]^=s[n->context].word[3];}
        NEED(atomic_load(&n->runs)==1 && n->outcome==AIOS_TASK_COMPLETED && n->value==value[i]);
    }
    for(uint32_t i=0;i<CONTEXTS;i++)NEED(!memcmp(&s[i],a[i].s,sizeof(s[i])));
    checks+=g.count+CONTEXTS;
}

/* --- when it submits ---------------------------------------------------------------- */
typedef enum {EACH,HANDED_OVER,GROUPED,JOINT} way;
static const char *const ways[]={"each when it is ready","with up to four to wait for","ready ones in groups","ready ones in one callback"};
/* To be submitted: what it needs is there, or is little enough for the runtime to watch
   and has been submitted before. */
static void consider(uint32_t i,uint32_t limit) {
    node *n=&g.n[i];
    if(n->sent || n->missing>limit)return;
    if(g.previous[i]>=0 && !g.n[g.previous[i]].sent)return;    /* the order of submission is ours */
    for(uint32_t k=0;n->missing && k<n->inputs;k++)if(!g.n[n->input[k]].sent)return;
    n->sent=1;g.ready[g.readies++]=i;
}
/* One that is on the list can be what another one needed to get there. */
static void announce(uint32_t limit) {
    for(;g.announced<g.readies;g.announced++) {
        const uint32_t i=g.ready[g.announced];
        if(g.following[i]>=0)consider((uint32_t)g.following[i],limit);
        for(uint32_t e=limit?g.head[i]:0;e;e=g.link[(e-1)/INPUTS][(e-1)%INPUTS])consider((e-1)/INPUTS,limit);
    }
}
static aios_request_spec describe(node *n,way w) {
    aios_request_spec q={.context=a[n->context].context,.run=step,.user=n,.width=1,
        .flags=(n->own?AIOS_TASK_ORDERED:0u)|(n->gate?AIOS_TASK_DEFERRABLE:0u)};
    for(uint32_t k=0;w==HANDED_OVER && k<n->inputs;k++)
        if(!g.n[n->input[k]].over)q.after[q.after_count++]=g.n[n->input[k]].request;
    return q;
}
/* What may share a callback: the same context, and nothing that insists on an order. */
#define GONE UINT32_MAX
static void submit_joint(void) {
    for(uint32_t i=0;i<g.readies;i++) {
        if(g.ready[i]==GONE)continue;
        node *x=&g.n[g.ready[i]];batch *b=&g.b[x->id];uint32_t at[8];aios_request r;
        memset(b,0,sizeof(*b));b->g=&g;b->n[0]=x;b->count=1;at[0]=i;
        for(uint32_t k=i+1;!x->own && k<g.readies && b->count<8;k++) {
            if(g.ready[k]==GONE || g.n[g.ready[k]].own || g.n[g.ready[k]].context!=x->context)continue;
            at[b->count]=k;b->n[b->count++]=&g.n[g.ready[k]];
        }
        const int rc=aios_async_submit(service,&(aios_request_spec){.context=a[x->context].context,.run=several,.user=b,
            .width=b->count,.flags=x->own?AIOS_TASK_ORDERED:0u},&r);
        if(rc==AIOS_BUSY)break;
        OK(rc);
        for(uint32_t k=0;k<b->count;k++)g.ready[at[k]]=GONE;
    }
    uint32_t left=0;
    for(uint32_t i=0;i<g.readies;i++)if(g.ready[i]!=GONE)g.ready[left++]=g.ready[i];
    g.readies=g.announced=left;
}
/* As much of what is ready as there is room for. */
static void submit(way w) {
    uint32_t sent=0;
    if(w==JOINT){submit_joint();return;}
    while(sent<g.readies) {
        aios_request_spec q[AIOS_POOL_GROUP];aios_request r[AIOS_POOL_GROUP];node *n[AIOS_POOL_GROUP];uint32_t k=0;
        for(const uint32_t most=w==GROUPED?AIOS_POOL_GROUP:1;k<most && sent+k<g.readies;k++){n[k]=&g.n[g.ready[sent+k]];q[k]=describe(n[k],w);}
        int rc=w==GROUPED?aios_async_submit_group(service,q,k,r):aios_async_submit(service,&q[0],&r[0]);
        for(uint32_t i=0;rc==AIOS_OK && i<k;i++)n[i]->request=r[i];
        if(rc==AIOS_BUSY && w==GROUPED && k>1) {          /* all or none: one alone may still fit */
            rc=aios_async_submit(service,&q[0],&r[0]);k=1;
            if(rc==AIOS_OK)n[0]->request=r[0];
        }
        if(rc==AIOS_BUSY)break;
        OK(rc);sent+=k;
    }
    memmove(g.ready,g.ready+sent,(g.readies-sent)*sizeof(*g.ready));g.readies-=sent;g.announced-=sent;
}
static void finished(node *n,uint32_t outcome,uint32_t limit) {
    NEED(!n->over);n->over=1;n->outcome=outcome;g.done++;
    for(uint32_t e=g.head[n->id];e;e=g.link[(e-1)/INPUTS][(e-1)%INPUTS]) {
        const uint32_t i=(e-1)/INPUTS;
        g.n[i].missing--;consider(i,limit);
    }
}
static void start(uint32_t limit) {
    int32_t last[CONTEXTS];memset(last,-1,sizeof(last));
    for(uint32_t i=0;i<g.count;i++) {
        node *n=&g.n[i];n->missing=n->inputs;g.previous[i]=g.following[i]=-1;
        if(n->own){
            g.previous[i]=last[n->context];last[n->context]=(int32_t)i;
            if(g.previous[i]>=0)g.following[g.previous[i]]=(int32_t)i;
        }
        for(uint32_t k=0;k<n->inputs;k++){g.link[i][k]=g.head[n->input[k]];g.head[n->input[k]]=i*INPUTS+k+1;}
    }
    for(uint32_t i=0;i<g.count;i++)consider(i,limit);
    announce(limit);
}
/* Until so many are over, and whatever is ready by then is submitted; sleeps on the bell when there is nothing to do. */
static void advance(uint32_t until,way w) {
    const uint32_t limit=w==HANDED_OVER?AIOS_REQUEST_AFTER:0;
    while(g.done<until) {
        aios_completion c[64];uint32_t n=0;
        announce(limit);submit(w);
        const int rc=aios_async_take(service,c,64,0,&n);
        if(rc==AIOS_BUSY) {
            struct pollfd p={bell,POLLIN,0};uint64_t rings;
            NEED(poll(&p,1,(int)(PATIENCE/MS))==1 && read(bell,&rings,sizeof(rings))==sizeof(rings));
            continue;
        }
        OK(rc);
        for(uint32_t i=0;i<n;i++) {
            if(w!=JOINT){finished(c[i].user,c[i].outcome,limit);continue;}
            const batch *b=c[i].user;
            for(uint32_t k=0;k<b->count;k++)finished(b->n[k],c[i].outcome,limit);
        }
    }
    announce(limit);submit(w);                  /* what the last ones have made ready */
}
static void whole(way w){start(w==HANDED_OVER?AIOS_REQUEST_AFTER:0);advance(g.count,w);compare();}
static void ring(void *user){const uint64_t one=1;(void)user;(void)!write(bell,&one,sizeof(one));}

/* --- the graphs ------------------------------------------------------------------------ */
static void shapes(void) {
    for(way w=EACH;w<=JOINT;w++) {
        aios_pool_stats p,q;OK(aios_pool_get_stats(h.pool,&p));
        begin(600);chain(0,600,3);whole(w);
        begin(800);chain(0,400,1);chain(400,800,2);whole(w);
        begin(1024);                             /* a field: each step needs its two neighbours */
        for(uint32_t i=0;i<1024;i++){g.n[i].context=i%CONTEXTS;g.n[i].own=i%5==0;if(i>=32)need(i,i-32);if(i%32)need(i,i-1);}
        whole(w);
        begin(1+64+8+1);                         /* one, then 64 at once, then together again */
        for(uint32_t i=1;i<74;i++)g.n[i].context=i%CONTEXTS;
        for(uint32_t i=1;i<65;i++)need(i,0);
        for(uint32_t i=0;i<64;i++)need(65+i/8,1+i);
        for(uint32_t i=0;i<8;i++)need(73,65+i);
        whole(w);
        uint32_t nodes=600+800+1024+74;
        for(uint32_t seed=1;seed<=3;seed++){random_graph(NODES,seed);whole(w);nodes+=NODES;}
        OK(aios_pool_get_stats(h.pool,&q));
        const uint64_t runs=q.runs-p.runs,operations=q.operations-p.operations;
        /* Submitting together saves round trips, not callbacks. Fewer callbacks are had by
           an application that gives several of its steps to one of them. */
        CHECK(operations==nodes && (w==JOINT?runs<nodes:runs==nodes));
        say("  %-28s %6u steps in %6" PRIu64 " callbacks\n",ways[w],nodes,runs);
        report("%s{\"way\": \"%s\", \"steps\": %u, \"callbacks\": %" PRIu64 "}",w==EACH?"\"graphs\": [":", ",ways[w],nodes,runs);
    }
    report("], ");
}
/* Not before the step has been there: it would pass by itself, and there were nothing to continue. */
static void unlock_gate(uint32_t n,atomic_uint *gate) {
    AWAIT(atomic_load(&g.n[n].turned_away));
    atomic_store(gate,1);OK(aios_async_resume(service,g.n[n].request));
}
/* A step that is not ready for a long time holds up what needs it and nothing else. */
static void delayed(way w) {
    atomic_uint gate;atomic_init(&gate,0);
    begin(900);chain(0,300,4);chain(300,600,5);chain(600,900,6);g.n[100].gate=&gate;
    start(w==HANDED_OVER?AIOS_REQUEST_AFTER:0);advance(700,w);
    CHECK(g.done==700 && g.n[99].over && !g.n[100].over && g.n[599].over && g.n[899].over);
    unlock_gate(100,&gate);
    advance(900,w);compare();
}
static void parked(void){aios_pool_stats p;AWAIT(aios_pool_get_stats(h.pool,&p)==AIOS_OK && p.deferred && !p.running && !p.ready);}
/* One that will never be ready is cancelled; what becomes of the rest is for us to say. */
static void given_up(void) {
    atomic_uint never;atomic_init(&never,0);
    begin(200);chain(0,100,7);chain(100,200,8);g.n[50].gate=&never;
    start(0);advance(150,EACH);parked();
    CHECK(aios_async_cancel(service,g.n[50].request)==AIOS_OK);
    aios_completion c;OK(aios_async_wait(service,g.n[50].request,PATIENCE,&c));
    CHECK(c.outcome==AIOS_TASK_CANCELLED && !g.n[51].sent && !atomic_load(&g.n[50].runs));    /* and 51 is not begun */
    /* Handed over, the ones behind it do start, because it is over; they see that it left nothing. */
    begin(60);chain(0,60,9);g.n[10].gate=&never;
    start(AIOS_REQUEST_AFTER);CHECK(g.readies==60);advance(10,HANDED_OVER);parked();
    CHECK(aios_async_cancel(service,g.n[10].request)==AIOS_OK);
    advance(60,HANDED_OVER);
    for(uint32_t i=0;i<60;i++) {
        const uint32_t expected=i<10?AIOS_TASK_COMPLETED:i==10?AIOS_TASK_CANCELLED:AIOS_TASK_FAILED;
        NEED(g.n[i].outcome==expected && atomic_load(&g.n[i].runs)==(i<10));
    }
    checks+=60;
}
/* Completions arrive as they happen, not as they were submitted, except within an order. */
static void overtaking(void) {
    atomic_uint gate;atomic_init(&gate,0);
    begin(3);g.n[0].context=10;g.n[1].context=11;g.n[2].context=12;g.n[0].gate=&gate;
    start(0);submit(EACH);
    aios_completion c;uint32_t n;
    for(int i=0;i<2;i++){OK(aios_async_take(service,&c,1,PATIENCE,&n));CHECK(c.user!=&g.n[0]);finished(c.user,c.outcome,0);}
    unlock_gate(0,&gate);
    OK(aios_async_take(service,&c,1,PATIENCE,&n));CHECK(c.user==&g.n[0]);finished(c.user,c.outcome,0);
    compare();
    aios_request_spec q={.context=a[0].context,.run=step,.user=&g.n[0],.width=1,.after_count=AIOS_REQUEST_AFTER+1};aios_request r;
    CHECK(aios_async_submit(service,&q,&r)==AIOS_INVALID);               /* four, and no more */
    q.after_count=1;q.after[0]=g.n[1].request;
    CHECK(aios_async_submit_group(service,&q,1,&r)==AIOS_INVALID);       /* not in a group */
}
/* Capacity goes and comes back while a graph is on its way. */
static void *weather(void *user) {
    atomic_uint *stop=user;uint32_t seed=99;
    while(!atomic_load(stop)) {
        host_lanes(&h,0);
        aios_lane_status l;uint64_t begun=now_ns();
        do {OK(aios_authority_lanes(h.authority,&l));NEED(now_ns()-begun<PATIENCE);} while(l.executing);
        const uint32_t runs=atomic_load(&total_runs);
        rest_ns(3*MS);NEED(atomic_load(&total_runs)==runs);              /* nothing at all */
        host_lanes(&h,1+next_random(&seed)%4);rest_ns(2*MS);
    }
    return NULL;
}
static void revoked(void) {
    for(way w=EACH;w<=JOINT;w++) {
        atomic_uint stop;atomic_init(&stop,0);pthread_t thread;
        const uint32_t before=atomic_load(&h.changes);
        NEED(!pthread_create(&thread,NULL,weather,&stop));
        for(uint32_t seed=10,rounds=0;rounds<2 || atomic_load(&h.changes)-before<20;seed++,rounds++){random_graph(NODES,seed);whole(w);}
        atomic_store(&stop,1);NEED(!pthread_join(thread,NULL));
        CHECK(atomic_load(&h.changes)-before>=20);
    }
    host_lanes(&h,4);
}
void stage_dependencies(void) {
    host_open(&h,&(host_options){.lanes=4,.contexts=CONTEXTS,.requests=512,.private_bytes=MIB});
    table_open(&t,&h,TABLE_WORDS);
    for(uint32_t i=0;i<CONTEXTS;i++)actor_open(&a[i],&h,t.resource,i);
    host_lanes(&h,4);
    /* A completion service of our own, that rings instead of being asked. */
    bell=eventfd(0,EFD_NONBLOCK|EFD_CLOEXEC);NEED(bell>=0);
    OK(aios_async_create(&h.threads,&(aios_async_config){.capacity=300,.notify=ring},h.pool,&service));
    shapes();
    delayed(EACH);delayed(HANDED_OVER);given_up();overtaking();revoked();
    aios_async_stats s;OK(aios_async_get_stats(service,&s));
    CHECK(s.accepted==s.completed+s.failed+s.cancelled && s.taken==s.accepted && s.failed==49 && s.cancelled==2 && !s.duplicates);
    CHECK(s.peak_pending<=300);
    report("\"requests\": %" PRIu64 ", \"completed\": %" PRIu64 ", \"changes_of_entitlement\": %u, ",s.accepted,s.completed,atomic_load(&h.changes));
    OK(aios_async_close(service,AIOS_POOL_DRAIN));count_requests(service);OK(aios_async_destroy(service));NEED(close(bell)==0);
    for(uint32_t i=0;i<CONTEXTS;i++)OK(aios_context_retire(h.authority,a[i].context));
    table_close(&t,&h);host_close(&h);
}
