#include "session_rig.h"
#include "aios_test.h"
#include <string.h>

static uint64_t sum(const unsigned char *p,uint64_t n){uint64_t h=n;while(n--)h=h*31+*p++;return h;}
void app_open(app *a,uint64_t bytes,int compressible) {
    memset(a,0,sizeof(*a));
    a->state=malloc((size_t)bytes);a->bytes=bytes;a->cache_bytes=bytes;a->cache=malloc((size_t)bytes);
    MUST(a->state && a->cache);
    uint64_t x=bytes*0x9e3779b97f4a7c15u+1;
    for(uint64_t i=0;i<bytes;i++) {
        x^=x<<13;x^=x>>7;x^=x<<17;
        a->state[i]=compressible?(unsigned char)("session state "[i%14]+(x%23==0)):(unsigned char)(x>>24);
    }
    a->check=sum(a->state,bytes);
}
void app_close(app *a){free(a->state);free(a->cache);memset(a,0,sizeof(*a));}
int app_whole(const app *a){return a->state && sum(a->state,a->bytes)==a->check;}
static int next(int *n){if(*n<=0)return 0;(*n)--;return 1;}
static void enter(app *a){MUST(!atomic_exchange(&a->inside,1));}
static int leave(app *a,int rc){atomic_store(&a->inside,0);return rc;}
static int quiesce(void *c,aios_session s,void *user) {
    (void)c;(void)s;app *a=user;enter(a);
    MUST(!a->quiet && a->state);
    if(a->during)a->during(a->with);
    if(a->refuse_quiesce)return leave(a,AIOS_BUSY);
    a->quiet=1;return leave(a,AIOS_OK);
}
static int resume(void *c,aios_session s,void *user) {
    (void)c;(void)s;app *a=user;enter(a);
    MUST(a->quiet && a->state);
    if(next(&a->fail_resume))return leave(a,AIOS_INTERNAL);
    a->quiet=0;return leave(a,AIOS_OK);
}
static int compact(void *c,aios_session s,void *user) {
    (void)c;(void)s;app *a=user;enter(a);
    MUST(a->quiet);
    if(next(&a->fail_compact))return leave(a,AIOS_INTERNAL);
    free(a->cache);a->cache=NULL;return leave(a,AIOS_OK);
}
static int measure(void *c,aios_session s,void *user,uint64_t *resident,uint64_t *reclaimable) {
    (void)c;(void)s;app *a=user;enter(a);
    *resident=(a->state?a->bytes:0)+(a->cache?a->cache_bytes:0);*reclaimable=a->cache?a->cache_bytes:0;
    return leave(a,AIOS_OK);
}
static int view(void *c,aios_session s,void *user,const void **state,uint64_t *bytes) {
    (void)c;(void)s;app *a=user;enter(a);
    MUST(a->quiet && a->state);
    if(next(&a->fail_view))return leave(a,AIOS_INTERNAL);
    *state=a->state;*bytes=a->bytes;return leave(a,AIOS_OK);
}
static int release(void *c,aios_session s,void *user) {
    (void)c;(void)s;app *a=user;enter(a);
    MUST(a->quiet && a->state);
    if(next(&a->fail_release))return leave(a,AIOS_INTERNAL);
    memset(a->state,0xdd,(size_t)a->bytes);
    free(a->state);free(a->cache);a->state=a->cache=NULL;return leave(a,AIOS_OK);
}
static int restore(void *c,aios_session s,void *user,const void *state,uint64_t bytes) {
    (void)c;(void)s;app *a=user;enter(a);
    MUST(!a->state && state && bytes);
    if(next(&a->fail_restore))return leave(a,AIOS_INTERNAL);
    a->state=malloc((size_t)bytes);MUST(a->state);
    memcpy(a->state,state,(size_t)bytes);
    a->bytes=bytes;a->quiet=0;return leave(a,AIOS_OK);
}
void rig_look_at(sessions_rig *r,uint64_t available) {
    atomic_fetch_add(&rig_clock,UINT64_C(1000000000));r->available=available;
    rig_sample(&r->g,4,available,AIOS_PRESSURE_NORMAL);
}
void rig_steady(sessions_rig *r,uint64_t available){for(int i=0;i<8;i++)rig_look_at(r,available);}
void rig_sessions_open(sessions_rig *r,const sessions_rig_config *c) {
    memset(r,0,sizeof(*r));
    rig_config base;memset(&base,0,sizeof(base));base.lanes=4;base.contexts=1;
    rig_open_base(&r->g,&base);
    MUST(aios_breakers_defaults(&r->breakers,sizeof(r->breakers),UINT64_C(4096)*MIB,0)==AIOS_OK && aios_fms_set_breakers(r->g.fms,&r->breakers)==AIOS_OK);
    rig_steady(r,2048*MIB);
    r->contract=(aios_session_contract){sizeof(r->contract),0,r,quiesce,resume,compact,measure,view,release,restore};
    aios_sessions_config t;MUST(aios_sessions_defaults(&t,sizeof(t))==AIOS_OK);
    t.sessions=64;t.links=256;t.descriptors=32;t.descriptor_bytes=512;
    if(c && c->table.size)t=c->table;
    if(!c || !c->no_table)CHECK(aios_sessions_create(&r->g.platform,&t,c && c->no_contract?NULL:&r->contract,c?c->codec:NULL,r->g.fms,&r->t)==AIOS_OK);
}
void rig_sessions_shut(sessions_rig *r) {
    if(r->t)MUST(aios_sessions_destroy(r->t)==AIOS_OK);
    MUST(!rig_class(&r->g,AIOS_MEMORY_COMPRESSED).committed && !rig_class(&r->g,AIOS_MEMORY_COMPRESSED).reserved);
    rig_shut_base(&r->g);
}
aios_session_spec rig_session_spec(app *a) {
    aios_session_spec s;memset(&s,0,sizeof(s));
    s.size=sizeof(s);s.kind=AIOS_SESSION_INSTANCE;s.name="an instance";s.user=a;
    s.capabilities=a?AIOS_SESSION_CAPABILITIES:0;s.flags=AIOS_SESSION_AUTHORIZED;
    return s;
}
aios_session rig_session(sessions_rig *r,app *a) {
    aios_session_spec s=rig_session_spec(a);aios_session h;
    MUST(aios_session_add(r->t,&s,&h)==AIOS_OK);
    return h;
}
aios_session_view rig_view(sessions_rig *r,aios_session h) {
    aios_session_view v;MUST(aios_session_get(r->t,h,&v,sizeof(v))==AIOS_OK);
    return v;
}
aios_sessions_stats rig_sessions_stats(sessions_rig *r) {
    aios_sessions_stats s;MUST(aios_sessions_get_stats(r->t,&s,sizeof(s))==AIOS_OK);
    uint32_t cursor=0,n,all=0,state[8]={0},out=0,in=0,descriptors=0,objects=0;uint64_t resident=0,reclaimable=0,store=0,content=0;
    do {
        aios_session h[64];
        MUST(aios_sessions_list(r->t,&cursor,h,64,&n)==AIOS_OK);
        for(uint32_t i=0;i<n;i++) {
            aios_session_view v=rig_view(r,h[i]);
            all++;state[v.state]++;out+=v.links_out;in+=v.links_in;resident+=v.resident_bytes-v.shared_bytes;reclaimable+=v.reclaimable_bytes;
            store+=v.compressed_bytes;content+=v.state_bytes;descriptors+=v.descriptor_bytes!=0;objects+=v.compressed_bytes!=0;
            MUST((v.state==AIOS_RESIDENCY_COMPRESSED)==(v.compressed_bytes!=0));
            uint32_t mine;aios_session next[256];
            /* As many of those that need it now as the table has counted. */
            uint32_t needed=0;
            MUST(aios_session_neighbours(r->t,h[i],AIOS_BOND_DEPENDS,1,next,256,&mine)==AIOS_OK);
            for(uint32_t k=0;k<mine;k++)needed+=rig_view(r,next[k]).state==AIOS_RESIDENCY_ACTIVE;
            MUST(aios_session_neighbours(r->t,h[i],AIOS_BOND_PROTECTS,1,next,256,&mine)==AIOS_OK);
            for(uint32_t k=0;k<mine;k++)needed+=rig_view(r,next[k]).state<AIOS_RESIDENCY_COMPRESSED;
            MUST(needed==v.active_dependents);
        }
    } while(cursor);
    MUST(all==s.registered && s.added==s.retired+s.registered && out==s.links && in==s.links);
    for(int i=0;i<8;i++)MUST(state[i]==s.in_state[i]);
    MUST(s.resident+s.dormant==s.registered && s.dormant==state[AIOS_RESIDENCY_COMPRESSED]+state[AIOS_RESIDENCY_RECONSTRUCTIBLE]);
    MUST(resident==s.resident_bytes && reclaimable==s.reclaimable_bytes && store==s.store_bytes && content==s.state_bytes);
    MUST(descriptors==s.descriptors && objects==s.objects && s.store_bytes<=s.store_limit_bytes);
    aios_ledger_class c=rig_class(&r->g,AIOS_MEMORY_COMPRESSED);
    MUST(c.committed==s.store_bytes && !c.reserved);
    MUST(rig_class(&r->g,AIOS_MEMORY_RUNTIME_METADATA).committed>=s.overhead_bytes);
    return s;
}
