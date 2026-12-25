/* S9C: one thing registered once and used by many, whoever it belongs to. */
#include "fixture.h"
#include <sys/wait.h>

#define SHARED_WORDS (4*MIB)                    /* 16 MiB: a second copy would be hard to miss */
static uint64_t external(host *h){aios_external_stats e;OK(aios_directory_get_external_stats(h->directory,&e));return e.bytes;}
static uint64_t shared_bytes(host *h){aios_ledger_usage u;OK(aios_ledger_get_usage(h->ledger,&u));return u.committed[AIOS_MEMORY_SHARED_IMMUTABLE];}
static uint32_t holders(host *h,aios_resource r){aios_resource_info i;OK(aios_resource_describe(h->directory,r,&i));return i.references;}

/* n contexts with a state each and the same table. */
static void share(uint32_t n) {
    host h;table t;
    host_open(&h,&(host_options){.lanes=4,.contexts=n,.private_bytes=(uint64_t)n*sizeof(state)});
    table_open(&t,&h,SHARED_WORDS);
    CHECK(external(&h)==t.bytes && !holders(&h,t.resource));
    actor *a=calloc(n,sizeof(*a));NEED(a);
    memset(a,1,n*sizeof(*a));                   /* the application's own bookkeeping is not what is measured */
    const footprint before=measure();
    for(uint32_t i=0;i<n;i++)actor_open(&a[i],&h,t.resource,i);
    const footprint after=measure();
    int same=1;for(uint32_t i=0;i<n;i++)same&=a[i].table==t.words;
    CHECK(same);                                /* the very bytes of the application */
    CHECK(holders(&h,t.resource)==n && external(&h)==t.bytes && !shared_bytes(&h));
    aios_memory_stats m;OK(aios_memory_get_stats(h.memory,&m));
    CHECK(m.blocks==n);
    /* Not one page of the table was taken again, for however many contexts. */
    const uint64_t growth=after.pss>before.pss?after.pss-before.pss:0;
    CHECK(growth<8*MIB+(uint64_t)n*4*KIB);
    /* Everybody works with it at the same time. */
    host_lanes(&h,4);
    for(uint32_t i=0;i<n;i++)OK(aios_async_submit(h.async,&(aios_request_spec){.context=a[i].context,.run=actor_step,.user=&a[i],.width=1},&a[i].request));
    for(uint32_t i=0;i<n;i++) {
        aios_completion c;OK(aios_async_wait(h.async,a[i].request,PATIENCE,&c));
        NEED(c.outcome==AIOS_TASK_COMPLETED && c.user==&a[i] && actor_agrees(&a[i],i,1));
    }
    checks+=n;
    /* The application is done with it; those who use it are not. */
    CHECK(aios_resource_retire(h.directory,NULL,t.resource)==AIOS_BUSY);
    aios_reference late;
    CHECK(aios_resource_acquire(h.directory,t.resource,&a[0].context,AIOS_RIGHT_READ,&late)==AIOS_REFUSED);
    /* Half of them let go themselves, for the others their end does it. */
    for(uint32_t i=0;i+1<n;i++) {
        if(i%2)OK(aios_reference_release(h.directory,&a[i].context,a[i].reference));
        OK(aios_context_retire(h.authority,a[i].context));
    }
    CHECK(!atomic_load(&t.returned) && a[n-1].table[0]==t.words[0] && holders(&h,t.resource)==1);
    OK(aios_context_retire(h.authority,a[n-1].context));
    CHECK(atomic_load(&t.returned)==1 && !external(&h));
    aios_resource_info gone;CHECK(aios_resource_describe(h.directory,t.resource,&gone)==AIOS_STALE);
    free(a);host_close(&h);
    printf("  %4u contexts: %" PRIu64 " bytes of theirs, %" PRIu64 " KiB resident, %" PRIu64 " bytes more for each\n",
           n,(uint64_t)n*sizeof(state),after.pss/KIB,growth/n);
    report("%s{\"contexts\": %u, \"shared_bytes\": %zu, \"private_bytes\": %zu, \"pss\": %" PRIu64 ", \"rss\": %" PRIu64
           ", \"growth\": %" PRIu64 ", \"per_context\": %" PRIu64 "}",n==1?"\"sharing\": [":", ",n,t.bytes,n*sizeof(state),after.pss,after.rss,growth,growth/n);
}
/* What the runtime allocated itself, with an owner among the contexts. */
static void owned(void) {
    host h;host_open(&h,&(host_options){.lanes=2,.contexts=4,.private_bytes=MIB});
    aios_drone c[3];for(int i=0;i<3;i++)host_admit(&h,&c[i],64*KIB);
    aios_resource r;aios_reference mine,yours,again;void *w;const void *p,*q;size_t bytes;
    const aios_resource_spec spec={.type=9,.bytes=MIB,.owner=c[0],.flags=AIOS_RESOURCE_PROTECT,.public_rights=AIOS_RIGHT_READ};
    OK(aios_resource_create(h.directory,&spec,&r,&w));
    CHECK(aios_resource_acquire(h.directory,r,&c[1],AIOS_RIGHT_READ,&yours)==AIOS_BUSY);    /* not finished */
    table_fill(w,MIB/4);
    CHECK(aios_resource_seal(h.directory,&c[1],r,&mine)==AIOS_FOREIGN);                      /* not theirs */
    OK(aios_resource_seal(h.directory,&c[0],r,&mine));
    CHECK(shared_bytes(&h)==MIB && !external(&h));
    OK(aios_resource_acquire(h.directory,r,&c[1],AIOS_RIGHT_READ,&yours));
    OK(aios_reference_data(h.directory,mine,&p,&bytes));CHECK(p==w && bytes==MIB);
    OK(aios_reference_data(h.directory,yours,&q,&bytes));CHECK(q==p);
    /* A writer is stopped by the host, not by good manners. */
    const pid_t child=fork();NEED(child>=0);
    if(!child){NEED(freopen("/dev/null","w",stderr));*(volatile uint32_t*)w=1;_exit(0);}
    int status;NEED(waitpid(child,&status,0)==child);
    CHECK(!(WIFEXITED(status) && WEXITSTATUS(status)==0));
    /* Rights are those that were granted, handles those that were issued to the caller. */
    CHECK(aios_resource_acquire(h.directory,r,&c[1],AIOS_RIGHT_READ|AIOS_RIGHT_SHARE,&again)==AIOS_REFUSED);
    CHECK(aios_reference_share(h.directory,&c[1],yours,&c[2],AIOS_RIGHT_READ,&again)==AIOS_REFUSED);
    CHECK(aios_reference_release(h.directory,&c[2],yours)==AIOS_FOREIGN);
    CHECK(aios_resource_retire(h.directory,&c[1],r)==AIOS_FOREIGN);
    /* In use by a callback, say. */
    OK(aios_reference_pin(h.directory,yours));
    CHECK(aios_reference_release(h.directory,&c[1],yours)==AIOS_BUSY && aios_context_retire(h.authority,c[1])==AIOS_BUSY);
    OK(aios_reference_unpin(h.directory,yours));
    /* A reference changes hands: exactly one of the two has it. */
    OK(aios_reference_transfer(h.directory,&c[0],mine,&c[2],AIOS_RIGHT_READ,&again));
    CHECK(aios_reference_data(h.directory,mine,&p,&bytes)==AIOS_STALE && holders(&h,r)==2);
    /* Its owner leaves; the users keep it. */
    OK(aios_context_retire(h.authority,c[0]));
    OK(aios_reference_data(h.directory,yours,&q,&bytes));CHECK(((const uint32_t*)q)[77]==(77u*2654435761u));
    OK(aios_reference_release(h.directory,&c[1],yours));
    CHECK(aios_reference_release(h.directory,&c[1],yours)==AIOS_STALE && shared_bytes(&h)==MIB);
    OK(aios_reference_release(h.directory,&c[2],again));
    CHECK(!shared_bytes(&h) && aios_resource_acquire(h.directory,r,&c[1],AIOS_RIGHT_READ,&yours)==AIOS_STALE);
    for(int i=1;i<3;i++)OK(aios_context_retire(h.authority,c[i]));
    host_close(&h);
}
/* Lent for a while and without a word at the end; a limit; and handles of another runtime. */
static void lent(void) {
    host h,other;const host_options o={.lanes=1,.contexts=2,.private_bytes=MIB};
    host_open(&h,&o);host_open(&other,&o);
    static const uint32_t words[1024]={1,2,3};
    const aios_resource_spec spec={.type=1,.bytes=sizeof(words),.public_rights=AIOS_RIGHT_READ};
    const aios_external memory={words,NULL,NULL};
    aios_resource r,more;aios_reference mine,theirs;const void *p;size_t bytes;
    OK(aios_directory_limit_external(h.directory,sizeof(words)));
    OK(aios_resource_adopt(h.directory,&spec,&memory,&r,&mine));
    CHECK(aios_resource_adopt(h.directory,&spec,&memory,&more,NULL)==AIOS_REFUSED);
    OK(aios_reference_data(h.directory,mine,&p,&bytes));CHECK(p==words && bytes==sizeof(words));
    CHECK(aios_reference_data(other.directory,mine,&p,&bytes)==AIOS_FOREIGN);
    CHECK(aios_resource_acquire(other.directory,r,NULL,AIOS_RIGHT_READ,&theirs)==AIOS_FOREIGN);
    aios_drone c;host_admit(&other,&c,0);
    CHECK(aios_resource_acquire(h.directory,r,&c,AIOS_RIGHT_READ,&theirs)==AIOS_FOREIGN);
    OK(aios_context_retire(other.authority,c));
    CHECK(aios_resource_retire(h.directory,NULL,r)==AIOS_BUSY);           /* still lent */
    OK(aios_reference_release(h.directory,NULL,mine));
    aios_resource_info i;CHECK(aios_resource_describe(h.directory,r,&i)==AIOS_STALE);  /* and back */
    aios_external_stats e;OK(aios_directory_get_external_stats(h.directory,&e));
    CHECK(e.adopted==1 && e.released==1 && e.refusals==1 && !e.bytes);
    host_close(&h);host_close(&other);
}
/* References come and go on eight threads while the resource is on its way out. */
#define THREADS 8
#define TURNS 20000
typedef struct {host *h;aios_resource r;aios_drone c[THREADS];const void *words;atomic_uint taken,next;} crowd;
static void *visitor(void *user) {
    crowd *w=user;const uint32_t me=atomic_fetch_add(&w->next,1);uint32_t seed=me+1;
    for(int i=0;i<TURNS;i++) {
        aios_reference a,b;const void *p;size_t bytes;const uint32_t you=next_random(&seed)%THREADS;
        OK(aios_resource_acquire(w->h->directory,w->r,&w->c[me],AIOS_RIGHT_READ|AIOS_RIGHT_SHARE,&a));
        if(i%3==0) {
            OK(aios_reference_share(w->h->directory,&w->c[me],a,&w->c[you],AIOS_RIGHT_READ,&b));
            OK(aios_reference_release(w->h->directory,&w->c[you],b));
        } else if(i%3==1) {
            OK(aios_reference_transfer(w->h->directory,&w->c[me],a,&w->c[you],AIOS_RIGHT_READ|AIOS_RIGHT_SHARE,&b));
            NEED(aios_reference_release(w->h->directory,&w->c[me],a)==AIOS_STALE);
            OK(aios_reference_transfer(w->h->directory,&w->c[you],b,&w->c[me],AIOS_RIGHT_READ,&a));
        }
        OK(aios_reference_data(w->h->directory,a,&p,&bytes));NEED(p==w->words);
        OK(aios_reference_release(w->h->directory,&w->c[me],a));
        atomic_fetch_add(&w->taken,1);
    }
    return NULL;
}
static void crowded(void) {
    host h;table t;crowd w;memset(&w,0,sizeof(w));
    host_open(&h,&(host_options){.lanes=1,.contexts=THREADS});table_open(&t,&h,TABLE_WORDS);
    w.h=&h;w.r=t.resource;w.words=t.words;
    for(int i=0;i<THREADS;i++)host_admit(&h,&w.c[i],0);
    pthread_t thread[THREADS];
    for(int i=0;i<THREADS;i++)NEED(!pthread_create(&thread[i],NULL,visitor,&w));
    for(int i=0;i<THREADS;i++)NEED(!pthread_join(thread[i],NULL));
    CHECK(atomic_load(&w.taken)==THREADS*TURNS && !holders(&h,t.resource) && !atomic_load(&t.returned));
    for(int i=0;i<THREADS;i++)OK(aios_context_retire(h.authority,w.c[i]));
    table_close(&t,&h);host_close(&h);
}
void stage_resources(void) {
    static const uint32_t n[]={1,8,32,128,256,512,1024};
    for(size_t i=0;i<sizeof(n)/sizeof(*n);i++)share(n[i]);
    report("], ");
    owned();lent();crowded();
}
