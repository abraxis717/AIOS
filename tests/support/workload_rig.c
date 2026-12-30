#define _POSIX_C_SOURCE 200809L
#include "workload_rig.h"
#include "aios_test.h"
#include <string.h>

static int start(void *context,const aios_workload_start_info *s,void **out) {
    workloads_rig *r=context;const script *is=s->launch;
    static const script plain;
    if(!is)is=&plain;
    *out=NULL;
    if(is->start!=AIOS_OK && !is->leaves_something)return is->start;
    while(atomic_flag_test_and_set(&r->guard)){}
    scripted *p=NULL;
    for(uint32_t i=0;i<SCRIPTED && !p;i++)if(!r->process[i].used)p=&r->process[i];
    MUST(p);
    memset(p,0,sizeof(*p));atomic_flag_clear(&p->at);p->used=1;p->is=*is;p->info=*s;
    atomic_flag_clear(&r->guard);
    atomic_fetch_add(&r->started,1);
    unsigned n=atomic_fetch_add(&r->alive,1)+1,peak=atomic_load(&r->peak);
    while(n>peak && !atomic_compare_exchange_weak(&r->peak,&peak,n)){}
    *out=p;
    return is->start;
}
static int fails(atomic_int *n) {
    int v=atomic_load(n);
    while(v>0 && !atomic_compare_exchange_weak(n,&v,v-1)){}
    return v>0;
}
static int observe_it(void *context,void *process,int measure,aios_workload_observation *o) {
    workloads_rig *r=context;scripted *p=process;
    if(fails(&r->fail_observe))return AIOS_INTERNAL;
    if(!p->frozen || p->killed)p->observed++;
    if(!p->over) {
        if(p->killed && p->observed>=p->ended_at)p->over=1;
        else if(p->is.exit_after && p->observed>=p->is.exit_after)p->over=1;
        else if(p->input_over && !p->is.ignores_input)p->over=1;
        else if(p->stop_seen && !p->is.ignores_stop)p->over=1;
    }
    o->state=p->over?AIOS_PROCESS_OVER:p->observed>p->is.slow_start?AIOS_PROCESS_RUNNING:AIOS_PROCESS_PREPARING;
    if(p->over) {
        o->end=p->killed?AIOS_END_SIGNAL:p->stop_seen && !p->input_over?AIOS_END_ASKED:AIOS_END_EXIT;
        o->code=p->killed?9:o->end==AIOS_END_ASKED?15:p->is.code;
    }
    if(measure) {
        o->known=AIOS_WORKLOAD_KNOWS_PID|p->is.known;o->pid=1000+(p-r->process);
        if(o->known&AIOS_WORKLOAD_KNOWS_CEILING)o->ceiling_bytes=p->is.ceiling?p->is.ceiling:p->info.ceiling_bytes;
        o->current_bytes=p->is.current;o->cached_bytes=p->is.cached;o->peak_bytes=p->is.peak;o->resident_bytes=p->is.resident;
    }
    return AIOS_OK;
}
static int ask_it(void *context,void *process,uint32_t request) {
    workloads_rig *r=context;scripted *p=process;
    MUST(request && request<8);
    atomic_fetch_add(&r->asked[request],1);
    if(fails(&r->fail_ask))return AIOS_INTERNAL;
    switch(request) {
    case AIOS_ASK_END_INPUT:p->input_over=1;break;
    case AIOS_ASK_STOP:p->stop_seen=1;break;
    case AIOS_ASK_KILL:if(!p->killed){p->killed=1;p->ended_at=p->observed+p->is.dies_slowly;}break;
    default:if(p->is.cannot_freeze)return AIOS_REFUSED;p->frozen=request==AIOS_ASK_FREEZE;break;
    }
    return AIOS_OK;
}
static int read_it(void *context,void *process,uint32_t stream,void *to,uint32_t bytes,uint32_t *done) {
    (void)context;scripted *p=process;
    if(stream>=AIOS_WORKLOAD_OUTPUT) {
        if(stream>AIOS_WORKLOAD_OUTPUT || !p->is.says || p->observed<=p->is.slow_start)return AIOS_BUSY;
        uint32_t n=(uint32_t)strlen(p->is.says+p->said);
        if(!n)return AIOS_BUSY;
        if(n>bytes)n=bytes;
        memcpy(to,p->is.says+p->said,n);p->said+=(int)n;*done=n;return AIOS_OK;
    }
    if(p->taken[stream]==p->from_bytes[stream]) {
        if(p->hung_up[stream] || p->over){*done=0;return AIOS_OK;}
        return AIOS_BUSY;
    }
    uint32_t n=p->from_bytes[stream]-p->taken[stream];
    if(n>bytes)n=bytes;
    memcpy(to,p->from[stream]+p->taken[stream],n);p->taken[stream]+=n;*done=n;
    if(p->taken[stream]==p->from_bytes[stream])p->taken[stream]=p->from_bytes[stream]=0;
    return AIOS_OK;
}
static int write_it(void *context,void *process,uint32_t stream,const void *from,uint32_t bytes,uint32_t *done) {
    (void)context;scripted *p=process;
    if(p->hung_up[stream] || p->over)return AIOS_LOST;
    if(p->full[stream] || p->frozen)return AIOS_BUSY;
    memcpy(p->to[stream],from,bytes);p->to_bytes[stream]=bytes;*done=bytes;
    if(p->is.echo){memcpy(p->from[stream],from,bytes);p->from_bytes[stream]=bytes;}
    return AIOS_OK;
}
static void hold(scripted *p){while(atomic_flag_test_and_set(&p->at)){}}
static int let(scripted *p,int rc){atomic_flag_clear(&p->at);return rc;}
static int observe(void *c,void *p,int measure,aios_workload_observation *o){hold(p);return let(p,observe_it(c,p,measure,o));}
static int ask(void *c,void *p,uint32_t request){hold(p);return let(p,ask_it(c,p,request));}
static int reading(void *c,void *p,uint32_t stream,void *to,uint32_t n,uint32_t *done){hold(p);return let(p,read_it(c,p,stream,to,n,done));}
static int writing(void *c,void *p,uint32_t stream,const void *from,uint32_t n,uint32_t *done){hold(p);return let(p,write_it(c,p,stream,from,n,done));}
/* Without the lock: nothing may coincide with this. */
static int clear(void *context,void *process) {
    workloads_rig *r=context;scripted *p=process;
    if(p->cleared<p->is.clears_slowly){p->cleared++;return AIOS_BUSY;}
    MUST(p->used && (p->over || p->is.start!=AIOS_OK));
    atomic_fetch_add(&r->cleared,1);atomic_fetch_sub(&r->alive,1);
    while(atomic_flag_test_and_set(&r->guard)){}
    p->used=0;
    atomic_flag_clear(&r->guard);
    return AIOS_OK;
}
static int usage(void *c,void *process,aios_workload_usage *u) {
    (void)c;scripted *p=process;hold(p);
    u->known=AIOS_USAGE_KNOWS_CPU|AIOS_USAGE_KNOWS_SOFT;u->soft_limit_bytes=p->soft?p->soft:UINT64_MAX;
    u->cpu_ns=atomic_load(&rig_clock)/1000*p->is.cpu_milli;
    return let(p,AIOS_OK);
}
static int soft_limit(void *c,void *process,uint64_t bytes) {
    (void)c;scripted *p=process;hold(p);
    if(p->is.no_soft_limit)return let(p,AIOS_REFUSED);
    p->soft=bytes;
    return let(p,AIOS_OK);
}
void rig_adapter(workloads_rig *r) {
    r->adapter=(aios_workload_adapter){sizeof(r->adapter),r,start,observe,ask,reading,writing,clear,usage,soft_limit};
}
void rig_workloads_open(workloads_rig *r,const workloads_rig_config *c) {
    memset(r,0,sizeof(*r));atomic_flag_clear(&r->guard);
    rig_open(&r->g,&c->base);
    rig_adapter(r);
    aios_workloads_config table;aios_workloads_defaults(&table);
    if(!c->no_table)CHECK(aios_workloads_create(&r->g.platform,c->table.capacity?&c->table:&table,&r->adapter,r->g.authority,&r->t)==AIOS_OK);
}
void rig_workloads_shut(workloads_rig *r) {
    if(r->t)MUST(aios_workloads_destroy(r->t)==AIOS_OK);
    MUST(atomic_load(&r->alive)==0 && atomic_load(&r->started)==atomic_load(&r->cleared));
    rig_finish(&r->g);rig_shut(&r->g);
}
aios_workload_spec rig_spec(void) {
    aios_workload_spec s;memset(&s,0,sizeof(s));
    s.name="w";s.reserve_bytes=MIB;s.links=1;s.link[0]=(aios_link_config){1,512,0};
    s.ready_ns=UINT64_C(1000000000);s.stop=AIOS_STOP_BY_INPUT;
    return s;
}
aios_workload rig_registered(workloads_rig *r,const aios_workload_spec *s) {
    aios_workload_spec usual=rig_spec();aios_workload h;
    MUST(aios_workload_register(r->t,s?s:&usual,&h)==AIOS_OK);
    return h;
}
void rig_until(workloads_rig *r,aios_workload h,uint32_t state) {
    for(int i=0;i<1000 && rig_look(r,h).state!=state;i++)MUST(aios_workload_step(r->t,h,NULL)==AIOS_OK);
    MUST(rig_look(r,h).state==state);
}
aios_workload rig_running(workloads_rig *r,const aios_workload_spec *s,const script *is) {
    aios_workload h=rig_registered(r,s);
    MUST(aios_workload_admit(r->t,h)==AIOS_OK && aios_workload_start(r->t,h,is)==AIOS_OK);
    rig_until(r,h,AIOS_WORKLOAD_RUNNING);
    return h;
}
aios_workload_snapshot rig_look(workloads_rig *r,aios_workload h) {
    aios_workload_snapshot s;MUST(aios_workload_get_snapshot(r->t,h,&s)==AIOS_OK);
    MUST(s.drawn_bytes<=s.reserved_bytes && s.now_ns>=s.since_ns);
    if(s.context.generation && s.state!=AIOS_WORKLOAD_CLEARING) {
        uint64_t reserved,committed;
        MUST(aios_ledger_context_bytes(r->g.ledger,s.context,&reserved,&committed)==AIOS_OK);
        MUST(committed==s.drawn_bytes && reserved+committed==s.reserved_bytes);
    }
    return s;
}
aios_workloads_stats rig_table(workloads_rig *r) {
    aios_workloads_stats s;MUST(aios_workloads_get_stats(r->t,&s)==AIOS_OK);
    aios_workload all[AIOS_WORKLOADS_MAX];uint32_t n;
    MUST(aios_workloads_list(r->t,all,AIOS_WORKLOADS_MAX,&n)==AIOS_OK && n==s.registered);
    uint64_t reserved=0,drawn=0;uint32_t active=0,outstanding=0;
    for(uint32_t i=0;i<n;i++) {
        aios_workload_snapshot w=rig_look(r,all[i]);
        reserved+=w.reserved_bytes;drawn+=w.drawn_bytes;active+=w.reserved_bytes!=0;outstanding+=w.outstanding;
    }
    MUST(reserved==s.reserved_bytes && drawn==s.drawn_bytes && active==s.active);
    MUST(s.requests==s.answers+s.abandoned+outstanding);
    MUST(s.registrations==s.retirements+s.registered);
    return s;
}
scripted *rig_process(workloads_rig *r,aios_workload h) {
    aios_workload_snapshot s=rig_look(r,h);
    MUST(s.known&AIOS_WORKLOAD_KNOWS_PID);
    scripted *p=&r->process[s.pid-1000];
    MUST(p->used);
    return p;
}
