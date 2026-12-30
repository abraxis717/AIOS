/* aios-sessions: the session keeper of one user's desktop or terminal.
 *
 * One process that holds the session residency graph (aios/session.h) with the FMS that
 * decides about its memory. The desktop's shell reports windows and what the user does with
 * them; aiosctl and the inspector ask and command. Optional: without it everything runs as
 * before, and nothing is known.
 *
 * Two threads besides those of the runtime. This one answers, and never waits: listing and
 * reports work at any time. The other one does what takes time, one thing after another: it
 * starts and ends browser engines, compresses, restores, reclaims.
 *
 * It writes no file but the socket in the user's runtime directory. */
#define _GNU_SOURCE
#include "aios/instance.h"
#include "aios/service.h"
#include "aios/version.h"
#include "engine.h"
#include "policy.h"
#include "programs.h"
#include "text.h"
#include "volatile.h"
#include "web.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#define SECOND UINT64_C(1000000000)
#define PEERS 16
#define JOBS 16
#define LINE 4096
#define ANSWER (512u*1024)
#define PAGE_OF_LIST 64u
#define IDLE_AFTER (120*SECOND)

typedef struct {int state,peer;uint64_t serial;char line[LINE];text answer;} job;   /* 0 free, 1 waits, 2 runs, 3 done */
typedef struct {int fd,job;uint64_t serial,until;size_t got,sent;char line[LINE];text answer;} peer;
static struct {
    aios_platform platform;aios_instance *instance;aios_instance_parts part;
    aios_sessions *graph;engines *engines;web *web;programs *programs;aios_service *service;
    keeper_policy policy;
    char socket[108],shell[108],engine[512];const char *group;
    pthread_t hands;pthread_mutex_t lock;pthread_cond_t work;
    job jobs[JOBS];uint64_t serial;int ending;
    uint64_t wanted;                   /* bytes to be reclaimed; guarded by lock */
    uint32_t deepest;
    int emergency;                     /* the last look at the breakers; guarded by lock */
    uint64_t reclaims,reclaimed;
    int news[2];
} K;
static uint64_t now_ns(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*SECOND+(uint64_t)t.tv_nsec;}
static volatile sig_atomic_t stop;
static void on_signal(int s){(void)s;stop=1;}
static void ring(void){char c=0;ssize_t n=write(K.news[1],&c,1);(void)n;}

/* --- the contract: pages and programs --------------------------------------------------- */
#define BY_KIND(on_page,on_program) (!user?AIOS_INTERNAL:*(int*)user==THING_PAGE?(on_page):(on_program))
static int c_quiesce(void *c,aios_session s,void *user){(void)c;return BY_KIND(web_quiesce(K.web,s,user),programs_quiesce(K.programs,s,user));}
static int c_resume(void *c,aios_session s,void *user){(void)c;return BY_KIND(web_resume(K.web,s,user),programs_resume(K.programs,s,user));}
static int c_compact(void *c,aios_session s,void *user){(void)c;return BY_KIND(web_compact(K.web,s,user),AIOS_REFUSED);}
static int c_measure(void *c,aios_session s,void *user,uint64_t *r,uint64_t *b) {
    (void)c;*r=*b=0;
    return !user?AIOS_REFUSED:BY_KIND(web_measure(K.web,s,user,r,b),programs_measure(K.programs,s,user,r,b));
}
static int c_view(void *c,aios_session s,void *user,const void **p,uint64_t *n){(void)c;return BY_KIND(web_view(K.web,s,user,p,n),AIOS_REFUSED);}
static int c_release(void *c,aios_session s,void *user){(void)c;return BY_KIND(web_release(K.web,s,user),programs_release(K.programs,s,user));}
static int c_restore(void *c,aios_session s,void *user,const void *p,uint64_t n) {
    (void)c;return BY_KIND(web_restore(K.web,s,user,p,n),programs_restore(K.programs,s,user,p,n));
}
/* A line to the desktop's shell. Its answer is a line and one with a dot. */
static int tell_shell(void *user,const char *line) {
    (void)user;struct sockaddr_un a;memset(&a,0,sizeof(a));a.sun_family=AF_UNIX;(void)snprintf(a.sun_path,sizeof(a.sun_path),"%s",K.shell);
    int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);if(fd<0)return 0;
    const struct timeval limit={2,0};char b[256];size_t n=0;ssize_t got=0;
    (void)setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&limit,sizeof(limit));(void)setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&limit,sizeof(limit));
    int size=snprintf(b,sizeof(b),"%s\n",line),ok=0;
    if(K.shell[0] && size>0 && (size_t)size<sizeof(b) && connect(fd,(struct sockaddr*)&a,sizeof(a))==0 && send(fd,b,(size_t)size,MSG_NOSIGNAL)==size) {
        while(n<sizeof(b)-1 && (got=recv(fd,b+n,sizeof(b)-1-n,0))>0){n+=(size_t)got;if(n>=3 && !memcmp(b+n-3,"\n.\n",3))break;}
        ok=n>=3 && !strncmp(b,"ok",2);
    }
    (void)close(fd);return ok;
}

/* --- looking: any thread ----------------------------------------------------------------- */
static void one(text *t,const aios_session_view *v) {
    text_add(t,"{\"id\":%llu,\"kind\":\"%s\",",(unsigned long long)v->logical,aios_session_kind_name(v->kind));
    char name[sizeof(v->name)];memcpy(name,v->name,sizeof(name));text_clean(name,strlen(name),0);
    text_quote(t,"name",name,strlen(name));
    text_add(t,",\"state\":\"%s\",\"relevance\":%.4f,\"touched_s\":%.1f,\"since_s\":%.1f",aios_residency_name(v->state),v->relevance/(double)AIOS_RELEVANCE_ONE,
        v->last_touch?(double)(v->now_ns-v->touched_ns)/1e9:-1.0,(double)(v->now_ns-v->since_ns)/1e9);
    text_add(t,",\"resident_bytes\":%llu,\"reclaimable_bytes\":%llu,\"compressed_bytes\":%llu,\"state_bytes\":%llu",
        (unsigned long long)v->resident_bytes,(unsigned long long)v->reclaimable_bytes,(unsigned long long)v->compressed_bytes,(unsigned long long)v->state_bytes);
    static const struct {uint32_t bit;const char *word;} why[]={{AIOS_SESSION_PINNED,"pinned"},{AIOS_SESSION_FOREGROUND,"foreground"},{AIOS_SESSION_DIRTY,"unsaved"},
        {AIOS_SESSION_BUSY,"busy"},{AIOS_SESSION_ESSENTIAL,"essential"},{AIOS_SESSION_EXTERNAL,"external"},{AIOS_PROTECTED_BY_DEPENDENT,"needed"},
        {AIOS_PROTECTED_BY_TIME,"recent"},{AIOS_PROTECTED_UNAUTHORIZED,"unasked"},{AIOS_PROTECTED_NO_CONTRACT,"unsupported"},{AIOS_PROTECTED_RELEVANT,"relevant"}};
    text_add(t,",\"protection\":[");
    const char *sep="";
    for(size_t i=0;i<sizeof(why)/sizeof(*why);i++)if(v->protection&why[i].bit){text_add(t,"%s\"%s\"",sep,why[i].word);sep=",";}
    static const struct {uint32_t bit;const char *word;} can[]={{AIOS_SESSION_CAN_QUIESCE,"quiesce"},{AIOS_SESSION_CAN_COMPACT,"compact"},
        {AIOS_SESSION_CAN_COMPRESS,"compress"},{AIOS_SESSION_CAN_RECONSTRUCT,"reconstruct"}};
    text_add(t,"],\"can\":[");sep="";
    for(size_t i=0;i<4;i++)if(v->capabilities&can[i].bit){text_add(t,"%s\"%s\"",sep,can[i].word);sep=",";}
    text_add(t,"],\"restorations\":%u,\"failures\":%u",v->restorations,v->failures);
    if(v->pid)text_add(t,",\"pid\":%lld",(long long)v->pid);
    page_facts f;aios_session owner;uint32_t n;aios_session_view o;
    if(v->kind==AIOS_SESSION_WEBSITE && web_facts(K.graph,v->id,&f)) {
        text_add(t,",");text_quote(t,"url",f.url,strlen(f.url));text_add(t,",");text_quote(t,"title",f.title,strlen(f.title));
        text_add(t,",\"position\":%u,\"status\":%u,\"engine_lost\":%s,\"truncated\":%s",f.position,f.status,f.flags&PAGE_ENGINE_LOST?"true":"false",f.flags&PAGE_TRUNCATED?"true":"false");
    }
    if(aios_session_neighbours(K.graph,v->id,AIOS_BOND_OWNS,1,&owner,1,&n)==AIOS_OK && n && aios_session_get(K.graph,owner,&o,sizeof(o))==AIOS_OK)
        text_add(t,",\"owner\":%llu",(unsigned long long)o.logical);
    text_add(t,"}");
}
/* Sessions from cursor on; kind 0: all. "next" is where to go on, 0 at the end. */
static void list(text *t,uint32_t cursor,uint32_t kind) {
    aios_session all[PAGE_OF_LIST];uint32_t n;aios_session_view v;const char *sep="";
    text_add(t,"{\"sessions\":[");
    if(aios_sessions_list(K.graph,&cursor,all,PAGE_OF_LIST,&n)!=AIOS_OK)n=0;
    for(uint32_t i=0;i<n;i++) {
        if(aios_session_get(K.graph,all[i],&v,sizeof(v))!=AIOS_OK || (kind && v.kind!=kind))continue;
        text_add(t,"%s",sep);one(t,&v);sep=",";
    }
    text_add(t,"],\"next\":%u}",cursor);
}
static void status(text *t) {
    aios_sessions_stats s;aios_breaker_status b[AIOS_BREAKER_COUNT];aios_physical p;
    memset(&s,0,sizeof(s));memset(b,0,sizeof(b));
    (void)aios_sessions_get_stats(K.graph,&s,sizeof(s));(void)aios_fms_get_breakers(K.part.fms,b);
    int disk=aios_fms_get_physical(K.part.fms,&p)==AIOS_OK && p.swap_known?(int)p.disk_swaps:-1;
    storage v=storage_of(getenv("XDG_RUNTIME_DIR"),disk);
    text_add(t,"{\"version\":\"%s\",\"storage\":{\"kind\":\"%s\",\"in_memory\":%s,\"volatile\":%s},\"disk_swaps\":%d",AIOS_VERSION_STRING,v.kind,v.memory?"true":"false",storage_volatile(v)?"true":"false",disk);
    /* What programs write there is their affair; whether a disk gets it is worth knowing. */
    const char *tmp=getenv("TMPDIR"),*home=getenv("HOME");
    const struct {const char *name,*path;} places[]={{"temporary",tmp && *tmp?tmp:"/tmp"},{"home",home?home:""}};
    for(int i=0;i<2;i++) {
        v=storage_of(places[i].path,disk);
        text_add(t,",\"%s\":{",places[i].name);text_quote(t,"path",places[i].path,strlen(places[i].path));
        text_add(t,",\"kind\":\"%s\",\"volatile\":%s}",v.kind,storage_volatile(v)?"true":"false");
    }
    text_add(t,",\"policy\":{\"usable_bytes\":%llu,\"graphics_bytes\":%llu,\"engines\":%u,\"engine_bytes\":%llu,\"store_bytes\":%llu,\"emergency_bytes\":%llu,\"limit_bytes\":%llu}",
        (unsigned long long)K.policy.usable_bytes,(unsigned long long)K.policy.graphics_bytes,K.policy.engines,(unsigned long long)K.policy.engine_bytes,
        (unsigned long long)K.policy.store_bytes,(unsigned long long)K.policy.emergency_bytes,(unsigned long long)K.policy.limit_bytes);
    text_add(t,",\"engine\":{");text_quote(t,"program",K.engines?K.engine:"",K.engines?strlen(K.engine):0);
    text_add(t,",\"contained\":%s},\"breakers\":{",K.engines && K.group?"true":"false");
    for(uint32_t i=0;i<AIOS_BREAKER_COUNT;i++)text_add(t,"%s\"%s\":\"%s\"",i?",":"",aios_breaker_name(i),aios_breaker_state_name(b[i].state));
    (void)pthread_mutex_lock(&K.lock);const uint64_t reclaims=K.reclaims,reclaimed=K.reclaimed;(void)pthread_mutex_unlock(&K.lock);
    text_add(t,"},\"sessions\":%u,\"resident\":%u,\"dormant\":%u,\"capacity\":%u,\"resident_bytes\":%llu,\"store_bytes\":%llu,\"table_bytes\":%llu,\"reclaims\":%llu,\"reclaimed_bytes\":%llu}",
        s.registered,s.resident,s.dormant,s.capacity,(unsigned long long)s.resident_bytes,(unsigned long long)s.store_bytes,(unsigned long long)s.overhead_bytes,
        (unsigned long long)reclaims,(unsigned long long)reclaimed);
}

/* --- the hands: what takes time ------------------------------------------------------------- */
static int hurry(void *user){(void)user;(void)pthread_mutex_lock(&K.lock);int now=K.emergency || K.ending;(void)pthread_mutex_unlock(&K.lock);return now;}
static void sorry(text *t,const char *why){text_add(t,"error: %s",why);}
static int by_number(const char *word,aios_session *s) {
    char *end;const unsigned long long n=strtoull(word,&end,10);
    return *word && !*end && n && aios_session_find(K.graph,n,s)==AIOS_OK;
}
static void answer_view(text *t,aios_session s) {
    aios_session_view v;
    if(aios_session_get(K.graph,s,&v,sizeof(v))==AIOS_OK)one(t,&v);else text_add(t,"ok");
}
static const char *refused(aios_session s,int rc) {
    aios_session_view v;
    if(rc==AIOS_BUSY)return "it is in use just now";
    if(rc==AIOS_STALE || aios_session_get(K.graph,s,&v,sizeof(v))!=AIOS_OK)return "there is no such session";
    return v.flags&AIOS_SESSION_PINNED?"it is pinned":v.flags&AIOS_SESSION_FOREGROUND?"it is in front":v.flags&AIOS_SESSION_DIRTY?"it has unsaved work":
        v.flags&AIOS_SESSION_BUSY?"it is busy":v.flags&AIOS_SESSION_ESSENTIAL?"the desktop needs it":v.protection&AIOS_PROTECTED_BY_DEPENDENT?"something in use needs it":
        v.protection&AIOS_PROTECTED_NO_CONTRACT?"this program cannot be put away and brought back":"not possible now";
}
/* word [ID [REST]], as asked by a peer. */
static void act(char *line,text *t) {
    char why[128]="",*rest=strchr(line,'\t');aios_session s;aios_session_view v;int rc;
    if(rest)*rest++=0;else rest=line+strlen(line);
    if(!strcmp(line,"open")){if(web_open(K.web,rest,&s,why)==AIOS_OK)answer_view(t,s);else sorry(t,why);return;}
    char *more=strchr(rest,'\t');
    if(more)*more++=0;else more=rest+strlen(rest);
    if(!by_number(rest,&s) || aios_session_get(K.graph,s,&v,sizeof(v))!=AIOS_OK){sorry(t,"there is no such session");return;}
    const int site=v.kind==AIOS_SESSION_WEBSITE;
    if(!strcmp(line,"read") && site) {
        const char *b;uint32_t n,total,from=(uint32_t)strtoul(more,NULL,10);page_facts f;
        if(web_text(K.web,s,from,&b,&n,&total,why)!=AIOS_OK){sorry(t,why);return;}
        text_add(t,"{\"id\":%llu,\"offset\":%u,\"total\":%u,\"more\":%s,",(unsigned long long)v.logical,from>total?total:from,total,from+n<total?"true":"false");
        if(web_facts(K.graph,s,&f)){text_quote(t,"url",f.url,strlen(f.url));text_add(t,",");text_quote(t,"title",f.title,strlen(f.title));text_add(t,",\"status\":%u,",f.status);}
        text_quote(t,"text",b,n);text_add(t,"}");
    } else if(!strcmp(line,"go") && site) {
        if(web_go(K.web,s,more,why)==AIOS_OK)answer_view(t,s);else sorry(t,why);
    } else if(!strcmp(line,"restore") || !strcmp(line,"focus")) {
        rc=site?web_wake(K.web,s,why):aios_session_wake(K.graph,s);
        if(rc==AIOS_OK)answer_view(t,s);else sorry(t,why[0]?why:refused(s,rc));
    } else if(!strcmp(line,"compact") || !strcmp(line,"dormant")) {
        aios_residency reached=AIOS_RESIDENCY_NONE;
        if(line[0]=='c' && !(v.capabilities&AIOS_SESSION_CAN_COMPACT) && v.capabilities){sorry(t,"it can only be put away as a whole: dormant");return;}
        rc=aios_session_shrink(K.graph,s,line[0]=='c'?AIOS_RESIDENCY_COMPACTED:AIOS_RESIDENCY_RECONSTRUCTIBLE,&reached);
        /* Compressed as well if there is something to gain and room for it; if not, compacted it is. */
        if(rc==AIOS_OK && line[0]=='c')(void)aios_session_shrink(K.graph,s,AIOS_RESIDENCY_COMPRESSED,&reached);
        if(rc==AIOS_OK)answer_view(t,s);else sorry(t,refused(s,rc));
    } else if(!strcmp(line,"close")) {
        if(site)rc=web_close(K.web,s);
        else if(v.kind==AIOS_SESSION_WINDOW || v.kind==AIOS_SESSION_INSTANCE || v.kind==AIOS_SESSION_BROWSER)rc=programs_close(K.programs,s);
        else {sorry(t,"only windows, programs and pages can be closed");return;}
        if(rc==AIOS_OK)text_add(t,"ok");else sorry(t,rc==AIOS_REFUSED?"the desktop does not answer":refused(s,rc));
    } else if(!strcmp(line,"pin") || !strcmp(line,"unpin")) {
        const int on=line[0]=='p';
        rc=aios_session_set_flags(K.graph,s,on?AIOS_SESSION_PINNED:0,on?0:AIOS_SESSION_PINNED);
        if(rc==AIOS_OK)answer_view(t,s);else sorry(t,refused(s,rc));
    } else if(!strcmp(line,"wake")){(void)aios_session_wake(K.graph,s);text_add(t,"ok");}
    else sorry(t,"unknown request, or not for this kind of session");
}
static void *hands(void *unused) {
    (void)unused;(void)pthread_setname_np(pthread_self(),"hands");
    int rc=AIOS_REFUSED;
    if(K.engine[0]) {
        const char *worker=getenv("AIOS_WEB_WORKER"),*proxy=getenv("AIOS_WEB_PROXY"),*local=getenv("AIOS_WEB_LOCAL");
        static char p[600];static const char *arguments[3],*environment[4];int n=0;
        arguments[0]="aios-obscura";arguments[1]=worker;
        /* Exactly this and nothing of the keeper's own environment. */
        environment[n++]="PATH=/usr/bin";
        if(proxy && snprintf(p,sizeof(p),"OBSCURA_PROXY=%s",proxy)<(int)sizeof(p))environment[n++]=p;
        if(local && !strcmp(local,"1"))environment[n++]="OBSCURA_ALLOW_PRIVATE_NETWORK=1";
        rc=engines_create(&(engines_config){.part=&K.part,.program=K.engine,.arguments=arguments,.environment=environment,.group=K.group,.count=K.policy.engines,
            .tasks=64,.memory_bytes=K.policy.engine_bytes,.text_bytes=K.policy.text_bytes,.admit_ns=15*SECOND,.start_ns=20*SECOND,.load_ns=45*SECOND,.hurry=hurry},&K.engines);
        if(rc!=AIOS_OK)fprintf(stderr,"aios-sessions: no browser engines: this control group cannot contain them (%d)\n",rc);
    }
    K.web=web_make(&(web_config){.ledger=K.part.ledger,.platform=&K.platform,.engines=K.engines,.pages=K.policy.sessions/2,.text_bytes=K.policy.text_bytes});
    if(K.web)web_use(K.web,K.graph);
    (void)pthread_mutex_lock(&K.lock);
    for(;;) {
        job *j=NULL;
        for(int i=0;i<JOBS;i++)if(K.jobs[i].state==1 && (!j || K.jobs[i].serial<j->serial))j=&K.jobs[i];
        if(K.ending)break;
        if(K.wanted) {
            const uint64_t bytes=K.wanted;const uint32_t deepest=K.deepest;aios_reclaim_result r;memset(&r,0,sizeof(r));
            (void)pthread_mutex_unlock(&K.lock);
            (void)aios_sessions_reclaim(K.graph,bytes,8,(aios_residency)deepest,&r);
            if(K.web)web_step(K.web);
            (void)pthread_mutex_lock(&K.lock);
            K.wanted=0;K.reclaims++;K.reclaimed+=r.reclaimed_bytes;
        } else if(j) {
            j->state=2;(void)pthread_mutex_unlock(&K.lock);
            j->answer=(text){.most=ANSWER};
            if(K.web){act(j->line,&j->answer);web_step(K.web);}else sorry(&j->answer,"no memory");
            (void)pthread_mutex_lock(&K.lock);
            j->state=3;ring();
        } else {
            struct timespec t;clock_gettime(CLOCK_REALTIME,&t);
            const int busy=K.engines && engines_active(K.engines);
            t.tv_sec+=busy?0:3600;t.tv_nsec+=busy?500000000:0;if(t.tv_nsec>=1000000000){t.tv_sec++;t.tv_nsec-=1000000000;}
            (void)pthread_cond_timedwait(&K.work,&K.lock,&t);
            if(busy){(void)pthread_mutex_unlock(&K.lock);web_step(K.web);(void)pthread_mutex_lock(&K.lock);}
        }
    }
    (void)pthread_mutex_unlock(&K.lock);
    web_destroy(K.web);K.web=NULL;
    engines_destroy(K.engines);K.engines=NULL;
    return NULL;
}
static int enqueue(const char *line,int peer_,uint64_t *serial) {
    int at=-1,known=0;
    (void)pthread_mutex_lock(&K.lock);
    for(int i=0;i<JOBS;i++){if(!K.jobs[i].state){if(at<0)at=i;}else known|=peer_<0 && K.jobs[i].peer<0 && !strcmp(K.jobs[i].line,line);}
    if(known)at=-1;
    if(at>=0){job *j=&K.jobs[at];j->state=1;j->peer=peer_;j->serial=++K.serial;(void)snprintf(j->line,LINE,"%s",line);if(serial)*serial=j->serial;(void)pthread_cond_signal(&K.work);}
    (void)pthread_mutex_unlock(&K.lock);
    return at;
}

/* A program that had been put away has been started again by the user. */
static void welcome(void) {
    aios_session back;aios_session_view v;char line[40];
    if(!programs_returned(K.programs,&back) || aios_session_get(K.graph,back,&v,sizeof(v))!=AIOS_OK)return;
    (void)snprintf(line,sizeof(line),"wake\t%llu",(unsigned long long)v.logical);
    (void)enqueue(line,-1,NULL);
}

/* --- answering --------------------------------------------------------------------------------- */
static char *field(char **at){char *f=*at;if(!f)return "";char *t=strchr(f,'\t');if(t)*t++=0;*at=t;return f;}
/* 1: answered. 0: the hands will. */
static int ask(char *line,peer *p,int index) {
    text *t=&p->answer;char copy[LINE],*at=copy;(void)snprintf(copy,sizeof(copy),"%s",line);
    const char *what=field(&at);int rc=AIOS_OK;
    if(!strcmp(what,"status"))status(t);
    else if(!strcmp(what,"list"))list(t,(uint32_t)strtoul(field(&at),NULL,10),0);
    else if(!strcmp(what,"pages"))list(t,(uint32_t)strtoul(field(&at),NULL,10),AIOS_SESSION_WEBSITE);
    else if(!strcmp(what,"window")) {
        programs_window w;w.window=(uint32_t)strtoul(field(&at),NULL,10);w.pid=strtoll(field(&at),NULL,10);w.class_name=field(&at);
        w.entry=field(&at);w.restorable=!strcmp(field(&at),"1");w.title=field(&at);
        rc=programs_seen(K.programs,&w);
        welcome();
    }
    else if(!strcmp(what,"gone"))rc=programs_gone(K.programs,(uint32_t)strtoul(field(&at),NULL,10));
    else if(!strcmp(what,"front"))rc=programs_focus(K.programs,(uint32_t)strtoul(field(&at),NULL,10));
    else if(!strcmp(what,"input"))rc=programs_input(K.programs,(uint32_t)strtoul(field(&at),NULL,10));
    else {
        p->job=enqueue(line,index,&p->serial);
        if(p->job>=0){p->until=now_ns()+180*SECOND;return 0;}
        sorry(t,"too much is being asked at once");return 1;
    }
    if(!t->n){if(rc==AIOS_OK)text_add(t,"ok");else sorry(t,rc==AIOS_NOMEM?"no place for it":"unknown window");}
    return 1;
}
static void drop(peer *p){if(p->fd>=0)(void)close(p->fd);text_free(&p->answer);memset(p,0,sizeof(*p));p->fd=-1;p->job=-1;}
static void push(peer *p) {
    while(p->sent<p->answer.n) {
        ssize_t n=send(p->fd,p->answer.at+p->sent,p->answer.n-p->sent,MSG_NOSIGNAL|MSG_DONTWAIT);
        if(n<=0){if(n<0 && (errno==EAGAIN || errno==EINTR))return;break;}
        p->sent+=(size_t)n;
    }
    drop(p);
}
static void reply(peer *p){text_add(&p->answer,"\n.\n");p->until=now_ns()+5*SECOND;if(p->answer.full){text_free(&p->answer);p->answer=(text){.most=ANSWER};text_add(&p->answer,"error: no memory for the answer\n.\n");}push(p);}
static void hear(peer *p,int index) {
    ssize_t n=recv(p->fd,p->line+p->got,LINE-p->got,MSG_DONTWAIT);
    if(n<0 && (errno==EAGAIN || errno==EINTR))return;
    if(n<=0){drop(p);return;}
    if(p->job>=0)return;                                       /* it has asked already */
    p->got+=(size_t)n;
    char *end=memchr(p->line,'\n',p->got);
    if(!end){if(p->got==LINE)drop(p);return;}
    *end=0;
    if(memchr(p->line,0,(size_t)(end-p->line))){drop(p);return;}
    text_clean(p->line,(size_t)(end-p->line),1);
    if(ask(p->line,p,index))reply(p);
}
static int listen_at(const char *path) {
    struct sockaddr_un a;memset(&a,0,sizeof(a));a.sun_family=AF_UNIX;(void)snprintf(a.sun_path,sizeof(a.sun_path),"%s",path);
    int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);struct stat s;
    if(fd<0)return -1;
    if(connect(fd,(struct sockaddr*)&a,sizeof(a))==0 || errno==EAGAIN){(void)close(fd);errno=EADDRINUSE;return -1;}
    if(lstat(path,&s)==0 && S_ISSOCK(s.st_mode))(void)unlink(path);                 /* left by one that is gone */
    if(fchmod(fd,0600)!=0 || bind(fd,(struct sockaddr*)&a,sizeof(a))!=0 || chmod(path,0600)!=0 || listen(fd,PEERS)!=0){int e=errno;(void)close(fd);errno=e;return -1;}
    return fd;
}
/* For programs that speak the protocol of local services: operation 1 is the list from the
   number in the message on, 2 the status. It only shows. */
static int serve(void *user,aios_call *q,aios_lane_view *v) {
    (void)user;(void)v;aios_call_info c;uint32_t piece;char from[16]="";
    if(aios_call_describe(q,&c)!=AIOS_OK || aios_call_piece_bytes(q,&piece)!=AIOS_OK || c.operation<1 || c.operation>2 || c.bytes>=sizeof(from))return AIOS_INVALID;
    if(c.bytes)memcpy(from,c.data,c.bytes);
    text t={.most=piece};
    if(c.operation==1)list(&t,(uint32_t)strtoul(from,NULL,10),0);else status(&t);
    int rc=t.full?AIOS_OVERFLOW:aios_call_answer(q,0,t.at,t.n);
    text_free(&t);
    return rc==AIOS_BUSY?AIOS_TASK_DEFER:rc;
}
/* Every second: what the breakers say, and what follows from it. */
static void watch(void) {
    static uint32_t round;uint32_t changed;
    aios_breaker_status b[AIOS_BREAKER_COUNT];aios_fms_demand d;memset(&d,0,sizeof(d));
    const int known=aios_fms_get_breakers(K.part.fms,b)==AIOS_OK;
#define OPEN(k) (known && b[k].state==AIOS_BREAKER_OPEN)
    const int emergency=OPEN(AIOS_BREAKER_EMERGENCY),hard=OPEN(AIOS_BREAKER_HARD),soft=OPEN(AIOS_BREAKER_SOFT);
#undef OPEN
    (void)aios_fms_get_demand(K.part.fms,&d);
    (void)pthread_mutex_lock(&K.lock);
    K.emergency=emergency;
    if(soft || hard || emergency) {
        K.wanted=d.reclaim_bytes?d.reclaim_bytes:UINT64_C(64)<<20;
        K.deepest=hard || emergency?AIOS_RESIDENCY_RECONSTRUCTIBLE:AIOS_RESIDENCY_COMPRESSED;
        (void)pthread_cond_signal(&K.work);
    }
    (void)pthread_mutex_unlock(&K.lock);
    if(++round%5==0)(void)aios_sessions_age(K.graph,IDLE_AFTER,&changed);
    if(round%4==0)programs_step(K.programs);
    welcome();                                                 /* again, if it was too soon */
}
static int loop(int listener) {
    static peer peers[PEERS];uint64_t next=now_ns()+SECOND;
    for(int i=0;i<PEERS;i++){peers[i].fd=-1;peers[i].job=-1;}
    while(!stop) {
        struct pollfd f[PEERS+2];int full=1;
        for(int i=0;i<PEERS;i++) {
            peer *p=&peers[i];
            f[i+2]=(struct pollfd){p->fd,p->answer.n && p->job<0?POLLOUT:POLLIN,0};full&=p->fd>=0;
        }
        f[0]=(struct pollfd){full?-1:listener,POLLIN,0};f[1]=(struct pollfd){K.news[0],POLLIN,0};
        uint64_t now=now_ns();
        int n=poll(f,PEERS+2,now>=next?0:(int)((next-now)/1000000)+1);
        if(n<0 && errno!=EINTR)return 1;
        if(n>0) {
            for(int i=0;i<PEERS;i++)if(f[i+2].revents && peers[i].fd>=0){if(f[i+2].events==POLLOUT)push(&peers[i]);else hear(&peers[i],i);}
            if(f[1].revents){char c[64];ssize_t got=read(K.news[0],c,sizeof(c));(void)got;}
            if(f[0].revents) {
                int fd=accept4(listener,NULL,NULL,SOCK_CLOEXEC|SOCK_NONBLOCK);struct ucred who;socklen_t size=sizeof(who);
                if(fd>=0 && (getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&who,&size)!=0 || (who.uid!=geteuid() && who.uid!=0))){(void)close(fd);fd=-1;}
                for(int i=0;i<PEERS && fd>=0;i++)if(peers[i].fd<0){drop(&peers[i]);peers[i].fd=fd;peers[i].until=now_ns()+5*SECOND;peers[i].answer.most=ANSWER;fd=-1;}
                if(fd>=0)(void)close(fd);
            }
        }
        (void)pthread_mutex_lock(&K.lock);
        for(int i=0;i<JOBS;i++) {
            job *j=&K.jobs[i];if(j->state!=3)continue;
            text t=j->answer;const int to=j->peer;const uint64_t serial=j->serial;
            memset(&j->answer,0,sizeof(j->answer));j->state=0;
            (void)pthread_mutex_unlock(&K.lock);
            if(to>=0 && peers[to].fd>=0 && peers[to].job==i && peers[to].serial==serial){peers[to].answer=t;peers[to].job=-1;reply(&peers[to]);}
            else text_free(&t);                                 /* it has gone away meanwhile */
            (void)pthread_mutex_lock(&K.lock);
        }
        (void)pthread_mutex_unlock(&K.lock);
        now=now_ns();
        for(int i=0;i<PEERS;i++)if(peers[i].fd>=0 && now>peers[i].until)drop(&peers[i]);
        if(now>=next){next=now+SECOND;watch();}
    }
    for(int i=0;i<PEERS;i++)drop(&peers[i]);
    return 0;
}
static int usage(FILE *f) {
    fputs("usage: aios-sessions [--profile FILE] [--engine PROGRAM] [--policy GIB]\n"
          "  Keeps track of applications, windows and web pages, and of the memory they need.\n"
          "  --profile FILE    limits, on top of those for the memory of this machine\n"
          "  --engine PROGRAM  the browser engine for \"aiosctl web\" (default: " AIOS_WEB_ENGINE ")\n"
          "  --policy GIB      show the limits for a machine with that much memory, and end\n"
          "Engines need a control group to be contained in: aios-run --delegate -- aios-sessions\n",f);
    return f==stdout?0:2;
}
static int show_policy(const char *gib) {
    keeper_policy p;char *end;const double g=strtod(gib,&end);
    /* The kernel keeps about a sixteenth of what is installed, more on small machines. */
    if(*end || !(g>=1 && g<=4096) || keeper_policy_for((uint64_t)(g*1024*(g<8?0.93:0.95))<<20,g<=16?(uint64_t)(g*64)<<20:UINT64_C(512)<<20,&p)!=AIOS_OK){fputs("a number of GiB from 1.2 to 4096\n",stderr);return 2;}
    printf("installed %.0f GiB: usable %llu MiB, of it for shared graphics %llu MiB\nemergency reserve %llu MiB\nbrowser engines %u of %llu MiB each\ncompressed store %llu MiB\nall of the keeper's together %llu MiB\nsessions %u\n",g,
        (unsigned long long)(p.usable_bytes>>20),(unsigned long long)(p.graphics_bytes>>20),(unsigned long long)(p.emergency_bytes>>20),p.engines,(unsigned long long)(p.engine_bytes>>20),
        (unsigned long long)(p.store_bytes>>20),(unsigned long long)(p.limit_bytes>>20),p.sessions);
    return 0;
}
int main(int n,char **a) {
    const char *profile=NULL,*engine=getenv("AIOS_WEB_ENGINE"),*runtime=getenv("XDG_RUNTIME_DIR");
    if(!engine)engine=AIOS_WEB_ENGINE;
    for(int i=1;i<n;i++) {
        if(!strcmp(a[i],"--help"))return usage(stdout);
        if(i+1==n)return usage(stderr);
        if(!strcmp(a[i],"--profile"))profile=a[++i];
        else if(!strcmp(a[i],"--engine"))engine=a[++i];
        else if(!strcmp(a[i],"--policy"))return show_policy(a[++i]);
        else return usage(stderr);
    }
    if(!runtime || *runtime!='/' || snprintf(K.socket,sizeof(K.socket),"%s/aios-sessions.sock",runtime)>=(int)sizeof(K.socket) ||
       snprintf(K.shell,sizeof(K.shell),"%s/aios-shell.sock",runtime)>=(int)sizeof(K.shell)){fputs("aios-sessions: XDG_RUNTIME_DIR is not usable\n",stderr);return 1;}
    (void)signal(SIGPIPE,SIG_IGN);
    (void)sigaction(SIGINT,&(struct sigaction){.sa_handler=on_signal},NULL);(void)sigaction(SIGTERM,&(struct sigaction){.sa_handler=on_signal},NULL);
    (void)sigaction(SIGHUP,&(struct sigaction){.sa_handler=on_signal},NULL);
    int listener=listen_at(K.socket);
    if(listener<0){fprintf(stderr,"aios-sessions: %s\n",errno==EADDRINUSE?"another one runs here":strerror(errno));return 1;}
    aios_setup setup;char error[200]="";int rc=aios_host_platform(&K.platform);
    if(rc==AIOS_OK)rc=aios_setup_defaults(&setup,sizeof(setup));
    if(rc==AIOS_OK)rc=keeper_policy_here(&K.platform,&K.policy);
    if(rc==AIOS_OK){keeper_policy_apply(&K.policy,&setup);strcpy(setup.profile.name,"sessions");}
    if(rc==AIOS_OK && profile)rc=aios_setup_load(profile,&setup,error,sizeof(error));
    setup.memory.breakers=1;                                  /* nothing here is decided without them */
    K.group=getenv("AIOS_GROUP");
    if(access(engine,X_OK)==0 && (K.group || (getenv("AIOS_WEB_UNCONTAINED") && !strcmp(getenv("AIOS_WEB_UNCONTAINED"),"1"))))(void)snprintf(K.engine,sizeof(K.engine),"%s",engine);
    static aios_session_contract contract;
    contract=(aios_session_contract){.size=sizeof(contract),.quiesce=c_quiesce,.resume=c_resume,.compact=c_compact,.measure=c_measure,.view=c_view,.release=c_release,.restore=c_restore};
    if(rc==AIOS_OK)rc=aios_instance_open_setup(&setup,&K.instance);
    if(rc==AIOS_OK)rc=aios_instance_get(K.instance,&K.part);
    if(rc==AIOS_OK)rc=aios_sessions_create(&K.platform,&setup.sessions,&contract,NULL,K.part.fms,&K.graph);
    if(rc!=AIOS_OK){fprintf(stderr,"aios-sessions: cannot start (%d) %s\n",rc,error);(void)unlink(K.socket);return 1;}
    pthread_condattr_t every;(void)pthread_condattr_init(&every);
    if(!(K.programs=programs_make(K.graph,tell_shell,NULL)) || pipe2(K.news,O_CLOEXEC|O_NONBLOCK) || pthread_mutex_init(&K.lock,NULL) || pthread_cond_init(&K.work,&every) ||
       pthread_create(&K.hands,NULL,hands,NULL)){fputs("aios-sessions: no memory\n",stderr);(void)unlink(K.socket);return 1;}
    /* Without it the list can still be had from the socket. */
    (void)aios_service_create(&K.part,&(aios_service_config){.name="sessions",.title="Sessions of this user",.connections=2,.message_bytes=256*1024,.answer_bytes=512*1024,.serve=serve},&K.service);
    int code=loop(listener);
    (void)pthread_mutex_lock(&K.lock);K.ending=1;(void)pthread_cond_signal(&K.work);(void)pthread_mutex_unlock(&K.lock);
    (void)pthread_join(K.hands,NULL);
    if(K.service)(void)aios_service_close(K.service,1,5*SECOND);
    (void)close(listener);(void)unlink(K.socket);
    rc=aios_sessions_destroy(K.graph);programs_destroy(K.programs);
    for(int i=0;i<100 && rc==AIOS_OK && (rc=aios_instance_close(K.instance,1))==AIOS_BUSY;i++){struct timespec t={0,20000000};nanosleep(&t,NULL);rc=AIOS_OK;}
    if(rc!=AIOS_OK)fprintf(stderr,"aios-sessions: did not end cleanly (%d)\n",rc);
    return code?code:rc!=AIOS_OK;
}
