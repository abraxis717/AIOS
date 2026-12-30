/* Programs of the desktop in the session keeper: put away, brought back by the keeper or by the
 * user, and what the desktop reports at the wrong moment. The programs are children of this test
 * that wait; the desktop is `tell`. */
#define _GNU_SOURCE
#include "support/aios_test.h"
#include "../tools/sessions/policy.h"
#include "../tools/sessions/programs.h"
#include "aios/instance.h"
#include <signal.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static aios_platform host;static aios_instance *instance;static aios_sessions *graph;static programs *all;
static pid_t child;static uint32_t window=100;
static int stays,launches,closes,woken_meanwhile;

static int c_quiesce(void *c,aios_session s,void *u){(void)c;return u?programs_quiesce(all,s,u):AIOS_REFUSED;}
static int c_resume(void *c,aios_session s,void *u){(void)c;return u?programs_resume(all,s,u):AIOS_REFUSED;}
static int c_measure(void *c,aios_session s,void *u,uint64_t *r,uint64_t *b){(void)c;*r=*b=0;return u?programs_measure(all,s,u,r,b):AIOS_REFUSED;}
static int c_none(void *c,aios_session s,void *u){(void)c;(void)s;(void)u;return AIOS_REFUSED;}
static int c_view(void *c,aios_session s,void *u,const void **p,uint64_t *n){(void)c;(void)s;(void)u;(void)p;(void)n;return AIOS_REFUSED;}
static int c_release(void *c,aios_session s,void *u){(void)c;return u?programs_release(all,s,u):AIOS_REFUSED;}
static int c_restore(void *c,aios_session s,void *u,const void *p,uint64_t n){(void)c;return u?programs_restore(all,s,u,p,n):AIOS_REFUSED;}

static void begin(void){child=fork();MUST(child>=0);if(!child){(void)prctl(PR_SET_PDEATHSIG,SIGKILL);for(;;)pause();}window++;}
static void end(void){MUST(kill(child,SIGKILL)==0 && waitpid(child,NULL,0)==child);}
static void seen(const char *title) {
    CHECK(programs_seen(all,&(programs_window){.window=window,.pid=child,.class_name="made-up",.entry="made-up.desktop",.title=title,.restorable=1})==AIOS_OK);
}
/* What the desktop says of windows comes whenever it likes, also while one is being closed. */
static int tell(void *user,const char *line) {
    aios_session s;(void)user;
    if(!strncmp(line,"close ",6)) {
        closes++;seen("Another title");woken_meanwhile+=programs_returned(all,&s);
        if(stays)return 1;
        end();seen("The last title");woken_meanwhile+=programs_returned(all,&s);
        CHECK(programs_gone(all,window)==AIOS_OK);return 1;
    }
    CHECK(!strcmp(line,"launch made-up.desktop"));launches++;
    begin();seen("Made up");woken_meanwhile+=programs_returned(all,&s);
    return 1;
}
static aios_session_view view(aios_session s){aios_session_view v;MUST(aios_session_get(graph,s,&v,sizeof(v))==AIOS_OK);return v;}
/* As the keeper: a computer that is waiting for memory just now restores nothing, and is asked again. */
static int wake(aios_session s) {
    int rc=aios_session_wake(graph,s);
    for(int i=0;i<150 && rc==AIOS_REFUSED;i++){nanosleep(&(struct timespec){0,100000000},NULL);rc=aios_session_wake(graph,s);}
    return rc;
}
#define CHECK_STATE(s,is) do {const int now_=(int)view(s).state;if(!(now_ is))fprintf(stderr,"state %d\n",now_);CHECK(now_ is);} while(0)
static aios_session the_instance(void) {
    aios_session s={0,0,0};aios_session_view v;
    for(uint64_t id=1;id<100;id++)if(aios_session_find(graph,id,&s)==AIOS_OK && aios_session_get(graph,s,&v,sizeof(v))==AIOS_OK && v.kind==AIOS_SESSION_INSTANCE)return s;
    MUST(0);return s;
}
int main(void) {
    aios_setup q;keeper_policy policy;aios_instance_parts part;aios_session s,back;
    MUST(aios_host_platform(&host)==AIOS_OK && aios_setup_defaults(&q,sizeof(q))==AIOS_OK);
    MUST(keeper_policy_here(&host,&policy)==AIOS_OK);keeper_policy_apply(&policy,&q);
    q.profile.diagnostics=0;q.profile.host_reserve_bytes=0;q.sessions.min_residency_ns=1;q.sessions.restore_interval_ns=1;
    MUST(aios_instance_open_setup(&q,&instance)==AIOS_OK && aios_instance_get(instance,&part)==AIOS_OK);
    const aios_session_contract contract={sizeof(contract),0,NULL,c_quiesce,c_resume,c_none,c_measure,c_view,c_release,c_restore};
    MUST(aios_sessions_create(&host,&q.sessions,&contract,NULL,part.fms,&graph)==AIOS_OK && (all=programs_make(graph,tell,NULL))!=NULL);

    begin();seen("Made up");s=the_instance();
    CHECK(!programs_returned(all,&back) && view(s).state==AIOS_RESIDENCY_ACTIVE);
    /* Put away. A report of its old window meanwhile does not mean that it is back. */
    for(int i=1;i<=3;i++) {
        CHECK(aios_session_shrink(graph,s,AIOS_RESIDENCY_RECONSTRUCTIBLE,NULL)==AIOS_OK && closes==i);
        CHECK(!woken_meanwhile && !programs_returned(all,&back) && view(s).state==AIOS_RESIDENCY_RECONSTRUCTIBLE);
        for(int k=0;k<5;k++)programs_step(all);
        CHECK(view(s).state==AIOS_RESIDENCY_RECONSTRUCTIBLE && launches==i-1);
        CHECK(wake(s)==AIOS_OK && launches==i && view(s).state==AIOS_RESIDENCY_ACTIVE);
        CHECK(!woken_meanwhile && !programs_returned(all,&back));
    }
    /* Started again by the user: the same session, and nothing is started for it. */
    CHECK(aios_session_shrink(graph,s,AIOS_RESIDENCY_RECONSTRUCTIBLE,NULL)==AIOS_OK && !programs_returned(all,&back));
    begin();seen("Made up");
    CHECK(programs_returned(all,&back) && !memcmp(&back,&s,sizeof(s)));
    CHECK(wake(back)==AIOS_OK && launches==3 && view(s).state==AIOS_RESIDENCY_ACTIVE && !programs_returned(all,&back));
    /* One that stays when it is asked to close has not been put away. */
    stays=1;
    CHECK(aios_session_shrink(graph,s,AIOS_RESIDENCY_RECONSTRUCTIBLE,NULL)!=AIOS_OK);
    CHECK_STATE(s,<=AIOS_RESIDENCY_IDLE);
    CHECK(!woken_meanwhile && !programs_returned(all,&back) && kill(child,0)==0);
    stays=0;
    CHECK(aios_session_shrink(graph,s,AIOS_RESIDENCY_RECONSTRUCTIBLE,NULL)==AIOS_OK && !programs_returned(all,&back));
    /* Closed while it is away: forgotten. */
    CHECK(programs_close(all,s)==AIOS_OK && aios_session_get(graph,s,&(aios_session_view){0},sizeof(aios_session_view))==AIOS_STALE);
    aios_sessions_stats z;CHECK(aios_sessions_get_stats(graph,&z,sizeof(z))==AIOS_OK && z.registered==0);
    programs_destroy(all);CHECK(aios_sessions_destroy(graph)==AIOS_OK && aios_instance_close(instance,1)==AIOS_OK);
    SUITE_END("programs");
    return 0;
}
