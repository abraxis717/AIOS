/* S9G: the same work for another process. The other side is this program again, started
 * anew with --serve, so nothing but the socket connects the two. */
#include "fixture.h"
#include <aios/client.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

/* --- the process that offers it ----------------------------------------------- */
static host sh;static table st;
/* A connection has a context, and a context a state: as in the process itself. */
static int connected(void *user,const aios_peer *peer,aios_drone context) {
    aios_block b;void *p;(void)user;
    if(peer->uid!=getuid())return AIOS_FOREIGN;
    int rc=aios_memory_allocate(sh.memory,context,sizeof(state),64,&b,&p);if(rc!=AIOS_OK)return rc;
    state_begin(p,0);
    return aios_context_set_state(sh.authority,context,p);
}
typedef struct {uint32_t done;} job;
static int offer(void *user,aios_call *call,aios_lane_view *lane) {
    aios_call_info c;void *p;uint32_t n=0;(void)user;
    OK(aios_call_describe(call,&c));lane->operations=1;
    if(c.operation==SERVE_ECHO){const int rc=aios_call_answer(call,0,c.data,c.bytes);return rc==AIOS_BUSY?AIOS_TASK_DEFER:rc;}
    if(c.operation==SERVE_WAIT){while(!aios_lane_cancel_requested(lane))rest_ns(100000);return -1;}
    if(c.operation==SERVE_CRASH)raise(SIGKILL);
    if((c.operation!=SERVE_STEPS && c.operation!=SERVE_WATCH && c.operation!=SERVE_BEGIN) || c.bytes!=sizeof(n))return -2;
    memcpy(&n,c.data,sizeof(n));
    OK(aios_context_get_state(sh.authority,c.context,&p));state *s=p;
    if(c.operation==SERVE_BEGIN){state_begin(s,n);return AIOS_TASK_DONE;}
    job *j=c.state;
    if(!j){NEED((j=calloc(1,sizeof(*j))));OK(aios_call_set_state(call,j));}
    while(j->done<n) {
        if(aios_lane_cancel_requested(lane))return -3;
        state next=*s;state_step(st.words,&next,32);
        if(c.operation==SERVE_WATCH) {             /* a piece for every step, and no step without its piece */
            const int rc=aios_call_answer(call,1,&next,sizeof(next));
            if(rc==AIOS_BUSY)return AIOS_TASK_DEFER;
            if(rc!=AIOS_OK)return -3;
        }
        *s=next;j->done++;
    }
    const int rc=aios_call_answer(call,0,s,sizeof(*s));
    return rc==AIOS_BUSY?AIOS_TASK_DEFER:rc;
}
static void ended(void *user,const aios_call_info *c,uint32_t outcome){(void)user;(void)outcome;free(c->state);}
int serve(const char *name,const char *directory) {
    sigset_t s;int got;aios_service *service;
    sigemptyset(&s);sigaddset(&s,SIGTERM);sigaddset(&s,SIGUSR1);sigaddset(&s,SIGUSR2);
    NEED(!pthread_sigmask(SIG_BLOCK,&s,NULL));
    /* One queue for all, bounded by what the connections may ask for at once. */
    host_open(&sh,&(host_options){.lanes=4,.contexts=16,.private_bytes=16*MIB});table_open(&st,&sh,TABLE_WORDS);
    const aios_instance_parts p=host_parts(&sh);
    OK(aios_service_create(&p,&(aios_service_config){.name=name,.title="Steps of the external fixture",.directory=directory,
        .capabilities=5,.connections=16,.calls=8,.private_bytes=sizeof(state),.flags=AIOS_SERVICE_ORDERED,
        .serve=offer,.connected=connected,.ended=ended},&service));
    for(;;) {
        NEED(!sigwait(&s,&got));
        if(got==SIGTERM)break;
        atomic_store(&sh.declared,got==SIGUSR1?0:4);OK(aios_control_poke(sh.control));     /* capacity goes, and comes */
    }
    int rc;while((rc=aios_service_close(service,1,SECOND))==AIOS_BUSY){}
    OK(rc);table_close(&st,&sh);host_close(&sh);
    return 0;
}

/* --- this process -------------------------------------------------------------------- */
char service_directory[64];
pid_t server_start(const char *name) {
    if(!*service_directory){strcpy(service_directory,"/tmp/aios-external-XXXXXX");NEED(mkdtemp(service_directory));}
    (void)fflush(NULL);
    const pid_t child=fork();NEED(child>=0);
    if(!child){(void)prctl(PR_SET_PDEATHSIG,SIGKILL);execl("/proc/self/exe","external_fixture","--serve",name,service_directory,(char*)NULL);_exit(127);}
    return child;
}
void server_stop(pid_t child,int gently) {
    int status;
    NEED(!kill(child,gently?SIGTERM:SIGKILL) && waitpid(child,&status,0)==child);
    CHECK(gently?WIFEXITED(status) && !WEXITSTATUS(status):WIFSIGNALED(status));
}
void service_clean(const char *name) {
    char path[128];
    (void)snprintf(path,sizeof(path),"%s/%s.sock",service_directory,name);
    struct stat i;CHECK(lstat(path,&i)!=0);             /* it cleans up after itself, or whoever followed it did */
    (void)snprintf(path,sizeof(path),"%s/%s.lock",service_directory,name);(void)unlink(path);
    NEED(!rmdir(service_directory));*service_directory=0;
}
aios_client *client_open(const char *name) {
    aios_client *c;char why[128];const uint64_t t=now_ns();
    while(aios_client_connect(&(aios_client_config){.service=name,.directory=service_directory},&c,why,sizeof(why))!=AIOS_OK) {
        if(now_ns()-t>PATIENCE){fprintf(stderr,"%s\n",why);NEED(!"connected");}
        rest_ns(5*MS);
    }
    return c;
}
static uint64_t call(aios_client *c,uint32_t operation,uint32_t n) {
    uint64_t id;OK(aios_client_call(c,operation,&n,sizeof(n),SECOND,&id));return id;
}
static aios_client_event next(aios_client *c){aios_client_event e;OK(aios_client_next(c,PATIENCE,&e));return e;}
static uint32_t end_of(aios_client *c,uint64_t id){for(;;){aios_client_event e=next(c);if(e.type==AIOS_CLIENT_END){NEED(e.id==id);return e.outcome;}}}
/* n steps there against the same steps here, alone. */
static void steps(aios_client *c,const uint32_t *words,state *mine,uint32_t operation,uint32_t n) {
    const uint64_t id=call(c,operation,n);uint32_t pieces=0;int right=0;
    for(;;) {
        aios_client_event e=next(c);NEED(e.id==id);
        if(e.type==AIOS_CLIENT_END){NEED(e.outcome==AIOS_CALL_DONE && right);break;}
        NEED(e.bytes==sizeof(state));
        if(e.kind){pieces++;state_step(words,mine,32);NEED(!memcmp(e.data,mine,sizeof(state)));continue;}
        while(operation==SERVE_STEPS && pieces<n){pieces++;state_step(words,mine,32);}
        right=pieces==n && !memcmp(e.data,mine,sizeof(state));
    }
}
typedef struct {const char *name;const uint32_t *words;uint32_t number;} visitor;
static void *visit(void *user) {
    const visitor *v=user;state mine;aios_client *c=client_open(v->name);uint32_t seed=v->number+7;
    NEED(end_of(c,call(c,SERVE_BEGIN,v->number))==AIOS_CALL_DONE);state_begin(&mine,v->number);
    for(int i=0;i<40;i++)steps(c,v->words,&mine,i%2?SERVE_WATCH:SERVE_STEPS,1+next_random(&seed)%50);
    OK(aios_client_close(c));return NULL;
}
void stage_service(void) {
    static uint32_t words[TABLE_WORDS];table_fill(words,TABLE_WORDS);
    const char *name="fixture";pid_t server=server_start(name);
    aios_client *c=client_open(name);aios_service_info i;state mine;aios_client_event e;uint64_t id[9];
    OK(aios_client_describe(c,&i));
    CHECK(i.protocol==AIOS_SERVICE_PROTOCOL && !strcmp(i.name,name) && i.capabilities==5 && i.calls==8 && i.message_bytes==64*KIB);
    /* Eight processes' worth of peers, each with a state of its own over there. */
    visitor v[8];pthread_t t[8];
    for(uint32_t k=0;k<8;k++){v[k]=(visitor){name,words,k+1};NEED(!pthread_create(&t[k],NULL,visit,&v[k]));}
    for(int k=0;k<8;k++)NEED(!pthread_join(t[k],NULL));
    checks+=8*40;
    state_begin(&mine,0);steps(c,words,&mine,SERVE_WATCH,500);CHECK(mine.steps==500);
    /* Too much, too long, unknown, and over there nobody minds. */
    static uint8_t large[64*1024+1];
    CHECK(aios_client_call(c,SERVE_ECHO,large,sizeof(large),SECOND,&id[0])==AIOS_INVALID);
    CHECK(end_of(c,call(c,77,0))==AIOS_CALL_FAILED);
    for(int k=0;k<8;k++)id[k]=call(c,SERVE_WAIT,0);
    CHECK(aios_client_call(c,SERVE_WAIT,NULL,0,0,&id[8])==AIOS_BUSY);
    for(int k=7;k>=0;k--)OK(aios_client_cancel(c,id[k]));
    for(int k=0;k<8;k++){e=next(c);NEED(e.type==AIOS_CLIENT_END && (e.outcome==AIOS_CALL_CANCELLED || e.outcome==AIOS_CALL_FAILED));}
    /* No capacity over there: it says so, keeps the call, and answers later. */
    NEED(!kill(server,SIGUSR1));
    aios_service_state s={0};
    AWAIT((aios_client_ask(c),e=next(c),e.type==AIOS_CLIENT_STATE) && (memcpy(&s,e.data,sizeof(s)),s.condition==AIOS_SERVICE_WAITING));
    CHECK(!s.lanes);
    id[0]=call(c,SERVE_STEPS,3);
    CHECK(aios_client_next(c,30*MS,&e)==AIOS_BUSY);
    NEED(!kill(server,SIGUSR2));
    e=next(c);for(int k=0;k<3;k++)state_step(words,&mine,32);
    CHECK(e.type==AIOS_CLIENT_PIECE && !memcmp(e.data,&mine,sizeof(mine)) && end_of(c,id[0])==AIOS_CALL_DONE);
    /* It dies in the middle of a call; what comes after it has nothing to do with it. */
    for(int round=0;round<3;round++) {
        id[0]=call(c,round==1?SERVE_CRASH:SERVE_WAIT,0);
        if(round!=1)server_stop(server,0);else {int status;NEED(waitpid(server,&status,0)==server && WIFSIGNALED(status));}
        CHECK(end_of(c,id[0])==AIOS_CALL_LOST);
        CHECK(aios_client_next(c,PATIENCE,&e)==AIOS_REFUSED && aios_client_call(c,SERVE_ECHO,"x",1,SECOND,&id[1])==AIOS_REFUSED);
        OK(aios_client_close(c));
        CHECK(aios_client_connect(&(aios_client_config){.service=name,.directory=service_directory},&c,NULL,0)==AIOS_REFUSED);
        server=server_start(name);c=client_open(name);
        state_begin(&mine,0);steps(c,words,&mine,SERVE_STEPS,20);CHECK(mine.steps==20);
    }
    /* An orderly end tells those who wait. */
    id[0]=call(c,SERVE_WAIT,0);
    server_stop(server,1);
    CHECK(end_of(c,id[0])!=AIOS_CALL_DONE);OK(aios_client_close(c));
    service_clean(name);
}
