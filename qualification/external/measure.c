/* S9I: contexts against lanes, and what the way through the runtime costs. The matrix is
 * about conservation, order and shares; the times mean something on a quiet machine only. */
#include "fixture.h"
#include <aios/client.h>
#include <math.h>

/* --- the matrix: everybody always has one step to do ---------------------------- */
typedef struct {_Alignas(64) uint64_t busy,runs;} lane_time;
static lane_time spent[8];
static int timed(void *user,aios_lane_view *lane) {
    const uint64_t t=now_ns();const int rc=actor_step(user,lane);
    spent[lane->lane].busy+=now_ns()-t;spent[lane->lane].runs++;
    return rc;
}
static double cell(uint32_t contexts,uint32_t lanes,uint64_t length) {
    static actor a[1024];static uint64_t steps[1024];host h;table t;
    host_open(&h,&(host_options){.lanes=lanes,.contexts=contexts,.private_bytes=contexts*sizeof(state)});
    table_open(&t,&h,TABLE_WORDS);
    for(uint32_t i=0;i<contexts;i++){actor_open(&a[i],&h,t.resource,i);a[i].rounds=400;steps[i]=0;}
    host_lanes(&h,lanes);memset(spent,0,sizeof(spent));
    uint64_t accepted=0,taken=0;const uint64_t begin=now_ns();uint64_t end=0;
    aios_request_spec q[AIOS_POOL_GROUP];aios_request r[AIOS_POOL_GROUP];uint32_t n=0;
    for(uint32_t i=0;i<contexts;i++) {
        q[n++]=(aios_request_spec){.context=a[i].context,.run=timed,.user=&a[i],.width=1};
        if(n==AIOS_POOL_GROUP || i+1==contexts){OK(aios_async_submit_group(h.async,q,n,r));accepted+=n;n=0;}
    }
    while(taken<accepted) {
        aios_completion c[AIOS_POOL_GROUP];uint32_t k;
        OK(aios_async_take(h.async,c,AIOS_POOL_GROUP,PATIENCE,&k));taken+=k;n=0;
        const int more=now_ns()-begin<length;if(!more && !end)end=now_ns();
        for(uint32_t i=0;i<k;i++) {
            actor *x=c[i].user;NEED(c[i].outcome==AIOS_TASK_COMPLETED && c[i].context.slot==x->context.slot);
            steps[x-a]++;
            if(more)q[n++]=(aios_request_spec){.context=x->context,.run=timed,.user=x,.width=1};
        }
        if(n){OK(aios_async_submit_group(h.async,q,n,r));accepted+=n;}
    }
    uint64_t busy=0,runs=0;for(uint32_t i=0;i<8;i++){busy+=spent[i].busy;runs+=spent[i].runs;}
    CHECK(runs==accepted && runs==taken);
    double sum=0,squares=0;uint64_t least=UINT64_MAX,most=0;
    for(uint32_t i=0;i<contexts;i++) {
        NEED(actor_agrees(&a[i],i,steps[i]));
        const double s=(double)steps[i];sum+=s;squares+=s*s;
        if(steps[i]<least)least=steps[i];
        if(steps[i]>most)most=steps[i];
    }
    checks+=contexts;
    const footprint f=measure();aios_pool_stats p;OK(aios_pool_get_stats(h.pool,&p));
    CHECK(p.workers==lanes && p.peak_running<=lanes);
    const double seconds=(double)(end-begin)/1e9,rate=(double)runs/seconds,fair=sum*sum/(contexts*squares);
    CHECK(fair>0.5);
    report("%s{\"contexts\": %u, \"lanes\": %u, \"runs_per_s\": %.0f, \"fairness\": %.4f, \"least\": %" PRIu64 ", \"most\": %" PRIu64
           ", \"callback_ns\": %.0f, \"busy_lanes\": %.2f, \"pss\": %" PRIu64 "}",contexts==1 && lanes==1?"\"matrix\": [":", ",
           contexts,lanes,rate,fair,least,most,(double)busy/(double)runs,(double)busy/1e9/seconds,f.pss);
    for(uint32_t i=0;i<contexts;i++)OK(aios_context_retire(h.authority,a[i].context));
    table_close(&t,&h);host_close(&h);
    return rate;
}
void stage_matrix(void) {
    static const uint32_t contexts[]={1,8,32,128,256,512,1024},lanes[]={1,2,4,8};
    for(size_t i=0;i<sizeof(contexts)/sizeof(*contexts);i++) {
        printf("  %4u contexts:",contexts[i]);
        for(size_t k=0;k<sizeof(lanes)/sizeof(*lanes);k++)printf(" %7.0f",cell(contexts[i],lanes[k],100*MS));
        printf("  steps/s with 1, 2, 4, 8 lanes\n");
    }
    report("], ");
}

/* --- the way through the runtime --------------------------------------------------- */
#define SAMPLES 20000
static uint32_t sample[SAMPLES];
static int ascending(const void *a,const void *b){const uint32_t x=*(const uint32_t*)a,y=*(const uint32_t*)b;return (x>y)-(x<y);}
static uint32_t clock_ns;                       /* what reading the clock adds to every sample */
static uint32_t since(uint64_t t){const uint64_t d=now_ns()-t;return d>clock_ns?(uint32_t)(d-clock_ns):0;}
static void percentiles(const char *name,uint32_t *s,uint32_t n) {
    qsort(s,n,sizeof(*s),ascending);
    printf("  %-34s %8u %8u %8u ns\n",name,s[n/2],s[n*95ull/100],s[n*99ull/100]);
    report("\"%s\": [%u, %u, %u], ",name,s[n/2],s[n*95ull/100],s[n*99ull/100]);
}
typedef struct {actor *a;uint64_t begun,ended;} trace;
static int traced(void *user,aios_lane_view *lane) {
    trace *x=user;x->begun=now_ns();const int rc=actor_step(x->a,lane);x->ended=now_ns();return rc;
}
/* One request at a time; gap: how long the application does something else in between. */
static void round_trips(host *h,actor *a,uint64_t gap,uint32_t n,const char *how) {
    static uint32_t submitted[SAMPLES],begun[SAMPLES],taken[SAMPLES],whole[SAMPLES];char name[64];
    for(uint32_t i=0;i<n;i++) {
        trace x={.a=a};aios_request r;aios_completion c;
        if(gap)rest_ns(gap);
        const uint64_t t=now_ns();
        NEED(aios_async_submit(h->async,&(aios_request_spec){.context=a->context,.run=traced,.user=&x,.width=1},&r)==AIOS_OK);
        submitted[i]=since(t);
        NEED(aios_async_wait(h->async,r,PATIENCE,&c)==AIOS_OK);
        const uint64_t e=now_ns();
        begun[i]=(uint32_t)(x.begun-t);taken[i]=(uint32_t)(e-x.ended);whole[i]=(uint32_t)(e-t-(x.ended-x.begun));
    }
    (void)snprintf(name,sizeof(name),"submission, %s",how);percentiles(name,submitted,n);
    (void)snprintf(name,sizeof(name),"until the callback, %s",how);percentiles(name,begun,n);
    (void)snprintf(name,sizeof(name),"callback to application, %s",how);percentiles(name,taken,n);
    (void)snprintf(name,sizeof(name),"there and back, %s",how);percentiles(name,whole,n);
}
static void calls(host *h,actor *a,aios_resource shared) {
    void *p;const void *q;size_t bytes;aios_reference r;
    for(uint32_t i=0;i<SAMPLES;i++){const uint64_t t=now_ns();for(int k=0;k<16;k++)NEED(aios_context_get_state(h->authority,a->context,&p)==AIOS_OK);sample[i]=since(t)/16;}
    percentiles("a call",sample,SAMPLES);
    for(uint32_t i=0;i<SAMPLES;i++){const uint64_t t=now_ns();NEED(aios_resource_acquire(h->directory,shared,&a->context,AIOS_RIGHT_READ,&r)==AIOS_OK);
        sample[i]=since(t);NEED(aios_reference_data(h->directory,r,&q,&bytes)==AIOS_OK && aios_reference_release(h->directory,&a->context,r)==AIOS_OK);}
    percentiles("a reference",sample,SAMPLES);
    static const uint32_t words[1024];static uint32_t back[SAMPLES];
    for(uint32_t i=0;i<SAMPLES;i++) {
        aios_resource x;const aios_resource_spec s={.type=1,.bytes=sizeof(words),.public_rights=AIOS_RIGHT_READ};
        uint64_t t=now_ns();NEED(aios_resource_adopt(h->directory,&s,&(aios_external){words,NULL,NULL},&x,NULL)==AIOS_OK);sample[i]=since(t);
        t=now_ns();NEED(aios_resource_retire(h->directory,NULL,x)==AIOS_OK);back[i]=since(t);
    }
    percentiles("registration",sample,SAMPLES);percentiles("withdrawal",back,SAMPLES);
}
static void groups(host *h,actor *a) {
    aios_request_spec q[AIOS_POOL_GROUP];aios_request r[AIOS_POOL_GROUP];aios_completion c[AIOS_POOL_GROUP];
    for(uint32_t i=0;i<AIOS_POOL_GROUP;i++)q[i]=(aios_request_spec){.context=a[i%8].context,.run=actor_step,.user=&a[i%8],.width=1,.flags=AIOS_TASK_ORDERED};
    for(uint32_t i=0;i<2000;i++) {
        const uint64_t t=now_ns();NEED(aios_async_submit_group(h->async,q,AIOS_POOL_GROUP,r)==AIOS_OK);sample[i]=since(t);
        for(uint32_t left=AIOS_POOL_GROUP,n;left;left-=n)OK(aios_async_take(h->async,c,AIOS_POOL_GROUP,PATIENCE,&n));
    }
    percentiles("submission of 64 together",sample,2000);
}
/* Until no callback runs any more, and until the first one runs again. */
static atomic_uint_fast64_t last_end;
static int stamp(void *user,aios_lane_view *lane) {
    const int rc=actor_step(user,lane);atomic_store(&last_end,now_ns());return rc;
}
static void changes(host *h,actor *a) {
    static uint32_t down[100],up[100];
    a->rounds=20000;
    for(int i=0;i<100;i++) {
        aios_request r[400];for(int k=0;k<400;k++)OK(aios_async_submit(h->async,&(aios_request_spec){.context=a->context,.run=stamp,.user=a,.width=1,.flags=AIOS_TASK_ORDERED},&r[k]));
        rest_ns(MS);
        aios_lane_status l;uint64_t t=now_ns();
        atomic_store(&h->declared,0);OK(aios_control_poke(h->control));
        do OK(aios_authority_lanes(h->authority,&l)); while(l.executing || atomic_load(&h->lanes));
        down[i]=(uint32_t)(now_ns()-t);
        const uint64_t before=atomic_load(&last_end);rest_ns(200000);NEED(atomic_load(&last_end)==before);
        t=now_ns();atomic_store(&h->declared,4);OK(aios_control_poke(h->control));
        while(atomic_load(&last_end)==before)NEED(now_ns()-t<PATIENCE);
        up[i]=(uint32_t)(now_ns()-t);
        NEED(aios_async_end_context(h->async,a->context,AIOS_POOL_CANCEL,NULL)==AIOS_BUSY);
        for(int k=0;k<400;k++){aios_completion c;OK(aios_async_wait(h->async,r[k],PATIENCE,&c));}
    }
    percentiles("withdrawn, last callback over",down,100);percentiles("granted, first callback over",up,100);
    a->rounds=32;
}
/* Where a message has to cross to another process and back. */
static void between(void) {
    static uint8_t data[64*1024];static const uint32_t size[]={64,4096,65536};
    const pid_t server=server_start("measure");aios_client *c=client_open("measure");aios_client_event e;uint64_t id;
    for(size_t k=0;k<sizeof(size)/sizeof(*size);k++) {
        const uint32_t n=4000;char name[64];
        for(uint32_t i=0;i<n;i++) {
            const uint64_t t=now_ns();
            OK(aios_client_call(c,SERVE_ECHO,data,size[k],SECOND,&id));
            do OK(aios_client_next(c,PATIENCE,&e)); while(e.type!=AIOS_CLIENT_END);
            sample[i]=since(t);NEED(e.id==id && e.outcome==AIOS_CALL_DONE);
        }
        (void)snprintf(name,sizeof(name),"another process, %u bytes",size[k]);percentiles(name,sample,n);
    }
    /* As many at once as the service takes from one connection. */
    for(size_t k=0;k<sizeof(size)/sizeof(*size);k++) {
        uint32_t sent=0,done=0;const uint64_t t=now_ns();
        while(now_ns()-t<300*MS || done<sent) {
            while(now_ns()-t<300*MS && sent-done<8){OK(aios_client_call(c,SERVE_ECHO,data,size[k],SECOND,&id));sent++;}
            if(done==sent)break;
            OK(aios_client_next(c,PATIENCE,&e));if(e.type==AIOS_CLIENT_END){NEED(e.outcome==AIOS_CALL_DONE);done++;}
        }
        const double s=(double)(now_ns()-t)/1e9;
        printf("  another process, 8 at once, %5u bytes %8.0f calls/s %7.1f MB/s each way\n",size[k],done/s,done/s*size[k]/1e6);
        report("\"another process, 8 at once, %u bytes\": {\"calls_per_s\": %.0f, \"mb_per_s\": %.1f}, ",size[k],done/s,done/s*size[k]/1e6);
    }
    OK(aios_client_close(c));server_stop(server,1);service_clean("measure");
}
void stage_latency(void) {
    static actor a[8];host h;table t;
    host_open(&h,&(host_options){.lanes=4,.contexts=8,.requests=512,.private_bytes=MIB});table_open(&t,&h,TABLE_WORDS);
    for(uint32_t i=0;i<8;i++)actor_open(&a[i],&h,t.resource,i);
    host_lanes(&h,4);
    clock_ns=0;for(uint32_t i=0;i<SAMPLES;i++){const uint64_t x=now_ns();sample[i]=since(x);}
    qsort(sample,SAMPLES,sizeof(*sample),ascending);clock_ns=sample[SAMPLES/2];
    printf("  %-34s %8s %8s %8s\n","","half","95 %","99 %");
    calls(&h,&a[0],t.resource);
    round_trips(&h,&a[0],0,SAMPLES,"busy");round_trips(&h,&a[1],300000,3000,"now and then");
    groups(&h,a);changes(&h,&a[2]);
    for(uint32_t i=0;i<8;i++)OK(aios_context_retire(h.authority,a[i].context));
    table_close(&t,&h);host_close(&h);
    between();
    report("\"clock_ns\": %u, ",clock_ns);
}
