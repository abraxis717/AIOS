/* S10K: the application has two accelerators besides the processors. They are simulated, so
 * this says something about order, ownership and accounts, and nothing about hardware.
 *
 * A context goes through rounds. In each, its state is advanced by a processor, by the first
 * device on a copy in the memory of that device, and by the second on a copy in memory that
 * the system and the device share; the second one mixes both results, and a processor takes
 * the mixture back. Which step needs which is said with the requests (.after), every copy is
 * asked for, and the outcome has to be that of the same steps done one after the other. */
#include "fixture.h"
#include <aios/device.h>
#include <aios/simulated.h>

#define DEVICES 2
enum {ADVANCE,UP_A,ON_A,ACROSS,UP_B,ON_B,INTO_B,MIX_B,DOWN_B,JOIN,STEPS};
static host h;static table t;static aios_devices *d;static aios_simulation *sim;
static aios_device device[DEVICES];static aios_domain memory[DEVICES];
static aios_queue compute[DEVICES],copies[DEVICES];static aios_native native[DEVICES];
static uint32_t rounds_ns;                                  /* what a computation takes on a device */

/* --- the runtime with devices ---------------------------------------------------------- */
static void devices_open(uint32_t n,uint32_t contexts,int peer) {
    /* After the pool and before the contexts, whose ends it has to hear of. */
    aios_devices_config c;aios_devices_defaults(&c);
    c.allocations=2*contexts+64;c.operations=1024;c.fences=64;
    OK(aios_devices_create(&h.threads,&c,h.fms,&d));
    static aios_simulated_device s[DEVICES];memset(s,0,sizeof(s));
    for(uint32_t i=0;i<DEVICES;i++) {
        aios_device_info *f=&s[i].info;
        (void)snprintf(f->name,sizeof(f->name),"Fixture %s",i?"unified":"discrete");
        f->device_class=AIOS_DEVICE_SIMULATED;f->known=AIOS_KNOWN_IDENTITY;f->identity[0]=0xf1;f->identity[1]=(uint8_t)i;
        f->unified=i?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO;f->peer_transfers=peer?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO;
        f->domains=1;f->engines=2;
        f->domain[0]=(aios_domain_info){.kind=i?AIOS_DOMAIN_UNIFIED:AIOS_DOMAIN_DEVICE,.known=AIOS_KNOWN_TOTAL|AIOS_KNOWN_ALIGNMENT,
            .total_bytes=16*MIB,.alignment=256,.host_access=i?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO};
        f->engine[0]=(aios_engine_info){AIOS_QUEUE_COMPUTE|AIOS_QUEUE_TRANSFER,0};f->engine[1]=(aios_engine_info){AIOS_QUEUE_TRANSFER,0};
        s[i].operation_ns=5000;s[i].copy_bytes_per_us=1000;s[i].unordered=i;
    }
    const aios_simulation_config sc={.name="fixture",.device=s,.devices=n,.allocations=2*contexts+64,.queues=8,.operations=1024,
        .offers=AIOS_SIMULATED_NOTIFY|AIOS_SIMULATED_CANCEL|(peer?AIOS_SIMULATED_PEER:0),.threads=&h.threads};
    aios_backend b;aios_device_limits l;uint32_t found=0,all;aios_device list[DEVICES+1];
    OK(aios_simulation_create(&h.platform,&sc,&sim));OK(aios_simulation_backend(sim,&b));
    aios_device_limits_defaults(&l);l.memory_bytes=8*MIB;l.operations=256;l.max_sample_age_ns=30*SECOND;l.interval_ns=MS;l.recovery_samples=1;
    OK(aios_devices_attach(d,&b,&l,&found));CHECK(found==n);
    OK(aios_devices_list(d,list,DEVICES+1,&all));CHECK(all==n+1);
    for(uint32_t i=0;i<n;i++) {
        aios_device_info f;aios_device_status s_;aios_queue_info q;
        device[i]=list[i+1];OK(aios_device_describe(d,device[i],&f));
        CHECK(!strcmp(f.backend,"fixture") && f.device_class==AIOS_DEVICE_SIMULATED && f.unified==(i?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO));
        OK(aios_device_domain(d,device[i],0,&memory[i]));
        AWAIT((aios_control_poke(h.control),aios_device_get_status(d,device[i],&s_)==AIOS_OK && s_.live));     /* measured with the host */
        CHECK(s_.entitlement.memory_bytes[0]==8*MIB && s_.entitlement.operations==256);
        OK(aios_queue_create(d,&(aios_queue_spec){device[i],0,128,0,0},&compute[i]));
        OK(aios_queue_create(d,&(aios_queue_spec){device[i],1,128,0,0},&copies[i]));
        OK(aios_queue_describe(d,compute[i],&q));native[i]=q.native;
    }
}
static void devices_shut(uint32_t n) {
    aios_devices_stats s;aios_simulation_stats m;
    for(uint32_t i=0;i<n;i++){OK(aios_queue_destroy(d,compute[i]));OK(aios_queue_destroy(d,copies[i]));}
    AWAIT(aios_devices_get_stats(d,&s)==AIOS_OK && !s.allocations);         /* the last is given back by the observer */
    CHECK(s.begun==s.withdrawn+s.submitted && s.submitted==s.completed+s.failed+s.lost && !s.duplicates);
    CHECK(s.allocated==s.freed && s.handles_given==s.handles_released && s.fences_created==s.fences_released);
    OK(aios_devices_detach(d,"fixture"));OK(aios_devices_destroy(d));
    /* The other side has accounts of its own. */
    OK(aios_simulation_get_stats(sim,&m));
    CHECK(!m.premature && !m.violations && m.allocated==m.freed && !m.bytes && !m.outstanding && m.submitted==s.submitted);
    OK(aios_simulation_destroy(sim));
    device_work.submitted+=s.submitted;device_work.completed+=s.completed;device_work.failed+=s.failed;device_work.lost+=s.lost;
}
device_tally device_work;

/* --- the application --------------------------------------------------------------------- */
typedef struct {state s,from_a,back;} own;                  /* in a private block of the context */
typedef struct unit unit;
typedef struct {unit *u;int what;aios_native at;} step;      /* at: what it computes on */
struct unit {
    aios_drone context;aios_block block;own *o;aios_allocation a,b;
    step step[STEPS];aios_request last;uint32_t done,submitted;
    uint32_t devices;                                       /* that it uses: 0, 1 or 2 */
};
static uint64_t *mixture(uint64_t *to,const uint64_t *with){for(uint32_t i=0;i<STATE_WORDS;i++)to[i]=to[i]*3+with[i];return to;}
static void join(state *s,const state *back){for(uint32_t i=0;i<STATE_WORDS;i++)s->word[i]^=back->word[i];}
/* What a device computes, on its own thread and in its own memory. */
static int compute_there(void *user,aios_simulation *x) {
    const step *w=user;
    state *s=aios_simulation_memory(x,w->at);if(!s)return -9;
    if(w->what==MIX_B)(void)mixture(s[0].word,s[1].word);else state_step(t.words,s,16);
    return 0;
}
static int run(void *user,aios_lane_view *lane) {
    step *w=user;unit *u=w->u;own *o=u->o;
    if(w->what==ADVANCE || w->what==JOIN) {
        if(w->what==ADVANCE)state_step(t.words,&o->s,16);else if(u->devices)join(&o->s,u->devices==2?&o->back:&o->from_a);
        lane->operations=1;return AIOS_TASK_DONE;
    }
    const uint32_t on=w->what==UP_A || w->what==ON_A || w->what==ACROSS;       /* the first device, or else the second */
    const int calculates=w->what==ON_A || w->what==ON_B || w->what==MIX_B;
    aios_operation_spec s;aios_operation id;memset(&s,0,sizeof(s));
    s.queue=(calculates?compute:copies)[!on];s.context=lane->context;s.kind=AIOS_OPERATION_COMPUTE;s.flags=AIOS_OPERATION_WAIT;s.lane=lane;
    int rc;
    if(calculates) {
        aios_allocation_use use={on?u->a:u->b,AIOS_ACCESS_READ|AIOS_ACCESS_WRITE,0};aios_native fence;
        s.uses=&use;s.use_count=1;
        if((rc=aios_operation_begin(d,&s,&id))==AIOS_OK) {
            NEED(aios_allocation_native(d,use.allocation,&w->at)==AIOS_OK);
            const aios_simulated_work work={.run=compute_there,.user=w,.duration_ns=rounds_ns,.uses=&w->at,.use_count=1};
            rc=aios_simulation_submit(sim,native[!on],&work,&fence);
            if(rc!=AIOS_OK){NEED(aios_operation_withdraw(d,id,rc<0?rc:-1)==AIOS_OK);return rc<0?rc:-1;}
            NEED(aios_operation_submitted(d,id,&fence,1)==AIOS_OK);
        }
    } else {
        static const aios_transfer_direction way[STEPS]={[UP_A]=AIOS_TRANSFER_TO_DEVICE,[UP_B]=AIOS_TRANSFER_TO_DEVICE,
            [ACROSS]=AIOS_TRANSFER_FROM_DEVICE,[INTO_B]=AIOS_TRANSFER_TO_DEVICE,[DOWN_B]=AIOS_TRANSFER_FROM_DEVICE};
        const aios_transfer_end a={.allocation=u->a},b={.allocation=u->b},b1={.allocation=u->b,.offset=sizeof(state)};
        aios_transfer c={.bytes=sizeof(state)};
        if(w->what==UP_A){c.from.address=&o->s;c.to=a;}
        if(w->what==UP_B){c.from.address=&o->s;c.to=b;}
        if(w->what==ACROSS){c.from=a;c.to.address=&o->from_a;}
        if(w->what==INTO_B){c.from.address=&o->from_a;c.to=b1;}
        if(w->what==DOWN_B){c.from=b;c.to.address=&o->back;}
        s.blocks=&u->block;s.block_count=1;                 /* the host's end stays where it is until the copy is done */
        rc=aios_operation_transfer(d,&s,way[w->what],&c,1,&id);
    }
    return rc==AIOS_OK?AIOS_TASK_SUBMITTED:rc==AIOS_BUSY?AIOS_TASK_DEFER:rc==AIOS_OVERFLOW?AIOS_TASK_YIELD:rc<0?rc:-100;
}
static void unit_open(unit *u,uint32_t id,uint32_t devices) {
    void *p;memset(u,0,sizeof(*u));u->devices=devices;
    host_admit(&h,&u->context,sizeof(own)+64);
    OK(aios_memory_allocate(h.memory,u->context,sizeof(own),64,&u->block,&p));u->o=memset(p,0,sizeof(own));state_begin(&u->o->s,id);
    if(devices>0)OK(aios_allocation_create(d,&(aios_allocation_spec){.domain=memory[0],.bytes=sizeof(state),.purpose=AIOS_ALLOCATION_PRIVATE,.owner=u->context},&u->a));
    if(devices>1)OK(aios_allocation_create(d,&(aios_allocation_spec){.domain=memory[1],.bytes=2*sizeof(state),.purpose=AIOS_ALLOCATION_PRIVATE,.owner=u->context},&u->b));
    for(int i=0;i<STEPS;i++)u->step[i]=(step){.u=u,.what=i};
}
/* One round, submitted at once. What needs what is all there is to say. */
static void submit_round(unit *u) {
    static const struct {uint32_t devices;int after[2];} plan[STEPS]={[ADVANCE]={0,{-1,-1}},
        [UP_A]={1,{ADVANCE,-1}},[ON_A]={1,{UP_A,-1}},[ACROSS]={1,{ON_A,-1}},
        [UP_B]={2,{ADVANCE,-1}},[ON_B]={2,{UP_B,-1}},[INTO_B]={2,{ACROSS,-1}},[MIX_B]={2,{ON_B,INTO_B}},[DOWN_B]={2,{MIX_B,-1}},[JOIN]={0,{-1,-1}}};
    const int last=u->devices==2?DOWN_B:u->devices?ACROSS:ADVANCE;
    aios_request r[STEPS];
    for(int i=0;i<STEPS;i++) {
        if(plan[i].devices>u->devices)continue;
        aios_request_spec q={.context=u->context,.run=run,.user=&u->step[i],.width=1,.flags=AIOS_TASK_DEFERRABLE|AIOS_TASK_EXTERNAL};
        if(i==ADVANCE && u->submitted)q.after[q.after_count++]=u->last;
        if(i==JOIN)q.after[q.after_count++]=r[last];
        for(int k=0;k<2;k++)if(plan[i].after[k]>=0)q.after[q.after_count++]=r[plan[i].after[k]];
        int rc;while((rc=aios_async_submit(h.async,&q,&r[i]))==AIOS_BUSY)rest_ns(20000);
        OK(rc);
    }
    u->last=r[JOIN];u->submitted++;
}
static int unit_agrees(const unit *u,uint32_t id) {
    state s,a,b;state_begin(&s,id);
    for(uint32_t i=0;i<u->done;i++) {
        state_step(t.words,&s,16);if(!u->devices)continue;
        a=s;state_step(t.words,&a,16);if(u->devices==1){join(&s,&a);continue;}
        b=s;state_step(t.words,&b,16);
        (void)mixture(b.word,a.word);join(&s,&b);
    }
    return !memcmp(&s,&u->o->s,sizeof(s));
}
/* Takes what is over and goes on with the next round, until each has done that many. */
static void drive(unit *u,uint32_t n,uint32_t rounds,uint64_t at_least_taken) {
    uint64_t taken=0;uint32_t ready=0;
    for(uint32_t i=0;i<n;i++)ready+=u[i].done>=rounds;
    while(ready<n && (!at_least_taken || taken<at_least_taken)) {
        aios_completion c[64];uint32_t k;OK(aios_async_take(h.async,c,64,PATIENCE,&k));taken+=k;
        for(uint32_t i=0;i<k;i++) {
            const step *w=c[i].user;if(!w)continue;
            if(c[i].outcome!=AIOS_TASK_COMPLETED){fprintf(stderr,"step %d: outcome %u code %d\n",w->what,c[i].outcome,c[i].code);NEED(!"a step failed");}
            if(w->what!=JOIN)continue;
            if(++w->u->done<rounds){if(w->u->submitted<rounds)submit_round(w->u);}else ready++;
        }
    }
}
static void begin(unit *u,uint32_t n,uint32_t rounds){for(uint32_t i=0;i<n;i++)for(uint32_t k=0;k<2 && u[i].submitted<rounds;k++)submit_round(&u[i]);}
static uint64_t of_host(void){aios_ledger_class c;OK(aios_ledger_get_class(h.ledger,AIOS_MEMORY_DEVICE,&c));return c.committed;}
static aios_domain_status domain(uint32_t i){aios_domain_status s;OK(aios_domain_get_status(d,memory[i],&s));return s;}
static aios_device_status status(uint32_t i){aios_device_status s;OK(aios_device_get_status(d,device[i],&s));return s;}

/* --- the devices' weather ------------------------------------------------------------------ */
static void pressure(uint32_t i,uint32_t p) {
    aios_simulated_condition c;OK(aios_simulation_get_condition(sim,i,&c));c.pressure=p;OK(aios_simulation_set_condition(sim,i,&c));
    AWAIT((aios_control_poke(h.control),status(i).entitlement.permitted==(p==AIOS_PRESSURE_NORMAL)));
}
static uint32_t finish(aios_request r){aios_completion c;OK(aios_async_wait(h.async,r,PATIENCE,&c));return c.outcome;}
/* The first device is taken away from under everybody: its work ends, the second one and the
   processors go on, and later everything goes on where it was. */
static void contraction(unit *u,uint32_t n,unit *apart) {
    begin(u,n,40);drive(u,n,40,n*20);
    pressure(0,AIOS_PRESSURE_CRITICAL);
    AWAIT(!status(0).outstanding);
    const uint64_t a=status(0).submitted,b=status(1).submitted;
    for(int i=0;i<20;i++) {
        aios_request r[2];
        for(int k=0;k<2;k++)OK(aios_async_submit(h.async,&(aios_request_spec){.context=apart->context,.run=run,.user=&apart->step[k?ADVANCE:ON_B],.width=1,
            .flags=AIOS_TASK_DEFERRABLE|AIOS_TASK_EXTERNAL},&r[k]));
        for(int k=0;k<2;k++)NEED(finish(r[k])==AIOS_TASK_COMPLETED);
    }
    CHECK(status(0).submitted==a && status(1).submitted>=b+20 && status(1).contractions==0);
    CHECK(domain(0).committed_bytes==(n+1)*((sizeof(state)+255)/256*256));                      /* nobody lost anything */
    pressure(0,AIOS_PRESSURE_NORMAL);
    drive(u,n,40,0);
    CHECK(status(0).recoveries==1 && status(1).recoveries==0 && status(0).submitted>a);
    int same=1;for(uint32_t i=0;i<n;i++)same&=unit_agrees(&u[i],i) && u[i].done==40;
    CHECK(same);
}
/* A fence joins what is not a request: an operation that no callback has begun. */
typedef struct {aios_fence f;atomic_uint runs;} gate;
static int through(void *user,aios_lane_view *lane) {
    gate *g=user;atomic_fetch_add(&g->runs,1);
    const int rc=aios_fence_await(d,g->f,lane);
    return rc==AIOS_BUSY?AIOS_TASK_DEFER:rc;
}
static void fences(unit *u) {
    gate g;memset(&g,0,sizeof(g));OK(aios_fence_create(d,&g.f));aios_request r;aios_fence_result how;aios_operation id;aios_native fence;
    OK(aios_async_submit(h.async,&(aios_request_spec){.context=u->context,.run=through,.user=&g,.width=1,.flags=AIOS_TASK_DEFERRABLE},&r));
    AWAIT(atomic_load(&g.runs)==1);
    CHECK(aios_fence_query(d,g.f,&how)==AIOS_BUSY && aios_fence_release(d,g.f)==AIOS_BUSY);
    aios_operation_spec s;memset(&s,0,sizeof(s));s.queue=compute[1];s.kind=AIOS_OPERATION_COMPUTE;s.fence=g.f;
    OK(aios_operation_begin(d,&s,&id));
    OK(aios_simulation_submit(sim,native[1],&(aios_simulated_work){.duration_ns=MS},&fence));OK(aios_operation_submitted(d,id,&fence,1));
    CHECK(finish(r)==AIOS_TASK_COMPLETED && atomic_load(&g.runs)==2);
    OK(aios_fence_wait(d,g.f,PATIENCE,&how));CHECK(how.outcome==AIOS_TASK_COMPLETED);OK(aios_fence_release(d,g.f));
}
/* The second device is gone with what was on it. The application has a copy, because it asked
   for one, and goes on with a new device in the place of the old one. */
static void loss(unit *u) {
    aios_request r;aios_completion c;const state before=u->o->s;
    rounds_ns=20*MS;
    OK(aios_async_submit(h.async,&(aios_request_spec){.context=u->context,.run=run,.user=&u->step[ON_B],.width=1,.flags=AIOS_TASK_EXTERNAL|AIOS_TASK_DEFERRABLE},&r));
    AWAIT(status(1).outstanding==1);
    aios_simulated_condition w;OK(aios_simulation_get_condition(sim,1,&w));w.state=AIOS_DEVICE_GONE;OK(aios_simulation_set_condition(sim,1,&w));
    OK(aios_device_report_lost(d,device[1]));
    OK(aios_async_wait(h.async,r,PATIENCE,&c));CHECK(c.outcome==AIOS_TASK_FAILED && c.code==AIOS_LOST);
    CHECK(status(0).live && status(0).lost==0 && !memcmp(&before,&u->o->s,sizeof(before)));
    aios_operation_spec s;aios_operation none;memset(&s,0,sizeof(s));s.queue=compute[1];s.kind=AIOS_OPERATION_COMPUTE;
    CHECK(aios_operation_begin(d,&s,&none)==AIOS_LOST);
    rounds_ns=5000;
}
void stage_devices(void) {
    enum {N=24};static unit u[N+1];
    host_open(&h,&(host_options){.lanes=3,.contexts=N+1,.requests=1024,.private_bytes=(N+1)*(sizeof(own)+64)});
    table_open(&t,&h,TABLE_WORDS);rounds_ns=5000;
    devices_open(2,N+1,0);
    for(uint32_t i=0;i<=N;i++)unit_open(&u[i],i,2);
    host_lanes(&h,3);
    /* Memory of the first is its own; that of the second is the system's, counted there and once. */
    CHECK(domain(1).coupled && !domain(0).coupled && domain(1).committed_bytes==of_host() && domain(0).committed_bytes>0);
    aios_device_status p;aios_device all[1];uint32_t n;aios_device_info f;
    (void)aios_devices_list(d,all,1,&n);OK(aios_device_get_status(d,all[0],&p));OK(aios_device_describe(d,all[0],&f));
    CHECK(f.device_class==AIOS_DEVICE_CPU && p.entitlement.operations==3);                       /* the processor is device 0 */
    void *near;CHECK(aios_allocation_host(d,u[0].b,&near)==AIOS_OK && near && aios_allocation_host(d,u[0].a,&near)==AIOS_REFUSED);

    begin(u,N,30);drive(u,N,30,0);
    int same=1;for(uint32_t i=0;i<N;i++)same&=unit_agrees(&u[i],i) && u[i].done==30;
    CHECK(same);
    contraction(u,N,&u[N]);
    fences(&u[0]);
    loss(&u[N]);
    /* Contexts give back what they have on devices when they end, also on the one that is gone. */
    for(uint32_t i=0;i<=N;i++){OK(aios_async_end_context(h.async,u[i].context,AIOS_POOL_DRAIN,NULL));OK(aios_context_retire(h.authority,u[i].context));}
    AWAIT(!domain(0).committed_bytes && !domain(1).committed_bytes && !of_host());
    aios_devices_stats s;OK(aios_devices_get_stats(d,&s));CHECK(s.devices_lost==1 && s.lost==1 && s.threads==1);
    report("\"rounds\": %d, \"device_operations\": %" PRIu64 ", ",N*40,s.submitted);
    devices_shut(2);
    table_close(&t,&h);host_close(&h);
}

/* --- S10Q: how many contexts, and which devices -------------------------------------------- */
static uint32_t threads_now(void) {
    char line[128];unsigned n=0;FILE *f=fopen("/proc/self/status","r");NEED(f);
    while(fgets(line,sizeof(line),f))if(sscanf(line,"Threads: %u",&n)==1)break;
    (void)fclose(f);return n;
}
static void devices_cell(uint32_t contexts,uint32_t devices,int first) {
    static unit u[1024];static uint32_t usual;
    host_open(&h,&(host_options){.lanes=4,.contexts=contexts,.requests=2*STEPS*contexts+64,.private_bytes=contexts*(sizeof(own)+64)});
    table_open(&t,&h,TABLE_WORDS);rounds_ns=2000;
    if(devices)devices_open(devices,contexts,0);
    for(uint32_t i=0;i<contexts;i++)unit_open(&u[i],i,devices);
    host_lanes(&h,4);
    const uint32_t rounds=contexts<32?64:contexts<256?16:4;
    const uint64_t t0=now_ns();begin(u,contexts,rounds);drive(u,contexts,rounds,0);const double s=(double)(now_ns()-t0)/1e9;
    int same=1;for(uint32_t i=0;i<contexts;i++)same&=unit_agrees(&u[i],i) && u[i].done==rounds;
    CHECK(same);
    /* Four lanes, the control service, one observer, and one thread for each imitated device. */
    const uint32_t threads=threads_now();
    if(first)usual=threads;                                 /* a sanitizer may have one of its own */
    CHECK(threads==usual+(devices?1+devices:0));
    aios_devices_stats x;memset(&x,0,sizeof(x));if(devices)OK(aios_devices_get_stats(d,&x));
    const footprint f=measure();
    say("  %4u contexts, %u devices: %6.0f rounds/s, %7" PRIu64 " device operations, most at once %3u, %u threads, %5" PRIu64 " KiB\n",
        contexts,devices,contexts*rounds/s,x.submitted,x.peak_outstanding,threads,f.pss/1024);
    report("%s{\"contexts\": %u, \"devices\": %u, \"rounds_per_s\": %.0f, \"device_operations\": %" PRIu64 ", \"peak_outstanding\": %u, \"threads\": %u, \"pss\": %" PRIu64 "}",
        first?"\"cells\": [":", ",contexts,devices,contexts*rounds/s,x.submitted,x.peak_outstanding,threads,f.pss);
    for(uint32_t i=0;i<contexts;i++)OK(aios_context_retire(h.authority,u[i].context));
    if(devices)devices_shut(devices);
    table_close(&t,&h);host_close(&h);
}
void stage_device_matrix(void) {
    static const uint32_t contexts[]={1,8,32,128,256,512,1024};
    for(size_t i=0;i<sizeof(contexts)/sizeof(*contexts);i++)for(uint32_t k=0;k<=2;k++)devices_cell(contexts[i],k,!i && !k);
    report("], ");
}
