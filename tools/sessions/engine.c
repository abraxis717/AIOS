#define _POSIX_C_SOURCE 200809L
#include "engine.h"
#include "aios/process.h"
#include "programs.h"
#include "text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#define SECOND UINT64_C(1000000000)
struct engines {
    engines_config c;
    aios_processes *processes;
    aios_workloads *table;
    struct {int used;aios_workload w;} at[ENGINES_MAX];
};
static uint64_t now_ns(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*SECOND+(uint64_t)t.tv_nsec;}
int engines_create(const engines_config *c,engines **out) {
    *out=NULL;
    if(!c->count || c->count>ENGINES_MAX || !c->program || c->program[0]!='/')return AIOS_INVALID;
    engines *g=calloc(1,sizeof(*g));if(!g)return AIOS_NOMEM;
    g->c=*c;
    aios_workload_adapter a;aios_workloads_config w;
    int rc=aios_processes_create(&(aios_processes_config){.capacity=c->count,.group=c->group,.tasks=c->tasks,
        .containment=c->group?AIOS_CONTAIN_REQUIRED:AIOS_CONTAIN_NONE,.flags=geteuid()==0?AIOS_PROCESSES_AS_ROOT:0},&g->processes);
    if(rc==AIOS_OK)rc=aios_processes_adapter_sized(g->processes,&a,sizeof(a));
    if(rc==AIOS_OK) {
        aios_workloads_defaults(&w);w.capacity=c->count;w.links=1;w.payload_bytes=ENGINE_FRAME;
        rc=aios_workloads_create(c->part->platform,&w,&a,c->part->authority,&g->table);
    }
    if(rc!=AIOS_OK){engines_destroy(g);return rc;}
    *out=g;return AIOS_OK;
}
void engines_destroy(engines *g) {
    if(!g)return;
    for(uint32_t i=0;i<g->c.count;i++)engine_stop(g,i);
    if(g->table)(void)aios_workloads_destroy(g->table);
    if(g->processes)(void)aios_processes_destroy(g->processes);
    free(g);
}
aios_workloads *engines_table(engines *g){return g->table;}
static int look(engines *g,uint32_t at,aios_workload_snapshot *s) {
    return at<g->c.count && g->at[at].used && aios_workload_get_snapshot(g->table,g->at[at].w,s)==AIOS_OK;
}
/* One round, and then until something happens, at most a tenth of a second. */
static void turn(engines *g) {
    uint64_t next=0;
    if(aios_workloads_step(g->table,&next)==AIOS_OK && next)(void)aios_processes_wait(g->processes,next<SECOND/10?next:SECOND/10);
}
void engines_step(engines *g){uint64_t next;(void)aios_processes_wait(g->processes,0);(void)aios_workloads_step(g->table,&next);}
uint32_t engines_active(engines *g){uint32_t n=0;for(uint32_t i=0;i<g->c.count;i++)n+=(uint32_t)g->at[i].used;return n;}
uint32_t engines_count(engines *g){return g->c.count;}
int engine_alive(engines *g,uint32_t at,uint64_t *bytes,int64_t *pid) {
    aios_workload_snapshot s;
    if(bytes)*bytes=0;
    if(pid)*pid=0;
    if(!look(g,at,&s) || s.state!=AIOS_WORKLOAD_RUNNING)return 0;
    if(bytes) {
        /* Without a control group nobody adds up its processes. */
        uint32_t n;int busy;
        if(s.known&AIOS_WORKLOAD_KNOWS_CURRENT)*bytes=s.current_bytes;
        else (void)programs_tree(s.pid,bytes,&n,&busy);
    }
    if(pid)*pid=s.pid;
    return 1;
}
/* What it said last, or how it ended. */
static void explain(engines *g,uint32_t at,char *why) {
    static const char *const cause[]={"it did not answer","it ended","it ended","it was ended","it failed","it crashed","it needed more memory than it may have",
        "it could not be started","it was not ready in time","it did not end in time","it ended"};
    aios_workload_snapshot s;
    /* Its end of the link closes before the system tells how it ended. */
    const uint64_t until=now_ns()+SECOND/2;
    while(look(g,at,&s) && s.state<AIOS_WORKLOAD_ENDED && now_ns()<until)turn(g);
    if(!look(g,at,&s)){(void)snprintf(why,128,"the browser engine is gone");return;}
    char said[80]="";uint32_t n=0;
    if(aios_workload_output(g->table,g->at[at].w,1,said,sizeof(said)-1,&n)==AIOS_OK && n) {
        if(n>sizeof(said)-1)n=sizeof(said)-1;
        while(n && said[n-1]=='\n')n--;
        said[n]=0;text_clean(said,n,0);
    } else said[0]=0;
    (void)snprintf(why,128,"browser engine: %s%s%.70s",cause[s.cause<=AIOS_CAUSE_UNKNOWN?s.cause:0],said[0]?": ":"",said);
}
static int patient(engines *g,uint64_t until,char *why) {
    if(g->c.hurry && g->c.hurry(g->c.user)){(void)snprintf(why,128,"given up: memory is short");return 0;}
    if(now_ns()>=until){(void)snprintf(why,128,"it took too long");return 0;}
    return 1;
}
/* Between two attempts to get memory. The kernel tells of stalls for some seconds after a large
   program was started or built, however much is free; then nothing is admitted for so long. */
int engine_patient(engines *g,uint64_t *until,char *why) {
    if(!*until)*until=now_ns()+g->c.admit_ns;
    if(!patient(g,UINT64_MAX,why))return 0;
    if(now_ns()>=*until){(void)snprintf(why,128,"no room in memory for a page now");return 0;}
    (void)aios_processes_wait(g->processes,SECOND/20);
    return 1;
}
int engine_start(engines *g,uint32_t *at,char *why) {
    uint32_t i=0;
    while(i<g->c.count && g->at[i].used)i++;
    if(i==g->c.count){(void)snprintf(why,128,"every browser engine is in use");return AIOS_REFUSED;}
    aios_workload_spec s;memset(&s,0,sizeof(s));
    s.name="browser";s.reserve_bytes=g->c.memory_bytes;s.tasks=g->c.tasks;s.links=1;s.link[0]=(aios_link_config){1,ENGINE_FRAME,5*SECOND};
    s.ready=AIOS_READY_LINE;s.ready_line="READY";s.ready_ns=g->c.start_ns;s.stop=AIOS_STOP_BY_INPUT;
    int rc=aios_workload_register(g->table,&s,&g->at[i].w);
    if(rc!=AIOS_OK){(void)snprintf(why,128,"no place for a browser engine (%d)",rc);return rc;}
    g->at[i].used=1;
    /* A moment may help: just after the start nothing has been measured yet, and what has just
       ended may not have been counted. */
    uint64_t enough=0;
    while((rc=aios_workload_admit(g->table,g->at[i].w))==AIOS_REFUSED && engine_patient(g,&enough,why));
    if(rc!=AIOS_OK){if(rc!=AIOS_REFUSED)(void)snprintf(why,128,"the browser engine is not admitted (%d)",rc);engine_stop(g,i);return AIOS_REFUSED;}
    aios_launch l;memset(&l,0,sizeof(l));
    l.program=g->c.program;l.arguments=g->c.arguments;l.environment=g->c.environment;l.links=1;l.link[0].input=3;l.link[0].output=4;
    l.descriptors=1024;                                         /* file_bytes 0: it can write no file at all */
    rc=aios_workload_start(g->table,g->at[i].w,&l);
    const uint64_t until=now_ns()+g->c.start_ns+5*SECOND;
    aios_workload_snapshot q;
    while(rc==AIOS_OK && look(g,i,&q) && q.state==AIOS_WORKLOAD_STARTING){if(!patient(g,until,why))rc=AIOS_EXPIRED;else turn(g);}
    if(rc==AIOS_OK && engine_alive(g,i,NULL,NULL)){*at=i;return AIOS_OK;}
    if(rc!=AIOS_EXPIRED)explain(g,i,why);
    engine_stop(g,i);
    return AIOS_LOST;
}
void engine_stop(engines *g,uint32_t at) {
    if(at>=g->c.count || !g->at[at].used)return;
    const aios_workload w=g->at[at].w;aios_workload_snapshot s;
    if(look(g,at,&s) && s.state>=AIOS_WORKLOAD_STARTING && s.state<=AIOS_WORKLOAD_RUNNING)
        if(s.outstanding || aios_workload_drain(g->table,w,SECOND/2,1)!=AIOS_OK)(void)aios_workload_terminate(g->table,w);
    /* A killed process is gone soon; whatever takes longer is tried again with the next stop. */
    const uint64_t until=now_ns()+10*SECOND;
    while(look(g,at,&s) && s.state>=AIOS_WORKLOAD_STARTING && s.state<AIOS_WORKLOAD_ENDED && now_ns()<until)turn(g);
    if(aios_workload_retire(g->table,w)==AIOS_OK)g->at[at].used=0;
}
static uint32_t number(const unsigned char *p){return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
/* One question and its answer, of which the first byte says what it is. */
static int ask(engines *g,uint32_t at,const void *frame,uint32_t bytes,unsigned char *answer,uint32_t *got,uint64_t until,char *why) {
    const aios_workload w=g->at[at].w;int rc;
    const uint64_t from=now_ns();
    while((rc=aios_workload_send(g->table,w,0,frame,bytes,until>from?until-from:1))==AIOS_BUSY || rc==AIOS_REFUSED) {
        if(!engine_alive(g,at,NULL,NULL)){rc=AIOS_LOST;break;}
        if(!patient(g,until,why))return AIOS_EXPIRED;
        turn(g);
    }
    while(rc==AIOS_OK && (rc=aios_workload_receive(g->table,w,0,answer,ENGINE_FRAME,got))==AIOS_BUSY) {
        if(!patient(g,until,why))return AIOS_EXPIRED;
        turn(g);rc=AIOS_OK;
    }
    if(rc==AIOS_EXPIRED)(void)snprintf(why,128,"it took too long");
    else if(rc!=AIOS_OK)explain(g,at,why);
    return rc;
}
int engine_load(engines *g,uint32_t at,const char *address,page_facts *f,char **text,uint32_t *bytes,char *why) {
    unsigned char out[PAGE_URL+1],in[ENGINE_FRAME+1];uint32_t n=0,length=1;
    *text=NULL;*bytes=0;
    out[0]='X';
    if(address){out[0]='G';length+=(uint32_t)strlen(address);memcpy(out+1,address,length-1);}
    const uint64_t until=now_ns()+g->c.load_ns;
    int rc=ask(g,at,out,length,in,&n,until,why);if(rc!=AIOS_OK)return rc;
    if(in[0]=='E'){text_clean((char*)in+1,n-1,0);(void)snprintf(why,128,"%.*s",(int)text_cut((char*)in+1,n-1,120),in+1);return AIOS_REFUSED;}
    if(in[0]!='K' || n<15)goto nonsense;
    uint32_t whole=number(in+5),total=whole,name=in[13]|(uint32_t)in[14]<<8;
    if(name>PAGE_URL || 15+name>n)goto nonsense;
    char url[PAGE_URL+1];memcpy(url,in+15,name);url[name]=0;
    if(strlen(url)!=name || !page_url_valid(url))goto nonsense;
    page_facts q;memset(&q,0,sizeof(q));
    memcpy(q.url,url,name+1);memcpy(q.account,f->account,sizeof(q.account));
    size_t title=text_cut((char*)in+15+name,n-15-name,PAGE_TITLE);
    memcpy(q.title,in+15+name,title);text_clean(q.title,title,0);
    q.status=number(in+1);q.flags=number(in+9)&(PAGE_TRUNCATED|PAGE_FORMS);
    if(total>g->c.text_bytes){total=(uint32_t)g->c.text_bytes;q.flags|=PAGE_TRUNCATED;}
    char *t=malloc((size_t)total+1);if(!t){(void)snprintf(why,128,"no memory");return AIOS_NOMEM;}
    uint32_t have=0;
    while(have<total) {
        out[0]='R';for(int k=0;k<4;k++)out[1+k]=(unsigned char)(have>>8*k);
        rc=ask(g,at,out,5,in,&n,until,why);
        if(rc!=AIOS_OK){free(t);return rc;}
        if(in[0]!='T' || n-1>whole-have){free(t);goto nonsense;}
        if(n==1)break;
        /* The end of what is kept may be in the middle of a piece. */
        const uint32_t more=n-1>total-have?(uint32_t)text_cut((char*)in+1,n-1,total-have):n-1;
        memcpy(t+have,in+1,more);have+=more;
        if(more<n-1)break;
    }
    text_clean(t,have,1);t[have]=0;
    q.position=!strcmp(q.url,f->url)?f->position:0;
    *f=q;*text=t;*bytes=have;
    return AIOS_OK;
nonsense:
    (void)snprintf(why,128,"the browser engine gave an answer that makes no sense");
    return AIOS_FOREIGN;
}
