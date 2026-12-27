/* The Elpis profile against a stand-in that was written from the same published contract
   (tests/fixtures/elpis_contract_guest.c): started by the ordinary adapter, asked INSPECT and
   STATUS, ended. This is synthetic. Elpis itself does not run here, and nothing in this
   file says that it would.

   With AIOS_GROUP the stand-in makes every check that the published guard makes. Without it,
   it is told to leave out what this machine does not provide, and the last line says so. */
#define _GNU_SOURCE
#include "../src/integration/elpis/elpis_profile.h"
#include "support/aios_test.h"
#include "support/process_rig.h"
#include <string.h>
#include <unistd.h>
#ifndef AIOS_ELPIS_GUEST
#define AIOS_ELPIS_GUEST ""
#endif
#define SECOND UINT64_C(1000000000)
static process_rig r;
static const char *program,*group;
static char skip[64];
static int landlock_abi;
typedef struct {aios_workload h;elpis_lane model,operator_;} session;

static void profile(elpis_profile *p){CHECK(elpis_profile_fill(p,program,128*MIB,landlock_abi)==AIOS_OK);}
static aios_workload launched(elpis_profile *p,const char *behave,const char *ticks) {
    static char b[64],t[32];static const char *environment[4];int n=0;aios_workload h;
    environment[n++]=skip;
    if(behave){snprintf(b,sizeof(b),"BEHAVE=%s",behave);environment[n++]=b;}
    if(ticks){snprintf(t,sizeof(t),"TICKS=%s",ticks);environment[n++]=t;}
    environment[n]=NULL;p->launch.environment=environment;
    CHECK(aios_workload_register(r.t,&p->spec,&h)==AIOS_OK && aios_workload_admit(r.t,h)==AIOS_OK);
    CHECK(aios_workload_start(r.t,h,&p->launch)==AIOS_OK);
    return h;
}
/* A sample that knows of the resident workload; the first may be from before it. */
static void entitle(void){for(int i=0;i<2;i++)rig_sample(&r.g,2,2048*MIB,AIOS_PRESSURE_NORMAL);}
static session started(const char *behave) {
    elpis_profile p;profile(&p);
    session s;memset(&s,0,sizeof(s));
    s.h=launched(&p,behave,NULL);
    (void)guest_until(&r,s.h,AIOS_WORKLOAD_RUNNING);
    entitle();
    return s;
}
static int inspection(session *s,elpis_inspection *i) {
    int rc;uint64_t limit=rig_real_ns()+5*SECOND;
    while((rc=elpis_hear_inspection(r.t,s->h,&s->model,i))==AIOS_BUSY){MUST(rig_real_ns()<limit);guest_step(&r,s->h);}
    return rc;
}
static int state(session *s,elpis_status *i) {
    int rc;uint64_t limit=rig_real_ns()+5*SECOND;
    while((rc=elpis_hear_status(r.t,s->h,&s->operator_,i))==AIOS_BUSY){MUST(rig_real_ns()<limit);guest_step(&r,s->h);}
    return rc;
}
static int ask(session *s,uint32_t lane){return elpis_ask(r.t,s->h,lane,lane==ELPIS_MODEL_LANE?&s->model:&s->operator_,2*SECOND);}
static void finish(session *s,uint32_t cause,int code) {
    CHECK(aios_workload_drain(r.t,s->h,5*SECOND,1)==AIOS_OK);
    guest_until(&r,s->h,cause==AIOS_CAUSE_COMPLETED?AIOS_WORKLOAD_ENDED:AIOS_WORKLOAD_FAILED);
    if(cause==AIOS_CAUSE_COMPLETED)CHECK(strstr(guest_said(&r,s->h,0),ELPIS_CLOSED "\n"));
    aios_workload_snapshot e=guest_over(&r,s->h);
    CHECK(e.cause==cause && e.code==code && !e.memory_kills);
}

static void test_life(void) {
    session s=started(NULL);
    elpis_inspection i;elpis_status o;
    aios_workload_snapshot w=guest_look(&r,s.h);
    CHECK(w.links==2 && w.declared_bytes==ELPIS_RESIDENCY_MAX && w.reserved_bytes==128*MIB);
    if(group)CHECK((w.known&AIOS_WORKLOAD_KNOWS_CEILING) && w.ceiling_bytes==128*MIB);
    else CHECK(!(w.known&AIOS_WORKLOAD_KNOWS_CEILING));
    CHECK(elpis_hear_status(r.t,s.h,&s.operator_,&o)==AIOS_BUSY);          /* not asked */
    /* Both at once: neither waits for the other. */
    CHECK(ask(&s,ELPIS_OPERATOR_LANE)==AIOS_OK && ask(&s,ELPIS_MODEL_LANE)==AIOS_OK && ask(&s,ELPIS_MODEL_LANE)==AIOS_BUSY);
    CHECK(inspection(&s,&i)==AIOS_OK && !i.status && i.at.instance==7 && i.physical==16 && i.payload_bytes==12345);
    CHECK(state(&s,&o)==AIOS_OK && !o.status && !o.pending && !memcmp(&o.at,&i.at,sizeof(o.at)));
    /* All it answers in its life, and not one more. */
    for(uint32_t n=1;n<ELPIS_REQUESTS;n++) {
        MUST(ask(&s,ELPIS_OPERATOR_LANE)==AIOS_OK && ask(&s,ELPIS_MODEL_LANE)==AIOS_OK);
        MUST(state(&s,&o)==AIOS_OK && inspection(&s,&i)==AIOS_OK);
    }
    CHECK(ask(&s,ELPIS_OPERATOR_LANE)==AIOS_REFUSED && ask(&s,ELPIS_MODEL_LANE)==AIOS_REFUSED);
    CHECK(s.model.answered==4096 && s.operator_.answered==4096);
    finish(&s,AIOS_CAUSE_COMPLETED,0);
}
/* A host that answers anything but what was asked for is not asked again on that lane. */
static void test_wrong_answers(void) {
    static const struct {const char *behave;int model,operator_;} is[]={
        {"other-number",AIOS_LOST,AIOS_LOST},{"other-operation",AIOS_LOST,AIOS_OK},{"proposed",AIOS_LOST,AIOS_OK},
        {"too-long",AIOS_LOST,AIOS_LOST},{"stale",AIOS_OK,AIOS_OK},{"unavailable",AIOS_OK,AIOS_OK}};
    for(unsigned k=0;k<sizeof(is)/sizeof(is[0]);k++) {
        session s=started(is[k].behave);elpis_inspection i;elpis_status o;
        CHECK(ask(&s,ELPIS_MODEL_LANE)==AIOS_OK && inspection(&s,&i)==is[k].model);
        CHECK(i.status==(k==4?3u:0u) && (k==5) == (i.physical==16));
        CHECK(ask(&s,ELPIS_MODEL_LANE)==is[k].model);
        CHECK(ask(&s,ELPIS_OPERATOR_LANE)==AIOS_OK && state(&s,&o)==is[k].operator_ && o.status==(k==5?6u:0u));
        CHECK(ask(&s,ELPIS_OPERATOR_LANE)==is[k].operator_);
        if(is[k].model==AIOS_OK)CHECK(inspection(&s,&i)==AIOS_OK);
        if(is[k].operator_==AIOS_OK)CHECK(state(&s,&o)==AIOS_OK);
        finish(&s,AIOS_CAUSE_COMPLETED,0);
    }
    /* No answer: the lane ends when its time is over, because a late one could not be told apart. */
    session s=started("mute");elpis_status o;
    CHECK(elpis_ask(r.t,s.h,ELPIS_OPERATOR_LANE,&s.operator_,SECOND/10)==AIOS_OK && state(&s,&o)==AIOS_EXPIRED);
    CHECK(ask(&s,ELPIS_OPERATOR_LANE)==AIOS_LOST && ask(&s,ELPIS_MODEL_LANE)==AIOS_OK);
    CHECK(aios_workload_terminate(r.t,s.h)==AIOS_OK && guest_over(&r,s.h).cause==AIOS_CAUSE_TERMINATED);
}
/* The host ends a lane on which the wrong number comes. Nothing opens it again, and the
   other one goes on. */
static void test_wrong_number(void) {
    session s=started(NULL);elpis_inspection i;elpis_status o;
    CHECK(ask(&s,ELPIS_OPERATOR_LANE)==AIOS_OK && state(&s,&o)==AIOS_OK);
    s.operator_.asked=s.operator_.answered=5;
    CHECK(ask(&s,ELPIS_OPERATOR_LANE)==AIOS_OK && state(&s,&o)==AIOS_LOST && ask(&s,ELPIS_OPERATOR_LANE)==AIOS_LOST);
    for(int n=0;n<50;n++)CHECK(ask(&s,ELPIS_MODEL_LANE)==AIOS_OK && inspection(&s,&i)==AIOS_OK);
    aios_workload_snapshot w=guest_look(&r,s.h);
    CHECK(w.state==AIOS_WORKLOAD_RUNNING && w.link[1].condition==AIOS_LINK_HUNG_UP && w.link[0].condition==AIOS_LINK_OPEN);
    finish(&s,AIOS_CAUSE_COMPLETED,0);
}
/* Without entitlement nobody is asked anything, and it can still be ended in order. */
static void test_entitlement(void) {
    session s=started(NULL);elpis_status o;
    (void)rig_capacity(&r.g,0);
    CHECK(ask(&s,ELPIS_OPERATOR_LANE)==AIOS_REFUSED && !s.operator_.asked);
    entitle();
    CHECK(ask(&s,ELPIS_OPERATOR_LANE)==AIOS_OK && state(&s,&o)==AIOS_OK);
    (void)rig_capacity(&r.g,0);
    finish(&s,AIOS_CAUSE_COMPLETED,0);
    entitle();
}
/* What is not as the contract says, the stand-in notices as the published guard would, and
   the workload has failed before it was ever ready. */
static void test_guard(void) {
    static const char *const two[]={"host","more",NULL};
    for(int what=0;what<4;what++) {
        elpis_profile p;elpis_finding f[ELPIS_CONTRACT];
        profile(&p);
        if(what==0)p.launch.arguments=two;
        if(what==1)p.launch.flags=0;
        if(what==2){p.launch.link[1].input=6;p.launch.link[1].output=5;}
        if(what==3)p.spec.links=p.launch.links=1;
        CHECK(elpis_contract_check(&p.spec,&p.launch,AIOS_CONTAIN_REQUIRED,f)==AIOS_REFUSED);
        aios_workload h=launched(&p,NULL,NULL);
        aios_workload_snapshot e=guest_until(&r,h,AIOS_WORKLOAD_FAILED);
        CHECK(e.cause==AIOS_CAUSE_EXIT_CODE && e.code==ELPIS_GUARD_EXIT && strstr(guest_said(&r,h,1),"CONTRACT NOT MET"));
        CHECK(!e.link[0].sent && aios_workload_retire(r.t,h)==AIOS_OK);
    }
    /* Its life is finite by itself, and that is not a clean end. */
    elpis_profile p;profile(&p);
    aios_workload h=launched(&p,NULL,"3");
    aios_workload_snapshot e=guest_until(&r,h,AIOS_WORKLOAD_FAILED);
    CHECK(e.cause==AIOS_CAUSE_EXIT_CODE && e.code==1 && aios_workload_retire(r.t,h)==AIOS_OK);
}
int main(void) {
    const char *s=getenv("AIOS_ELPIS_GUEST");program=s?s:AIOS_ELPIS_GUEST;
    group=getenv("AIOS_GROUP");
    elpis_host_facts h;CHECK(elpis_host_look(group,&h)==AIOS_OK);
    landlock_abi=h.landlock_abi>=ELPIS_LANDLOCK_ABI?h.landlock_abi:0;
    snprintf(skip,sizeof(skip),"SKIP=%s%s%s",h.ordinary_user && h.no_capabilities==1?"":"identity ",group?"":"resources ",landlock_abi?"":"landlock");
    if(!landlock_abi){printf("SUITE=elpis_transport RESULT=SKIPPED no Landlock 5\n");return 77;}
    uint32_t fds=open_descriptors();
    rig_processes_open(&r,group,2,2);
    test_life();test_wrong_answers();test_wrong_number();test_entitlement();test_guard();
    rig_processes_shut(&r);
    CHECK(open_descriptors()==fds && children()==0);
    printf("synthetic transport only; guard checks left out here: %s\n",skip[5]?skip+5:"none");
    SUITE_END("elpis_transport");
    return 0;
}
