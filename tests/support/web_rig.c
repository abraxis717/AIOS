#define _POSIX_C_SOURCE 200809L
#include "web_rig.h"
#include <string.h>
#include <time.h>
static int hurry(void *r){return ((web_rig*)r)->impatient;}
/* Sessions without a page, such as processes, cannot do anything. */
#define W (((web_rig*)c)->web)
static int c_quiesce(void *c,aios_session s,void *p){return p?web_quiesce(W,s,p):AIOS_REFUSED;}
static int c_resume(void *c,aios_session s,void *p){return p?web_resume(W,s,p):AIOS_REFUSED;}
static int c_compact(void *c,aios_session s,void *p){return p?web_compact(W,s,p):AIOS_REFUSED;}
static int c_measure(void *c,aios_session s,void *p,uint64_t *r,uint64_t *b){*r=*b=0;return p?web_measure(W,s,p,r,b):AIOS_REFUSED;}
static int c_view(void *c,aios_session s,void *p,const void **at,uint64_t *n){return p?web_view(W,s,p,at,n):AIOS_REFUSED;}
static int c_release(void *c,aios_session s,void *p){return p?web_release(W,s,p):AIOS_REFUSED;}
static int c_restore(void *c,aios_session s,void *p,const void *at,uint64_t n){return p?web_restore(W,s,p,at,n):AIOS_REFUSED;}
void web_rig_open(web_rig *r,const web_rig_config *q) {
    static const char *arguments[3],*const plain[]={"PATH=/usr/bin",NULL};
    keeper_policy p,here;aios_setup s;
    memset(r,0,sizeof(*r));arguments[0]="web-engine";arguments[1]=q->worker;
    CHECK(aios_host_platform(&r->host)==AIOS_OK && keeper_policy_here(&r->host,&here)==AIOS_OK && aios_setup_defaults(&s,sizeof(s))==AIOS_OK);
    MUST(keeper_policy_for(here.usable_bytes<8000*MIB?here.usable_bytes:8000*MIB,0,&p)==AIOS_OK);
    p.engines=q->count;p.engine_bytes=q->engine_bytes;p.limit_bytes=q->count*q->engine_bytes+p.store_bytes+64*MIB;p.sessions=2*q->pages;
    keeper_policy_apply(&p,&s);
    s.profile.diagnostics=0;s.profile.host_reserve_bytes=0;s.sessions.min_residency_ns=1;s.sessions.restore_interval_ns=1;
    aios_session_contract contract={sizeof(contract),0,r,c_quiesce,c_resume,c_compact,c_measure,c_view,c_release,c_restore};
    MUST(aios_instance_open_setup(&s,&r->instance)==AIOS_OK && aios_instance_get(r->instance,&r->part)==AIOS_OK);
    MUST(aios_sessions_create(&r->host,&s.sessions,&contract,NULL,r->part.fms,&r->graph)==AIOS_OK);
    MUST(engines_create(&(engines_config){.part=&r->part,.program=q->program,.arguments=arguments,.environment=q->environment?q->environment:plain,.group=q->group,
        .count=q->count,.tasks=64,.memory_bytes=q->engine_bytes,.text_bytes=p.text_bytes,.admit_ns=UINT64_C(3000000000),.start_ns=UINT64_C(20000000000),.load_ns=q->load_ns,.hurry=hurry,.user=r},&r->engines)==AIOS_OK);
    MUST((r->web=web_make(&(web_config){.ledger=r->part.ledger,.platform=&r->host,.engines=r->engines,.pages=q->pages,.text_bytes=p.text_bytes}))!=NULL);
    web_use(r->web,r->graph);
}
uint64_t web_rig_charged(web_rig *r) {
    aios_ledger_usage l;uint64_t n=0;MUST(aios_ledger_get_usage(r->part.ledger,&l)==AIOS_OK);
    for(int i=0;i<AIOS_MEMORY_CLASSES;i++)n+=l.reserved[i]+l.committed[i];
    return n;
}
aios_session_view web_rig_view(web_rig *r,aios_session s) {
    aios_session_view v;memset(&v,0,sizeof(v));MUST(aios_session_get(r->graph,s,&v,sizeof(v))==AIOS_OK);return v;
}
void web_rig_shut(web_rig *r) {
    web_destroy(r->web);engines_destroy(r->engines);MUST(aios_sessions_destroy(r->graph)==AIOS_OK);
    int rc=AIOS_BUSY;
    for(int i=0;i<100 && rc==AIOS_BUSY;i++){rc=aios_instance_close(r->instance,1);if(rc==AIOS_BUSY)nanosleep(&(struct timespec){0,20000000},NULL);}
    MUST(rc==AIOS_OK);
}
