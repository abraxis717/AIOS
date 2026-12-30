/* The session graph: places and handles, links, protection, relevance, every step of the
   residency with everything that can fail in it, oscillation, and many threads. */
#include "support/aios_test.h"
#include "support/session_rig.h"
#include <string.h>

#define SECOND UINT64_C(1000000000)
static sessions_rig r;
#define T r.t
static void pass(uint64_t ns){atomic_fetch_add(&rig_clock,ns);}
static uint64_t seed=0x2545f4914f6cdd1du;
static uint32_t roll(uint32_t n){seed^=seed<<13;seed^=seed>>7;seed^=seed<<17;return (uint32_t)(seed>>33)%n;}
static uint32_t state_of(aios_session h){return rig_view(&r,h).state;}

static void test_relevance(void) {
    const uint32_t one=AIOS_RELEVANCE_ONE;const uint64_t h=600*SECOND;
    CHECK(aios_relevance_after(one,0,h)==one && aios_relevance_after(one,h,h)==one/2 && aios_relevance_after(one,3*h,h)==one/8);
    CHECK(aios_relevance_after(one,16*h,h)==1 && !aios_relevance_after(one,17*h,h) && !aios_relevance_after(one,UINT64_MAX,h));
    CHECK(aios_relevance_after(one,1,0)==0 && !aios_relevance_after(0,1,h) && aios_relevance_after(one*5,0,h)==one);
    CHECK(aios_relevance_after(one,h/2,h)==46340);              /* 65536/sqrt(2) = 46340.95 */
    /* 65536*2^(-t/h), rounded down, for hundredths of a half life: hardly off. */
    static const struct {uint32_t t,r;} exact[]={{1,65083},{5,63303},{13,59888},{25,55108},{33,52136},{66,41476},{75,38967},{99,32995},{150,23170},{333,6517},{800,256},{1210,14}};
    for(size_t i=0;i<sizeof(exact)/sizeof(exact[0]);i++) {
        const uint32_t now=aios_relevance_after(one,h/100*exact[i].t,h);
        CHECK(now<=exact[i].r+4 && now+4>=exact[i].r);
    }
    /* Never rises, whatever the half life, and the same every time. */
    static const uint64_t lives[]={1,2,3,7,1000,SECOND,h,UINT64_C(86400)*SECOND,UINT64_MAX/3,UINT64_MAX};
    for(size_t i=0;i<sizeof(lives)/sizeof(lives[0]);i++) {
        uint64_t step=lives[i]/997+1;uint32_t last=one;
        for(uint64_t t=0,n=0;n<20000;n++) {
            uint32_t now=aios_relevance_after(one,t,lives[i]);
            MUST(now<=last && now==aios_relevance_after(one,t,lives[i]));
            last=now;
            if(t>UINT64_MAX-step)break;
            t+=step;
        }
        CHECK(aios_relevance_after(one,lives[i]-1,lives[i])>=one/2);
    }
}
static void test_table(void) {
    sessions_rig_config rc;memset(&rc,0,sizeof(rc));rc.no_table=1;
    rig_sessions_open(&r,&rc);
    aios_sessions_config c;aios_sessions *t=(aios_sessions*)1;
    CHECK(aios_sessions_defaults(&c,3)==AIOS_INVALID && aios_sessions_defaults(&c,sizeof(c))==AIOS_OK);
#define BAD(field,value) do{aios_sessions_config x=c;x.field=(value); \
        CHECK(aios_sessions_create(&r.g.platform,&x,&r.contract,NULL,r.g.fms,&t)==AIOS_INVALID && !t);}while(0)
    BAD(size,1);BAD(sessions,0);BAD(sessions,AIOS_SESSIONS_MAX+1);BAD(links,AIOS_SESSION_LINKS_MAX+1);BAD(descriptors,1025);
    BAD(descriptor_bytes,65537);BAD(descriptor_bytes,0);BAD(saving_permille,1000);BAD(object_bytes,UINT64_C(1)<<31);BAD(half_life_ns,0);
    BAD(reclaim_below,AIOS_RELEVANCE_ONE+1);BAD(weight[AIOS_TOUCH_INPUT],AIOS_RELEVANCE_ONE+1);BAD(reserved,1);
    CHECK(aios_sessions_create(&r.g.platform,&c,&r.contract,NULL,NULL,&t)==AIOS_INVALID);
    aios_ledger_class before=rig_class(&r.g,AIOS_MEMORY_RUNTIME_METADATA);
    c.sessions=5;c.links=3;c.descriptors=2;c.descriptor_bytes=100;
    CHECK(aios_sessions_create(&r.g.platform,&c,&r.contract,NULL,r.g.fms,&T)==AIOS_OK);
    CHECK(aios_sessions_create(&r.g.platform,&c,&r.contract,NULL,r.g.fms,&t)==AIOS_BUSY && aios_fms_destroy(r.g.fms)==AIOS_BUSY);
    aios_sessions_stats s=rig_sessions_stats(&r);
    CHECK(rig_class(&r.g,AIOS_MEMORY_RUNTIME_METADATA).committed==before.committed+s.overhead_bytes && s.bytes_per_session<=320 && s.bytes_per_link<=48);
    printf("bytes: %llu per session, %llu per link, %llu per descriptor of 100\n",(unsigned long long)s.bytes_per_session,
        (unsigned long long)s.bytes_per_link,(unsigned long long)s.bytes_per_descriptor);

    /* Capacity: refused, and what is there stays as it is. */
    aios_session h[5],x;aios_session_spec spec=rig_session_spec(NULL);
    for(int i=0;i<5;i++){spec.logical=100+(uint64_t)i;spec.name="one\nline";CHECK(aios_session_add(T,&spec,&h[i])==AIOS_OK);}
    spec.logical=0;CHECK(aios_session_add(T,&spec,&x)==AIOS_NOMEM && !x.table_id);
    spec.logical=100;CHECK(aios_session_add(T,&spec,&x)==AIOS_BUSY);
    aios_session_link k[4];
    for(int i=0;i<3;i++)CHECK(aios_session_relate(T,h[i],AIOS_BOND_DEPENDS,h[4],&k[i])==AIOS_OK);
    CHECK(aios_session_relate(T,h[3],AIOS_BOND_DEPENDS,h[4],&k[3])==AIOS_NOMEM && !k[3].table_id);
    CHECK(aios_session_describe(T,h[0],"abc",3)==AIOS_OK && aios_session_describe(T,h[1],"abcd",4)==AIOS_OK && aios_session_describe(T,h[2],"x",1)==AIOS_NOMEM);
    char d[101]={0};uint32_t n;
    CHECK(aios_session_describe(T,h[0],d,101)==AIOS_INVALID && aios_session_descriptor(T,h[0],d,2,&n)==AIOS_NOMEM && n==3);
    CHECK(aios_session_descriptor(T,h[0],d,100,&n)==AIOS_OK && n==3 && !memcmp(d,"abc",3) && aios_session_describe(T,h[0],NULL,0)==AIOS_OK);
    CHECK(aios_session_describe(T,h[2],"x",1)==AIOS_OK);
    s=rig_sessions_stats(&r);CHECK(s.capacity_refusals==3 && s.registered==5 && s.links==3 && s.descriptors==2);
    aios_session_view v=rig_view(&r,h[2]);CHECK(!strcmp(v.name,"one?line") && v.logical==102 && v.state==AIOS_RESIDENCY_ACTIVE);

    /* A handle is good for one session only. */
    CHECK(aios_session_retire(T,h[4])==AIOS_BUSY);                 /* three active ones need it */
    CHECK(aios_session_retire(T,h[0])==AIOS_OK && aios_session_retire(T,h[0])==AIOS_STALE && aios_session_get(T,h[0],&v,sizeof(v))==AIOS_STALE);
    CHECK(aios_session_unrelate(T,k[0])==AIOS_STALE && aios_session_find(T,100,&x)==AIOS_STALE);
    spec.logical=100;CHECK(aios_session_add(T,&spec,&x)==AIOS_OK && x.slot==h[0].slot && x.generation!=h[0].generation);
    CHECK(aios_session_set_flags(T,h[0],AIOS_SESSION_PINNED,0)==AIOS_STALE && rig_view(&r,x).flags==AIOS_SESSION_AUTHORIZED);
    CHECK(aios_session_focus(T,h[0])==AIOS_STALE && aios_session_wake(T,h[0])==AIOS_STALE && aios_session_shrink(T,h[0],AIOS_RESIDENCY_IDLE,NULL)==AIOS_STALE);
    CHECK(aios_session_relate(T,x,AIOS_BOND_OWNS,h[0],&k[0])==AIOS_STALE);
    aios_session foreign=x;foreign.table_id++;CHECK(aios_session_touched(T,foreign,AIOS_TOUCH_INPUT)==AIOS_FOREIGN);
    aios_session found;CHECK(aios_session_find(T,100,&found)==AIOS_OK && found.slot==x.slot && found.generation==x.generation);
    /* Numbers the table chooses avoid those that are taken. */
    CHECK(aios_session_retire(T,x)==AIOS_OK);spec.logical=1;CHECK(aios_session_add(T,&spec,&x)==AIOS_OK && aios_session_retire(T,h[1])==AIOS_OK);
    spec.logical=0;CHECK(aios_session_add(T,&spec,&found)==AIOS_OK && rig_view(&r,found).logical==2);

    /* The same process number, later another process. */
    CHECK(aios_session_set_process(T,x,4242,777)==AIOS_OK && aios_session_is_process(T,x,4242,777)==AIOS_OK);
    CHECK(aios_session_is_process(T,x,4242,778)==AIOS_STALE && aios_session_is_process(T,x,4243,777)==AIOS_STALE && aios_session_is_process(T,x,0,0)==AIOS_STALE);
    CHECK(aios_session_by_process(T,4242,777,&found)==AIOS_OK && found.slot==x.slot && aios_session_by_process(T,4242,778,&found)==AIOS_STALE);
    CHECK(aios_session_set_process(T,x,4242,0)==AIOS_INVALID && aios_session_set_process(T,x,-1,1)==AIOS_INVALID && aios_session_set_process(T,x,0,0)==AIOS_OK);
    CHECK(aios_session_by_process(T,4242,777,&found)==AIOS_STALE);
    /* No contract function, no such capability. */
    spec.capabilities=16;CHECK(aios_session_add(T,&spec,&x)==AIOS_INVALID);
    spec=rig_session_spec(NULL);spec.flags=AIOS_SESSION_FOREGROUND;CHECK(aios_session_add(T,&spec,&x)==AIOS_INVALID);
    spec.flags=0;spec.kind=0;CHECK(aios_session_add(T,&spec,&x)==AIOS_INVALID);spec.kind=AIOS_SESSION_KINDS;CHECK(aios_session_add(T,&spec,&x)==AIOS_INVALID);
    CHECK(rig_sessions_stats(&r).stale>=12);
    for(uint32_t i=0;i<AIOS_SESSION_KINDS;i++)CHECK(strcmp(aios_session_kind_name(i),"unknown")!=0);
    CHECK(!strcmp(aios_residency_name(7),"retired") && !strcmp(aios_bond_name(7),"protects") && !strcmp(aios_bond_name(8),"unknown"));
    rig_sessions_shut(&r);
    /* Without a contract nothing can be taken from any. */
    memset(&rc,0,sizeof(rc));rc.no_contract=1;rig_sessions_open(&r,&rc);
    spec=rig_session_spec(NULL);spec.capabilities=AIOS_SESSION_CAN_QUIESCE;CHECK(aios_session_add(T,&spec,&x)==AIOS_INVALID);
    x=rig_session(&r,NULL);aios_residency reached;
    CHECK(aios_session_shrink(T,x,AIOS_RESIDENCY_IDLE,&reached)==AIOS_OK && reached==AIOS_RESIDENCY_IDLE);
    CHECK(aios_session_shrink(T,x,AIOS_RESIDENCY_QUIESCED,&reached)==AIOS_REFUSED && (rig_view(&r,x).protection&AIOS_PROTECTED_NO_CONTRACT));
    rig_sessions_shut(&r);
}
static void test_links(void) {
    rig_sessions_open(&r,NULL);
    aios_session h[AIOS_SESSION_DEPTH+3];aios_session_link k,o[AIOS_SESSION_DEPTH+3];
    for(uint32_t i=0;i<AIOS_SESSION_DEPTH+3;i++)h[i]=rig_session(&r,NULL);
    CHECK(aios_session_relate(T,h[0],AIOS_BOND_OWNS,h[0],&k)==AIOS_INVALID && aios_session_relate(T,h[0],(aios_session_bond)8,h[1],&k)==AIOS_INVALID);
    /* A chain as long as allowed; then neither a circle nor one more, at either end. */
    for(uint32_t i=0;i<AIOS_SESSION_DEPTH;i++)CHECK(aios_session_relate(T,h[i],AIOS_BOND_OWNS,h[i+1],&o[i])==AIOS_OK);
    CHECK(aios_session_relate(T,h[AIOS_SESSION_DEPTH],AIOS_BOND_OWNS,h[AIOS_SESSION_DEPTH+1],&k)==AIOS_INVALID);
    CHECK(aios_session_relate(T,h[AIOS_SESSION_DEPTH+1],AIOS_BOND_OWNS,h[0],&k)==AIOS_INVALID);
    CHECK(aios_session_relate(T,h[5],AIOS_BOND_OWNS,h[0],&k)==AIOS_INVALID);
    CHECK(aios_session_relate(T,h[AIOS_SESSION_DEPTH+1],AIOS_BOND_OWNS,h[3],&k)==AIOS_BUSY);      /* it has an owner */
    CHECK(aios_session_relate(T,h[0],AIOS_BOND_OWNS,h[1],&k)==AIOS_BUSY);
    /* Two halves that are fine alone. */
    CHECK(aios_session_unrelate(T,o[8])==AIOS_OK && aios_session_unrelate(T,o[8])==AIOS_STALE);
    CHECK(aios_session_relate(T,h[AIOS_SESSION_DEPTH],AIOS_BOND_OWNS,h[AIOS_SESSION_DEPTH+1],&k)==AIOS_OK);
    CHECK(aios_session_relate(T,h[8],AIOS_BOND_OWNS,h[9],&o[8])==AIOS_INVALID && aios_session_unrelate(T,k)==AIOS_OK);
    CHECK(aios_session_relate(T,h[8],AIOS_BOND_OWNS,h[9],&o[8])==AIOS_OK);
    /* Two links between the same two, but not twice the same. */
    CHECK(aios_session_relate(T,h[0],AIOS_BOND_DEPENDS,h[1],&k)==AIOS_OK && aios_session_relate(T,h[0],AIOS_BOND_DEPENDS,h[1],&k)==AIOS_BUSY);
    aios_session out[32];uint32_t n;
    CHECK(aios_session_neighbours(T,h[0],0,0,out,32,&n)==AIOS_OK && n==1);           /* each once */
    CHECK(aios_session_reach(T,h[0],AIOS_BOND_OWNS,0,out,32,&n)==AIOS_OK && n==AIOS_SESSION_DEPTH+1);
    for(uint32_t i=0;i<n;i++)CHECK(out[i].slot==h[i].slot);                          /* nearest first */
    CHECK(aios_session_reach(T,h[AIOS_SESSION_DEPTH],AIOS_BOND_OWNS,1,out,32,&n)==AIOS_OK && n==AIOS_SESSION_DEPTH+1);
    CHECK(aios_session_reach(T,h[0],0,0,out,5,&n)==AIOS_BUSY && n==5);
    /* Circles of other links end the search as well. */
    aios_session_link c1;CHECK(aios_session_relate(T,h[4],AIOS_BOND_SHARES,h[0],&c1)==AIOS_OK);
    CHECK(aios_session_reach(T,h[0],0,0,out,32,&n)==AIOS_OK && n==AIOS_SESSION_DEPTH+1);
    /* One in the middle goes: what it owned stays, without an owner. */
    CHECK(aios_session_retire(T,h[7])==AIOS_OK && aios_session_reach(T,h[0],AIOS_BOND_OWNS,0,out,32,&n)==AIOS_OK && n==7);
    CHECK(aios_session_reach(T,h[8],AIOS_BOND_OWNS,1,out,32,&n)==AIOS_OK && n==1);
    rig_sessions_stats(&r);
    rig_sessions_shut(&r);
}
static void test_interaction(void) {
    rig_sessions_open(&r,NULL);
    aios_session a=rig_session(&r,NULL),i=rig_session(&r,NULL),win=rig_session(&r,NULL),doc=rig_session(&r,NULL),other=rig_session(&r,NULL),none={0};
    aios_session_link k;
    CHECK(aios_session_relate(T,a,AIOS_BOND_OWNS,i,&k)==AIOS_OK && aios_session_relate(T,i,AIOS_BOND_OWNS,win,&k)==AIOS_OK);
    CHECK(aios_session_relate(T,win,AIOS_BOND_PRESENTS,doc,&k)==AIOS_OK);
    CHECK(rig_view(&r,a).relevance==AIOS_RELEVANCE_ONE && !rig_view(&r,a).last_touch);
    pass(600*SECOND);
    CHECK(rig_view(&r,a).relevance==AIOS_RELEVANCE_ONE/2 && rig_view(&r,other).relevance==AIOS_RELEVANCE_ONE/2);
    /* What a program does by itself changes nothing. */
    CHECK(aios_session_set_memory(T,other,50*MIB,MIB,0)==AIOS_OK && aios_session_set_flags(T,other,AIOS_SESSION_BUSY,0)==AIOS_OK &&
          aios_session_set_process(T,other,1,1)==AIOS_OK && rig_view(&r,other).relevance==AIOS_RELEVANCE_ONE/2);
    /* The window has been used: so have what it shows and those it belongs to. */
    CHECK(aios_session_touched(T,win,AIOS_TOUCH_INPUT)==AIOS_OK && aios_session_touched(T,win,(aios_session_touch)6)==AIOS_INVALID);
    CHECK(rig_view(&r,win).relevance==AIOS_RELEVANCE_ONE && rig_view(&r,doc).relevance==AIOS_RELEVANCE_ONE && rig_view(&r,i).relevance==AIOS_RELEVANCE_ONE &&
          rig_view(&r,a).relevance==AIOS_RELEVANCE_ONE && rig_view(&r,other).relevance==AIOS_RELEVANCE_ONE/2 && rig_view(&r,doc).last_touch==AIOS_TOUCH_INPUT);
    /* A weaker act does not make it less relevant. */
    CHECK(aios_session_focus(T,win)==AIOS_OK && rig_view(&r,win).relevance==AIOS_RELEVANCE_ONE && (rig_view(&r,win).flags&AIOS_SESSION_FOREGROUND));
    pass(6000*SECOND);uint32_t changed;
    CHECK(aios_session_focus(T,other)==AIOS_OK && rig_view(&r,other).relevance==AIOS_RELEVANCE_ONE*3/4 && !(rig_view(&r,win).flags&AIOS_SESSION_FOREGROUND));
    CHECK(aios_sessions_age(T,100*SECOND,&changed)==AIOS_OK && changed==4 && state_of(win)==AIOS_RESIDENCY_IDLE && state_of(other)==AIOS_RESIDENCY_ACTIVE);
    CHECK(aios_session_touched(T,i,AIOS_TOUCH_ACTIVATE)==AIOS_OK && state_of(i)==AIOS_RESIDENCY_ACTIVE && state_of(win)==AIOS_RESIDENCY_IDLE);
    /* Nobody has it; the one that had it may be retired while it has it. */
    CHECK(aios_session_focus(T,none)==AIOS_OK && !(rig_view(&r,other).flags&AIOS_SESSION_FOREGROUND) && aios_session_focus(T,win)==AIOS_OK && aios_session_retire(T,win)==AIOS_OK);
    aios_session later=rig_session(&r,NULL);CHECK(aios_session_focus(T,i)==AIOS_OK && !(rig_view(&r,later).flags&AIOS_SESSION_FOREGROUND));
    rig_sessions_shut(&r);
}
static int shrink(aios_session h,aios_residency to){return aios_session_shrink(T,h,to,NULL);}
static void test_protection(void) {
    rig_sessions_open(&r,NULL);
    app a,b;app_open(&a,MIB,1);app_open(&b,MIB,1);
    aios_session h=rig_session(&r,&a),needy=rig_session(&r,&b);
    aios_reclaim_result got;
    pass(7200*SECOND);rig_steady(&r,2048*MIB);
    static const uint32_t flags[]={AIOS_SESSION_PINNED,AIOS_SESSION_DIRTY,AIOS_SESSION_BUSY,AIOS_SESSION_ESSENTIAL,AIOS_SESSION_EXTERNAL};
    for(size_t i=0;i<5;i++) {
        CHECK(aios_session_set_flags(T,h,flags[i],0)==AIOS_OK && shrink(h,AIOS_RESIDENCY_COMPRESSED)==AIOS_REFUSED && (rig_view(&r,h).protection&flags[i] || i==4));
        CHECK(app_whole(&a) && a.cache && !a.quiet && aios_session_set_flags(T,h,0,flags[i])==AIOS_OK);
    }
    CHECK(aios_session_set_flags(T,h,AIOS_SESSION_FOREGROUND,0)==AIOS_INVALID && aios_session_focus(T,h)==AIOS_OK && shrink(h,AIOS_RESIDENCY_QUIESCED)==AIOS_REFUSED);
    aios_session none={0};CHECK(aios_session_focus(T,none)==AIOS_OK);
    pass(7200*SECOND);rig_steady(&r,2048*MIB);
    /* EXTERNAL may be made smaller, and no more than that. */
    CHECK(aios_session_set_flags(T,h,AIOS_SESSION_EXTERNAL,0)==AIOS_OK && shrink(h,AIOS_RESIDENCY_COMPACTED)==AIOS_OK && !a.cache && app_whole(&a) && shrink(h,AIOS_RESIDENCY_COMPRESSED)==AIOS_REFUSED);
    CHECK(aios_session_wake(T,h)==AIOS_OK && !a.quiet && aios_session_set_flags(T,h,0,AIOS_SESSION_EXTERNAL)==AIOS_OK);
    /* Something active needs it; when that rests, not any more. */
    aios_session_link k;CHECK(aios_session_relate(T,needy,AIOS_BOND_DEPENDS,h,&k)==AIOS_OK && aios_session_touched(T,needy,AIOS_TOUCH_INPUT)==AIOS_OK);
    CHECK((rig_view(&r,h).protection&AIOS_PROTECTED_BY_DEPENDENT) && shrink(h,AIOS_RESIDENCY_COMPRESSED)==AIOS_REFUSED && aios_session_retire(T,h)==AIOS_BUSY);
    CHECK(shrink(needy,AIOS_RESIDENCY_IDLE)==AIOS_OK && !rig_view(&r,h).active_dependents && shrink(h,AIOS_RESIDENCY_COMPRESSED)==AIOS_OK && !a.state);
    CHECK(aios_session_wake(T,h)==AIOS_OK && app_whole(&a) && aios_session_unrelate(T,k)==AIOS_OK);
    CHECK(aios_session_relate(T,needy,AIOS_BOND_PROTECTS,h,&k)==AIOS_OK && shrink(h,AIOS_RESIDENCY_QUIESCED)==AIOS_REFUSED && aios_session_unrelate(T,k)==AIOS_OK);
    /* Reclaiming, which nobody asked for by name, needs the owner's leave besides, and little
       relevance; both alone do nothing. */
    CHECK(aios_session_set_flags(T,h,0,AIOS_SESSION_AUTHORIZED)==AIOS_OK && aios_session_set_flags(T,needy,AIOS_SESSION_PINNED,0)==AIOS_OK);
    pass(UINT64_C(100000)*SECOND);rig_steady(&r,2048*MIB);
    CHECK(!rig_view(&r,h).relevance && aios_sessions_reclaim(T,UINT64_MAX,32,AIOS_RESIDENCY_COMPRESSED,&got)==AIOS_OK && !got.considered && app_whole(&a));
    CHECK(rig_view(&r,h).protection==AIOS_PROTECTED_UNAUTHORIZED);
    CHECK(aios_session_set_flags(T,h,AIOS_SESSION_AUTHORIZED,0)==AIOS_OK && aios_session_touched(T,h,AIOS_TOUCH_FOCUS)==AIOS_OK);
    CHECK(rig_view(&r,h).protection==AIOS_PROTECTED_RELEVANT && aios_sessions_reclaim(T,UINT64_MAX,32,AIOS_RESIDENCY_COMPRESSED,&got)==AIOS_OK && !got.considered);
    pass(600*SECOND);rig_steady(&r,2048*MIB);
    CHECK(!rig_view(&r,h).protection && aios_sessions_reclaim(T,UINT64_MAX,32,AIOS_RESIDENCY_COMPRESSED,&got)==AIOS_OK && got.shrunk==1 && got.reclaimed_bytes>MIB/2);
    CHECK(!a.state && app_whole(&b) && b.cache);
    rig_sessions_stats(&r);
    rig_sessions_shut(&r);app_close(&a);app_close(&b);
}
/* The shorter memory is, the less it helps to have been used a moment ago. */
static void test_urgency(void) {
    rig_sessions_open(&r,NULL);
    app a[3];aios_session h[3];aios_reclaim_result got;aios_session_candidate c[4];uint32_t n;
    for(int i=0;i<3;i++) {
        app_open(&a[i],MIB,(uint32_t)i+1);h[i]=rig_session(&r,&a[i]);
        CHECK(aios_session_describe(T,h[i],"where",5)==AIOS_OK && aios_session_touched(T,h[i],AIOS_TOUCH_INPUT)==AIOS_OK && aios_session_set_memory(T,h[i],2*MIB,MIB,0)==AIOS_OK);
    }
    /* Usable are 4 GiB: soft at 640 MiB, hard at 384, emergency at 256. */
    pass(60*SECOND);rig_steady(&r,500*MIB);CHECK(aios_session_set_flags(T,h[1],AIOS_SESSION_PINNED,0)==AIOS_OK && aios_session_touched(T,h[2],AIOS_TOUCH_INPUT)==AIOS_OK);
    CHECK(rig_view(&r,h[0]).protection==AIOS_PROTECTED_RELEVANT && aios_sessions_rank(T,c,4,&n)==AIOS_OK && !n);
    CHECK(aios_sessions_reclaim(T,UINT64_MAX,8,AIOS_RESIDENCY_RECONSTRUCTIBLE,&got)==AIOS_OK && !got.considered);
    rig_steady(&r,350*MIB);
    CHECK(!rig_view(&r,h[0]).protection && rig_view(&r,h[1]).protection==AIOS_SESSION_PINNED);
    CHECK(aios_sessions_rank(T,c,4,&n)==AIOS_OK && n==2 && c[0].logical==rig_view(&r,h[0]).logical && c[0].deepest==AIOS_RESIDENCY_COMPRESSED);
    CHECK(aios_sessions_reclaim(T,1,8,AIOS_RESIDENCY_RECONSTRUCTIBLE,&got)==AIOS_OK && got.shrunk==1 && got.reclaimed_bytes>MIB/2);
    CHECK(rig_view(&r,h[0]).state==AIOS_RESIDENCY_COMPRESSED && a[2].state);
    rig_steady(&r,200*MIB);
    CHECK(aios_sessions_reclaim(T,UINT64_MAX,8,AIOS_RESIDENCY_RECONSTRUCTIBLE,&got)==AIOS_OK && got.shrunk==2);
    CHECK(rig_view(&r,h[0]).state==AIOS_RESIDENCY_RECONSTRUCTIBLE && rig_view(&r,h[2]).state==AIOS_RESIDENCY_RECONSTRUCTIBLE && app_whole(&a[1]) && a[1].cache);
    rig_sessions_stats(&r);
    rig_steady(&r,2048*MIB);
    rig_sessions_shut(&r);for(int i=0;i<3;i++)app_close(&a[i]);
}
static void touch_it(void *with){CHECK(aios_session_touched(T,*(aios_session*)with,AIOS_TOUCH_INPUT)==AIOS_OK);}
static void same_call(void *with) {        /* what is being moved is nobody else's */
    aios_session h=*(aios_session*)with;
    CHECK(aios_session_wake(T,h)==AIOS_BUSY && shrink(h,AIOS_RESIDENCY_QUIESCED)==AIOS_BUSY && aios_session_retire(T,h)==AIOS_BUSY);
    CHECK(aios_session_set_user(T,h,NULL)==AIOS_BUSY && aios_session_describe(T,h,"x",1)==AIOS_BUSY && aios_sessions_destroy(T)==AIOS_BUSY);
}
static void test_steps(void) {
    rig_sessions_open(&r,NULL);
    app a;app_open(&a,4*MIB,1);aios_session h=rig_session(&r,&a);aios_residency at;
    CHECK(shrink(h,AIOS_RESIDENCY_ACTIVE)==AIOS_INVALID && shrink(h,AIOS_RESIDENCY_RETIRED)==AIOS_INVALID);
    a.during=same_call;a.with=&h;
    /* Standing still gives nothing back: it is charged for all it occupies. */
    CHECK(aios_session_shrink(T,h,AIOS_RESIDENCY_QUIESCED,&at)==AIOS_OK && at==AIOS_RESIDENCY_QUIESCED && a.quiet);
    a.during=NULL;
    aios_session_view v=rig_view(&r,h);CHECK(v.resident_bytes==8*MIB && v.reclaimable_bytes==4*MIB && !rig_sessions_stats(&r).reclaimed_bytes);
    CHECK(shrink(h,AIOS_RESIDENCY_COMPACTED)==AIOS_OK && !a.cache && rig_view(&r,h).resident_bytes==4*MIB && rig_sessions_stats(&r).reclaimed_bytes==4*MIB);
    CHECK(shrink(h,AIOS_RESIDENCY_COMPRESSED)==AIOS_OK && !a.state);
    v=rig_view(&r,h);CHECK(!v.resident_bytes && v.state_bytes==4*MIB && v.compressed_bytes<2*MIB && v.state==AIOS_RESIDENCY_COMPRESSED);
    aios_sessions_stats s=rig_sessions_stats(&r);
    CHECK(s.compressions==1 && s.peak_scratch_bytes>=v.compressed_bytes+16384 && s.peak_scratch_bytes<4*MIB && s.dormant==1);
    CHECK(shrink(h,AIOS_RESIDENCY_QUIESCED)==AIOS_OK && state_of(h)==AIOS_RESIDENCY_COMPRESSED);      /* already beyond */
    CHECK(shrink(h,AIOS_RESIDENCY_RECONSTRUCTIBLE)==AIOS_REFUSED);        /* from what? */
    /* Back: the first time it fails and everything is as before. */
    a.fail_restore=1;CHECK(aios_session_wake(T,h)==AIOS_INTERNAL && state_of(h)==AIOS_RESIDENCY_COMPRESSED && rig_view(&r,h).failures==1);
    rig_sessions_stats(&r);
    CHECK(aios_session_wake(T,h)==AIOS_OK && app_whole(&a) && !a.quiet && state_of(h)==AIOS_RESIDENCY_ACTIVE && rig_view(&r,h).last_touch==AIOS_TOUCH_RESTORE);
    s=rig_sessions_stats(&r);CHECK(s.restorations==1 && s.restore_failures==1 && !s.store_bytes && s.peak_restore_bytes==4*MIB);
    CHECK(aios_session_wake(T,h)==AIOS_OK && rig_sessions_stats(&r).restorations==1);                 /* is there */

    /* From a descriptor. With compressed state first, then without. */
    CHECK(aios_session_describe(T,h,"where it was",12)==AIOS_OK);
    pass(5*SECOND);CHECK(shrink(h,AIOS_RESIDENCY_COMPRESSED)==AIOS_OK && shrink(h,AIOS_RESIDENCY_RECONSTRUCTIBLE)==AIOS_OK);
    s=rig_sessions_stats(&r);CHECK(!s.store_bytes && s.in_state[AIOS_RESIDENCY_RECONSTRUCTIBLE]==1 && aios_session_describe(T,h,NULL,0)==AIOS_BUSY);
    a.fail_restore=1;CHECK(aios_session_wake(T,h)==AIOS_INTERNAL && state_of(h)==AIOS_RESIDENCY_RECONSTRUCTIBLE);
    CHECK(aios_session_wake(T,h)==AIOS_OK && a.bytes==12 && !memcmp(a.state,"where it was",12));
    pass(5*SECOND);CHECK(shrink(h,AIOS_RESIDENCY_RECONSTRUCTIBLE)==AIOS_OK && !a.state);
    /* Too soon. */
    pass(5*SECOND);CHECK(aios_session_wake(T,h)==AIOS_OK && shrink(h,AIOS_RESIDENCY_RECONSTRUCTIBLE)==AIOS_OK && aios_session_wake(T,h)==AIOS_BUSY);
    pass(SECOND);CHECK(aios_session_wake(T,h)==AIOS_OK);
    CHECK(aios_session_retire(T,h)==AIOS_OK);app_close(&a);

    /* Each thing that can fail on the way down. The original is whole, awake again, and nothing
       is left in the store. */
    static const char *const places[]={"quiesce","compact","view","release"};
    for(int i=0;i<4;i++) {
        app_open(&a,MIB,1);h=rig_session(&r,&a);
        if(i==0)a.refuse_quiesce=1;else if(i==1)a.fail_compact=1;else if(i==2)a.fail_view=1;else a.fail_release=1;
        int rc=shrink(h,AIOS_RESIDENCY_COMPRESSED);
        CHECK(rc==(i==0?AIOS_BUSY:i==1?AIOS_REFUSED:AIOS_INTERNAL) && app_whole(&a));
        s=rig_sessions_stats(&r);CHECK(!s.store_bytes);
        printf("fails in %s: %d, then %s\n",places[i],rc,aios_residency_name(state_of(h)));
        CHECK(state_of(h)==(i<2?AIOS_RESIDENCY_IDLE:AIOS_RESIDENCY_COMPACTED));
        a.refuse_quiesce=0;CHECK(shrink(h,AIOS_RESIDENCY_COMPRESSED)==AIOS_OK && aios_session_wake(T,h)==AIOS_OK && app_whole(&a));
        CHECK(aios_session_retire(T,h)==AIOS_OK);app_close(&a);
    }
    /* Somebody uses it while it is on its way. */
    app_open(&a,MIB,1);h=rig_session(&r,&a);a.during=touch_it;a.with=&h;pass(SECOND);
    CHECK(aios_session_shrink(T,h,AIOS_RESIDENCY_COMPRESSED,&at)==AIOS_BUSY && at==AIOS_RESIDENCY_ACTIVE && app_whole(&a) && a.cache && !a.quiet);
    a.during=NULL;
    /* What cannot be made smaller stays as it is, and is not tried again until it has been used. */
    aios_session n;app noise;app_open(&noise,2*MIB,0);n=rig_session(&r,&noise);
    CHECK(aios_session_shrink(T,n,AIOS_RESIDENCY_COMPRESSED,&at)==AIOS_REFUSED && at==AIOS_RESIDENCY_COMPACTED && app_whole(&noise));
    s=rig_sessions_stats(&r);CHECK(rig_view(&r,n).incompressible && s.incompressible==1 && !s.store_bytes);
    CHECK(shrink(n,AIOS_RESIDENCY_COMPRESSED)==AIOS_REFUSED && rig_sessions_stats(&r).incompressible==1);
    CHECK(aios_session_wake(T,n)==AIOS_OK && !rig_view(&r,n).incompressible);
    CHECK(aios_session_retire(T,h)==AIOS_OK && aios_session_retire(T,n)==AIOS_OK);app_close(&a);app_close(&noise);
    rig_sessions_shut(&r);
}
static void test_room(void) {
    sessions_rig_config rc;memset(&rc,0,sizeof(rc));CHECK(aios_sessions_defaults(&rc.table,sizeof(rc.table))==AIOS_OK);
    rc.table.sessions=8;rc.table.descriptors=8;rc.table.store_bytes=3*MIB;rc.table.object_bytes=8*MIB;
    rig_sessions_open(&r,&rc);
    app a[4];aios_session h[4];
    for(int i=0;i<4;i++){app_open(&a[i],4*MIB,1);aios_session_spec s=rig_session_spec(&a[i]);s.restore_peak_bytes=8*MIB;CHECK(aios_session_add(T,&s,&h[i])==AIOS_OK);}
    /* The store is bounded. */
    CHECK(shrink(h[0],AIOS_RESIDENCY_COMPRESSED)==AIOS_OK);uint64_t one=rig_view(&r,h[0]).compressed_bytes;
    int in=1;while(in<4 && shrink(h[in],AIOS_RESIDENCY_COMPRESSED)==AIOS_OK)in++;
    CHECK(in==(int)(3*MIB/one) && in<4 && app_whole(&a[in]) && !rig_view(&r,h[in]).incompressible && state_of(h[in])==AIOS_RESIDENCY_COMPACTED);
    aios_sessions_stats s=rig_sessions_stats(&r);CHECK(s.refused_memory==1 && s.store_bytes==(uint64_t)in*one);
    /* No room to restore: the breaker of the emergency reserve plus what restoration must
       leave, 256+384 MiB, and 12 MiB for this one. */
    rig_look_at(&r,640*MIB+11*MIB+rig_class(&r.g,AIOS_MEMORY_ALL).reserved);
    CHECK(aios_session_wake(T,h[0])==AIOS_REFUSED && state_of(h[0])==AIOS_RESIDENCY_COMPRESSED && !a[0].state);
    rig_look_at(&r,640*MIB+12*MIB+rig_class(&r.g,AIOS_MEMORY_ALL).reserved);
    CHECK(aios_session_wake(T,h[0])==AIOS_OK && app_whole(&a[0]) && rig_sessions_stats(&r).peak_restore_bytes==12*MIB);
    /* No room to compress either once the breaker is open; nothing of the original is lost. */
    rig_look_at(&r,300*MIB);
    CHECK(shrink(h[0],AIOS_RESIDENCY_COMPRESSED)==AIOS_REFUSED && app_whole(&a[0]) && state_of(h[0])==AIOS_RESIDENCY_COMPACTED);
    /* Under pressure but above that, compressing is still possible: it is what it is for. */
    rig_steady(&r,2048*MIB);CHECK(aios_session_wake(T,h[0])==AIOS_OK);
    rig_look_at(&r,350*MIB);aios_breaker_status b[AIOS_BREAKER_COUNT];CHECK(aios_fms_get_breakers(r.g.fms,b)==AIOS_OK && b[AIOS_BREAKER_HARD].state==AIOS_BREAKER_OPEN);
    CHECK(shrink(h[0],AIOS_RESIDENCY_COMPRESSED)==AIOS_OK && aios_session_wake(T,h[0])==AIOS_REFUSED);
    rig_sessions_stats(&r);
    rig_sessions_shut(&r);for(int i=0;i<4;i++)app_close(&a[i]);
}
/* A codec that lies: what it wrote is not the state. The original must survive. */
static const aios_codec *real;static int lie;
static int lying(void *c,const void *from,uint64_t n,void *to,uint64_t cap,void *scratch,uint64_t *done) {
    int rc=real->compress(c,from,n,to,cap,scratch,done);
    if(rc==AIOS_OK && lie==1)((unsigned char*)to)[*done-1]^=1;
    return rc;
}
static int expanding(void *c,const void *from,uint64_t n,void *to,uint64_t size) {
    int rc=real->expand(c,from,n,to,size);
    if(rc==AIOS_OK && lie==2)((unsigned char*)to)[size/2]^=1;
    return rc;
}
static void test_codec(void) {
    real=aios_codec_builtin();
    aios_codec c=*real;c.compress=lying;c.expand=expanding;
    for(int with=0;with<2;with++) {
        c.verify=with?real->verify:NULL;lie=1;
        sessions_rig_config rc;memset(&rc,0,sizeof(rc));rc.codec=&c;rig_sessions_open(&r,&rc);
        app a;app_open(&a,MIB,1);aios_session h=rig_session(&r,&a);
        CHECK(shrink(h,AIOS_RESIDENCY_COMPRESSED)==AIOS_INTERNAL && app_whole(&a) && !rig_sessions_stats(&r).store_bytes);
        lie=0;CHECK(shrink(h,AIOS_RESIDENCY_COMPRESSED)==AIOS_OK);
        /* Damaged later: noticed, nothing is handed over, and it can be tried again. */
        lie=2;CHECK(aios_session_wake(T,h)==AIOS_INTERNAL && !a.state && state_of(h)==AIOS_RESIDENCY_COMPRESSED);
        lie=0;CHECK(aios_session_wake(T,h)==AIOS_OK && app_whole(&a));
        CHECK(rig_sessions_stats(&r).peak_scratch_bytes>(with?0:MIB));
        rig_sessions_shut(&r);app_close(&a);
    }
}
static void test_order(void) {
    rig_sessions_open(&r,NULL);
    app a[4];aios_session h[4];static const uint64_t mib[]={1,8,8,8};
    for(int i=0;i<4;i++) {
        app_open(&a[i],mib[i]*MIB,1);aios_session_spec s=rig_session_spec(&a[i]);
        if(i==3)s.restore_cost_ns=60*SECOND;                /* slow to come back */
        CHECK(aios_session_add(T,&s,&h[i])==AIOS_OK && aios_session_set_memory(T,h[i],2*mib[i]*MIB,mib[i]*MIB,0)==AIOS_OK);
    }
    pass(1200*SECOND);CHECK(aios_session_touched(T,h[2],AIOS_TOUCH_INPUT)==AIOS_OK);pass(700*SECOND);rig_steady(&r,2048*MIB);
    aios_session_candidate c[4];uint32_t n;
    CHECK(aios_sessions_rank(T,c,4,&n)==AIOS_OK && n==4 && c[0].session.slot==h[1].slot && c[1].session.slot==h[2].slot && c[3].session.slot==h[3].slot);
    CHECK(c[0].priority>c[1].priority && c[0].deepest==AIOS_RESIDENCY_COMPRESSED && aios_sessions_rank(T,c,1,&n)==AIOS_OK && n==1 && c[0].session.slot==h[1].slot);
    aios_reclaim_result got;
    CHECK(aios_sessions_reclaim(T,4*MIB,32,AIOS_RESIDENCY_COMPACTED,&got)==AIOS_OK && got.shrunk==1 && got.reclaimed_bytes==8*MIB && !a[1].cache && a[2].cache);
    /* Not back and forth: after each return it stays longer, and is not brought back at once. */
    uint64_t stay=30;
    for(int i=0;i<5;i++) {
        CHECK(shrink(h[1],AIOS_RESIDENCY_COMPRESSED)==AIOS_OK);pass(2*SECOND);CHECK(aios_session_wake(T,h[1])==AIOS_OK);
        aios_session_view v=rig_view(&r,h[1]);CHECK(v.protection&AIOS_PROTECTED_BY_TIME);
        pass((stay-1)*SECOND);CHECK(rig_view(&r,h[1]).protection&AIOS_PROTECTED_BY_TIME);
        pass(2*SECOND);CHECK(!(rig_view(&r,h[1]).protection&AIOS_PROTECTED_BY_TIME));
        if(stay*2<=240)stay*=2;else break;
    }
    CHECK(stay==240);
    rig_sessions_stats(&r);
    rig_sessions_shut(&r);for(int i=0;i<4;i++)app_close(&a[i]);
}
/* Everything at random against the checks of the rig: more than 100000 changes of state. */
static void test_many(void) {
    enum {N=48,ROUNDS=260000};
    rig_sessions_open(&r,NULL);
    static app a[N];static aios_session h[N],dead[N];aios_session_link k[128];uint32_t links=0;uint64_t accepted=0;
    for(int i=0;i<N;i++){app_open(&a[i],1024+(uint64_t)i*64,i%7!=0);h[i]=rig_session(&r,&a[i]);dead[i]=(aios_session){0};}
    aios_sessions_stats s;
    for(uint32_t n=0;n<ROUNDS;n++) {
        uint32_t i=roll(N);int rc;
        if(!roll(40))rig_look_at(&r,2048*MIB);
        switch(roll(12)) {
        case 0:case 1:case 2:rc=shrink(h[i],(aios_residency)(2+roll(5)));MUST(rc==AIOS_OK || rc==AIOS_REFUSED);break;
        case 3:case 4:case 5:rc=aios_session_wake(T,h[i]);MUST(rc==AIOS_OK || rc==AIOS_BUSY);break;
        case 6:MUST(aios_session_touched(T,h[i],(aios_session_touch)(1+roll(5)))==AIOS_OK);break;
        case 7:{uint32_t f=1u<<roll(7);if(f!=AIOS_SESSION_FOREGROUND)MUST(aios_session_set_flags(T,h[i],roll(8)?0:f,0)==AIOS_OK && aios_session_set_flags(T,h[i],0,roll(8)?AIOS_SESSION_FLAGS&~(AIOS_SESSION_FOREGROUND|AIOS_SESSION_AUTHORIZED):0)==AIOS_OK);}break;
        case 8:if(links<24){rc=aios_session_relate(T,h[i],(aios_session_bond)(1+roll(7)),h[roll(N)],&k[links]);if(rc==AIOS_OK)links++;}break;
        case 9:if(links){uint32_t l=roll(links);rc=aios_session_unrelate(T,k[l]);MUST(rc==AIOS_OK || rc==AIOS_STALE);k[l]=k[--links];}break;
        case 10:if(!roll(4)) {
                rc=aios_session_retire(T,h[i]);MUST(rc==AIOS_OK || rc==AIOS_BUSY);
                if(rc==AIOS_OK){dead[i]=h[i];app_close(&a[i]);app_open(&a[i],1024+(uint64_t)i*64,i%7!=0);h[i]=rig_session(&r,&a[i]);
                    if(roll(2))MUST(aios_session_describe(T,h[i],&i,4)==AIOS_OK || 1);}
            }break;
        default:
            if(dead[i].table_id) {
                aios_session_view v;
                accepted+=aios_session_get(T,dead[i],&v,sizeof(v))==AIOS_OK;accepted+=aios_session_wake(T,dead[i])==AIOS_OK;
                accepted+=aios_session_retire(T,dead[i])==AIOS_OK;accepted+=shrink(dead[i],AIOS_RESIDENCY_COMPRESSED)==AIOS_OK;
            }
            if(!roll(4))MUST(aios_session_focus(T,h[i])==AIOS_OK);
            pass(roll(3)*SECOND);
        }
        if(n%2000==0) {
            rig_sessions_stats(&r);
            for(int m=0;m<N;m++){uint32_t st=state_of(h[m]);MUST(st>=AIOS_RESIDENCY_COMPRESSED?!a[m].state:a[m].state!=NULL);MUST(a[m].bytes==4 || !a[m].state || app_whole(&a[m]));}
        }
    }
    s=rig_sessions_stats(&r);
    printf("%llu transitions, %llu compressions, %llu restorations, %llu protected, %llu stale handles refused\n",(unsigned long long)s.transitions,
        (unsigned long long)s.compressions,(unsigned long long)s.restorations,(unsigned long long)s.refused_protected,(unsigned long long)s.stale);
    CHECK(!accepted && s.transitions>100000 && s.stale>10000);
    CHECK(s.compressions>1000 && s.restorations>1000);
    rig_sessions_shut(&r);for(int i=0;i<N;i++)app_close(&a[i]);
}
/* Several threads on the same few sessions. */
static app shared[6];static aios_session on[6];
static void worker(void *arg) {
    uint64_t x=(uint64_t)(uintptr_t)arg*0x9e3779b97f4a7c15u+1;
    for(int n=0;n<6000;n++) {
        x^=x<<13;x^=x>>7;x^=x<<17;
        uint32_t i=(uint32_t)(x>>40)%6,op=(uint32_t)(x>>20)%8;int rc=AIOS_OK;aios_session_view v;aios_reclaim_result g;aios_session_candidate c[6];uint32_t m;
        if(op<2)rc=shrink(on[i],AIOS_RESIDENCY_COMPRESSED);
        else if(op<4)rc=aios_session_wake(T,on[i]);
        else if(op==4)rc=aios_session_touched(T,on[i],AIOS_TOUCH_INPUT);
        else if(op==5)rc=aios_session_get(T,on[i],&v,sizeof(v));
        else if(op==6)rc=aios_sessions_reclaim(T,MIB,4,AIOS_RESIDENCY_COMPRESSED,&g);
        else rc=aios_sessions_rank(T,c,6,&m);
        MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_REFUSED);
        if(!(n%16)){atomic_fetch_add(&rig_clock,SECOND);rig_nap();}
    }
}
static void test_threads(void) {
    rig_sessions_open(&r,NULL);r.g.validity=UINT64_MAX/4;rig_look_at(&r,2048*MIB);
    for(int i=0;i<6;i++){app_open(&shared[i],20000,1);on[i]=rig_session(&r,&shared[i]);}
    void *t[4];
    for(uintptr_t i=0;i<4;i++)CHECK(r.g.ops.thread_create(r.g.ops.context,worker,(void*)(i+1),&t[i])==0);
    for(int i=0;i<4;i++)CHECK(r.g.ops.thread_join(r.g.ops.context,t[i])==0);
    aios_sessions_stats s=rig_sessions_stats(&r);CHECK(s.compressions && s.restorations);
    pass(2*SECOND);
    for(int i=0;i<6;i++)CHECK(aios_session_wake(T,on[i])==AIOS_OK && app_whole(&shared[i]));
    rig_sessions_shut(&r);for(int i=0;i<6;i++)app_close(&shared[i]);
}
int main(void) {
    test_relevance();test_table();test_links();test_interaction();test_protection();test_urgency();test_steps();test_room();test_codec();test_order();test_many();test_threads();
    SUITE_END("session");
    return 0;
}
